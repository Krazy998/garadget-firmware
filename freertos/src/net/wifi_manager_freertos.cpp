#include "net/wifi_manager.h"

#include "net_p1.h"
#include "p1_board.h"
#include "version.h"

#include "FreeRTOS.h"
#include "task.h"

#include <cstdio>
#include <cstring>

namespace garadget {

void WifiManager::cacheSystemInfo() {
    char uid[25];
    p1_unique_id_hex(uid);
    std::snprintf(deviceId_, sizeof(deviceId_), "%s", uid);
    std::snprintf(systemVersion_, sizeof(systemVersion_), "FreeRTOS %s (%s)",
                  tskKERNEL_VERSION_NUMBER, garadget::kReleaseChannel);
}

void WifiManager::init(uint32_t nowMs, const DeviceConfig& cfg) {
    (void)nowMs;
    (void)cfg;
    cacheSystemInfo();
}

void WifiManager::applyIpConfig(const DeviceConfig& cfg) {
    garadget_rtos::net_apply_ip_config(cfg);
}

void WifiManager::tick(uint32_t nowMs, bool hasAdminPassword) {
    (void)nowMs;
    (void)hasAdminPassword;
}

void WifiManager::enterSetupMode() {}
void WifiManager::requestExitSetupMode() {}
void WifiManager::touchSetupActivity() {}

void WifiManager::clearCredentials() {
    garadget_rtos::net_wifi_forget();
}

bool WifiManager::isReady() const {
    return garadget_rtos::net_is_ready();
}

bool WifiManager::isListening() const {
    return garadget_rtos::net_is_softap();
}

int WifiManager::rssiDbm() const {
    return static_cast<int>(garadget_rtos::net_cached_rssi());
}

void WifiManager::formatIp(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.ip);
}

void WifiManager::formatSubnet(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.netmask);
}

void WifiManager::formatGateway(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.gateway);
}

void WifiManager::formatDns(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.dns);
}

void WifiManager::formatMac(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.mac);
}

void WifiManager::formatSsid(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    garadget_rtos::NetStatus ns{};
    garadget_rtos::net_get_status(&ns);
    std::snprintf(out, outCap, "%s", ns.ssid);
}

void WifiManager::formatDeviceId(char* out, size_t outCap) const {
    if (!out || outCap == 0) return;
    std::snprintf(out, outCap, "%s", deviceId_);
}

}  // namespace garadget
