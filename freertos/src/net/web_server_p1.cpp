#include "web_server_p1.h"
#include "fs_p1.h"
#include "net_p1.h"
#include "p1_board.h"

#include "core/http_request.h"
#include "core/http_security.h"
#include "core/json_utils.h"
#include "core/timer.h"
#include "core/types.h"
#include "generated/web_ui_gz.h"
#include "version.h"

#include "lwip/sockets.h"

#include "FreeRTOS.h"
#include "task.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace garadget_rtos {

namespace {

WebServerContext g_ctx{};

TaskHandle_t g_http_task = nullptr;
StaticTask_t g_http_tcb;
StackType_t  g_http_stack[768];

/* Off-stack request/response buffers (single active connection serialized in http_task) */
garadget::HttpRequestParser g_req_parser;
garadget::MonotonicMillis   g_uptime_clock;
char                        g_resp_buf[1600];

uint32_t tick_ms() {
    return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

bool send_all(int sock, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    const uint32_t start = tick_ms();

    while (sent < len) {
        p1_iwdg_feed();
        const size_t chunk = ((len - sent) > 1024u) ? 1024u : (len - sent);
        const int n = lwip_send(sock, p + sent, chunk, 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
            if ((tick_ms() - start) >= 3000u) {
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        return false;
    }
    return true;
}

void send_text_response(int sock, int code, const char* reason, const char* contentType,
                        const char* body, size_t bodyLen) {
    char hdr[320];
    const int hlen = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: close\r\n\r\n",
        code, reason, contentType, static_cast<unsigned>(bodyLen));
    if (hlen > 0 && send_all(sock, hdr, static_cast<size_t>(hlen)) && body && bodyLen > 0) {
        send_all(sock, body, bodyLen);
    }
}

void send_gzip_html(int sock, const uint8_t* data, size_t len) {
    char hdr[360];
    const int hlen = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Encoding: gzip\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-cache\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: close\r\n\r\n",
        static_cast<unsigned>(len));
    if (hlen > 0 && send_all(sock, hdr, static_cast<size_t>(hlen))) {
        send_all(sock, data, len);
    }
}

bool is_known_system_action(const char* act) {
    return act && (std::strcmp(act, "scan") == 0 ||
                   std::strcmp(act, "sync-time") == 0 ||
                   std::strcmp(act, "ha-rediscover") == 0 ||
                   std::strcmp(act, "wifi-setup") == 0 ||
                   std::strcmp(act, "clear-wifi") == 0 ||
                   std::strcmp(act, "reboot") == 0 ||
                   std::strcmp(act, "factory-reset") == 0 ||
                   std::strcmp(act, "reset") == 0);
}

void format_local_time(uint32_t utcSec, const garadget::Timezone& tz, char out[24]) {
    if (utcSec == 0u) {
        out[0] = '\0';
        return;
    }
    const time_t localEpoch = static_cast<time_t>(
        static_cast<int64_t>(utcSec) +
        static_cast<int64_t>(tz.offsetMinutesForUtc(static_cast<time_t>(utcSec))) * 60);
    struct tm t{};
    gmtime_r(&localEpoch, &t);
    const unsigned yr  = static_cast<unsigned>(t.tm_year + 1900) % 10000u;
    const unsigned mon = static_cast<unsigned>(t.tm_mon + 1) % 100u;
    const unsigned day = static_cast<unsigned>(t.tm_mday) % 100u;
    const unsigned hr  = static_cast<unsigned>(t.tm_hour) % 100u;
    const unsigned min = static_cast<unsigned>(t.tm_min) % 100u;
    const unsigned sec = static_cast<unsigned>(t.tm_sec) % 100u;
    std::snprintf(out, 24, "%04u-%02u-%02u %02u:%02u:%02u", yr, mon, day, hr, min, sec);
}

void handle_client(int sock) {
    struct timeval tv{};
    tv.tv_sec  = 2;
    tv.tv_usec = 0;
    lwip_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec  = 3;
    lwip_setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    int nodelay = 1;
    lwip_setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    g_req_parser.reset();
    uint8_t rxChunk[128];
    const uint32_t deadline = tick_ms() + 2500u;

    while (g_req_parser.status() == garadget::HttpRequestParser::Status::Incomplete &&
           static_cast<int32_t>(deadline - tick_ms()) > 0) {
        p1_iwdg_feed();
        const int n = lwip_recv(sock, rxChunk, sizeof(rxChunk), 0);
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; ++i) {
            if (!g_req_parser.feedByte(rxChunk[i])) {
                break;
            }
        }
    }

    const auto parseStatus = g_req_parser.finish();
    if (parseStatus != garadget::HttpRequestParser::Status::Ready) {
        switch (parseStatus) {
            case garadget::HttpRequestParser::Status::HeadersTooLarge: {
                const char* err = "{\"ok\":false,\"error\":\"headers_too_large\"}";
                send_text_response(sock, 431, "Request Header Fields Too Large", "application/json", err, std::strlen(err));
                break;
            }
            case garadget::HttpRequestParser::Status::PayloadTooLarge: {
                const char* err = "{\"ok\":false,\"error\":\"payload_too_large\"}";
                send_text_response(sock, 413, "Payload Too Large", "application/json", err, std::strlen(err));
                break;
            }
            case garadget::HttpRequestParser::Status::BodyTimeout: {
                const char* err = "{\"ok\":false,\"error\":\"body_timeout\"}";
                send_text_response(sock, 408, "Request Timeout", "application/json", err, std::strlen(err));
                break;
            }
            default: {
                const char* err = "{\"ok\":false,\"error\":\"malformed_request\"}";
                send_text_response(sock, 400, "Bad Request", "application/json", err, std::strlen(err));
                break;
            }
        }
        return;
    }

    const char* method  = g_req_parser.method();
    const char* path    = g_req_parser.path();
    const char* reqBuf  = g_req_parser.rawHeaders();
    const size_t hdrLen = g_req_parser.headerLen();
    const char* body    = g_req_parser.body();
    const size_t bodyLen = g_req_parser.bodyLen();

    /* Serve gzipped Web UI dashboard without auth (JS handles 401/428 modals cleanly) */
    if (std::strcmp(method, "GET") == 0 &&
        (std::strcmp(path, "/") == 0 || std::strcmp(path, "/index.html") == 0)) {
        send_gzip_html(sock, garadget::kWebUiIndexGz, garadget::kWebUiIndexGzLen);
        return;
    }

    /* CSRF & Origin protection on all state-changing API requests */
    if (std::strncmp(path, "/api/", 5) == 0 &&
        !garadget::verifyCsrfProtection(reqBuf, hdrLen, method, path)) {
        const char* err = "{\"ok\":false,\"error\":\"csrf_rejected\"}";
        send_text_response(sock, 403, "Forbidden", "application/json", err, std::strlen(err));
        return;
    }

    /* Mandatory Web Admin Password gate + constant-time X-Auth-Token check */
    if (std::strncmp(path, "/api/", 5) == 0) {
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const bool hasPass = g_ctx.config->hasAdminPassword();
        const bool authOk = hasPass && garadget::verifyAuthToken(reqBuf, hdrLen, g_ctx.config->data().adminPass);
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        if (!hasPass) {
            const char* err = "{\"ok\":false,\"error\":\"password_setup_required\"}";
            send_text_response(sock, 428, "Precondition Required", "application/json", err, std::strlen(err));
            return;
        }
        if (!authOk) {
            const char* err = "{\"ok\":false,\"error\":\"unauthorized\"}";
            send_text_response(sock, 401, "Unauthorized", "application/json", err, std::strlen(err));
            return;
        }
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota") == 0) {
        const char* err = "{\"ok\":false,\"error\":\"ota_not_enabled_yet\"}";
        send_text_response(sock, 501, "Not Implemented", "application/json", err, std::strlen(err));
        return;
    }

    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/status") == 0) {
        NetStatus ns{};
        net_get_status(&ns);

        char dur[16], up[16], timeStr[24];
        const uint32_t nowMs = tick_ms();
        const uint64_t upMs = g_uptime_clock.update(nowMs);
        garadget::formatDuration(upMs, up, sizeof(up));

        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        garadget::formatDuration(g_ctx.door->timeInStatusMs(nowMs), dur, sizeof(dur));
        format_local_time(ns.timeSynced ? ns.unixTime : 0u, g_ctx.config->timezone(), timeStr);

        const auto& r = g_ctx.door->lastReading();
        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyString("status", garadget::doorStatusToString(g_ctx.door->status()));
        w.keyString("time", dur);
        w.keyUInt("sensor", r.reflectionPct);
        w.keyUInt("threshold", g_ctx.config->data().sensorThreshold);
        w.keyUInt("bright", r.brightnessPct);
        w.keyUInt("raw", r.rawBase);
        w.keyInt("signal", ns.rssi);
        w.keyUInt("smode", g_ctx.config->data().sensorMode);
        w.keyBool("wifiReady", ns.linkUp && ns.hasIp);
        w.keyBool("mqttEnabled", g_ctx.config->data().mqttEnabled != 0);
        w.keyBool("mqttConnected", g_ctx.mqtt && g_ctx.mqtt->isConnected());
        w.keyBool("ntpSynced", ns.timeSynced);
        w.keyString("localTime", timeStr);
        w.keyString("ver", garadget::kFirmwareVersion);
        w.keyString("sys", g_ctx.wifi->systemVersion());
        w.keyString("id", g_ctx.wifi->deviceId());
        w.keyString("ssid", ns.ssid);
        w.keyString("ip", ns.ip);
        w.keyString("snet", ns.netmask);
        w.keyString("gway", ns.gateway);
        w.keyString("dns", ns.dns);
        w.keyString("mac", ns.mac);
        w.keyString("uptime", up);
        w.keyUInt("freeMem", static_cast<uint32_t>(xPortGetFreeHeapSize()));

        w.keyArray("alerts");
        const size_t acount = g_ctx.alerts->historyCount();
        for (size_t i = 0; i < acount; ++i) {
            const auto& rec = g_ctx.alerts->historyItem(i);
            w.beginObject();
            w.keyString("type", rec.type);
            w.keyString("data", rec.data);
            w.keyUInt("up", rec.uptimeSec);
            w.endObject();
        }
        w.endArray();
        w.endObject();
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        send_text_response(sock, 200, "OK", "application/json", w.c_str(), w.length());
    } else if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/perf") == 0) {
        TaskStatus_t tasks[12];
        uint32_t totalRunTime = 0;
        const UBaseType_t count = uxTaskGetSystemState(tasks, sizeof(tasks) / sizeof(tasks[0]), &totalRunTime);
        if (totalRunTime == 0u) totalRunTime = 1u;

        /* Deterministic sort: highest priority first, IDLE at bottom */
        for (UBaseType_t i = 0; i < count; ++i) {
            for (UBaseType_t j = i + 1; j < count; ++j) {
                const bool swapIt = (tasks[j].uxCurrentPriority > tasks[i].uxCurrentPriority) ||
                                    (tasks[j].uxCurrentPriority == tasks[i].uxCurrentPriority &&
                                     std::strcmp(tasks[j].pcTaskName, tasks[i].pcTaskName) < 0);
                if (swapIt) {
                    const TaskStatus_t tmp = tasks[i];
                    tasks[i] = tasks[j];
                    tasks[j] = tmp;
                }
            }
        }

        uint32_t idlePermille = 0;
        for (UBaseType_t i = 0; i < count; ++i) {
            if (std::strcmp(tasks[i].pcTaskName, "IDLE") == 0) {
                idlePermille = static_cast<uint32_t>(
                    (static_cast<uint64_t>(tasks[i].ulRunTimeCounter) * 1000ULL) / totalRunTime);
                if (idlePermille > 1000u) idlePermille = 1000u;
                break;
            }
        }
        const uint32_t activePermille = (idlePermille <= 1000u) ? (1000u - idlePermille) : 0u;

        uint32_t fsUsed = 0, fsTotal = 0;
        fs_stats(&fsUsed, &fsTotal);
        NetStatus ns{};
        net_get_status(&ns);
        char mqttTcp[64];
        mqtt_tcp_last_status(mqttTcp, sizeof(mqttTcp));
        const uint8_t mqttAck = g_ctx.mqtt ? g_ctx.mqtt->lastConnAck() : 0u;

        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyUInt("cpuActive", activePermille);
        w.keyUInt("idle", idlePermille);
        w.keyUInt("heapFree", static_cast<uint32_t>(xPortGetFreeHeapSize()));
        w.keyUInt("heapMin", static_cast<uint32_t>(xPortGetMinimumEverFreeHeapSize()));
        w.keyUInt("heapTotal", static_cast<uint32_t>(configTOTAL_HEAP_SIZE));
        w.keyUInt("fsUsed", fsUsed);
        w.keyUInt("fsTotal", fsTotal);
        w.keyUInt("ethTx", ns.ethTx);
        w.keyUInt("ethRx", ns.ethRx);
        w.keyInt("rssi", ns.rssi);
        w.keyString("mqttTcp", mqttTcp);
        w.keyUInt("mqttAck", mqttAck);
        w.keyArray("tasks");
        for (UBaseType_t i = 0; i < count; ++i) {
            const uint32_t pm = static_cast<uint32_t>(
                (static_cast<uint64_t>(tasks[i].ulRunTimeCounter) * 1000ULL) / totalRunTime);
            w.beginObject();
            w.keyString("n", tasks[i].pcTaskName);
            w.keyUInt("p", static_cast<uint32_t>(tasks[i].uxCurrentPriority));
            w.keyUInt("cpu", pm);
            w.keyUInt("sf", static_cast<uint32_t>(tasks[i].usStackHighWaterMark * sizeof(StackType_t)));
            w.endObject();
        }
        w.endArray();
        w.endObject();

        send_text_response(sock, 200, "OK", "application/json", w.c_str(), w.length());
    } else if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/config") == 0) {
        NetStatus ns{};
        net_get_status(&ns);
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        g_ctx.config->toJson(g_resp_buf, sizeof(g_resp_buf),
                             g_ctx.wifi->deviceId(), g_ctx.wifi->systemVersion(),
                             ns.ssid, ns.ip, ns.mac);
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        send_text_response(sock, 200, "OK", "application/json", g_resp_buf, std::strlen(g_resp_buf));
    } else if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/config") == 0) {
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const int res = g_ctx.config->applyJsonConfig(body, bodyLen);
        bool triggerSaved = false;
        if (res > 0) {
            g_ctx.config->save(*g_ctx.storage);
            g_ctx.alerts->onConfigUpdated(tick_ms());
            triggerSaved = true;
        }
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        if (res < 0) {
            const char* err = "{\"ok\":false,\"error\":\"invalid_config\"}";
            send_text_response(sock, 400, "Bad Request", "application/json", err, std::strlen(err));
        } else {
            const char* ok = "{\"ok\":true}";
            send_text_response(sock, 200, "OK", "application/json", ok, std::strlen(ok));
            if (triggerSaved && g_ctx.onConfigSaved) {
                g_ctx.onConfigSaved(g_ctx.hookCtx);
            }
        }
    } else if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/command") == 0) {
        struct CmdCtx {
            char cmd[24] = {};
        } c;
        auto cb = [](const char* k, const char* v, bool, void* u) -> bool {
            if (std::strcmp(k, "command") == 0) {
                auto* ctx = static_cast<CmdCtx*>(u);
                std::strncpy(ctx->cmd, v, sizeof(ctx->cmd) - 1);
            }
            return true;
        };
        garadget::parseFlatJsonObject(body, bodyLen, cb, &c);
        const auto dc = garadget::parseDoorCommand(c.cmd);

        bool ok = false;
        if (dc != garadget::DoorCommand::None) {
            xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
            ok = g_ctx.door->executeCommand(dc, tick_ms());
            xSemaphoreGiveRecursive(g_ctx.appMutex);
        }

        if (ok) {
            const char* resp = "{\"ok\":true}";
            send_text_response(sock, 200, "OK", "application/json", resp, std::strlen(resp));
        } else {
            const char* err = "{\"ok\":false,\"error\":\"invalid_or_busy\"}";
            send_text_response(sock, 400, "Bad Request", "application/json", err, std::strlen(err));
        }
    } else if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/system") == 0) {
        struct ActCtx {
            char action[24] = {};
        } a;
        auto cb = [](const char* k, const char* v, bool, void* u) -> bool {
            if (std::strcmp(k, "action") == 0) {
                auto* ctx = static_cast<ActCtx*>(u);
                std::strncpy(ctx->action, v, sizeof(ctx->action) - 1);
            }
            return true;
        };
        garadget::parseFlatJsonObject(body, bodyLen, cb, &a);
        if (!is_known_system_action(a.action)) {
            const char* err = "{\"ok\":false,\"error\":\"unknown_action\"}";
            send_text_response(sock, 400, "Bad Request", "application/json", err, std::strlen(err));
            return;
        }
        const char* ok = "{\"ok\":true}";
        send_text_response(sock, 200, "OK", "application/json", ok, std::strlen(ok));
        if (g_ctx.onSystemAction) {
            g_ctx.onSystemAction(a.action, g_ctx.hookCtx);
        }
    } else {
        const char* nf = "{\"ok\":false,\"error\":\"not_found\"}";
        send_text_response(sock, 404, "Not Found", "application/json", nf, std::strlen(nf));
    }
}

void http_server_task(void* arg) {
    (void)arg;
    /* Wait for LwIP tcpip_thread to initialize */
    while (!g_ctx.wifi || !g_ctx.wifi->isReady()) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    int listenSock = -1;
    for (;;) {
        if (listenSock < 0) {
            listenSock = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (listenSock < 0) {
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            int opt = 1;
            lwip_setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

            struct sockaddr_in addr{};
            addr.sin_family      = AF_INET;
            addr.sin_port        = lwip_htons(80);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);

            if (lwip_bind(listenSock, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
                lwip_listen(listenSock, 3) < 0) {
                lwip_close(listenSock);
                listenSock = -1;
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
        }

        struct sockaddr_in peer{};
        socklen_t peerLen = sizeof(peer);
        const int clientSock = lwip_accept(listenSock, reinterpret_cast<struct sockaddr*>(&peer), &peerLen);
        if (clientSock >= 0) {
            handle_client(clientSock);
            lwip_close(clientSock);
        } else {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

}  // namespace

void web_server_start(const WebServerContext& ctx) {
    g_ctx = ctx;
    if (g_http_task == nullptr) {
        g_http_task = xTaskCreateStatic(
            http_server_task, "http_srv",
            sizeof(g_http_stack) / sizeof(g_http_stack[0]), nullptr,
            3, g_http_stack, &g_http_tcb);
    }
}

}  // namespace garadget_rtos
