#pragma once

#include <cstddef>
#include <cstdint>

#include "../core/alert_engine.h"
#include "../core/config.h"
#include "../core/door_controller.h"
#include "../core/timer.h"
#include "mqtt_client.h"
#include "wifi_manager.h"

namespace garadget {

using ConfigSavedCallback = void (*)(void* ctx);
using SystemActionCallback = void (*)(const char* action, void* ctx);

struct SystemDiagnostics {
    uint32_t uptimeSec = 0;
    uint16_t cpuTenthsPct = 0;    // 0..1000 => 0.0..100.0 %
    uint32_t heapFreeBytes = 0;
    uint32_t heapMinBytes = 0;
    uint16_t flashTenthsPct = 0;  // 0..1000 => 0.0..100.0 %
    uint16_t rawAdc = 0;          // 0..4095
    bool     ntpSynced = false;
    char     resetReason[24]{};
};

using DiagnosticsProvider = bool (*)(SystemDiagnostics& out, void* ctx);

// Garadget MQTT Bridge + Home Assistant MQTT Auto-Discovery Engine.
class HaMqttBridge {
public:
    HaMqttBridge(ConfigManager& config,
                 ConfigStorage& storage,
                 DoorController& door,
                 AlertEngine& alerts,
                 WifiManager& wifi);

    void setHooks(ConfigSavedCallback onConfigSaved, SystemActionCallback onSystemAction, void* ctx) {
        onConfigSaved_ = onConfigSaved;
        onSystemAction_ = onSystemAction;
        hookCtx_ = ctx;
    }

    void setDiagnosticsProvider(DiagnosticsProvider provider, void* ctx) {
        diagProvider_ = provider;
        diagCtx_ = ctx;
    }

    void init(uint32_t nowMs);
    void reconfigure(uint32_t nowMs);
    void tick(uint32_t nowMs);

    void publishStatus(uint32_t nowMs);
    void publishDiagnostics();
    void publishAvailability();
    void publishConfig();
    void publishAlert(const char* alertJson);
    void triggerDiscoveryRefresh();

    bool isConnected() const { return client_.isConnected(); }
    uint8_t lastConnAck() const { return client_.lastConnAckCode(); }
    const char* topicId() const { return topicId_; }

    // Pure builders exposed for unit testing HA Discovery & Diagnostics JSON payloads
    static bool buildDiscoveryPayload(uint8_t entityIndex,
                                      const DeviceConfig& cfg,
                                      const char* deviceId,
                                      const char* topicId,
                                      const char* ipStr,
                                      char* outTopic, size_t topicCap,
                                      char* outPayload, size_t payloadCap,
                                      const char* macStr = nullptr);
    static bool buildDiagnosticsPayload(const SystemDiagnostics& diag,
                                        char* outPayload, size_t payloadCap);
    static constexpr uint8_t kCoreEntityCount = 19;      // 0..9 legacy + 10..18 config & IP/SSID
    static constexpr uint8_t kDiscoveryEntityCount = 27; // + 19..26 opt-in extended diagnostics (hadiag)

    // Returns true if an incoming retained MQTT message must be dropped (all command/setter topics;
    // Home Assistant's retained <haPrefix>/status birth message remains allowed).
    static bool shouldDropRetained(const char* topic, const char* haPrefix, bool haDiscovery, bool retained);
    // Builds a unique MQTT 3.1.1 client ID (<= 23 chars) derived from hardware deviceId when available.
    static void buildClientId(const char* deviceId, const char* topicId, char* out, size_t outCap);

private:
    static void onConnectStatic(void* ctx);
    static void onMessageTrampoline(const char* topic, const char* payload, size_t len, bool retained, void* ctx);

    void onConnected();
    void onMessage(const char* topic, const char* payload, size_t len, bool retained);
    void refreshTopicId();

    ConfigManager& config_;
    ConfigStorage& storage_;
    DoorController& door_;
    AlertEngine& alerts_;
    WifiManager& wifi_;
    MqttClient client_;

    char topicId_[kDeviceNameCap]{};
    char deviceId_[32]{};

    Timer reconnectTimer_;
    Timer periodicStatusTimer_;
    Timer reflPublishCooldown_;
    uint32_t backoffMs_ = 2000;
    uint8_t discoveryStep_ = kDiscoveryEntityCount; // < kDiscoveryEntityCount means publishing in progress
    uint8_t lastPublishedReflection_ = 255;

    ConfigSavedCallback onConfigSaved_ = nullptr;
    SystemActionCallback onSystemAction_ = nullptr;
    void* hookCtx_ = nullptr;
    DiagnosticsProvider diagProvider_ = nullptr;
    void* diagCtx_ = nullptr;
};

} // namespace garadget
