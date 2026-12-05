#include "web_server_p1.h"
#include "fs_p1.h"
#include "net_p1.h"
#include "ota_p1.h"
#include "ota_pubkey.h"
#include "p1_board.h"
#include "softap_portal_html.h"
#include "tls_p1.h"

#include "core/http_request.h"
#include "core/http_security.h"
#include "core/json_utils.h"
#include "core/timer.h"
#include "core/types.h"
#include "generated/web_ui_gz.h"
#include "version.h"

#include "lwip/sockets.h"
#include "mbedtls/ssl.h"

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
StackType_t  g_http_stack[1152]; /* 4608 B for safe mbedTLS 3.6 ECDSA/X25519 handshakes */

/* Off-stack request/response buffers (single active connection serialized in http_task) */
garadget::HttpRequestParser g_req_parser;
garadget::MonotonicMillis   g_uptime_clock;
char                        g_resp_buf[1600];

struct HttpConn {
    int                  sock      = -1;
    mbedtls_ssl_context* ssl       = nullptr;
    bool                 keepAlive = false;
};

uint32_t tick_ms() {
    return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

int conn_recv(HttpConn& conn, void* buf, size_t len, uint32_t maxWaitMs = 1200u) {
    if (conn.ssl) {
        const uint32_t start = tick_ms();
        for (;;) {
            p1_iwdg_feed();
            const int n = mbedtls_ssl_read(conn.ssl, static_cast<unsigned char*>(buf), len);
            if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
                continue;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if ((tick_ms() - start) >= maxWaitMs) {
                    return -1;
                }
                vTaskDelay(pdMS_TO_TICKS(2));
                continue;
            }
            return n;
        }
    }
    p1_iwdg_feed();
    return lwip_recv(conn.sock, buf, len, 0);
}

bool send_all(HttpConn& conn, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    const uint32_t start = tick_ms();

    while (sent < len) {
        p1_iwdg_feed();
        const size_t chunk = ((len - sent) > 4096u) ? 4096u : (len - sent);
        if (conn.ssl) {
            const int n = mbedtls_ssl_write(conn.ssl, p + sent, chunk);
            if (n > 0) {
                sent += static_cast<size_t>(n);
                continue;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) {
                if ((tick_ms() - start) >= 3000u) {
                    return false;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            return false;
        }
        errno = 0;
        const int n = lwip_send(conn.sock, p + sent, chunk, 0);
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

void send_text_response(HttpConn& conn, int code, const char* reason, const char* contentType,
                        const char* body, size_t bodyLen) {
    char hdr[360];
    const int hlen = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %u\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: %s\r\n"
        "Keep-Alive: timeout=20\r\n\r\n",
        code, reason, contentType, static_cast<unsigned>(bodyLen),
        conn.keepAlive ? "keep-alive" : "close");
    if (hlen > 0 && send_all(conn, hdr, static_cast<size_t>(hlen)) && body && bodyLen > 0) {
        send_all(conn, body, bodyLen);
    }
}

void send_https_redirect(HttpConn& conn, const char* path) {
    /* Always redirect to the device's own LAN IP rather than trusting the client Host header */
    NetStatus ns{};
    net_get_status(&ns);
    if (ns.ip[0] == '\0') {
        const char* err = "{\"ok\":false,\"error\":\"https_required\"}";
        send_text_response(conn, 426, "Upgrade Required", "application/json", err, std::strlen(err));
        return;
    }
    const char* safePath = (path && path[0] == '/' && path[1] != '/') ? path : "/";
    char hdr[256];
    const int hlen = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 301 Moved Permanently\r\n"
        "Location: https://%s%s\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n",
        ns.ip, safePath);
    if (hlen > 0) {
        send_all(conn, hdr, static_cast<size_t>(hlen));
    }
}

bool is_relay_busy() {
    if (!g_ctx.door) return false;
    xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
    const bool busy = g_ctx.door->isClickSequenceBusy();
    xSemaphoreGiveRecursive(g_ctx.appMutex);
    return busy;
}

void send_gzip_html(HttpConn& conn, const uint8_t* data, size_t len) {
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
        "Connection: %s\r\n"
        "Keep-Alive: timeout=20\r\n\r\n",
        static_cast<unsigned>(len),
        conn.keepAlive ? "keep-alive" : "close");
    if (hlen > 0 && send_all(conn, hdr, static_cast<size_t>(hlen))) {
        send_all(conn, data, len);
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

/* Returns true if the connection handled a clean request and may be kept alive. */
bool handle_client(HttpConn& conn, bool isHttps) {
    g_req_parser.reset();
    uint8_t rxChunk[128];
    uint8_t leftover[128];
    size_t  leftoverLen = 0;
    const uint32_t deadline = tick_ms() + 1500u;

    while (g_req_parser.status() == garadget::HttpRequestParser::Status::Incomplete &&
           static_cast<int32_t>(deadline - tick_ms()) > 0) {
        const int n = conn_recv(conn, rxChunk, sizeof(rxChunk));
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; ++i) {
            if (!g_req_parser.feedByte(rxChunk[i])) {
                /* Preserve any streaming-upload body bytes that arrived in the same chunk */
                if (g_req_parser.isOtaStream() && (i + 1) < n) {
                    leftoverLen = static_cast<size_t>(n - (i + 1));
                    std::memcpy(leftover, rxChunk + i + 1, leftoverLen);
                }
                break;
            }
        }
    }

    if (g_req_parser.rawLen() == 0) {
        /* Clean peer close or speculative empty socket */
        return false;
    }

    const auto parseStatus = g_req_parser.finish();
    if (parseStatus != garadget::HttpRequestParser::Status::Ready) {
        conn.keepAlive = false;
        switch (parseStatus) {
            case garadget::HttpRequestParser::Status::HeadersTooLarge: {
                const char* err = "{\"ok\":false,\"error\":\"headers_too_large\"}";
                send_text_response(conn, 431, "Request Header Fields Too Large", "application/json", err, std::strlen(err));
                break;
            }
            case garadget::HttpRequestParser::Status::PayloadTooLarge: {
                const char* err = "{\"ok\":false,\"error\":\"payload_too_large\"}";
                send_text_response(conn, 413, "Payload Too Large", "application/json", err, std::strlen(err));
                break;
            }
            case garadget::HttpRequestParser::Status::BodyTimeout: {
                const char* err = "{\"ok\":false,\"error\":\"body_timeout\"}";
                send_text_response(conn, 408, "Request Timeout", "application/json", err, std::strlen(err));
                break;
            }
            default: {
                const char* err = "{\"ok\":false,\"error\":\"malformed_request\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                break;
            }
        }
        return false;
    }

    const char* method   = g_req_parser.method();
    const char* path     = g_req_parser.path();
    const char* reqBuf   = g_req_parser.rawHeaders();
    const size_t hdrLen  = g_req_parser.headerLen();
    const char* body     = g_req_parser.body();
    const size_t bodyLen = g_req_parser.bodyLen();

    /* Honor Connection: close from client if requested */
    if (conn.keepAlive) {
        size_t clen = 0;
        const char* chdr = garadget::findHttpHeaderValue(reqBuf, hdrLen, "connection", &clen);
        if (chdr && clen == 5 &&
            (chdr[0] == 'c' || chdr[0] == 'C') &&
            (chdr[1] == 'l' || chdr[1] == 'L') &&
            (chdr[2] == 'o' || chdr[2] == 'O') &&
            (chdr[3] == 's' || chdr[3] == 'S') &&
            (chdr[4] == 'e' || chdr[4] == 'E')) {
            conn.keepAlive = false;
        }
    }

    /* SoftAP Wi-Fi & Admin Password Setup Mode (192.168.0.1) */
    if (net_is_softap()) {
        conn.keepAlive = false;
        if (std::strcmp(method, "GET") == 0 &&
            (std::strcmp(path, "/") == 0 || std::strcmp(path, "/index.html") == 0)) {
            send_text_response(conn, 200, "OK", "text/html; charset=utf-8",
                               kSoftApPortalHtml, sizeof(kSoftApPortalHtml) - 1u);
            return false;
        }
        if (std::strcmp(method, "GET") == 0 &&
            (std::strcmp(path, "/api/softap/scan") == 0 || std::strcmp(path, "/api/softap/rescan") == 0)) {
            const bool rescan = (std::strcmp(path, "/api/softap/rescan") == 0);
            constexpr size_t kMaxAps = 12u;
            auto* aps = static_cast<bcm_scan_result_t*>(pvPortMalloc(sizeof(bcm_scan_result_t) * kMaxAps));
            size_t count = 0;
            if (aps) {
                count = net_softap_get_scan(aps, kMaxAps, rescan);
            }

            char apSsid[33];
            net_softap_ssid(apSsid);
            WifiCredentials saved{};
            const bool hasSaved = fs_wifi_load(&saved);

            xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
            const bool hasPass = g_ctx.config->hasAdminPassword();
            xSemaphoreGiveRecursive(g_ctx.appMutex);

            garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
            w.beginObject();
            w.keyString("apSsid", apSsid);
            w.keyString("id", g_ctx.wifi->deviceId());
            w.keyString("ver", garadget::kFirmwareVersion);
            w.keyBool("hasPass", hasPass);
            w.keyString("savedSsid", hasSaved ? saved.ssid : "");
            w.keyArray("aps");
            for (size_t i = 0; i < count; ++i) {
                if (aps[i].ssid[0] == '\0') continue;
                w.beginObject();
                w.keyString("s", aps[i].ssid);
                w.keyInt("r", aps[i].rssi);
                w.keyString("sec", bcm_security_str(aps[i].security));
                w.keyUInt("ch", aps[i].channel);
                w.endObject();
            }
            w.endArray();
            w.endObject();
            if (aps) vPortFree(aps);
            send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
            return false;
        }
        if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/softap/configure") == 0) {
            struct SoftApCfg {
                char ssid[33]  = {};
                char pass[65]  = {};
                char apass[33] = {};
                bool overflow  = false;
            } sc;
            auto cb = [](const char* k, const char* v, bool, void* u) -> bool {
                auto* s = static_cast<SoftApCfg*>(u);
                const size_t vlen = std::strlen(v);
                if (std::strcmp(k, "ssid") == 0) {
                    if (vlen >= sizeof(s->ssid)) { s->overflow = true; return false; }
                    std::memcpy(s->ssid, v, vlen + 1);
                } else if (std::strcmp(k, "pass") == 0) {
                    if (vlen >= sizeof(s->pass)) { s->overflow = true; return false; }
                    std::memcpy(s->pass, v, vlen + 1);
                } else if (std::strcmp(k, "apass") == 0) {
                    if (vlen >= sizeof(s->apass)) { s->overflow = true; return false; }
                    std::memcpy(s->apass, v, vlen + 1);
                }
                return true;
            };
            if (!garadget::parseFlatJsonObject(body, bodyLen, cb, &sc) || sc.overflow) {
                const char* err = "{\"ok\":false,\"error\":\"invalid_input\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                return false;
            }

            WifiCredentials existing{};
            const bool hasExistingWifi = fs_wifi_load(&existing);
            const size_t ssidLen = std::strlen(sc.ssid);
            const size_t passLen = std::strlen(sc.pass);
            const size_t apassLen = std::strlen(sc.apass);

            if (ssidLen == 0u && !hasExistingWifi) {
                const char* err = "{\"ok\":false,\"error\":\"ssid_required\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                return false;
            }
            if (ssidLen > 0u && passLen > 0u && (passLen < 8u || passLen > 63u)) {
                const char* err = "{\"ok\":false,\"error\":\"invalid_wifi_pass\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                return false;
            }

            xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
            const bool hadPass = g_ctx.config->hasAdminPassword();
            int passRes = 0;
            if (apassLen > 0u) {
                passRes = g_ctx.config->setParam("apass", sc.apass, garadget::ConfigScope::Full);
                if (passRes > 0) {
                    g_ctx.config->save(*g_ctx.storage);
                }
            }
            xSemaphoreGiveRecursive(g_ctx.appMutex);

            if (apassLen == 0u && !hadPass) {
                const char* err = "{\"ok\":false,\"error\":\"admin_pass_required\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                return false;
            }
            if (passRes < 0) {
                const char* err = "{\"ok\":false,\"error\":\"invalid_admin_pass\"}";
                send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
                return false;
            }
            if (ssidLen > 0u) {
                if (!fs_wifi_save(sc.ssid, sc.pass)) {
                    const char* err = "{\"ok\":false,\"error\":\"wifi_save_failed\"}";
                    send_text_response(conn, 500, "Internal Server Error", "application/json", err, std::strlen(err));
                    return false;
                }
            }

            const char* resp = "{\"ok\":true,\"rebooting\":true}";
            send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
            if (g_ctx.onSystemAction) {
                g_ctx.onSystemAction("ota-reboot", g_ctx.hookCtx);
            }
            return false;
        }
        if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/softap/exit") == 0) {
            const char* resp = "{\"ok\":true,\"rebooting\":true}";
            send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
            if (g_ctx.onSystemAction) {
                g_ctx.onSystemAction("ota-reboot", g_ctx.hookCtx);
            }
            return false;
        }
        /* Captive-portal probe redirect for iOS/Android/Windows/macOS */
        const char* redir =
            "HTTP/1.1 302 Found\r\n"
            "Location: http://192.168.0.1/\r\n"
            "Cache-Control: no-store\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n\r\n";
        send_all(conn, redir, std::strlen(redir));
        return false;
    }

    /* Optional HTTPS-only redirect on port 80 when both htps and htpo flags are enabled */
    if (!isHttps && tls_is_ready()) {
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const uint8_t tf = g_ctx.config->data().tlsFlags;
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        const bool httpsEn   = (tf & garadget::DeviceConfig::kTlsFlagHttpsEnable) != 0;
        const bool httpsOnly = (tf & garadget::DeviceConfig::kTlsFlagHttpsOnly) != 0;
        if (httpsEn && httpsOnly) {
            conn.keepAlive = false;
            send_https_redirect(conn, path);
            return false;
        }
    }

    /* Fast cached 204 for /favicon.ico so browsers stop re-requesting it */
    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/favicon.ico") == 0) {
        char hdr[160];
        const int hlen = std::snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 204 No Content\r\n"
            "Cache-Control: public, max-age=86400\r\n"
            "Content-Length: 0\r\n"
            "Connection: %s\r\n\r\n",
            conn.keepAlive ? "keep-alive" : "close");
        if (hlen > 0) send_all(conn, hdr, static_cast<size_t>(hlen));
        return conn.keepAlive;
    }

    /* Serve gzipped Web UI dashboard without auth (JS handles 401/428 modals cleanly) */
    if ((std::strcmp(method, "GET") == 0 || std::strcmp(method, "HEAD") == 0) &&
        (std::strcmp(path, "/") == 0 || std::strcmp(path, "/index.html") == 0)) {
        if (std::strcmp(method, "HEAD") == 0) {
            send_text_response(conn, 200, "OK", "text/html; charset=utf-8", nullptr, 0);
        } else {
            send_gzip_html(conn, garadget::kWebUiIndexGz, garadget::kWebUiIndexGzLen);
        }
        return conn.keepAlive;
    }

    /* CSRF & Origin protection on all state-changing API requests */
    if (std::strncmp(path, "/api/", 5) == 0 &&
        !garadget::verifyCsrfProtection(reqBuf, hdrLen, method, path)) {
        const char* err = "{\"ok\":false,\"error\":\"csrf_rejected\"}";
        send_text_response(conn, 403, "Forbidden", "application/json", err, std::strlen(err));
        return conn.keepAlive;
    }

    /* Mandatory Web Admin Password gate + constant-time X-Auth-Token check */
    if (std::strncmp(path, "/api/", 5) == 0) {
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const bool hasPass = g_ctx.config->hasAdminPassword();
        const bool authOk = hasPass && garadget::verifyAuthToken(reqBuf, hdrLen, g_ctx.config->data().adminPass);
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        if (!hasPass) {
            const char* err = "{\"ok\":false,\"error\":\"password_setup_required\"}";
            send_text_response(conn, 428, "Precondition Required", "application/json", err, std::strlen(err));
            return conn.keepAlive;
        }
        if (!authOk) {
            const char* err = "{\"ok\":false,\"error\":\"unauthorized\"}";
            send_text_response(conn, 401, "Unauthorized", "application/json", err, std::strlen(err));
            return conn.keepAlive;
        }
    }

    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/ota/info") == 0) {
        garadget_ota_ctrl_t ctrl{};
        const bool hasCtrl = ota_read_ctrl(&ctrl);
        char backVer[16] = {};
        const bool hasBack = ota_has_valid_backup(backVer);
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const uint8_t tf = g_ctx.config->data().tlsFlags;
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyString("ver", garadget::kFirmwareVersion);
        w.keyString("sigAlgo", "ECDSA P-256");
        w.keyString("keyId", GARADGET_OTA_PUBKEY_ID);
        w.keyString("state", hasCtrl ? ota_state_str(ctrl.state) : "idle");
        w.keyUInt("stagedSize", hasCtrl ? ctrl.image_size : 0u);
        w.keyBool("hasBackup", hasBack);
        w.keyString("backupVer", backVer);
        w.keyBool("upchk", (tf & garadget::DeviceConfig::kTlsFlagUpdateCheckOff) == 0);
        w.keyBool("upbeta", (tf & garadget::DeviceConfig::kTlsFlagUpdateBeta) != 0);
        w.keyBool("otaunsig", (tf & garadget::DeviceConfig::kTlsFlagOtaUnsigned) != 0);
        w.endObject();
        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
        return conn.keepAlive;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota/rollback") == 0) {
        conn.keepAlive = false;
        if (is_relay_busy()) {
            const char* err = "{\"ok\":false,\"error\":\"relay_busy\"}";
            send_text_response(conn, 503, "Service Unavailable", "application/json", err, std::strlen(err));
            return false;
        }
        char errBuf[40] = {};
        if (!ota_request_rollback(errBuf, sizeof(errBuf))) {
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}",
                          errBuf[0] ? errBuf : "rollback_failed");
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }
        const char* resp = "{\"ok\":true,\"rebooting\":true}";
        send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
        if (g_ctx.onSystemAction) {
            g_ctx.onSystemAction("ota-reboot", g_ctx.hookCtx);
        }
        return false;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota/begin") == 0) {
        if (is_relay_busy()) {
            conn.keepAlive = false;
            const char* err = "{\"ok\":false,\"error\":\"relay_busy\"}";
            send_text_response(conn, 503, "Service Unavailable", "application/json", err, std::strlen(err));
            return false;
        }
        const size_t cl = g_req_parser.contentLength();
        constexpr size_t kHdrV1 = sizeof(garadget_ota_header_t);
        constexpr size_t kHdrV2 = sizeof(garadget_ota_header_v2_t);
        if (cl != kHdrV1 && cl != kHdrV2) {
            conn.keepAlive = false;
            const char* err = "{\"ok\":false,\"error\":\"invalid_ota_header_size\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }
        garadget_ota_header_v2_t hdrV2{};
        uint8_t* hdrBytes = reinterpret_cast<uint8_t*>(&hdrV2);
        size_t hdrGot = 0;
        if (leftoverLen > 0u) {
            const size_t take = (leftoverLen < cl) ? leftoverLen : cl;
            std::memcpy(hdrBytes, leftover, take);
            hdrGot = take;
        }
        const uint32_t dl = tick_ms() + 4000u;
        while (hdrGot < cl && static_cast<int32_t>(dl - tick_ms()) > 0) {
            const int n = conn_recv(conn, hdrBytes + hdrGot, cl - hdrGot);
            if (n <= 0) break;
            hdrGot += static_cast<size_t>(n);
        }
        if (hdrGot != cl) {
            conn.keepAlive = false;
            const char* err = "{\"ok\":false,\"error\":\"incomplete_ota_header\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }

        /* Online updates ALWAYS require a valid ECDSA P-256 signature; offline uploads require it unless otaunsig=1 */
        size_t srcLen = 0;
        const char* srcHdr = garadget::findHttpHeaderValue(reqBuf, hdrLen, "x-ota-source", &srcLen);
        const bool isOnline = (srcHdr && srcLen == 6u && std::strncmp(srcHdr, "online", 6) == 0);
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const bool allowUnsignedOffline = (g_ctx.config->data().tlsFlags & garadget::DeviceConfig::kTlsFlagOtaUnsigned) != 0;
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        const bool requireSigned = isOnline || !allowUnsignedOffline;

        char errBuf[40] = {};
        if (!ota_stage_begin_v2(&hdrV2, requireSigned, errBuf, sizeof(errBuf))) {
            conn.keepAlive = false;
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}",
                          errBuf[0] ? errBuf : "invalid_ota_header");
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }
        const char* ok = "{\"ok\":true}";
        send_text_response(conn, 200, "OK", "application/json", ok, std::strlen(ok));
        return conn.keepAlive;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota/chunk") == 0) {
        const size_t cl = g_req_parser.contentLength();
        if (cl == 0u || cl > 3072u) {
            conn.keepAlive = false;
            ota_stage_abort();
            const char* err = "{\"ok\":false,\"error\":\"invalid_chunk_size\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }
        size_t loPos = 0;
        size_t remaining = cl;
        uint8_t* streamBuf = reinterpret_cast<uint8_t*>(g_resp_buf);
        constexpr size_t kPiece = 1024u;
        const uint32_t dl = tick_ms() + 8000u;
        bool ok = true;
        while (remaining > 0u) {
            const size_t want = (remaining > kPiece) ? kPiece : remaining;
            int n = 0;
            if (loPos < leftoverLen) {
                const size_t avail = leftoverLen - loPos;
                const size_t take = (avail < want) ? avail : want;
                std::memcpy(streamBuf, leftover + loPos, take);
                loPos += take;
                n = static_cast<int>(take);
            } else if (static_cast<int32_t>(dl - tick_ms()) <= 0) {
                n = -1;
            } else {
                n = conn_recv(conn, streamBuf, want);
            }
            if (n <= 0 || !ota_stage_write(streamBuf, static_cast<size_t>(n))) {
                ok = false;
                break;
            }
            remaining -= static_cast<size_t>(n);
        }
        if (!ok) {
            conn.keepAlive = false;
            ota_stage_abort();
            const char* err = "{\"ok\":false,\"error\":\"chunk_write_failed\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }
        const char* resp = "{\"ok\":true}";
        send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
        return conn.keepAlive;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota/finish") == 0) {
        conn.keepAlive = false;
        char finErr[32] = {};
        if (!ota_stage_finish(finErr, sizeof(finErr))) {
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}",
                          finErr[0] ? finErr : "ota_verify_failed");
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }
        garadget_ota_ctrl_t ctrl{};
        const bool hasCtrl = ota_read_ctrl(&ctrl);
        char verClean[9] = {};
        if (hasCtrl) std::memcpy(verClean, ctrl.fw_version, 8);
        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyBool("ok", true);
        w.keyUInt("size", hasCtrl ? ctrl.image_size : 0u);
        w.keyString("ver", verClean);
        w.keyBool("rebooting", true);
        w.endObject();
        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
        if (g_ctx.onSystemAction) {
            g_ctx.onSystemAction("ota-reboot", g_ctx.hookCtx);
        }
        return false;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/ota") == 0) {
        conn.keepAlive = false;
        if (is_relay_busy()) {
            const char* err = "{\"ok\":false,\"error\":\"relay_busy\"}";
            send_text_response(conn, 503, "Service Unavailable", "application/json", err, std::strlen(err));
            return false;
        }
        const size_t cl = g_req_parser.contentLength();
        constexpr size_t kHdrSize = sizeof(garadget_ota_header_t);
        constexpr size_t kMinOta  = kHdrSize + 256u;
        constexpr size_t kMaxOta  = sizeof(garadget_ota_header_v2_t) + GARADGET_APP_MAX_SIZE;

        if (cl < kMinOta || cl > kMaxOta) {
            const char* err = "{\"ok\":false,\"error\":\"invalid_ota_size\"}";
            send_text_response(conn, 413, "Payload Too Large", "application/json", err, std::strlen(err));
            return false;
        }

        /* Honor Expect: 100-continue (sent by curl for uploads > 1 KB) */
        size_t expLen = 0;
        const char* expHdr = garadget::findHttpHeaderValue(reqBuf, hdrLen, "expect", &expLen);
        if (expHdr && expLen >= 12u) {
            const char* cont = "HTTP/1.1 100 Continue\r\n\r\n";
            send_all(conn, cont, std::strlen(cont));
        }

        /* Helper to read bytes seamlessly from leftover[] first, then socket/TLS */
        size_t loPos = 0;
        const uint32_t otaDeadline = tick_ms() + 90000u;
        auto read_stream = [&](uint8_t* dst, size_t want) -> int {
            if (loPos < leftoverLen) {
                const size_t avail = leftoverLen - loPos;
                const size_t take  = (avail < want) ? avail : want;
                std::memcpy(dst, leftover + loPos, take);
                loPos += take;
                return static_cast<int>(take);
            }
            if (static_cast<int32_t>(otaDeadline - tick_ms()) <= 0) {
                return -1;
            }
            return conn_recv(conn, dst, want);
        };

        /* 1. Read 64-byte base header (and optional 64-byte ECDSA P-256 v2 signature) */
        garadget_ota_header_v2_t hdrV2{};
        uint8_t* hdrBytes = reinterpret_cast<uint8_t*>(&hdrV2);
        size_t hdrGot = 0;
        while (hdrGot < kHdrSize) {
            const int n = read_stream(hdrBytes + hdrGot, kHdrSize - hdrGot);
            if (n <= 0) break;
            hdrGot += static_cast<size_t>(n);
        }
        if (hdrGot != kHdrSize || !garadget_ota_validate_header(&hdrV2.base)) {
            const char* err = "{\"ok\":false,\"error\":\"invalid_ota_header\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }
        const size_t fullHdrSize = hdrV2.base.header_size;
        while (hdrGot < fullHdrSize) {
            const int n = read_stream(hdrBytes + hdrGot, fullHdrSize - hdrGot);
            if (n <= 0) break;
            hdrGot += static_cast<size_t>(n);
        }
        if (hdrGot != fullHdrSize || (hdrV2.base.image_size + fullHdrSize) != cl) {
            const char* err = "{\"ok\":false,\"error\":\"invalid_ota_size\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return false;
        }

        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const bool requireSigned = (g_ctx.config->data().tlsFlags & garadget::DeviceConfig::kTlsFlagOtaUnsigned) == 0;
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        char beginErr[40] = {};
        if (!ota_stage_begin_v2(&hdrV2, requireSigned, beginErr, sizeof(beginErr))) {
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}",
                          beginErr[0] ? beginErr : "ota_stage_init_failed");
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }
        const garadget_ota_header_t& hdr = hdrV2.base;

        /* 2. Stream raw firmware payload into SPI2 staging flash (reusing g_resp_buf as 1 KB rx buffer) */
        uint8_t* streamBuf = reinterpret_cast<uint8_t*>(g_resp_buf);
        constexpr size_t kStreamChunk = 1024u;
        size_t remaining = hdr.image_size;
        bool streamOk = true;
        const char* streamErr = "ota_stream_error";

        while (remaining > 0u) {
            const size_t want = (remaining > kStreamChunk) ? kStreamChunk : remaining;
            const int n = read_stream(streamBuf, want);
            if (n <= 0) {
                streamOk = false;
                streamErr = "upload_interrupted";
                break;
            }
            if (!ota_stage_write(streamBuf, static_cast<size_t>(n))) {
                streamOk = false;
                streamErr = "invalid_image_or_flash_err";
                break;
            }
            remaining -= static_cast<size_t>(n);
        }

        if (!streamOk) {
            ota_stage_abort();
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}", streamErr);
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }

        /* 3. Verify streaming SHA-256 + full SPI2 read-back SHA-256 & arm Stage-2 swap */
        char finErr[32] = {};
        if (!ota_stage_finish(finErr, sizeof(finErr))) {
            char errJson[96];
            std::snprintf(errJson, sizeof(errJson), "{\"ok\":false,\"error\":\"%s\"}",
                          finErr[0] ? finErr : "ota_verify_failed");
            send_text_response(conn, 400, "Bad Request", "application/json", errJson, std::strlen(errJson));
            return false;
        }

        char verClean[9] = {};
        std::memcpy(verClean, hdr.fw_version, 8);
        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyBool("ok", true);
        w.keyUInt("size", hdr.image_size);
        w.keyString("ver", verClean);
        w.keyBool("rebooting", true);
        w.endObject();
        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());

        if (g_ctx.onSystemAction) {
            g_ctx.onSystemAction("ota-reboot", g_ctx.hookCtx);
        }
        return false;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/tls/ca") == 0) {
        conn.keepAlive = false;
        const size_t cl = g_req_parser.contentLength();
        if (cl > 6000u) {
            const char* err = "{\"ok\":false,\"error\":\"ca_too_large\"}";
            send_text_response(conn, 413, "Payload Too Large", "application/json", err, std::strlen(err));
            return false;
        }
        if (cl == 0u) {
            const bool ok = tls_set_ca_cert_pem(nullptr, 0);
            if (ok) {
                const char* resp = "{\"ok\":true,\"caCert\":false}";
                send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
            } else {
                const char* err = "{\"ok\":false,\"error\":\"clear_failed\"}";
                send_text_response(conn, 500, "Internal Server Error", "application/json", err, std::strlen(err));
            }
            return false;
        }

        auto* pemBuf = static_cast<char*>(pvPortMalloc(cl + 1));
        if (!pemBuf) {
            const char* err = "{\"ok\":false,\"error\":\"out_of_memory\"}";
            send_text_response(conn, 500, "Internal Server Error", "application/json", err, std::strlen(err));
            return false;
        }
        size_t got = 0;
        if (leftoverLen > 0) {
            const size_t copy = (leftoverLen > cl) ? cl : leftoverLen;
            std::memcpy(pemBuf, leftover, copy);
            got = copy;
        }
        const uint32_t caDeadline = tick_ms() + 4000u;
        while (got < cl && static_cast<int32_t>(caDeadline - tick_ms()) > 0) {
            const int n = conn_recv(conn, pemBuf + got, cl - got);
            if (n <= 0) break;
            got += static_cast<size_t>(n);
        }
        pemBuf[got] = '\0';

        const bool ok = (got == cl) && tls_set_ca_cert_pem(pemBuf, got);
        vPortFree(pemBuf);
        if (ok) {
            const char* resp = "{\"ok\":true,\"caCert\":true}";
            send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
        } else {
            const char* err = "{\"ok\":false,\"error\":\"invalid_pem\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
        }
        return false;
    }

    if (std::strcmp(method, "POST") == 0 && std::strcmp(path, "/api/tls/regen") == 0) {
        conn.keepAlive = false;
        const bool ok = tls_regenerate_server_cert();
        if (ok) {
            TlsInfo ti{};
            tls_get_info(&ti);
            garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
            w.beginObject();
            w.keyBool("ok", true);
            w.keyString("fp", ti.certFingerprint);
            w.keyString("subj", ti.certSubject);
            w.endObject();
            send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
        } else {
            const char* err = "{\"ok\":false,\"error\":\"cert_regen_failed\"}";
            send_text_response(conn, 500, "Internal Server Error", "application/json", err, std::strlen(err));
        }
        return false;
    }

    if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/tls") == 0) {
        TlsInfo ti{};
        tls_get_info(&ti);
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const uint8_t tf = g_ctx.config->data().tlsFlags;
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        garadget::JsonWriter w(g_resp_buf, sizeof(g_resp_buf));
        w.beginObject();
        w.keyBool("ready", ti.ready);
        w.keyBool("httpsEnabled", (tf & garadget::DeviceConfig::kTlsFlagHttpsEnable) != 0);
        w.keyBool("httpsOnly", (tf & garadget::DeviceConfig::kTlsFlagHttpsOnly) != 0);
        w.keyBool("srvCert", ti.serverCertLoaded);
        w.keyBool("caCert", ti.caCertLoaded);
        w.keyString("fp", ti.certFingerprint);
        w.keyString("subj", ti.certSubject);
        w.keyString("httpsProto", ti.lastHttpsProto);
        w.keyString("httpsCipher", ti.lastHttpsCipher);
        w.keyString("mqttsProto", ti.lastMqttsProto);
        w.keyString("mqttsCipher", ti.lastMqttsCipher);
        w.endObject();
        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
        return conn.keepAlive;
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

        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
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
        char mqttTcp[80];
        mqtt_tcp_last_status(mqttTcp, sizeof(mqttTcp));
        const uint8_t mqttAck = g_ctx.mqtt ? g_ctx.mqtt->lastConnAck() : 0u;
        char rstStr[40];
        p1_reset_reason_str(rstStr, sizeof(rstStr));
        garadget_ota_ctrl_t otaCtrl{};
        const bool hasOtaCtrl = ota_read_ctrl(&otaCtrl);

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
        w.keyString("reset", rstStr);
        w.keyString("ota", hasOtaCtrl ? ota_state_str(otaCtrl.state) : "idle");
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

        send_text_response(conn, 200, "OK", "application/json", w.c_str(), w.length());
    } else if (std::strcmp(method, "GET") == 0 && std::strcmp(path, "/api/config") == 0) {
        NetStatus ns{};
        net_get_status(&ns);
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        g_ctx.config->toJson(g_resp_buf, sizeof(g_resp_buf),
                             g_ctx.wifi->deviceId(), g_ctx.wifi->systemVersion(),
                             ns.ssid, ns.ip, ns.mac);
        xSemaphoreGiveRecursive(g_ctx.appMutex);
        send_text_response(conn, 200, "OK", "application/json", g_resp_buf, std::strlen(g_resp_buf));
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
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
        } else {
            const char* ok = "{\"ok\":true}";
            send_text_response(conn, 200, "OK", "application/json", ok, std::strlen(ok));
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
            send_text_response(conn, 200, "OK", "application/json", resp, std::strlen(resp));
        } else {
            const char* err = "{\"ok\":false,\"error\":\"invalid_or_busy\"}";
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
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
            send_text_response(conn, 400, "Bad Request", "application/json", err, std::strlen(err));
            return conn.keepAlive;
        }
        const char* ok = "{\"ok\":true}";
        send_text_response(conn, 200, "OK", "application/json", ok, std::strlen(ok));
        if (g_ctx.onSystemAction) {
            g_ctx.onSystemAction(a.action, g_ctx.hookCtx);
        }
    } else {
        const char* nf = "{\"ok\":false,\"error\":\"not_found\"}";
        send_text_response(conn, 404, "Not Found", "application/json", nf, std::strlen(nf));
    }
    return conn.keepAlive;
}

struct HttpsSlot {
    int                  sock           = -1;
    mbedtls_ssl_context* ssl            = nullptr;
    uint32_t             lastActivityMs = 0;
};

/* Two concurrent keep-alive HTTPS slots fit comfortably in 56 KB FreeRTOS heap
 * alongside MQTTS when using 4 KB TLS buffers (~24 KB free with 1 slot, ~13 KB with 2). */
constexpr int      kHttpsSlots         = 2;
constexpr uint32_t kHttpsIdleTimeoutMs = 20000u;

void close_https_slot(HttpsSlot& slot) {
    if (slot.ssl) {
        mbedtls_ssl_close_notify(slot.ssl);
        mbedtls_ssl_free(slot.ssl);
        vPortFree(slot.ssl);
        slot.ssl = nullptr;
    }
    if (slot.sock >= 0) {
        lwip_close(slot.sock);
        slot.sock = -1;
    }
    slot.lastActivityMs = 0;
}

bool open_https_slot(HttpsSlot& slot, int clientSock) {
    close_https_slot(slot);
    const mbedtls_ssl_config* conf = tls_server_config();
    if (!conf) {
        lwip_close(clientSock);
        return false;
    }

    auto* ssl = static_cast<mbedtls_ssl_context*>(pvPortMalloc(sizeof(mbedtls_ssl_context)));
    if (!ssl) {
        lwip_close(clientSock);
        return false;
    }
    mbedtls_ssl_init(ssl);
    if (mbedtls_ssl_setup(ssl, conf) != 0) {
        mbedtls_ssl_free(ssl);
        vPortFree(ssl);
        lwip_close(clientSock);
        return false;
    }

    slot.sock = clientSock;
    slot.ssl  = ssl;

    struct timeval tv{};
    tv.tv_sec  = 2;
    tv.tv_usec = 0;
    lwip_setsockopt(slot.sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    lwip_setsockopt(slot.sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int nodelay = 1;
    lwip_setsockopt(slot.sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    mbedtls_ssl_set_bio(slot.ssl, &slot.sock, tls_bio_send, tls_bio_recv, tls_bio_recv_timeout);

    tls_handshake_lock();
    int rc = 0;
    const uint32_t hsStart = tick_ms();
    do {
        p1_iwdg_feed();
        rc = mbedtls_ssl_handshake(slot.ssl);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if ((tick_ms() - hsStart) >= 3500u) {
                rc = MBEDTLS_ERR_SSL_TIMEOUT;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
    const uint32_t hsMs = tick_ms() - hsStart;
    tls_handshake_unlock();

    if (rc != 0) {
        close_https_slot(slot);
        return false;
    }

    tls_note_https_session(slot.ssl, hsMs);

    /* Post-handshake: switch to short 250 ms socket recv timeout without 3 s BIO block
     * so speculative/idle browser sockets never stall http_srv. */
    struct timeval rtv{};
    rtv.tv_sec  = 0;
    rtv.tv_usec = 250000;
    lwip_setsockopt(slot.sock, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    mbedtls_ssl_set_bio(slot.ssl, &slot.sock, tls_bio_send, tls_bio_recv, nullptr);

    slot.lastActivityMs = tick_ms();
    return true;
}

int bind_listen_socket(uint16_t port) {
    const int s = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
        return -1;
    }
    int opt = 1;
    lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = lwip_htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (lwip_bind(s, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        lwip_listen(s, 4) < 0) {
        lwip_close(s);
        return -1;
    }
    return s;
}

volatile bool g_web_ready = false;

void http_server_task(void* arg) {
    (void)arg;
    while (!g_ctx.wifi || (!g_ctx.wifi->isReady() && !net_is_softap())) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    int listenHttp  = -1;
    int listenHttps = -1;
    HttpsSlot slots[kHttpsSlots];

    for (;;) {
        if (listenHttp < 0) {
            listenHttp = bind_listen_socket(80);
            if (listenHttp >= 0) {
                g_web_ready = true;
            }
        }

        /* Opt-in HTTPS listener lifecycle: dynamically open/close port 443 without rebooting */
        xSemaphoreTakeRecursive(g_ctx.appMutex, portMAX_DELAY);
        const bool wantHttps = ((g_ctx.config->data().tlsFlags & garadget::DeviceConfig::kTlsFlagHttpsEnable) != 0) &&
                               !net_is_softap();
        xSemaphoreGiveRecursive(g_ctx.appMutex);

        if (wantHttps) {
            if (!tls_is_ready()) {
                tls_ensure_server_cert();
            }
            if (listenHttps < 0 && tls_is_ready()) {
                listenHttps = bind_listen_socket(443);
            }
        } else if (listenHttps >= 0) {
            for (int i = 0; i < kHttpsSlots; ++i) {
                close_https_slot(slots[i]);
            }
            lwip_close(listenHttps);
            listenHttps = -1;
            tls_unload_server_cert();
        }

        if (listenHttp < 0 && listenHttps < 0) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        /* Service any slot that already has decrypted bytes buffered in mbedTLS */
        for (int i = 0; i < kHttpsSlots; ++i) {
            if (slots[i].ssl && mbedtls_ssl_get_bytes_avail(slots[i].ssl) > 0) {
                HttpConn conn{slots[i].sock, slots[i].ssl, true};
                if (handle_client(conn, true)) {
                    slots[i].lastActivityMs = tick_ms();
                } else {
                    close_https_slot(slots[i]);
                }
            }
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        int maxFd = -1;
        if (listenHttp >= 0) {
            FD_SET(listenHttp, &rfds);
            if (listenHttp > maxFd) maxFd = listenHttp;
        }
        if (listenHttps >= 0) {
            FD_SET(listenHttps, &rfds);
            if (listenHttps > maxFd) maxFd = listenHttps;
        }
        for (int i = 0; i < kHttpsSlots; ++i) {
            if (slots[i].sock >= 0) {
                FD_SET(slots[i].sock, &rfds);
                if (slots[i].sock > maxFd) maxFd = slots[i].sock;
            }
        }

        struct timeval tv{};
        tv.tv_sec  = 0;
        tv.tv_usec = 250000;
        p1_iwdg_feed();
        const int ready = lwip_select(maxFd + 1, &rfds, nullptr, nullptr, &tv);

        const uint32_t now = tick_ms();
        if (ready > 0) {
            /* 1. Prioritize already-open keep-alive HTTPS slots (zero handshake!) */
            for (int i = 0; i < kHttpsSlots; ++i) {
                if (slots[i].sock >= 0 && FD_ISSET(slots[i].sock, &rfds)) {
                    HttpConn conn{slots[i].sock, slots[i].ssl, true};
                    if (handle_client(conn, true)) {
                        slots[i].lastActivityMs = tick_ms();
                    } else {
                        close_https_slot(slots[i]);
                    }
                }
            }

            /* 2. Accept new HTTPS connection into a free slot (evict oldest only if full) */
            if (listenHttps >= 0 && FD_ISSET(listenHttps, &rfds)) {
                struct sockaddr_in peer{};
                socklen_t peerLen = sizeof(peer);
                const int clientSock = lwip_accept(listenHttps, reinterpret_cast<struct sockaddr*>(&peer), &peerLen);
                if (clientSock >= 0) {
                    int target = -1;
                    for (int i = 0; i < kHttpsSlots; ++i) {
                        if (slots[i].sock < 0) {
                            target = i;
                            break;
                        }
                    }
                    if (target < 0) {
                        target = 0;
                        uint32_t oldestAge = now - slots[0].lastActivityMs;
                        for (int i = 1; i < kHttpsSlots; ++i) {
                            const uint32_t age = now - slots[i].lastActivityMs;
                            if (age > oldestAge) {
                                oldestAge = age;
                                target = i;
                            }
                        }
                    }
                    open_https_slot(slots[target], clientSock);
                }
            }

            /* 3. Accept plain HTTP connection on port 80 */
            if (listenHttp >= 0 && FD_ISSET(listenHttp, &rfds)) {
                struct sockaddr_in peer{};
                socklen_t peerLen = sizeof(peer);
                const int clientSock = lwip_accept(listenHttp, reinterpret_cast<struct sockaddr*>(&peer), &peerLen);
                if (clientSock >= 0) {
                    struct timeval ctv{};
                    ctv.tv_sec  = 2;
                    ctv.tv_usec = 0;
                    lwip_setsockopt(clientSock, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));
                    lwip_setsockopt(clientSock, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));
                    int nodelay = 1;
                    lwip_setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
                    HttpConn conn{clientSock, nullptr, false};
                    handle_client(conn, false);
                    lwip_close(clientSock);
                }
            }
        }

        /* 4. Reap idle HTTPS slots after 20s of silence to return RAM to heap */
        const uint32_t afterNow = tick_ms();
        for (int i = 0; i < kHttpsSlots; ++i) {
            if (slots[i].sock >= 0 && (afterNow - slots[i].lastActivityMs) >= kHttpsIdleTimeoutMs) {
                close_https_slot(slots[i]);
            }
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

bool web_server_is_ready() {
    return g_web_ready;
}

}  // namespace garadget_rtos
