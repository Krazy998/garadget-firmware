#include "ha_mqtt.h"

#include <cstdio>
#include <cstring>

#include "../core/json_utils.h"
#include "../version.h"

#ifdef PARTICLE
#include "Particle.h"
#elif defined(GARADGET_FREERTOS)
#include "freertos_particle_shim.h"
#endif

namespace garadget {

HaMqttBridge::HaMqttBridge(ConfigManager& config,
                           ConfigStorage& storage,
                           DoorController& door,
                           AlertEngine& alerts,
                           WifiManager& wifi)
    : config_(config), storage_(storage), door_(door), alerts_(alerts), wifi_(wifi) {}

bool HaMqttBridge::buildDiscoveryPayload(uint8_t entityIndex,
                                         const DeviceConfig& cfg,
                                         const char* deviceId,
                                         const char* topicId,
                                         const char* ipStr,
                                         char* outTopic, size_t topicCap,
                                         char* outPayload, size_t payloadCap,
                                         const char* macStr) {
    if (entityIndex >= kDiscoveryEntityCount || !outTopic || !outPayload || payloadCap == 0) return false;

    const char* prefix = (cfg.haPrefix[0] != '\0') ? cfg.haPrefix : "homeassistant";
    const char* devName = (cfg.deviceName[0] != '\0') ? cfg.deviceName : "Garadget";
    const char* uidBase = (deviceId && deviceId[0] != '\0') ? deviceId : topicId;
    const bool extDiag = (cfg.tlsFlags & DeviceConfig::kTlsFlagHaDiag) != 0;

    char baseTopic[64];
    std::snprintf(baseTopic, sizeof(baseTopic), "garadget/%s", topicId);

    char availTopic[80];
    std::snprintf(availTopic, sizeof(availTopic), "%s/LWT", baseTopic);
    char stateTopic[80];
    std::snprintf(stateTopic, sizeof(stateTopic), "%s/status", baseTopic);
    char diagTopic[80];
    std::snprintf(diagTopic, sizeof(diagTopic), "%s/diagnostics", baseTopic);
    char cmdTopic[80];
    std::snprintf(cmdTopic, sizeof(cmdTopic), "%s/command", baseTopic);
    char alertTopic[80];
    std::snprintf(alertTopic, sizeof(alertTopic), "%s/alert", baseTopic);
    char cfgTopic[80];
    std::snprintf(cfgTopic, sizeof(cfgTopic), "%s/config", baseTopic);
    char setCfgTopic[80];
    std::snprintf(setCfgTopic, sizeof(setCfgTopic), "%s/set-config", baseTopic);
    char threshCmdTopic[80];
    std::snprintf(threshCmdTopic, sizeof(threshCmdTopic), "%s/set-threshold", baseTopic);
    char stealthCmdTopic[96];
    std::snprintf(stealthCmdTopic, sizeof(stealthCmdTopic), "%s/set-stealth", baseTopic);
    char ledBriCmdTopic[96];
    std::snprintf(ledBriCmdTopic, sizeof(ledBriCmdTopic), "%s/set-led-brightness", baseTopic);

    char uid[64];
    char cfgUrl[48];
    if (ipStr && ipStr[0] != '\0' && std::strcmp(ipStr, "0.0.0.0") != 0) {
        const bool httpsOn = (cfg.tlsFlags & DeviceConfig::kTlsFlagHttpsEnable) != 0;
        std::snprintf(cfgUrl, sizeof(cfgUrl), "%s://%s/", httpsOn ? "https" : "http", ipStr);
    } else {
        cfgUrl[0] = '\0';
    }

    auto writeDeviceBlock = [&](JsonWriter& w, bool full) {
        w.keyObject("dev");
        w.keyArray("ids");
        w.stringValue(uidBase);
        w.endArray();
        if (full) {
            w.keyString("name", devName);
            w.keyString("mf", kManufacturer);
            w.keyString("mdl", kModelName);
            w.keyString("hw", "Particle P1 (STM32F205)");
            w.keyString("sw", kFirmwareVersion);
            if (deviceId && deviceId[0] != '\0') {
                w.keyString("sn", deviceId);
            }
            if (macStr && macStr[0] != '\0' && std::strcmp(macStr, "00:00:00:00:00:00") != 0) {
                w.keyArray("cns");
                w.beginArray();
                w.stringValue("mac");
                w.stringValue(macStr);
                w.endArray();
                w.endArray();
            }
            if (cfgUrl[0] != '\0') {
                w.keyString("cu", cfgUrl);
            }
        }
        w.endObject();
    };

    auto writeAvail = [&](JsonWriter& w) {
        w.keyString("avty_t", availTopic);
        w.keyString("pl_avail", "Online");
        w.keyString("pl_not_avail", "Offline");
    };

    auto writeOrigin = [&](JsonWriter& w) {
        w.keyObject("o");
        w.keyString("name", "Garadget Local");
        w.keyString("sw", kFirmwareVersion);
        w.keyString("url", "https://github.com/Krazy998/garadget-firmware");
        w.endObject();
    };

    /* When Extended Diagnostic Telemetry (hadiag) is OFF, emit empty retained payloads on
     * indices 19..26 so Home Assistant cleanly removes any previously registered entities. */
    if (entityIndex >= kCoreEntityCount && !extDiag) {
        static const char* const kDiagComp[] = {
            "sensor", "sensor", "binary_sensor", "sensor", "sensor", "sensor", "sensor", "sensor"
        };
        static const char* const kDiagSuffix[] = {
            "uptime", "reset_reason", "ntp_sync", "cpu", "heap_free", "heap_min", "flash_used", "raw_adc"
        };
        const uint8_t dIdx = static_cast<uint8_t>(entityIndex - kCoreEntityCount);
        std::snprintf(outTopic, topicCap, "%s/%s/%s_%s/config", prefix, kDiagComp[dIdx], uidBase, kDiagSuffix[dIdx]);
        outPayload[0] = '\0';
        return true;
    }

    JsonWriter w(outPayload, payloadCap);
    w.beginObject();

    switch (entityIndex) {
        case 0: // Main Garage Door Cover
            std::snprintf(outTopic, topicCap, "%s/cover/%s_door/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_door", uidBase);
            w.keyString("name", "Door");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "garage");
            w.keyString("cmd_t", cmdTopic);
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.status }}");
            w.keyString("pl_open", "open");
            w.keyString("pl_cls", "close");
            w.keyString("pl_stop", "stop");
            w.keyString("stat_open", "open");
            w.keyString("stat_clsd", "closed");
            w.keyString("stat_opening", "opening");
            w.keyString("stat_closing", "closing");
            w.keyString("stat_stopped", "stopped");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, true);
            break;

        case 1: // Laser Reflection Sensor
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_reflection/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_reflection", uidBase);
            w.keyString("name", "Reflection");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.sensor }}");
            w.keyString("unit_of_meas", "%");
            w.keyString("stat_cla", "measurement");
            w.keyString("ic", "mdi:laser-pointer");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 2: // Ambient Brightness Sensor
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_brightness/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_brightness", uidBase);
            w.keyString("name", "Ambient Brightness");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.bright }}");
            w.keyString("unit_of_meas", "%");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:brightness-6");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 3: // Wi-Fi Signal Strength
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_rssi/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_rssi", uidBase);
            w.keyString("name", "Wi-Fi Signal");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "signal_strength");
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.signal }}");
            w.keyString("unit_of_meas", "dBm");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 4: // Time in Current State (numeric duration in seconds; legacy "time" string preserved in MQTT status)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_time/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_time", uidBase);
            w.keyString("name", "Time in State");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.time_s }}");
            w.keyString("unit_of_meas", "s");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:timer-outline");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 5: // Last Alert
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_alert/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_alert", uidBase);
            w.keyString("name", "Last Alert");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", alertTopic);
            w.keyString("val_tpl", "{{ value_json.type }}: {{ value_json.data }}");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:bell-alert-outline");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 6: // Sensor Threshold Number (configurable from HA!)
            std::snprintf(outTopic, topicCap, "%s/number/%s_threshold/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_threshold", uidBase);
            w.keyString("name", "Sensor Threshold");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.srt }}");
            w.keyString("cmd_t", threshCmdTopic);
            w.keyInt("min", kMinSensorThreshold);
            w.keyInt("max", kMaxSensorThreshold);
            w.keyInt("step", 1);
            w.keyString("unit_of_meas", "%");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:tune");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 7: // Reboot Button
            std::snprintf(outTopic, topicCap, "%s/button/%s_reboot/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_reboot", uidBase);
            w.keyString("name", "Reboot");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "restart");
            w.keyString("cmd_t", cmdTopic);
            w.keyString("pl_prs", "reboot");
            w.keyString("ent_cat", "config");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 8: // Stealth Mode Switch (turns RGB status LED off)
            std::snprintf(outTopic, topicCap, "%s/switch/%s_stealth/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_stealth", uidBase);
            w.keyString("name", "Stealth Mode");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ 'ON' if value_json.leds == 1 else 'OFF' }}");
            w.keyString("cmd_t", stealthCmdTopic);
            w.keyString("pl_on", "ON");
            w.keyString("pl_off", "OFF");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:led-off");
            w.keyString("avty_t", availTopic);
            w.keyString("pl_avail", "Online");
            w.keyString("pl_not_avail", "Offline");
            writeDeviceBlock(w, false);
            break;

        case 9: // Status LED Brightness Number (0..100%)
            std::snprintf(outTopic, topicCap, "%s/number/%s_led_brightness/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_led_brightness", uidBase);
            w.keyString("name", "LED Brightness");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.ledb }}");
            w.keyString("cmd_t", ledBriCmdTopic);
            w.keyInt("min", 0);
            w.keyInt("max", 100);
            w.keyInt("step", 5);
            w.keyString("unit_of_meas", "%");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:brightness-6");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 10: // Door Motion Time (ms)
            std::snprintf(outTopic, topicCap, "%s/number/%s_motion_time/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_motion_time", uidBase);
            w.keyString("name", "Door Motion Time");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.mtt }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "mtt={{ value | int }}");
            w.keyInt("min", static_cast<int32_t>(kMinMotionTimeMs));
            w.keyInt("max", static_cast<int32_t>(kMaxMotionTimeMs));
            w.keyInt("step", 500);
            w.keyString("mode", "box");
            w.keyString("unit_of_meas", "ms");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:timer-sand");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 11: // Sensor Scan Interval (ms)
            std::snprintf(outTopic, topicCap, "%s/number/%s_scan_interval/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_scan_interval", uidBase);
            w.keyString("name", "Sensor Scan Interval");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.rdt }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "rdt={{ value | int }}");
            w.keyInt("min", kMinReadIntervalMs);
            w.keyInt("max", kMaxReadIntervalMs);
            w.keyInt("step", 100);
            w.keyString("mode", "box");
            w.keyString("unit_of_meas", "ms");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:radar");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 12: // Sensor Samples
            std::snprintf(outTopic, topicCap, "%s/number/%s_sensor_samples/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_sensor_samples", uidBase);
            w.keyString("name", "Sensor Samples");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.srr }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "srr={{ value | int }}");
            w.keyInt("min", kMinSensorReads);
            w.keyInt("max", kMaxSensorReads);
            w.keyInt("step", 1);
            w.keyString("mode", "box");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:counter");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 13: // Relay On Time (ms)
            std::snprintf(outTopic, topicCap, "%s/number/%s_relay_on_time/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_relay_on_time", uidBase);
            w.keyString("name", "Relay On Time");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.rlt }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "rlt={{ value | int }}");
            w.keyInt("min", kMinRelayOnMs);
            w.keyInt("max", kMaxRelayOnMs);
            w.keyInt("step", 10);
            w.keyString("mode", "box");
            w.keyString("unit_of_meas", "ms");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:electric-switch");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 14: // Relay Pause (ms)
            std::snprintf(outTopic, topicCap, "%s/number/%s_relay_pause/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_relay_pause", uidBase);
            w.keyString("name", "Relay Pause");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.rlp }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "rlp={{ value | int }}");
            w.keyInt("min", kMinRelayPauseMs);
            w.keyInt("max", kMaxRelayPauseMs);
            w.keyInt("step", 10);
            w.keyString("mode", "box");
            w.keyString("unit_of_meas", "ms");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:pause-circle-outline");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 15: // Sensor Mode Select
            std::snprintf(outTopic, topicCap, "%s/select/%s_sensor_mode/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_sensor_mode", uidBase);
            w.keyString("name", "Sensor Mode");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ ['Laser','Switch (NO)','Switch (NC)'][value_json.smode] }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "smode={{ {'Laser':0,'Switch (NO)':1,'Switch (NC)':2}[value] }}");
            w.keyArray("options");
            w.stringValue("Laser");
            w.stringValue("Switch (NO)");
            w.stringValue("Switch (NC)");
            w.endArray();
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:ray-start-arrow");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 16: // Open Timeout Alert (s)
            std::snprintf(outTopic, topicCap, "%s/number/%s_open_timeout/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_open_timeout", uidBase);
            w.keyString("name", "Open Timeout Alert");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.aot }}");
            w.keyString("cmd_t", setCfgTopic);
            w.keyString("cmd_tpl", "aot={{ value | int }}");
            w.keyInt("min", 0);
            w.keyInt("max", kMaxAlertTimeoutSec);
            w.keyInt("step", 60);
            w.keyString("mode", "box");
            w.keyString("unit_of_meas", "s");
            w.keyString("ent_cat", "config");
            w.keyString("ic", "mdi:clock-alert-outline");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 17: // IP Address (existing status.ip)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_ip/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_ip", uidBase);
            w.keyString("name", "IP Address");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", stateTopic);
            w.keyString("val_tpl", "{{ value_json.ip }}");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:ip-network");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 18: // Wi-Fi SSID (existing config.ssid)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_ssid/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_ssid", uidBase);
            w.keyString("name", "Wi-Fi SSID");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", cfgTopic);
            w.keyString("val_tpl", "{{ value_json.ssid }}");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:wifi");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 19: // Opt-in Extended Diagnostic: Uptime (s)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_uptime/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_uptime", uidBase);
            w.keyString("name", "Uptime");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "duration");
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.uptime }}");
            w.keyString("unit_of_meas", "s");
            w.keyString("stat_cla", "total_increasing");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:clock-check-outline");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 20: // Opt-in Extended Diagnostic: Last Reset Reason
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_reset_reason/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_reset_reason", uidBase);
            w.keyString("name", "Last Reset Reason");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.reset }}");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:restart-alert");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 21: // Opt-in Extended Diagnostic: NTP Synchronisation
            std::snprintf(outTopic, topicCap, "%s/binary_sensor/%s_ntp_sync/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_ntp_sync", uidBase);
            w.keyString("name", "NTP Synchronised");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ 'ON' if value_json.ntp else 'OFF' }}");
            w.keyString("pl_on", "ON");
            w.keyString("pl_off", "OFF");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:clock-sync");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 22: // Opt-in Extended Diagnostic: CPU Utilisation (%)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_cpu/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_cpu", uidBase);
            w.keyString("name", "CPU Utilisation");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.cpu }}");
            w.keyString("unit_of_meas", "%");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:cpu-32-bit");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 23: // Opt-in Extended Diagnostic: Free Heap Memory (KiB)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_heap_free/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_heap_free", uidBase);
            w.keyString("name", "Free Heap Memory");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "data_size");
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.heap_free }}");
            w.keyString("unit_of_meas", "KiB");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:memory");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 24: // Opt-in Extended Diagnostic: Minimum Free Heap Memory (KiB)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_heap_min/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_heap_min", uidBase);
            w.keyString("name", "Minimum Free Heap Memory");
            w.keyString("uniq_id", uid);
            w.keyString("dev_cla", "data_size");
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.heap_min }}");
            w.keyString("unit_of_meas", "KiB");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:memory");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 25: // Opt-in Extended Diagnostic: Flash Storage Utilisation (%)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_flash_used/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_flash_used", uidBase);
            w.keyString("name", "Flash Storage Utilisation");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.flash_pct }}");
            w.keyString("unit_of_meas", "%");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:chip");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        case 26: // Opt-in Extended Diagnostic: Raw Optical Sensor Reading (ADC)
            std::snprintf(outTopic, topicCap, "%s/sensor/%s_raw_adc/config", prefix, uidBase);
            std::snprintf(uid, sizeof(uid), "%s_raw_adc", uidBase);
            w.keyString("name", "Raw Optical Sensor");
            w.keyString("uniq_id", uid);
            w.keyString("stat_t", diagTopic);
            w.keyString("val_tpl", "{{ value_json.raw_adc }}");
            w.keyString("stat_cla", "measurement");
            w.keyString("ent_cat", "diagnostic");
            w.keyString("ic", "mdi:sine-wave");
            writeAvail(w);
            writeDeviceBlock(w, false);
            break;

        default:
            return false;
    }

    writeOrigin(w);
    w.endObject();
    return !w.truncated();
}

bool HaMqttBridge::buildDiagnosticsPayload(const SystemDiagnostics& diag,
                                           char* outPayload, size_t payloadCap) {
    if (!outPayload || payloadCap == 0) return false;
    JsonWriter w(outPayload, payloadCap);
    w.beginObject();
    w.keyUInt("uptime", diag.uptimeSec);
    w.keyString("reset", diag.resetReason[0] ? diag.resetReason : "UNKNOWN");
    w.keyBool("ntp", diag.ntpSynced);
    w.keyTenths("cpu", diag.cpuTenthsPct);
    const uint32_t heapFreeTenthsKiB = (diag.heapFreeBytes * 10u + 512u) / 1024u;
    const uint32_t heapMinTenthsKiB  = (diag.heapMinBytes  * 10u + 512u) / 1024u;
    w.keyTenths("heap_free", heapFreeTenthsKiB);
    w.keyTenths("heap_min", heapMinTenthsKiB);
    w.keyTenths("flash_pct", diag.flashTenthsPct);
    w.keyUInt("raw_adc", diag.rawAdc);
    w.endObject();
    return !w.truncated();
}

bool HaMqttBridge::shouldDropRetained(const char* topic, const char* haPrefix, bool haDiscovery, bool retained) {
    if (!retained) return false;
    if (!topic) return true;
    if (haDiscovery) {
        char haStatusTopic[64];
        const char* pfx = (haPrefix && haPrefix[0] != '\0') ? haPrefix : "homeassistant";
        std::snprintf(haStatusTopic, sizeof(haStatusTopic), "%s/status", pfx);
        if (std::strcmp(topic, haStatusTopic) == 0) {
            return false; // Allow Home Assistant's retained birth message ("online")
        }
    }
    return true;
}

void HaMqttBridge::buildClientId(const char* deviceId, const char* topicId, char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    if (deviceId && deviceId[0] != '\0') {
        const size_t dlen = std::strlen(deviceId);
        const char* suffix = (dlen > 12u) ? (deviceId + (dlen - 12u)) : deviceId;
        std::snprintf(out, outCap, "garadget-%.12s", suffix);
        return;
    }
    std::snprintf(out, outCap, "garadget-%.12s", (topicId && topicId[0] != '\0') ? topicId : "p1");
}

#if defined(PARTICLE) || defined(GARADGET_FREERTOS)

void HaMqttBridge::onConnectStatic(void* ctx) {
    static_cast<HaMqttBridge*>(ctx)->onConnected();
}

void HaMqttBridge::onMessageTrampoline(const char* topic, const char* payload, size_t len, bool retained, void* ctx) {
    static_cast<HaMqttBridge*>(ctx)->onMessage(topic, payload, len, retained);
}

void HaMqttBridge::refreshTopicId() {
    wifi_.formatDeviceId(deviceId_, sizeof(deviceId_));
    config_.buildTopicId(topicId_, sizeof(topicId_), deviceId_);
}

void HaMqttBridge::init(uint32_t nowMs) {
    client_.setCallbacks(&HaMqttBridge::onConnectStatic, &HaMqttBridge::onMessageTrampoline, this);
    refreshTopicId();
    backoffMs_ = 2000;
    reconnectTimer_.start(nowMs, 1000);
    periodicStatusTimer_.start(nowMs, 60000);
}

void HaMqttBridge::reconfigure(uint32_t nowMs) {
    client_.disconnect();
    client_.invalidateDnsCache();
    refreshTopicId();
    backoffMs_ = 2000;
    discoveryStep_ = kDiscoveryEntityCount;
    reconnectTimer_.start(nowMs, 500);
}

void HaMqttBridge::triggerDiscoveryRefresh() {
    if (client_.isConnected()) {
        publishAvailability();
        if (config_.data().haDiscovery) {
            discoveryStep_ = 0;
            publishDiagnostics();
        }
    }
}

void HaMqttBridge::onConnected() {
    backoffMs_ = 2000;

    publishAvailability();

    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/LWT", topicId_);
    client_.subscribe(topic, 0);

    std::snprintf(topic, sizeof(topic), "garadget/%s/command", topicId_);
    client_.subscribe(topic, 0);

    std::snprintf(topic, sizeof(topic), "garadget/%s/set-config", topicId_);
    client_.subscribe(topic, 0);

    std::snprintf(topic, sizeof(topic), "garadget/%s/set-threshold", topicId_);
    client_.subscribe(topic, 0);

    std::snprintf(topic, sizeof(topic), "garadget/%s/set-stealth", topicId_);
    client_.subscribe(topic, 0);

    std::snprintf(topic, sizeof(topic), "garadget/%s/set-led-brightness", topicId_);
    client_.subscribe(topic, 0);

    if (config_.data().haDiscovery) {
        const char* pfx = (config_.data().haPrefix[0] != '\0') ? config_.data().haPrefix : "homeassistant";
        std::snprintf(topic, sizeof(topic), "%s/status", pfx);
        client_.subscribe(topic, 0);
        discoveryStep_ = 0; // Staggered publish in tick()
    }

    publishStatus(millis());
    publishConfig();
    publishDiagnostics();
}

void HaMqttBridge::onMessage(const char* topic, const char* payload, size_t len, bool retained) {
    if (!topic || !payload) return;

    // Self-healing availability: if the broker ever delivers a non-"Online" payload (such as a
    // stale or raced "Offline" LWT) on our own LWT topic while connected, re-assert "Online".
    char lwtTopic[96];
    std::snprintf(lwtTopic, sizeof(lwtTopic), "garadget/%s/LWT", topicId_);
    if (std::strcmp(topic, lwtTopic) == 0) {
        if (std::strcmp(payload, "Online") != 0) {
            Log.warn("MQTT: self-healing LWT ('%s' -> 'Online')", payload);
            publishAvailability();
        }
        return;
    }

    if (shouldDropRetained(topic, config_.data().haPrefix, config_.data().haDiscovery != 0, retained)) {
        Log.warn("MQTT: ignored retained message on '%s'", topic);
        return;
    }
    if (std::strstr(topic, "/set-config") != nullptr) {
        Log.info("MQTT rx: %s -> [redacted %u bytes]", topic, static_cast<unsigned>(len));
    } else {
        Log.info("MQTT rx: %s -> %s", topic, payload);
    }

    // Home Assistant birth message -> re-publish discovery + availability + current state
    if (config_.data().haDiscovery) {
        char haStatusTopic[64];
        const char* pfx = (config_.data().haPrefix[0] != '\0') ? config_.data().haPrefix : "homeassistant";
        std::snprintf(haStatusTopic, sizeof(haStatusTopic), "%s/status", pfx);
        if (std::strcmp(topic, haStatusTopic) == 0) {
            if (std::strcmp(payload, "online") == 0) {
                Log.info("MQTT: Home Assistant online, refreshing discovery");
                discoveryStep_ = 0;
                publishAvailability();
                publishStatus(millis());
                publishConfig();
                publishDiagnostics();
            }
            return;
        }
    }

    char expected[96];

    // Command topic
    std::snprintf(expected, sizeof(expected), "garadget/%s/command", topicId_);
    if (std::strcmp(topic, expected) == 0) {
        if (std::strcmp(payload, "get-status") == 0) {
            publishStatus(millis());
        } else if (std::strcmp(payload, "get-config") == 0) {
            publishConfig();
        } else if (std::strcmp(payload, "refresh-discovery") == 0) {
            triggerDiscoveryRefresh();
        } else if (std::strcmp(payload, "reboot") == 0) {
            if (onSystemAction_) onSystemAction_("reboot", hookCtx_);
        } else {
            DoorCommand cmd = parseDoorCommand(payload);
            if (cmd != DoorCommand::None) {
                door_.executeCommand(cmd, millis());
            } else {
                Log.warn("MQTT: unknown command '%s'", payload);
            }
        }
        return;
    }

    // Set-threshold topic (from Home Assistant Number entity)
    std::snprintf(expected, sizeof(expected), "garadget/%s/set-threshold", topicId_);
    if (std::strcmp(topic, expected) == 0) {
        int res = config_.setParam("srt", payload);
        if (res > 0) {
            config_.save(storage_);
            publishConfig();
            alerts_.onConfigUpdated(millis());
        }
        return;
    }

    // Set-stealth topic (from Home Assistant Switch entity: ON / OFF)
    std::snprintf(expected, sizeof(expected), "garadget/%s/set-stealth", topicId_);
    if (std::strcmp(topic, expected) == 0) {
        int res = config_.setParam("leds", payload);
        if (res >= 0) {
            if (res > 0) {
                config_.save(storage_);
                alerts_.onConfigUpdated(millis());
                if (onConfigSaved_) onConfigSaved_(hookCtx_);
            } else {
                publishConfig();
            }
        }
        return;
    }

    // Set-led-brightness topic (from Home Assistant Number entity: 0..100)
    std::snprintf(expected, sizeof(expected), "garadget/%s/set-led-brightness", topicId_);
    if (std::strcmp(topic, expected) == 0) {
        int res = config_.setParam("ledb", payload);
        if (res >= 0) {
            if (res > 0) {
                config_.save(storage_);
                alerts_.onConfigUpdated(millis());
                if (onConfigSaved_) onConfigSaved_(hookCtx_);
            } else {
                publishConfig();
            }
        }
        return;
    }

    // Set-config topic (supports JSON & pipe format; restricted to operational sensor/alert/LED settings)
    std::snprintf(expected, sizeof(expected), "garadget/%s/set-config", topicId_);
    if (std::strcmp(topic, expected) == 0) {
        int updates = (len > 0 && payload[0] == '{')
                          ? config_.applyJsonConfig(payload, len, ConfigScope::Operational)
                          : config_.applyPipeConfig(payload, ConfigScope::Operational);
        if (updates < 0) {
            Log.warn("MQTT: rejected set-config payload (invalid or privileged key)");
        } else if (updates > 0) {
            config_.save(storage_);
            alerts_.onConfigUpdated(millis());
            if (onConfigSaved_) {
                onConfigSaved_(hookCtx_);
            }
        }
    }
}

void HaMqttBridge::tick(uint32_t nowMs) {
    const DeviceConfig& cfg = config_.data();
    if (!cfg.mqttEnabled || cfg.mqttHost[0] == '\0' || !wifi_.isReady()) {
        if (client_.isConnected()) {
            client_.disconnect();
        }
        return;
    }

    if (client_.state() == MqttClient::State::Disconnected) {
        if (!reconnectTimer_.isRunning() || reconnectTimer_.expired(nowMs)) {
            refreshTopicId();
            char lwtTopic[96];
            std::snprintf(lwtTopic, sizeof(lwtTopic), "garadget/%s/LWT", topicId_);

            char clientId[48];
            buildClientId(deviceId_, topicId_, clientId, sizeof(clientId));

            MqttClient::Options opts;
            opts.host = cfg.mqttHost;
            opts.port = cfg.mqttPort;
            opts.keepAliveSec = cfg.mqttKeepAliveSec;
            opts.clientId = clientId;
            opts.username = cfg.mqttUser;
            opts.password = cfg.mqttPass;
            opts.willTopic = lwtTopic;
            opts.willPayload = "Offline";
            opts.willRetain = true;

            if (!client_.connect(opts, nowMs)) {
                reconnectTimer_.start(nowMs, backoffMs_);
                backoffMs_ = (backoffMs_ < 30000u) ? (backoffMs_ * 2u) : 30000u;
            }
        }
        return;
    }

    client_.tick(nowMs);
    if (!client_.isConnected()) {
        // Just disconnected -> schedule reconnect with backoff
        if (client_.state() == MqttClient::State::Disconnected) {
            reconnectTimer_.start(nowMs, backoffMs_);
            backoffMs_ = (backoffMs_ < 30000u) ? (backoffMs_ * 2u) : 30000u;
        }
        return;
    }

    // Staggered Home Assistant Discovery publication (1 entity per tick)
    if (cfg.haDiscovery && discoveryStep_ < kDiscoveryEntityCount) {
        char discTopic[128];
        static char discPayload[896];
        char ipStr[20];
        char macStr[24];
        wifi_.formatIp(ipStr, sizeof(ipStr));
        wifi_.formatMac(macStr, sizeof(macStr));
        if (buildDiscoveryPayload(discoveryStep_, cfg, deviceId_, topicId_, ipStr,
                                  discTopic, sizeof(discTopic), discPayload, sizeof(discPayload), macStr)) {
            client_.publish(discTopic, discPayload, true);
        } else {
            Log.warn("MQTT: HA discovery payload %u truncated, skipped", static_cast<unsigned>(discoveryStep_));
        }
        discoveryStep_++;
    }

    // Periodic status heartbeat (every 60s, or debounced every >=5s if reflection changed notably)
    uint8_t curRefl = door_.lastReading().reflectionPct;
    bool reflDelta = (lastPublishedReflection_ == 255) ||
                     (curRefl > lastPublishedReflection_ ? (curRefl - lastPublishedReflection_) : (lastPublishedReflection_ - curRefl)) >= 5;
    bool reflShift = reflDelta && (!reflPublishCooldown_.isRunning() || reflPublishCooldown_.expired(nowMs));
    const bool periodicTick = periodicStatusTimer_.expired(nowMs);
    if (periodicTick || reflShift) {
        if (periodicTick) {
            publishAvailability();
            publishDiagnostics();
        }
        publishStatus(nowMs);
        periodicStatusTimer_.start(nowMs, 60000);
    }
}

void HaMqttBridge::publishDiagnostics() {
    if (!client_.isConnected()) return;
    if (!config_.data().haDiscovery ||
        (config_.data().tlsFlags & DeviceConfig::kTlsFlagHaDiag) == 0) {
        return;
    }
    if (!diagProvider_) return;
    SystemDiagnostics diag{};
    if (!diagProvider_(diag, diagCtx_)) return;

    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/diagnostics", topicId_);
    char payload[256];
    if (!buildDiagnosticsPayload(diag, payload, sizeof(payload))) {
        Log.warn("MQTT: diagnostics JSON truncated, skipped publish");
        return;
    }
    client_.publish(topic, payload, true);
}

void HaMqttBridge::publishAvailability() {
    if (!client_.isConnected()) return;
    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/LWT", topicId_);
    client_.publish(topic, "Online", true);
}

void HaMqttBridge::publishStatus(uint32_t nowMs) {
    if (!client_.isConnected()) return;

    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/status", topicId_);

    const uint64_t statusMs = door_.timeInStatusMs(nowMs);
    char dur[16];
    formatDuration(statusMs, dur, sizeof(dur));
    const uint32_t durSec = static_cast<uint32_t>(statusMs / 1000ULL);
    char ip[20];
    wifi_.formatIp(ip, sizeof(ip));

    const SensorReading& r = door_.lastReading();
    lastPublishedReflection_ = r.reflectionPct;
    reflPublishCooldown_.start(nowMs, 5000);

    char payload[256];
    JsonWriter w(payload, sizeof(payload));
    w.beginObject();
    w.keyString("status", doorStatusToString(door_.status()));
    w.keyString("time", dur);
    w.keyUInt("time_s", durSec);
    w.keyUInt("sensor", r.reflectionPct);
    w.keyUInt("bright", r.brightnessPct);
    w.keyInt("signal", wifi_.rssiDbm());
    w.keyString("ip", ip);
    w.endObject();

    client_.publish(topic, payload, true);
}

void HaMqttBridge::publishConfig() {
    if (!client_.isConnected()) return;

    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/config", topicId_);

    char ssid[40];
    char ip[20];
    char mac[24];
    wifi_.formatSsid(ssid, sizeof(ssid));
    wifi_.formatIp(ip, sizeof(ip));
    wifi_.formatMac(mac, sizeof(mac));

    static char payload[1152];
    if (!config_.toJson(payload, sizeof(payload), deviceId_, wifi_.systemVersion(), ssid, ip, mac)) {
        Log.warn("MQTT: config JSON truncated, skipped publish");
        return;
    }
    client_.publish(topic, payload, true);
}

void HaMqttBridge::publishAlert(const char* alertJson) {
    if (!client_.isConnected() || !alertJson) return;
    char topic[96];
    std::snprintf(topic, sizeof(topic), "garadget/%s/alert", topicId_);
    client_.publish(topic, alertJson, false);
}

#endif // PARTICLE || GARADGET_FREERTOS

} // namespace garadget
