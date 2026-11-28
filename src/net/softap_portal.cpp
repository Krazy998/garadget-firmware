#include "softap_portal.h"

#ifdef PARTICLE
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../generated/softap_ui.h"

namespace garadget {

namespace {
ConfigManager* gSoftApConfig = nullptr;
ConfigStorage* gSoftApStorage = nullptr;
WifiManager* gSoftApWifi = nullptr;
ConfigSavedCallback gSoftApOnSaved = nullptr;
void* gSoftApHookCtx = nullptr;

enum class SoftApOp : uint8_t {
    None = 0,
    LoadConfig,
    SaveConfig,
    ClearWifi,
};

enum class OpState : uint8_t {
    Idle = 0,
    Reserved = 1,
    Pending = 2,
    Processing = 3,
    Done = 4,
};

// Cross-thread staging slots with exclusive single-thread ownership enforced by gOpState:
// Idle/Done -> (HTTP) Reserved -> Pending -> (App) Processing -> Done -> (HTTP) Idle.
uint8_t gOpState = static_cast<uint8_t>(OpState::Idle);
SoftApOp gPendingOp = SoftApOp::None;
int gOpResult = -1;
char gJsonOutBuf[1152]{};
char gSaveInBuf[1025]{};
size_t gSaveInLen = 0;

bool acquireStagingSlot() {
    uint8_t cur = __atomic_load_n(&gOpState, __ATOMIC_ACQUIRE);
    while (cur == static_cast<uint8_t>(OpState::Idle) ||
           cur == static_cast<uint8_t>(OpState::Done)) {
        if (__atomic_compare_exchange_n(&gOpState, &cur,
                                        static_cast<uint8_t>(OpState::Reserved),
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return true;
        }
    }
    return false;
}

void releaseStagingSlot() {
    __atomic_store_n(&gOpState, static_cast<uint8_t>(OpState::Idle), __ATOMIC_RELEASE);
}

bool submitAndWait(SoftApOp op, uint32_t timeoutMs = 500u) {
    gPendingOp = op;
    gOpResult = -1;
    __atomic_store_n(&gOpState, static_cast<uint8_t>(OpState::Pending), __ATOMIC_RELEASE);

    uint32_t start = millis();
    while (static_cast<uint32_t>(millis() - start) < timeoutMs) {
        if (__atomic_load_n(&gOpState, __ATOMIC_ACQUIRE) == static_cast<uint8_t>(OpState::Done)) {
            return true;
        }
        delay(1);
    }

    uint8_t expected = static_cast<uint8_t>(OpState::Pending);
    if (__atomic_compare_exchange_n(&gOpState, &expected,
                                    static_cast<uint8_t>(OpState::Idle),
                                    false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return false;
    }
    if (expected == static_cast<uint8_t>(OpState::Done)) {
        return true;
    }
    // App thread is currently Processing: leave state untouched so it completes safely to Done.
    return false;
}
} // namespace

void initSoftApPortal(ConfigManager* config,
                      ConfigStorage* storage,
                      WifiManager* wifi,
                      ConfigSavedCallback onConfigSaved,
                      void* hookCtx) {
    gSoftApConfig = config;
    gSoftApStorage = storage;
    gSoftApWifi = wifi;
    gSoftApOnSaved = onConfigSaved;
    gSoftApHookCtx = hookCtx;
}

void tickSoftApPortal(uint32_t /*nowMs*/) {
    uint8_t expected = static_cast<uint8_t>(OpState::Pending);
    if (!__atomic_compare_exchange_n(&gOpState, &expected,
                                    static_cast<uint8_t>(OpState::Processing),
                                    false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    SoftApOp op = gPendingOp;

    int rc = -1;
    if (op == SoftApOp::LoadConfig && gSoftApConfig && gSoftApWifi) {
        char id[32], ssid[40], ip[20], mac[24];
        gSoftApWifi->formatDeviceId(id, sizeof(id));
        gSoftApWifi->formatSsid(ssid, sizeof(ssid));
        gSoftApWifi->formatIp(ip, sizeof(ip));
        gSoftApWifi->formatMac(mac, sizeof(mac));
        bool ok = gSoftApConfig->toJson(gJsonOutBuf, sizeof(gJsonOutBuf), id, gSoftApWifi->systemVersion(), ssid, ip, mac);
        if (!ok) {
            Log.warn("SoftAP: /load-config JSON truncated");
        }
        rc = ok ? 0 : -1;
    } else if (op == SoftApOp::ClearWifi && gSoftApWifi) {
        gSoftApWifi->clearCredentials();
        if (gSoftApConfig && gSoftApStorage && gSoftApConfig->data().ipMode != 0) {
            gSoftApConfig->mutableData().ipMode = 0;
            gSoftApConfig->save(*gSoftApStorage);
        }
        rc = 0;
    } else if (op == SoftApOp::SaveConfig && gSoftApConfig && gSoftApStorage) {
        DeviceConfig backup = gSoftApConfig->data();
        Timezone tzBackup = gSoftApConfig->timezone();
        // Physical/local SoftAP setup is the sanctioned channel for initial Web Admin Password setup & reset
        rc = gSoftApConfig->applyJsonConfig(gSaveInBuf, gSaveInLen, ConfigScope::Full);
        if (rc >= 0 && !gSoftApConfig->hasAdminPassword()) {
            // Server-side enforcement: SoftAP setup must result in a configured Web Admin Password
            gSoftApConfig->restore(backup, tzBackup);
            rc = -1;
        }
        if (rc >= 0) {
            gSoftApConfig->save(*gSoftApStorage);
            if (gSoftApWifi) {
                gSoftApWifi->applyIpConfig(gSoftApConfig->data());
            }
            if (gSoftApOnSaved) {
                gSoftApOnSaved(gSoftApHookCtx);
            }
        }
    }

    gOpResult = rc;
    __atomic_store_n(&gOpState, static_cast<uint8_t>(OpState::Done), __ATOMIC_RELEASE);
}

void softapPageHandler(const char* url,
                       ResponseCallback* cb,
                       void* cbArg,
                       Reader* request,
                       Writer* response,
                       void* /*reserved*/) {
    if (!url || !cb || !response) return;
    if (gSoftApWifi) {
        gSoftApWifi->touchSetupActivity();
    }

    if (std::strcmp(url, "/index") == 0 || std::strcmp(url, "/") == 0) {
        Header h("Location: /index.html\r\n");
        cb(cbArg, 0, 301, "text/plain", &h);
        return;
    }

    if (std::strcmp(url, "/index.html") == 0) {
        char hdr[64];
        size_t len = kSoftApIndexHtmlLen - 1;
        std::snprintf(hdr, sizeof(hdr), "Content-Length: %lu\r\n", static_cast<unsigned long>(len));
        Header h(hdr);
        cb(cbArg, 0, 200, "text/html", &h);
        response->write(reinterpret_cast<const uint8_t*>(kSoftApIndexHtml), len);
        return;
    }

    if (std::strcmp(url, "/rsa.js") == 0) {
        char hdr[64];
        size_t len = kSoftApRsaJsLen - 1;
        std::snprintf(hdr, sizeof(hdr), "Content-Length: %lu\r\n", static_cast<unsigned long>(len));
        Header h(hdr);
        cb(cbArg, 0, 200, "application/javascript", &h);
        response->write(reinterpret_cast<const uint8_t*>(kSoftApRsaJs), len);
        return;
    }

    if (std::strcmp(url, "/load-config") == 0 && gSoftApConfig && gSoftApWifi) {
        if (acquireStagingSlot()) {
            if (submitAndWait(SoftApOp::LoadConfig)) {
                int rc = gOpResult;
                if (rc == 0) {
                    cb(cbArg, 0, 200, "application/json", nullptr);
                    response->write(gJsonOutBuf);
                } else {
                    cb(cbArg, 0, 503, "application/json", nullptr);
                    response->write("{\"r\":-1}");
                }
                releaseStagingSlot();
                return;
            }
        }
        cb(cbArg, 0, 503, "application/json", nullptr);
        response->write("{\"r\":-1}");
        return;
    }

    if (std::strcmp(url, "/clear-wifi") == 0 && gSoftApWifi) {
        bool ok = false;
        if (acquireStagingSlot()) {
            if (submitAndWait(SoftApOp::ClearWifi)) {
                ok = (gOpResult == 0);
                releaseStagingSlot();
            }
        }
        cb(cbArg, 0, ok ? 200 : 503, "application/json", nullptr);
        response->write(ok ? "{\"r\":0}" : "{\"r\":-1}");
        return;
    }

    if (std::strcmp(url, "/exit-setup") == 0 && gSoftApWifi) {
        cb(cbArg, 0, 200, "application/json", nullptr);
        response->write("{\"r\":0}");
        // Defer WiFi.listen(false) to main loop so the HTTP response flushes cleanly first
        gSoftApWifi->requestExitSetupMode();
        return;
    }

    if (std::strcmp(url, "/save-config") == 0 && gSoftApConfig && gSoftApStorage && request) {
        int rc = -1;
        if (request->bytes_left > 0 && request->bytes_left <= 1024) {
            char* body = request->fetch_as_string();
            if (body) {
                size_t blen = std::strlen(body);
                if (blen < sizeof(gSaveInBuf) && acquireStagingSlot()) {
                    std::memcpy(gSaveInBuf, body, blen + 1);
                    gSaveInLen = blen;
                    std::free(body);
                    body = nullptr;
                    if (submitAndWait(SoftApOp::SaveConfig)) {
                        rc = gOpResult;
                        releaseStagingSlot();
                    }
                }
                if (body) {
                    std::free(body);
                }
            }
        }
        cb(cbArg, 0, 200, "application/json", nullptr);
        response->write(rc >= 0 ? "{\"r\":0}" : "{\"r\":-1}");
        return;
    }

    cb(cbArg, 0, 404, nullptr, nullptr);
}

} // namespace garadget
#endif
