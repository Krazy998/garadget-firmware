#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/alert_engine.h"
#include "core/config.h"
#include "core/door_controller.h"
#include "core/http_request.h"
#include "core/http_security.h"
#include "core/json_utils.h"
#include "core/ota_validator.h"
#include "core/timer.h"
#include "core/timezone.h"
#include "core/types.h"
#include "net/ha_mqtt.h"
#include "net/mqtt_client.h"
#include "ota_p1.h"

using namespace garadget;

namespace {

int gTestsRun = 0;

#define RUN_TEST(fn)                                    \
    do {                                                \
        fn();                                           \
        gTestsRun++;                                    \
        std::printf("  [PASS] %s\n", #fn);              \
    } while (0)

class MemStorage : public ConfigStorage {
public:
    uint8_t buf[2048]{};
    bool read(void* dst, size_t len) override {
        if (len > sizeof(buf)) return false;
        std::memcpy(dst, buf, len);
        return true;
    }
    bool write(const void* src, size_t len) override {
        if (len > sizeof(buf)) return false;
        std::memcpy(buf, src, len);
        return true;
    }
};

class MockHardware : public DoorHardware {
public:
    bool relayState = false;
    int relayOnCount = 0;
    int relayOffCount = 0;
    SensorReading nextReading{80, 1000, 75};

    void setRelay(bool active) override {
        if (active && !relayState) relayOnCount++;
        if (!active && relayState) relayOffCount++;
        relayState = active;
    }

    SensorReading readSensor(SensorMode /*mode*/, uint8_t /*samples*/) override {
        return nextReading;
    }
};

void testTimerRollover() {
    Timer t(500);
    uint32_t nearMax = 0xFFFFFE00u; // 512 ms before rollover
    t.start(nearMax);
    assert(t.isRunning());
    assert(!t.expired(nearMax + 499u));
    assert(t.isRunning());
    assert(t.expired(nearMax + 500u));
    assert(!t.isRunning());
    // Must not fire twice
    assert(!t.expired(nearMax + 600u));

    // Rollover right across 0xFFFFFFFF -> 0
    uint32_t wrapStart = 0xFFFFFF00u;
    t.start(wrapStart, 512u);
    assert(!t.expired(0x000000FFu));
    assert(t.expired(0x00000100u));
}

void testJsonWriterAndParser() {
    char buf[256];
    JsonWriter w(buf, sizeof(buf));
    w.beginObject();
    w.keyString("name", "Bob's \"Garage\" \\ Door\n");
    w.keyInt("rssi", -62);
    w.keyUInt("srt", 25);
    w.keyBool("ha", true);
    w.endObject();
    assert(!w.truncated());
    assert(std::strstr(buf, "\"name\":\"Bob's \\\"Garage\\\" \\\\ Door\\n\"") != nullptr);
    assert(std::strstr(buf, "\"rssi\":-62") != nullptr);
    assert(std::strstr(buf, "\"ha\":true") != nullptr);

    // Parse it back
    struct Ctx {
        char name[64] = {};
        int rssi = 0;
        bool ha = false;
        int fields = 0;
    } ctx;

    bool ok = parseFlatJsonObject(
        buf, std::strlen(buf),
        [](const char* k, const char* v, bool /*isStr*/, void* u) -> bool {
            auto* c = static_cast<Ctx*>(u);
            c->fields++;
            if (std::strcmp(k, "name") == 0) std::strncpy(c->name, v, sizeof(c->name) - 1);
            if (std::strcmp(k, "rssi") == 0) c->rssi = std::atoi(v);
            if (std::strcmp(k, "ha") == 0) c->ha = (std::strcmp(v, "true") == 0);
            return true;
        },
        &ctx);
    assert(ok);
    assert(ctx.fields == 4);
    assert(std::strcmp(ctx.name, "Bob's \"Garage\" \\ Door\n") == 0);
    assert(ctx.rssi == -62);
    assert(ctx.ha == true);

    // Truncation safety
    char tiny[12];
    JsonWriter tw(tiny, sizeof(tiny));
    tw.beginObject();
    tw.keyString("longkey", "longvalue");
    tw.endObject();
    assert(tw.truncated());
    assert(std::strlen(tiny) < sizeof(tiny));
}

void testTimezoneNorthAndSouth() {
    Timezone tz;

    // Fixed offset with optional disambiguating letter
    assert(tz.setConfig("-7.00A"));
    assert(!tz.hasDst());
    assert(tz.offsetMinutesForUtc(1700000000) == -420);

    // Half-hour offset (India +5:30)
    assert(tz.setConfig("5.5"));
    assert(tz.offsetMinutesForUtc(1700000000) == 330);

    // Northern Hemisphere: US Mountain (MST -7 on 1st Sun Nov 2am, MDT -6 on 2nd Sun Mar 2am)
    assert(tz.setConfig("10112-7.00,20032-6.00"));
    assert(tz.hasDst());
    // 2026-01-15 12:00 UTC -> Winter (MST = -420)
    assert(tz.offsetMinutesForUtc(1768478400) == -420);
    // 2026-07-15 12:00 UTC -> Summer (MDT = -360)
    assert(tz.offsetMinutesForUtc(1784116800) == -360);

    // Southern Hemisphere: Sydney (AEST +10 on 1st Sun Apr 3am, AEDT +11 on 1st Sun Oct 2am)
    assert(tz.setConfig("10043+10.00,10102+11.00"));
    assert(tz.hasDst());
    // 2026-01-15 12:00 UTC -> Australian Summer (AEDT = +660)
    assert(tz.offsetMinutesForUtc(1768478400) == 660);
    // 2026-07-15 12:00 UTC -> Australian Winter (AEST = +600)
    assert(tz.offsetMinutesForUtc(1784116800) == 600);
    // 2026-11-20 00:00 UTC -> Australian Summer (AEDT = +660)
    assert(tz.offsetMinutesForUtc(1795132800) == 660);

    // Invalid rules rejected
    assert(!tz.setConfig(""));
    assert(!tz.setConfig("99999+5"));
    assert(!tz.setConfig("50032-6"));  // weekNum=5 invalid
    assert(!tz.setConfig("17032-6"));  // weekDay=7 invalid
    assert(!tz.setConfig("10132-6"));  // month=13 invalid
    assert(!tz.setConfig(" -7"));      // leading space
    assert(!tz.setConfig("\n-7"));     // control char
    assert(!tz.setConfig("0x"));       // hex prefix
    assert(!tz.setConfig("+0X"));      // hex prefix
    assert(!tz.setConfig("-13.1"));    // below -780 min
    assert(!tz.setConfig("14.1"));     // above +840 min
    assert(tz.setConfig("-13"));
    assert(tz.offsetMinutesForUtc(1700000000) == -780);
    assert(tz.setConfig("14"));
    assert(tz.offsetMinutesForUtc(1700000000) == 840);
    assert(tz.setConfig("+10:00"));
    assert(tz.offsetMinutesForUtc(1700000000) == 600);
    assert(tz.setConfig("-05:30"));
    assert(tz.offsetMinutesForUtc(1700000000) == -330);
    assert(!tz.setConfig("+10:60"));
    assert(!tz.setConfig("+10:5"));

    // Leap year Feb 29 handling + weekNum=0 (last weekday of month: Europe/Berlin CET +1 / CEST +2)
    // Last Sun Mar 1am UTC (standard +1) -> 00031+1; Last Sun Oct 1am (wait: hour=2 CET / 3 CEST)
    // Rule: 0=last, 0=Sunday, 03=March, 2=2am -> "00032+1.00,00103+2.00" (wait: std=Oct 3am +1, dst=Mar 2am +2)
    assert(tz.setConfig("00103+1.00,00032+2.00"));
    // 2024 is leap year; 2024-02-29 12:00 UTC = 1709208000 -> CET (+60)
    assert(tz.offsetMinutesForUtc(1709208000) == 60);
    // 2024-03-31 is last Sunday of March; 2024-03-31 00:59 UTC (1711846740) -> +60, 01:01 UTC (1711846860) -> +120
    assert(tz.offsetMinutesForUtc(1711846740) == 60);
    assert(tz.offsetMinutesForUtc(1711846860) == 120);

    // weekNum=4 in Feb (2024-02-25 is 4th Sunday of Feb in leap year 2024)
    assert(tz.setConfig("40102+0.00,40022+1.00"));
    // 2024-02-26 12:00 UTC = 1708948800 -> after 4th Sun Feb (+60)
    assert(tz.offsetMinutesForUtc(1708948800) == 60);
}

void testConfigPersistenceAndValidation() {
    MemStorage storage;
    ConfigManager cfg;

    // Empty EEPROM -> fails CRC & loads defaults
    assert(!cfg.load(storage));
    assert(std::strcmp(cfg.data().deviceName, "Garage") == 0);
    assert(cfg.data().readTimeMs == 1000);
    assert(cfg.data().sensorThreshold == 15);
    assert(cfg.data().haDiscovery == 1);

    // Update via JSON (including legacy fields & ms->s conversion)
    const char* j = "{\"nme\":\"Main Door\",\"srt\":28,\"mqtt\":2,\"mqhost\":\"mqtt.home.lan\",\"mqpt\":1883,\"mqpw\":\"secret123\",\"mqto\":5000,\"smode\":1}";
    int updated = cfg.applyJsonConfig(j, std::strlen(j));
    assert(updated == 7);
    assert(cfg.data().mqttEnabled == 1);
    assert(cfg.data().mqttKeepAliveSec == 5);
    assert(cfg.data().sensorMode == 1);
    assert(cfg.save(storage));

    // Reload from storage -> succeeds with intact data
    ConfigManager cfg2;
    assert(cfg2.load(storage));
    assert(std::strcmp(cfg2.data().deviceName, "Main Door") == 0);
    assert(std::strcmp(cfg2.data().mqttHost, "mqtt.home.lan") == 0);
    assert(cfg2.data().sensorThreshold == 28);

    // Corrupt a byte in EEPROM -> CRC catches it and resets cleanly
    storage.buf[20] ^= 0xFF;
    ConfigManager cfg3;
    assert(!cfg3.load(storage));
    assert(cfg3.data().sensorThreshold == 15);

    // JSON serialization must redact passwords
    char jsonOut[1024];
    cfg2.toJson(jsonOut, sizeof(jsonOut), "abc123", "3.3.1", "HomeWiFi", "192.168.1.50", "AA:BB:CC:DD:EE:FF");
    assert(std::strstr(jsonOut, "secret123") == nullptr);
    assert(std::strstr(jsonOut, "\"mqpwSet\":true") != nullptr);

    // Topic slug sanitization
    char slug[32];
    cfg2.buildTopicId(slug, sizeof(slug), "fallback");
    assert(std::strcmp(slug, "Main_Door") == 0);

    // Out-of-range values rejected
    assert(cfg2.setParam("srt", "0") == -1);
    assert(cfg2.setParam("srt", "81") == -1);
    assert(cfg2.setParam("rlt", "5000") == -1);
    assert(cfg2.setParam("mqpt", "0") == -1);

    // Must Fix #6: tzo length >= 32, control/whitespace/hex chars, and validate() check
    assert(cfg2.setParam("tzo", "10112-7.00,20032-6.0000000000000") == -1); // 32 chars -> >= sizeof(timeZone)
    assert(cfg2.setParam("tzo", "\n-7") == -1);
    assert(cfg2.setParam("tzo", "\t0") == -1);
    assert(cfg2.setParam("tzo", " -7") == -1);
    assert(cfg2.setParam("tzo", "0x") == -1);
    assert(cfg2.setParam("tzo", "-7\x7f") == -1);
    assert(cfg2.validate());
    std::strcpy(cfg2.mutableData().timeZone, "\n-7");
    assert(!cfg2.validate());
    std::strcpy(cfg2.mutableData().timeZone, "0x");
    assert(!cfg2.validate());
    cfg2.setParam("tzo", "-5");
    assert(cfg2.validate());

    // ConfigManager::restore rolls back both DeviceConfig and Timezone
    DeviceConfig cfgSnap = cfg2.data();
    Timezone tzSnap = cfg2.timezone();
    assert(cfg2.setParam("tzo", "5.5") == 1);
    assert(cfg2.timezone().offsetMinutesForUtc(1700000000) == 330);
    cfg2.restore(cfgSnap, tzSnap);
    assert(std::strcmp(cfg2.data().timeZone, "-5") == 0);
    assert(cfg2.timezone().offsetMinutesForUtc(1700000000) == -300);
}

void testLaserMathSafety() {
    // Normal reflected laser: ambient ADC 3000, laser hits reflector -> ADC drops to 600
    int32_t base1[3] = {3000, 3000, 3000};
    int32_t lit1[3] = {600, 600, 600};
    uint8_t refl1 = DoorController::computeLaserReflection(base1, lit1, 3, 100);
    // delta=2400, effBase=2900 => 82%
    assert(refl1 == 82);

    // Extreme sunlight (base < bias): must NOT underflow!
    int32_t base2[3] = {50, 40, 20};
    int32_t lit2[3] = {10, 10, 5};
    uint8_t refl2 = DoorController::computeLaserReflection(base2, lit2, 3, 100);
    assert(refl2 == 0);

    // Ambient got dimmer during pulse (lit > base): must NOT underflow!
    int32_t base3[3] = {2000, 2000, 2000};
    int32_t lit3[3] = {2500, 2500, 2500};
    uint8_t refl3 = DoorController::computeLaserReflection(base3, lit3, 3, 100);
    assert(refl3 == 0);
}

void testDoorControllerStateMachine() {
    ConfigManager cfgMgr;
    cfgMgr.resetDefaults();
    cfgMgr.setParam("rdt", "1000");
    cfgMgr.setParam("mtt", "10000");
    cfgMgr.setParam("rlt", "300");
    cfgMgr.setParam("rlp", "1000");
    cfgMgr.setParam("srt", "20");

    MockHardware hw;
    hw.nextReading = {80, 1000, 75}; // Above threshold => Closed

    DoorController door(hw, cfgMgr.data());
    std::vector<DoorStatus> transitions;
    door.setStatusCallback(
        [](DoorStatus, DoorStatus next, void* ctx) {
            static_cast<std::vector<DoorStatus>*>(ctx)->push_back(next);
        },
        &transitions);

    // Boot scan sets Closed without firing spurious transition
    door.init(0);
    assert(door.status() == DoorStatus::Closed);
    assert(!hw.relayState);
    assert(transitions.empty());

    // Open command from Closed => 1 click, stays Closed until sensor drops
    assert(door.executeCommand(DoorCommand::Open, 100));
    assert(hw.relayState);
    assert(door.status() == DoorStatus::Closed);
    // Duplicate command rejected while relay busy
    assert(!door.executeCommand(DoorCommand::Open, 200));

    // Relay releases after 300ms
    door.tick(400);
    assert(!hw.relayState);
    assert(hw.relayOnCount == 1 && hw.relayOffCount == 1);

    // Second Open 500ms after first (before sensor scan sees motion) MUST NOT click relay again!
    assert(door.executeCommand(DoorCommand::Open, 600));
    assert(!hw.relayState);
    assert(hw.relayOnCount == 1);

    // Door starts moving off reflector -> accelerated scan at 400+500=900ms sees 5% -> Opening
    hw.nextReading = {5, 2500, 38};
    door.tick(900);
    assert(door.status() == DoorStatus::Opening);
    assert(transitions.size() == 1 && transitions.back() == DoorStatus::Opening);

    // After motionTimeMs (10000ms), Opening -> Open
    door.tick(10900);
    assert(door.status() == DoorStatus::Open);
    assert(transitions.back() == DoorStatus::Open);

    // Close command from Open -> 1 click, status becomes Closing immediately
    assert(door.executeCommand(DoorCommand::Close, 12000));
    assert(door.status() == DoorStatus::Closing);
    assert(hw.relayState);
    door.tick(12300);
    assert(!hw.relayState);

    // Door obstructed (reflection stays low after mtt) -> Stopped
    door.tick(22000);
    assert(door.status() == DoorStatus::Stopped);

    // Open from Stopped requires 2 clicks!
    int prevOn = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Open, 23000));
    assert(door.status() == DoorStatus::Opening);
    assert(hw.relayState);
    door.tick(23300); // End click 1
    assert(!hw.relayState);
    door.tick(24300); // Pause ends -> start click 2
    assert(hw.relayState);
    door.tick(24600); // End click 2
    assert(!hw.relayState);
    assert(hw.relayOnCount == prevOn + 2);

    // If door returns Closed and an Open fails to move the door, retry works after cooldown (3s)
    hw.nextReading = {80, 1000, 75};
    door.tick(26000);
    assert(door.status() == DoorStatus::Closed);
    int beforeStuck = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Open, 30000));
    door.tick(30300); // Relay releases
    assert(door.executeCommand(DoorCommand::Open, 31000)); // Within 3s cooldown -> suppressed
    assert(hw.relayOnCount == beforeStuck + 1);
    door.tick(33000); // Cooldown expires -> retry allowed
    assert(door.executeCommand(DoorCommand::Open, 33100));
    assert(hw.relayOnCount == beforeStuck + 2);
    door.forceRelayOff();
    assert(!hw.relayState && !door.isClickSequenceBusy());

    // Worth Fixing #9: relayTimeMs=2000 + motionTimeMs=1000 keeps openPendingTimer_ >= 2600ms
    cfgMgr.setParam("rlt", "2000");
    cfgMgr.setParam("mtt", "1000");
    cfgMgr.setParam("rdt", "200");
    hw.nextReading = {80, 1000, 75};
    door.init(40000);
    assert(door.status() == DoorStatus::Closed);
    int rlyBase = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Open, 40000));
    door.tick(42000); // 2000ms relay pulse ends
    assert(!hw.relayState);
    assert(door.executeCommand(DoorCommand::Open, 42500)); // Within 2600ms cooldown -> suppressed
    assert(hw.relayOnCount == rlyBase + 1);
    door.tick(42600); // 40000 + 2600ms cooldown expires
    assert(door.executeCommand(DoorCommand::Open, 42650)); // Allowed now
    assert(hw.relayOnCount == rlyBase + 2);
    door.forceRelayOff();

    // Toggle, Stop from Closing (2 clicks), Close from Opening (2 clicks), SwitchNO/SwitchNC
    cfgMgr.setParam("rlt", "300");
    cfgMgr.setParam("mtt", "10000");
    cfgMgr.setParam("rdt", "1000");
    cfgMgr.setParam("smode", "1"); // SwitchNO
    hw.nextReading = {100, 1000, 50};
    door.init(50000);
    assert(door.status() == DoorStatus::Closed);
    // Toggle from Closed -> Open (1 click)
    int tOn = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Toggle, 50100));
    assert(hw.relayOnCount == tOn + 1);
    door.tick(50400);
    hw.nextReading = {0, 1000, 50};
    door.tick(50900);
    assert(door.status() == DoorStatus::Opening);
    // Close from Opening -> 2 clicks
    int cOn = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Close, 51000));
    assert(door.status() == DoorStatus::Closing);
    door.tick(51300);
    door.tick(52300);
    door.tick(52600);
    assert(hw.relayOnCount == cOn + 2);
    // Stop from Closing -> 2 clicks
    int sOn = hw.relayOnCount;
    assert(door.executeCommand(DoorCommand::Stop, 53000));
    assert(door.status() == DoorStatus::Stopped);
    door.tick(53300);
    door.tick(54300);
    door.tick(54600);
    assert(hw.relayOnCount == sOn + 2);
    // Toggle from Stopped -> Closing (1 click)
    assert(door.executeCommand(DoorCommand::Toggle, 55000));
    assert(door.status() == DoorStatus::Closing);
    door.forceRelayOff();

    // Opt #6: 64-bit monotonic timeInStatusMs & formatDuration across 49.7-day wraparound
    cfgMgr.setParam("smode", "2"); // SwitchNC
    hw.nextReading = {100, 1000, 50};
    door.init(0xFFFFFF00u); // 256ms before 32-bit wrap
    // Jitter backward (2ms older) must NOT trigger +49.7-day jump
    assert(door.timeInStatusMs(0xFFFFFEFEu) == 0);
    // Wrap across 0xFFFFFFFF -> 0
    door.tick(0x00000100u);
    assert(door.timeInStatusMs(0x00000100u) == 512ULL);
    // Advance +20 days twice + 10 days = 50 days (> UINT32_MAX ms)
    const uint32_t kStep20d = 20u * 86400u * 1000u;
    const uint32_t kStep10d = 10u * 86400u * 1000u;
    uint32_t sim = 0x00000100u;
    sim += kStep20d; door.tick(sim);
    sim += kStep20d; door.tick(sim);
    sim += kStep10d; door.tick(sim);
    uint64_t elapsed50d = door.timeInStatusMs(sim);
    assert(elapsed50d == 50ULL * 86400ULL * 1000ULL + 512ULL);
    char durBuf[16];
    formatDuration(elapsed50d, durBuf, sizeof(durBuf));
    assert(std::strcmp(durBuf, "50d") == 0);

    // Probe 4 regression: backward millis() jitter must not prematurely cut off relay
    cfgMgr.setParam("rlt", "300");
    cfgMgr.setParam("mtt", "10000");
    cfgMgr.setParam("rdt", "1000");
    cfgMgr.setParam("smode", "0");
    hw.nextReading = {80, 1000, 75}; // Closed
    door.init(1000);
    assert(door.status() == DoorStatus::Closed);
    assert(door.executeCommand(DoorCommand::Open, 1000));
    assert(door.relayActive());
    door.tick(995); // 5ms backward jitter -> must NOT prematurely expire relayOnTimer_
    assert(door.relayActive());
    door.tick(1300); // 1000 + 300ms -> turns relay OFF
    assert(!door.relayActive());
    door.forceRelayOff();
}

void testAlertEngine() {
    ConfigManager cfgMgr;
    cfgMgr.resetDefaults();
    cfgMgr.setParam("aev", "2");    // Open alert only (bit 1)
    cfgMgr.setParam("aot", "60");   // 60s open timeout
    cfgMgr.setParam("ans", "1320"); // 22:00
    cfgMgr.setParam("ane", "360");  // 06:00

    AlertEngine alerts(cfgMgr.data());
    std::vector<std::string> fired;
    alerts.setCallback(
        [](const char* type, const char* data, const char* /*json*/, void* ctx) {
            auto* vec = static_cast<std::vector<std::string>*>(ctx);
            vec->push_back(std::string(type) + ":" + data);
        },
        &fired);

    alerts.onInit(DoorStatus::Closed, 0);
    assert(fired.empty());

    // Transition to Open fires "state:open"
    alerts.onStatusChange(DoorStatus::Open, 1000);
    assert(fired.size() == 1 && fired[0] == "state:open");

    // Daytime (14:00 = 840 min): no night alert; after 60s fires timeout alert
    alerts.tick(DoorStatus::Open, 30000, true, 840);
    assert(fired.size() == 1);
    alerts.tick(DoorStatus::Open, 61000, true, 840);
    assert(fired.size() == 2 && fired[1] == "timeout:60s");

    // Nighttime (23:00 = 1380 min): fires night alert once
    alerts.tick(DoorStatus::Open, 62000, true, 1380);
    assert(fired.size() == 3 && fired[2] == "night:1320-360");
    alerts.tick(DoorStatus::Open, 63000, true, 1380);
    assert(fired.size() == 3); // Must not repeat within the same night

    // Daytime next morning (10:00 = 600 min) resets night latch so Night 2 fires again while still open
    alerts.tick(DoorStatus::Open, 64000, true, 600);
    assert(fired.size() == 3);
    alerts.tick(DoorStatus::Open, 65000, true, 1380);
    assert(fired.size() == 4 && fired[3] == "night:1320-360");

    // Closing resets timeout & night alert latches
    alerts.onStatusChange(DoorStatus::Closed, 70000);
    assert(alerts.historyCount() == 4);
    assert(std::strcmp(alerts.historyItem(0).type, "night") == 0);

    // Changing aot while door is already open reschedules timer dynamically
    fired.clear();
    alerts.onStatusChange(DoorStatus::Open, 80000);
    assert(fired.size() == 1); // state:open
    cfgMgr.setParam("aot", "15");
    alerts.tick(DoorStatus::Open, 90000, true, 840);
    assert(fired.size() == 1); // 10s elapsed < 15s
    alerts.tick(DoorStatus::Open, 95000, true, 840);
    assert(fired.size() == 2 && fired[1] == "timeout:15s");

    // Worth Fixing #11: lowering aot while open so elapsedMs >= targetMs fires immediately
    alerts.onStatusChange(DoorStatus::Closed, 100000);
    fired.clear();
    cfgMgr.setParam("aot", "60");
    alerts.onStatusChange(DoorStatus::Open, 101000);
    assert(fired.size() == 1); // state:open
    cfgMgr.setParam("aot", "10");
    alerts.tick(DoorStatus::Open, 121000, true, 840); // 20s elapsed >= 10s
    assert(fired.size() == 2 && fired[1] == "timeout:20s");

    // aot == 0 disables timeout; onInit while Open starts timeout
    alerts.onStatusChange(DoorStatus::Closed, 130000);
    fired.clear();
    cfgMgr.setParam("aot", "0");
    alerts.onStatusChange(DoorStatus::Open, 131000);
    alerts.tick(DoorStatus::Open, 200000, true, 840);
    assert(fired.size() == 1); // Only state:open, no timeout

    AlertEngine initOpenAlerts(cfgMgr.data());
    std::vector<std::string> initFired;
    initOpenAlerts.setCallback(
        [](const char* type, const char* data, const char*, void* ctx) {
            static_cast<std::vector<std::string>*>(ctx)->push_back(std::string(type) + ":" + data);
        },
        &initFired);
    cfgMgr.setParam("aev", "32"); // kAlertInit
    cfgMgr.setParam("aot", "10");
    initOpenAlerts.onInit(DoorStatus::Open, 1000);
    assert(initFired.size() == 1 && initFired[0] == "state:initialized");
    initOpenAlerts.tick(DoorStatus::Open, 11000, false, 0);
    assert(initFired.size() == 2 && initFired[1] == "timeout:10s");

    // Opt #6: 49.7-day rollover keeps AlertRecord.uptimeSec monotonic (> 4294967s)
    cfgMgr.setParam("aev", "256"); // kAlertConfig
    AlertEngine rollAlerts(cfgMgr.data());
    rollAlerts.onInit(DoorStatus::Closed, 1000);
    const uint32_t kStep20d = 20u * 86400u * 1000u;
    rollAlerts.tick(DoorStatus::Closed, 1000u + kStep20d, false, 0);
    rollAlerts.tick(DoorStatus::Closed, 1000u + kStep20d * 2u, false, 0);
    uint32_t after50d = 1000u + kStep20d * 2u + 10u * 86400u * 1000u;
    rollAlerts.onConfigUpdated(after50d);
    assert(rollAlerts.historyCount() == 1);
    assert(rollAlerts.historyItem(0).uptimeSec >= 50u * 86400u);

    // Probe 4 regression: backward millis() jitter across rollover boundary must not fire spurious timeout
    cfgMgr.setParam("aev", "0");
    cfgMgr.setParam("aot", "5");
    AlertEngine jitterAlerts(cfgMgr.data());
    std::vector<std::string> jitterFired;
    jitterAlerts.setCallback(
        [](const char* type, const char* data, const char*, void* ctx) {
            static_cast<std::vector<std::string>*>(ctx)->push_back(std::string(type) + ":" + data);
        },
        &jitterFired);
    jitterAlerts.onInit(DoorStatus::Open, 0xFFFFFFF0u);
    jitterAlerts.tick(DoorStatus::Open, 0xFFFFFFEBu, false, 0); // 5ms backward jitter -> must NOT fire
    assert(jitterFired.empty());
    jitterAlerts.tick(DoorStatus::Open, 0xFFFFFFF0u + 5000u, false, 0); // 5s after init -> fires timeout
    assert(jitterFired.size() == 1 && jitterFired[0] == "timeout:5s");
}

void testMqttAndHaDiscovery() {
    uint8_t ip[4];
    assert(MqttClient::parseIpv4("192.168.1.42", ip));
    assert(ip[0] == 192 && ip[1] == 168 && ip[2] == 1 && ip[3] == 42);
    assert(!MqttClient::parseIpv4("mqtt.home.lan", ip));
    assert(!MqttClient::parseIpv4("999.1.1.1", ip));

    uint8_t enc[4];
    assert(MqttClient::encodeRemainingLength(127, enc) == 1 && enc[0] == 127);
    assert(MqttClient::encodeRemainingLength(128, enc) == 2 && enc[0] == 0x80 && enc[1] == 0x01);
    assert(MqttClient::encodeRemainingLength(321, enc) == 2 && enc[0] == 0xC1 && enc[1] == 0x02);

    ConfigManager cfgMgr;
    cfgMgr.resetDefaults();
    cfgMgr.setParam("nme", "Garage");
    char topic[128];
    char payload[896];

    // With hadiaq=0 (default): core entities 0..18 publish full JSON; extended 19..26 emit empty removal payloads
    for (uint8_t i = 0; i < HaMqttBridge::kDiscoveryEntityCount; ++i) {
        bool ok = HaMqttBridge::buildDiscoveryPayload(
            i, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
            topic, sizeof(topic), payload, sizeof(payload), "AA:BB:CC:DD:EE:FF");
        assert(ok);
        assert(std::strncmp(topic, "homeassistant/", 14) == 0);
        if (i < HaMqttBridge::kCoreEntityCount) {
            assert(std::strstr(payload, "\"avty_t\":\"garadget/Garage/LWT\"") != nullptr);
        } else {
            assert(payload[0] == '\0');
        }
    }

    // Verify cover entity specifics & expanded device metadata (index 0)
    assert(HaMqttBridge::buildDiscoveryPayload(
        0, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload), "AA:BB:CC:DD:EE:FF"));
    assert(std::strcmp(topic, "homeassistant/cover/1a2b3c4d_door/config") == 0);
    assert(std::strstr(payload, "\"dev_cla\":\"garage\"") != nullptr);
    assert(std::strstr(payload, "\"cu\":\"http://192.168.1.77/\"") != nullptr);
    assert(std::strstr(payload, "\"sn\":\"1a2b3c4d\"") != nullptr);
    assert(std::strstr(payload, "\"hw\":\"Particle P1 (STM32F205)\"") != nullptr);
    assert(std::strstr(payload, "\"cns\":[[\"mac\",\"AA:BB:CC:DD:EE:FF\"]]") != nullptr);
    char expectedSw[32];
    std::snprintf(expectedSw, sizeof(expectedSw), "\"sw\":\"%s\"", kFirmwareVersion);
    assert(std::strstr(payload, expectedSw) != nullptr);
    assert(std::strstr(payload, "\"stat_stopped\":\"stopped\"") != nullptr);

    // Verify HTTPS configuration URL & opt-in extended diagnostic telemetry (hadiag=1)
    assert(cfgMgr.setParam("hadiag", "1", ConfigScope::Operational) == -1); // Blocked over MQTT
    assert(cfgMgr.setParam("hadiag", "1", ConfigScope::Full) == 1);
    assert(cfgMgr.setParam("htps", "1", ConfigScope::Full) == 1);
    for (uint8_t i = 0; i < HaMqttBridge::kDiscoveryEntityCount; ++i) {
        bool ok = HaMqttBridge::buildDiscoveryPayload(
            i, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
            topic, sizeof(topic), payload, sizeof(payload), "AA:BB:CC:DD:EE:FF");
        assert(ok);
        assert(std::strstr(payload, "\"avty_t\":\"garadget/Garage/LWT\"") != nullptr);
        assert(std::strstr(payload, "\"o\":{\"name\":\"Garadget Local\"") != nullptr);
    }
    assert(HaMqttBridge::buildDiscoveryPayload(
        0, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload), "AA:BB:CC:DD:EE:FF"));
    assert(std::strstr(payload, "\"cu\":\"https://192.168.1.77/\"") != nullptr);

    // Verify numeric Time in State (#4) & duration device classes / step alignment (#10, #14, #16)
    assert(HaMqttBridge::buildDiscoveryPayload(
        4, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/sensor/1a2b3c4d_time/config") == 0);
    assert(std::strstr(payload, "\"dev_cla\":\"duration\"") != nullptr);
    assert(std::strstr(payload, "\"val_tpl\":\"{{ value_json.time_s }}\"") != nullptr);
    assert(std::strstr(payload, "\"unit_of_meas\":\"s\"") != nullptr);

    assert(HaMqttBridge::buildDiscoveryPayload(
        14, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/number/1a2b3c4d_relay_pause/config") == 0);
    assert(std::strstr(payload, "\"dev_cla\":\"duration\"") != nullptr);
    assert(std::strstr(payload, "\"step\":10") != nullptr);

    // Verify new config & extended diagnostics entities (e.g. Sensor Mode Select #15, Uptime #19, NTP #21)
    assert(HaMqttBridge::buildDiscoveryPayload(
        15, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/select/1a2b3c4d_sensor_mode/config") == 0);
    assert(std::strstr(payload, "\"cmd_t\":\"garadget/Garage/set-config\"") != nullptr);
    assert(std::strstr(payload, "\"Switch (NO)\"") != nullptr);

    assert(HaMqttBridge::buildDiscoveryPayload(
        19, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/sensor/1a2b3c4d_uptime/config") == 0);
    assert(std::strstr(payload, "\"stat_t\":\"garadget/Garage/diagnostics\"") != nullptr);
    assert(std::strstr(payload, "\"dev_cla\":\"duration\"") != nullptr);

    assert(HaMqttBridge::buildDiscoveryPayload(
        21, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/binary_sensor/1a2b3c4d_ntp_sync/config") == 0);

    // Verify diagnostics JSON builder
    SystemDiagnostics diag{};
    diag.uptimeSec      = 14400;
    diag.cpuTenthsPct   = 5;
    diag.heapFreeBytes  = 34040;
    diag.heapMinBytes   = 31424;
    diag.flashTenthsPct = 62;
    diag.rawAdc         = 2913;
    diag.ntpSynced      = true;
    std::snprintf(diag.resetReason, sizeof(diag.resetReason), "SW_RESET");
    char diagJson[256];
    assert(HaMqttBridge::buildDiagnosticsPayload(diag, diagJson, sizeof(diagJson)));
    assert(std::strstr(diagJson, "\"uptime\":14400") != nullptr);
    assert(std::strstr(diagJson, "\"reset\":\"SW_RESET\"") != nullptr);
    assert(std::strstr(diagJson, "\"ntp\":true") != nullptr);
    assert(std::strstr(diagJson, "\"cpu\":0.5") != nullptr);
    assert(std::strstr(diagJson, "\"heap_free\":33.2") != nullptr);
    assert(std::strstr(diagJson, "\"heap_min\":30.7") != nullptr);
    assert(std::strstr(diagJson, "\"flash_pct\":6.2") != nullptr);
    assert(std::strstr(diagJson, "\"raw_adc\":2913") != nullptr);

    // Verify Stealth Mode Switch (index 8) & LED Brightness Number (index 9)
    assert(HaMqttBridge::buildDiscoveryPayload(
        8, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/switch/1a2b3c4d_stealth/config") == 0);
    assert(std::strstr(payload, "\"cmd_t\":\"garadget/Garage/set-stealth\"") != nullptr);
    assert(std::strstr(payload, "\"pl_on\":\"ON\"") != nullptr);

    assert(HaMqttBridge::buildDiscoveryPayload(
        9, cfgMgr.data(), "1a2b3c4d", "Garage", "192.168.1.77",
        topic, sizeof(topic), payload, sizeof(payload)));
    assert(std::strcmp(topic, "homeassistant/number/1a2b3c4d_led_brightness/config") == 0);
    assert(std::strstr(payload, "\"cmd_t\":\"garadget/Garage/set-led-brightness\"") != nullptr);

    // Opt #3 & #9: Pure MQTT RX framing & PUBLISH payload truncation/drop tests
    auto buildPublishPkt = [](const char* top, const char* msg, size_t msgLen, uint8_t qos, uint16_t pktId) {
        std::vector<uint8_t> body;
        uint16_t tlen = static_cast<uint16_t>(std::strlen(top));
        body.push_back(static_cast<uint8_t>(tlen >> 8));
        body.push_back(static_cast<uint8_t>(tlen & 0xFF));
        body.insert(body.end(), top, top + tlen);
        if (qos > 0) {
            body.push_back(static_cast<uint8_t>(pktId >> 8));
            body.push_back(static_cast<uint8_t>(pktId & 0xFF));
        }
        body.insert(body.end(), msg, msg + msgLen);

        uint8_t rem[4];
        size_t remCount = MqttClient::encodeRemainingLength(static_cast<uint32_t>(body.size()), rem);
        std::vector<uint8_t> pkt;
        pkt.push_back(static_cast<uint8_t>(0x30u | ((qos & 0x03u) << 1)));
        pkt.insert(pkt.end(), rem, rem + remCount);
        pkt.insert(pkt.end(), body.begin(), body.end());
        return pkt;
    };

    MqttClient rx;
    // 1. Multi-byte remaining length (200-byte payload, QoS 0)
    std::string msg200(200, 'X');
    auto pkt200 = buildPublishPkt("garadget/Garage/command", msg200.data(), msg200.size(), 0, 0);
    MqttClient::RxFeedResult res = MqttClient::RxFeedResult::NeedMore;
    for (uint8_t b : pkt200) {
        res = rx.feedRxByte(b, 1000);
    }
    assert(res == MqttClient::RxFeedResult::PacketReady);
    char parsedTopic[128], parsedPayload[512];
    size_t parsedLen = 0;
    uint8_t parsedQos = 0;
    uint16_t parsedId = 0;
    bool truncated = false;
    assert(MqttClient::parsePublishPayload(rx.rxHeader(), rx.rxBody(), rx.rxBodyLen(),
                                           parsedTopic, sizeof(parsedTopic),
                                           parsedPayload, sizeof(parsedPayload),
                                           parsedLen, parsedQos, parsedId, truncated));
    assert(!truncated && parsedLen == 200 && parsedQos == 0);
    assert(std::strcmp(parsedTopic, "garadget/Garage/command") == 0);
    rx.resetRx();

    // 2. 512-byte QoS 1 payload: PacketReady, parsePublishPayload sets truncated=true while returning qos=1 & packetId
    std::string msg512(512, 'Y');
    auto pkt512 = buildPublishPkt("garadget/Garage/set-config", msg512.data(), msg512.size(), 1, 0x1234);
    res = MqttClient::RxFeedResult::NeedMore;
    for (uint8_t b : pkt512) {
        res = rx.feedRxByte(b, 2000);
    }
    assert(res == MqttClient::RxFeedResult::PacketReady);
    assert(MqttClient::parsePublishPayload(rx.rxHeader(), rx.rxBody(), rx.rxBodyLen(),
                                           parsedTopic, sizeof(parsedTopic),
                                           parsedPayload, sizeof(parsedPayload),
                                           parsedLen, parsedQos, parsedId, truncated));
    assert(truncated);
    assert(parsedQos == 1 && parsedId == 0x1234);
    rx.resetRx();

    // 3. 511-byte payload is accepted (not truncated)
    std::string msg511(511, 'Z');
    auto pkt511 = buildPublishPkt("garadget/Garage/set-config", msg511.data(), msg511.size(), 1, 0x1235);
    for (uint8_t b : pkt511) {
        res = rx.feedRxByte(b, 2500);
    }
    assert(res == MqttClient::RxFeedResult::PacketReady);
    assert(MqttClient::parsePublishPayload(rx.rxHeader(), rx.rxBody(), rx.rxBodyLen(),
                                           parsedTopic, sizeof(parsedTopic),
                                           parsedPayload, sizeof(parsedPayload),
                                           parsedLen, parsedQos, parsedId, truncated));
    assert(!truncated && parsedLen == 511 && parsedId == 0x1235);
    rx.resetRx();

    // 4. >= 1280-byte QoS 1 packet returns OversizedDropped with exact PUBACK id
    std::string msg1300(1300, 'W');
    auto pkt1300 = buildPublishPkt("garadget/Garage/command", msg1300.data(), msg1300.size(), 1, 0xABCD);
    uint16_t ovfId = 0;
    bool sendAck = false;
    for (uint8_t b : pkt1300) {
        res = rx.feedRxByte(b, 3000, &ovfId, &sendAck);
    }
    assert(res == MqttClient::RxFeedResult::OversizedDropped);
    assert(sendAck && ovfId == 0xABCD);
    rx.resetRx();

    // 5. >4-byte malformed remaining length triggers Malformed
    assert(rx.feedRxByte(0x30, 4000) == MqttClient::RxFeedResult::NeedMore);
    assert(rx.feedRxByte(0x80, 4000) == MqttClient::RxFeedResult::NeedMore);
    assert(rx.feedRxByte(0x80, 4000) == MqttClient::RxFeedResult::NeedMore);
    assert(rx.feedRxByte(0x80, 4000) == MqttClient::RxFeedResult::NeedMore);
    assert(rx.feedRxByte(0x80, 4000) == MqttClient::RxFeedResult::Malformed);
    rx.resetRx();
}

void testOtaValidator() {
    // Construct a synthetic valid Particle P1 user-part binary (1024 bytes)
    std::vector<uint8_t> bin(1024, 0xAA);
    auto wr32le = [&](size_t off, uint32_t v) {
        bin[off + 0] = static_cast<uint8_t>(v & 0xFF);
        bin[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        bin[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        bin[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    wr32le(0, 0x080A0000u);            // start_addr
    wr32le(4, 0x080A0000u + 1020u);    // end_addr
    bin[12] = 8; bin[13] = 0;          // platform_id = 8 (P1)
    bin[14] = 5;                       // module_func = 5 (user-part)

    // Append big-endian IEEE 802.3 CRC32 over bytes [0..1020)
    uint32_t crc = ConfigManager::computeCrc32(bin.data(), bin.size() - 4);
    bin[1020] = static_cast<uint8_t>((crc >> 24) & 0xFF);
    bin[1021] = static_cast<uint8_t>((crc >> 16) & 0xFF);
    bin[1022] = static_cast<uint8_t>((crc >> 8) & 0xFF);
    bin[1023] = static_cast<uint8_t>(crc & 0xFF);

    assert(OtaValidator::validateHeader(bin.data(), bin.size()) == nullptr);

    // Stream in uneven chunks (e.g. 200 bytes each)
    OtaValidator v;
    v.reset(bin.size());
    for (size_t off = 0; off < bin.size(); off += 200) {
        size_t n = (bin.size() - off < 200) ? (bin.size() - off) : 200;
        v.feed(bin.data() + off, n);
    }
    assert(v.verifyCrc());

    // Wrong platform (6 = Photon) must be rejected
    auto badPlat = bin;
    badPlat[12] = 6;
    assert(std::strcmp(OtaValidator::validateHeader(badPlat.data(), badPlat.size()), "wrong_platform") == 0);

    // Wrong start address must be rejected
    auto badStart = bin;
    badStart[2] = 0x06;
    assert(std::strcmp(OtaValidator::validateHeader(badStart.data(), badStart.size()), "invalid_start_addr") == 0);

    // Oversized binary (>128KB) must be rejected
    assert(std::strcmp(OtaValidator::validateHeader(bin.data(), 131073), "invalid_size") == 0);

    // Non-4-byte-aligned binary size must be rejected
    assert(std::strcmp(OtaValidator::validateHeader(bin.data(), 1025), "unaligned_size") == 0);

    // Length mismatch (truncated or padded relative to endAddr - startAddr + 4) must be rejected
    assert(std::strcmp(OtaValidator::validateHeader(bin.data(), bin.size() - 4), "length_mismatch") == 0);
    assert(std::strcmp(OtaValidator::validateHeader(bin.data(), bin.size() + 4), "length_mismatch") == 0);

    // Single-bit flip in payload must fail CRC32
    auto corrupted = bin;
    corrupted[500] ^= 0x01;
    v.reset(corrupted.size());
    v.feed(corrupted.data(), corrupted.size());
    assert(!v.verifyCrc());
}

void testHttpSecurityAndAcl() {
    // 1. Header scanner must NOT scan past \r\n\r\n into body
    const char* reqWithBodySmuggle =
        "POST /api/command HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Content-Type: application/json\r\n"
        "\r\n"
        "X-Auth-Token: secret\r\n";
    size_t hdrEnd = static_cast<size_t>((std::strstr(reqWithBodySmuggle, "\r\n\r\n") - reqWithBodySmuggle) + 4);
    assert(findHttpHeaderValue(reqWithBodySmuggle, hdrEnd, "x-auth-token") == nullptr);
    assert(!verifyAuthToken(reqWithBodySmuggle, hdrEnd, "secret"));

    // 2. Constant-time auth token check (rejects prefix/suffix/wrong length, including 256B mismatch)
    const char* authedReq =
        "POST /api/command HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Origin: http://192.168.1.50\r\n"
        "Content-Type: application/json\r\n"
        "X-Auth-Token: MyPass123\r\n\r\n";
    size_t aLen = std::strlen(authedReq);
    assert(verifyAuthToken(authedReq, aLen, "MyPass123"));
    assert(!verifyAuthToken(authedReq, aLen, "MyPass12"));
    assert(!verifyAuthToken(authedReq, aLen, "MyPass1234"));
    assert(!verifyAuthToken(authedReq, aLen, "")); // Must fail closed on empty adminPass
    std::string longA(257, 'A');
    assert(!constantTimeEquals(longA.data(), longA.size(), "A", 1));
    assert(!constantTimeEquals("A", 1, longA.data(), longA.size()));
    assert(!constantTimeEquals(nullptr, 1, "A", 1));
    assert(constantTimeEquals("", 0, "", 0));

    // 3. CSRF protection: same-origin JSON passes; cross-origin or text/plain fails
    assert(verifyCsrfProtection(authedReq, aLen, "POST", "/api/command"));

    const char* crossOriginReq =
        "POST /api/command HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Origin: http://evil.example\r\n"
        "Content-Type: application/json\r\n\r\n";
    assert(!verifyCsrfProtection(crossOriginReq, std::strlen(crossOriginReq), "POST", "/api/command"));

    const char* simpleTextPlainCsrf =
        "POST /api/command HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Content-Type: text/plain\r\n\r\n";
    assert(!verifyCsrfProtection(simpleTextPlainCsrf, std::strlen(simpleTextPlainCsrf), "POST", "/api/command"));

    const char* validOtaReq =
        "POST /api/ota HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Content-Type: application/octet-stream\r\n\r\n";
    assert(verifyCsrfProtection(validOtaReq, std::strlen(validOtaReq), "POST", "/api/ota"));

    // 4. Mandatory 8-char apass + Operational (MQTT) scope blocks network/broker/NTP/apass/nme/defaults
    ConfigManager cfg;
    cfg.resetDefaults();
    assert(!cfg.hasAdminPassword());
    assert(cfg.setParam("apass", "", ConfigScope::Full) == -1);        // Empty rejected
    assert(cfg.setParam("apass", "1234567", ConfigScope::Full) == -1); // < 8 chars rejected
    assert(cfg.setParam("apass", "Admin123", ConfigScope::Full) == 1); // 8 chars accepted
    assert(cfg.hasAdminPassword());

    // Operational scope (MQTT) allows sensor/alert/LED tuning, blocks privileged network/broker/NTP/apass/nme keys
    assert(cfg.setParam("srt", "25", ConfigScope::Operational) == 1);
    assert(cfg.setParam("leds", "1", ConfigScope::Operational) == 1);
    assert(cfg.setParam("nme", "Hijacked", ConfigScope::Operational) == -1);
    assert(cfg.setParam("mqhost", "evil.lan", ConfigScope::Operational) == -1);
    assert(cfg.setParam("ipm", "1", ConfigScope::Operational) == -1);
    assert(cfg.setParam("ntp", "evil.ntp", ConfigScope::Operational) == -1);
    assert(cfg.setParam("apass", "OtherPass1", ConfigScope::Operational) == -1);
    assert(cfg.applyPipeConfig("defaults", ConfigScope::Operational) == -1);
    cfg.setParam("srt", "15", ConfigScope::Full);
    cfg.setParam("leds", "0", ConfigScope::Full);

    // Atomic JSON rollback: forbidden key or invalid field rejects whole payload with zero partial writes
    const char* mqttAttempt = "{\"apass\":\"NewPass12\",\"srt\":22}";
    assert(cfg.applyJsonConfig(mqttAttempt, std::strlen(mqttAttempt), ConfigScope::Operational) == -1);
    assert(std::strcmp(cfg.data().adminPass, "Admin123") == 0); // Unchanged!
    assert(cfg.data().sensorThreshold == 15);                   // Rolled back!

    const char* partialBadJson = "{\"nme\":\"Changed\",\"srt\":99}";
    assert(cfg.applyJsonConfig(partialBadJson, std::strlen(partialBadJson), ConfigScope::Full) == -1);
    assert(std::strcmp(cfg.data().deviceName, "Garage") == 0);  // Rolled back!

    // Read-only keys from GET /api/config are cleanly ignored on re-import
    const char* withReadOnly = "{\"ssid\":\"Net\",\"ip\":\"1.2.3.4\",\"mac\":\"AA:BB\",\"mqpwSet\":false,\"apassSet\":true,\"srt\":22}";
    assert(cfg.applyJsonConfig(withReadOnly, std::strlen(withReadOnly), ConfigScope::Operational) == 1);
    assert(cfg.data().sensorThreshold == 22);

    // Pipe config must validate & roll back atomically (prevents ipm=1 without sip/sgw corrupting EEPROM)
    assert(cfg.applyPipeConfig("defaults", ConfigScope::Operational) == -1);
    assert(cfg.applyPipeConfig("nme=Temp|ipm=1", ConfigScope::Full) == -1);
    assert(cfg.data().ipMode == 0);
    assert(std::strcmp(cfg.data().deviceName, "Garage") == 0);

    // Full worst-case toJson() fits comfortably in 1152-byte buffer without truncation
    {
        ConfigManager maxCfg;
        maxCfg.resetDefaults();
        maxCfg.setParam("nme", "Very Long Double Garage Door 01");
        maxCfg.setParam("tzo", "10043+10.00,10102+11.00");
        maxCfg.setParam("ntp", "ntp-primary.internal.home.example.local.domain.test");
        maxCfg.setParam("mqhost", "mqtt-broker-01.internal.home.example.local.domain.test");
        maxCfg.setParam("mqus", "garadget_homeassistant_user");
        maxCfg.setParam("hapfx", "homeassistant_custom_prefix");
        maxCfg.applyJsonConfig("{\"ipm\":1,\"sip\":\"192.168.100.200\",\"smask\":\"255.255.255.0\",\"sgw\":\"192.168.100.254\",\"sdns\":\"192.168.100.253\"}", 107);
        char bigJson[1152];
        assert(maxCfg.toJson(bigJson, sizeof(bigJson), "1234567890abcdef12345678", "3.3.1",
                             "MySuperLongHomeWifiNetworkName32", "192.168.100.200", "AA:BB:CC:DD:EE:FF"));
        size_t jlen = std::strlen(bigJson);
        assert(jlen < sizeof(bigJson) - 1);
        assert(bigJson[jlen - 1] == '}');
        // Tiny buffer returns false (truncated)
        char tinyJson[32];
        assert(!maxCfg.toJson(tinyJson, sizeof(tinyJson), "id", "3.3.1", "ssid", "1.2.3.4", "AA"));
    }

    // 6. Static IP & DNS validation + atomic rollback on incomplete static IP config
    const char* badStatic = "{\"ipm\":1}"; // Missing sip/sgw -> must reject & roll back!
    assert(cfg.applyJsonConfig(badStatic, std::strlen(badStatic)) == -1);
    assert(cfg.data().ipMode == 0);

    const char* goodStatic = "{\"ipm\":1,\"sip\":\"192.168.50.20\",\"smask\":\"255.255.255.0\",\"sgw\":\"192.168.50.1\",\"sdns\":\"1.1.1.1\"}";
    assert(cfg.applyJsonConfig(goodStatic, std::strlen(goodStatic)) > 0);
    assert(cfg.data().ipMode == 1);
    assert(cfg.data().staticIp[0] == 192 && cfg.data().staticIp[3] == 20);
    assert(cfg.data().staticDns[0] == 1 && cfg.data().staticDns[3] == 1);

    // 7. Seamless schema v2 -> v4 EEPROM migration using real DeviceConfigV2 layout (CRC at offset 376)
    struct DeviceConfigV2 {
        uint32_t magic;
        uint16_t schemaVersion;
        uint16_t reserved;
        char deviceName[kDeviceNameCap];
        uint16_t readTimeMs;
        uint32_t motionTimeMs;
        uint16_t relayTimeMs;
        uint16_t relayPauseMs;
        uint8_t  sensorReads;
        uint8_t  sensorThreshold;
        uint8_t  sensorMode;
        uint16_t alertEvents;
        uint16_t alertOpenTimeout;
        uint16_t alertNightStart;
        uint16_t alertNightEnd;
        char timeZone[kTimeZoneCap];
        char ntpServer[kNtpServerCap];
        uint8_t  mqttEnabled;
        uint8_t  haDiscovery;
        uint16_t mqttPort;
        uint16_t mqttKeepAliveSec;
        char mqttHost[kMqttHostCap];
        char mqttUser[kMqttUserCap];
        char mqttPass[kMqttPassCap];
        char haPrefix[kHaPrefixCap];
        char adminPass[kAdminPassCap];
        uint32_t crc32;
    };
    static_assert(offsetof(DeviceConfigV2, crc32) == 376, "DeviceConfigV2 crc32 must be at offset 376");

    MemStorage migStorage;
    std::memset(migStorage.buf, 0xFF, sizeof(migStorage.buf)); // Simulate erased EEPROM tail
    DeviceConfigV2 v2{};
    v2.magic = DeviceConfig::kMagic;
    v2.schemaVersion = 2;
    std::strncpy(v2.deviceName, "Workshop", sizeof(v2.deviceName) - 1);
    v2.readTimeMs = 1000;
    v2.motionTimeMs = 10000;
    v2.relayTimeMs = 300;
    v2.relayPauseMs = 1000;
    v2.sensorReads = 3;
    v2.sensorThreshold = 33;
    v2.sensorMode = 0;
    std::strncpy(v2.timeZone, "-5", sizeof(v2.timeZone) - 1);
    std::strncpy(v2.ntpServer, "pool.ntp.org", sizeof(v2.ntpServer) - 1);
    v2.haDiscovery = 1;
    v2.mqttPort = 1883;
    v2.mqttKeepAliveSec = 15;
    std::strncpy(v2.haPrefix, "homeassistant", sizeof(v2.haPrefix) - 1);
    std::strncpy(v2.adminPass, "LegacyPass1", sizeof(v2.adminPass) - 1);
    v2.crc32 = ConfigManager::computeCrc32(&v2, offsetof(DeviceConfigV2, crc32));
    migStorage.write(&v2, sizeof(v2));

    ConfigManager migrated;
    assert(migrated.load(migStorage));
    assert(migrated.data().schemaVersion == 4);
    assert(std::strcmp(migrated.data().deviceName, "Workshop") == 0);
    assert(migrated.data().sensorThreshold == 33);
    assert(std::strcmp(migrated.data().adminPass, "LegacyPass1") == 0);
    assert(migrated.data().ipMode == 0);
    assert(migrated.data().staticMask[0] == 255 && migrated.data().staticMask[3] == 0);
    assert(migrated.data().ledStealth == 0);
    assert(migrated.data().ledBrightness == 100);

    // Corrupt v2 CRC must fail cleanly
    v2.crc32 ^= 1u;
    migStorage.write(&v2, sizeof(v2));
    ConfigManager badV2;
    assert(!badV2.load(migStorage));

    // 8. LED Stealth Mode & Brightness validation + v3 -> v4 migration
    assert(migrated.setParam("leds", "ON") == 1 && migrated.data().ledStealth == 1);
    assert(migrated.setParam("leds", "OFF") == 1 && migrated.data().ledStealth == 0);
    assert(migrated.setParam("leds", "maybe") == -1);
    assert(migrated.setParam("ledb", "25") == 1 && migrated.data().ledBrightness == 25);
    assert(migrated.setParam("ledb", "101") == -1);
    assert(migrated.setParam("ledb", "-5") == -1);

    // Simulate schema v3 EEPROM blob -> migrates seamlessly to v4 preserving Static IP
    MemStorage v3Storage;
    DeviceConfig v3 = cfg.data();
    v3.schemaVersion = 3;
    v3.ledStealth = 0;
    v3.ledBrightness = 0;
    v3.crc32 = ConfigManager::computeCrc32(&v3, offsetof(DeviceConfig, crc32));
    v3Storage.write(&v3, sizeof(v3));

    ConfigManager migV3;
    assert(migV3.load(v3Storage));
    assert(migV3.data().schemaVersion == 4);
    assert(migV3.data().ipMode == 1);
    assert(migV3.data().staticIp[3] == 20);
    assert(migV3.data().ledStealth == 0);
    assert(migV3.data().ledBrightness == 100);
}

void testHttpRequestParser() {
    auto feedAll = [](HttpRequestParser& p, const char* data, size_t len) -> size_t {
        p.reset();
        size_t consumed = 0;
        for (size_t i = 0; i < len; ++i) {
            consumed++;
            if (!p.feedByte(static_cast<uint8_t>(data[i]))) break;
        }
        return consumed;
    };

    HttpRequestParser p;

    // 1. GET with query string strips query cleanly
    const char* getReq = "GET /api/status?t=123 HTTP/1.1\r\nHost: 192.168.1.50\r\n\r\n";
    feedAll(p, getReq, std::strlen(getReq));
    assert(p.finish() == HttpRequestParser::Status::Ready);
    assert(std::strcmp(p.method(), "GET") == 0);
    assert(std::strcmp(p.path(), "/api/status") == 0);
    assert(p.bodyLen() == 0);

    // 2. POST JSON with exact Content-Length
    const char* postReq =
        "POST /api/command HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 18\r\n\r\n"
        "{\"command\":\"open\"}";
    feedAll(p, postReq, std::strlen(postReq));
    assert(p.finish() == HttpRequestParser::Status::Ready);
    assert(std::strcmp(p.method(), "POST") == 0);
    assert(std::strcmp(p.path(), "/api/command") == 0);
    assert(p.bodyLen() == 18);
    assert(std::strcmp(p.body(), "{\"command\":\"open\"}") == 0);

    // 3. POST /api/ota stops immediately at \r\n\r\n without consuming binary payload bytes
    const char* otaReq =
        "POST /api/ota HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Content-Type: application/octet-stream\r\n"
        "Content-Length: 100000\r\n\r\n"
        "BINARY_BYTES";
    size_t consumed = feedAll(p, otaReq, std::strlen(otaReq));
    assert(p.finish() == HttpRequestParser::Status::Ready);
    assert(p.isOtaStream());
    assert(p.contentLength() == 100000u);
    assert(consumed == p.headerLen());
    assert(p.bodyLen() == 0);

    // 4. Truncated JSON body triggers 408 BodyTimeout
    const char* partialPost =
        "POST /api/config HTTP/1.1\r\n"
        "Content-Length: 50\r\n\r\n"
        "{\"srt\":20";
    feedAll(p, partialPost, std::strlen(partialPost));
    assert(p.finish() == HttpRequestParser::Status::BodyTimeout);

    // 5. Non-OTA body > 1280B triggers 413 PayloadTooLarge
    const char* bigPost =
        "POST /api/config HTTP/1.1\r\n"
        "Content-Length: 2000\r\n\r\n";
    feedAll(p, bigPost, std::strlen(bigPost));
    assert(p.finish() == HttpRequestParser::Status::PayloadTooLarge);

    // 6. Oversized headers without \r\n\r\n trigger 431 HeadersTooLarge
    std::string hugeHdr = "GET /api/status HTTP/1.1\r\nX-Pad: ";
    hugeHdr.append(HttpRequestParser::kBufSize, 'A');
    feedAll(p, hugeHdr.data(), hugeHdr.size());
    assert(p.finish() == HttpRequestParser::Status::HeadersTooLarge);

    // 7. Invalid / negative Content-Length triggers 400 BadRequest
    const char* badCl = "POST /api/command HTTP/1.1\r\nContent-Length: -5\r\n\r\n";
    feedAll(p, badCl, std::strlen(badCl));
    assert(p.finish() == HttpRequestParser::Status::BadRequest);

    // 8. POST /api/tls/ca streams PEM body without hitting 1280B JSON limit & enforces PEM Content-Type
    const char* caReq =
        "POST /api/tls/ca HTTP/1.1\r\n"
        "Host: 192.168.1.50\r\n"
        "Origin: https://192.168.1.50\r\n"
        "Content-Type: application/x-pem-file\r\n"
        "Content-Length: 2400\r\n\r\n"
        "-----BEGIN CERTIFICATE-----";
    size_t caConsumed = feedAll(p, caReq, std::strlen(caReq));
    assert(p.finish() == HttpRequestParser::Status::Ready);
    assert(p.isOtaStream());
    assert(p.contentLength() == 2400u);
    assert(caConsumed == p.headerLen());
    assert(verifyCsrfProtection(p.rawHeaders(), p.headerLen(), "POST", "/api/tls/ca"));

    // 9. TLS & OTA config flags require Full scope and round-trip via JSON
    ConfigManager tlsCfg;
    tlsCfg.resetDefaults();
    assert(tlsCfg.setParam("mqts", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("mqinsec", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("htps", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("htpo", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("upchk", "0", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("upbeta", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("otaunsig", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("hadiag", "1", ConfigScope::Operational) == -1);
    assert(tlsCfg.setParam("mqts", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("mqinsec", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("htps", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("htpo", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("upchk", "0", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("upbeta", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("otaunsig", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("hadiag", "1", ConfigScope::Full) == 1);
    assert(tlsCfg.setParam("mqts", "2", ConfigScope::Full) == -1);
    assert(tlsCfg.data().tlsFlags == DeviceConfig::kTlsFlagMask);
    assert(tlsCfg.validate());
    // Disabling HTTPS (htps=0) must automatically clear HTTP->HTTPS redirect (htpo)
    assert(tlsCfg.setParam("htps", "0", ConfigScope::Full) == 1);
    assert((tlsCfg.data().tlsFlags & DeviceConfig::kTlsFlagHttpsEnable) == 0);
    assert((tlsCfg.data().tlsFlags & DeviceConfig::kTlsFlagHttpsOnly) == 0);
    // Re-enabling upchk clears the inverted UpdateCheckOff bit
    assert(tlsCfg.setParam("upchk", "1", ConfigScope::Full) == 1);
    assert((tlsCfg.data().tlsFlags & DeviceConfig::kTlsFlagUpdateCheckOff) == 0);
}

void testPhase5aOtaHeaderAndVectors() {
    static_assert(sizeof(garadget_ota_header_t) == 64, "OTA header v1 must be 64 bytes");
    static_assert(sizeof(garadget_ota_header_v2_t) == 128, "OTA header v2 must be 128 bytes");
    static_assert(sizeof(garadget_ota_ctrl_t) == 64, "OTA control block must be 64 bytes");
    static_assert(sizeof(garadget_ota_meta_t) == 64, "OTA metadata block must be 64 bytes");

    // 1. IEEE 802.3 CRC32 standard check value ("123456789" -> 0xCBF43926)
    assert(garadget_ota_crc32("123456789", 9) == 0xCBF43926u);

    // 2. Vector table validation for 0x08040000..0x080DFFFF (640 KB app slot)
    assert(garadget_ota_validate_vectors(0x20020000u, 0x08040185u));
    assert(!garadget_ota_validate_vectors(0x20020004u, 0x08040185u)); // SP past 128 KB SRAM
    assert(!garadget_ota_validate_vectors(0x2001FFFEu, 0x08040185u)); // unaligned SP
    assert(!garadget_ota_validate_vectors(0x20020000u, 0x08040184u)); // non-Thumb reset vector
    assert(!garadget_ota_validate_vectors(0x20020000u, 0x08020185u)); // points into Sector 5 boot
    assert(!garadget_ota_validate_vectors(0x20020000u, 0x080E0001u)); // points into Sector 11 scratch

    // 3. Valid OTA header passes; any mutation or bad size/load_addr fails
    garadget_ota_header_t hdr{};
    hdr.magic       = GARADGET_OTA_HDR_MAGIC;
    hdr.header_ver  = GARADGET_OTA_HDR_VERSION;
    hdr.header_size = sizeof(garadget_ota_header_t);
    hdr.image_size  = 548000u;
    hdr.load_addr   = GARADGET_APP_BASE;
    std::memset(hdr.sha256, 0x5A, sizeof(hdr.sha256));
    std::memcpy(hdr.fw_version, "3.4.0", 5);
    hdr.header_crc32 = garadget_ota_crc32(&hdr, sizeof(hdr) - sizeof(uint32_t));
    assert(garadget_ota_validate_header(&hdr));

    // Corrupt 1 bit in SHA-256 -> CRC32 mismatch
    garadget_ota_header_t bad = hdr;
    bad.sha256[0] ^= 0x01u;
    assert(!garadget_ota_validate_header(&bad));

    // Wrong load_addr (e.g. old 0x08020000) -> rejected even with valid CRC
    bad = hdr;
    bad.load_addr = GARADGET_BOOT_BASE;
    bad.header_crc32 = garadget_ota_crc32(&bad, sizeof(bad) - sizeof(uint32_t));
    assert(!garadget_ota_validate_header(&bad));

    // Oversized image (> 640 KB) -> rejected even with valid CRC
    bad = hdr;
    bad.image_size = GARADGET_APP_MAX_SIZE + 4u;
    bad.header_crc32 = garadget_ota_crc32(&bad, sizeof(bad) - sizeof(uint32_t));
    assert(!garadget_ota_validate_header(&bad));
}

void testStrictInputAndMqttRetain() {
    // 1. MQTT RETAIN bit extraction & HaMqttBridge retained message policy
    const uint8_t pubBody[] = {
        0x00, 0x17, // topic len = 23 ("garadget/Garage/command")
        'g','a','r','a','d','g','e','t','/','G','a','r','a','g','e','/','c','o','m','m','a','n','d',
        'o','p','e','n'
    };
    char topic[64]{};
    char payload[64]{};
    size_t plen = 0;
    uint8_t qos = 0;
    uint16_t pid = 0;
    bool trunc = false;
    bool retained = false;

    assert(MqttClient::parsePublishPayload(0x31u, pubBody, sizeof(pubBody),
                                           topic, sizeof(topic), payload, sizeof(payload),
                                           plen, qos, pid, trunc, &retained));
    assert(retained == true);
    assert(std::strcmp(topic, "garadget/Garage/command") == 0);
    assert(std::strcmp(payload, "open") == 0);
    assert(HaMqttBridge::shouldDropRetained(topic, "homeassistant", true, true));
    assert(!HaMqttBridge::shouldDropRetained(topic, "homeassistant", true, false));
    assert(HaMqttBridge::shouldDropRetained("garadget/Garage/set-config", "homeassistant", true, true));
    assert(HaMqttBridge::shouldDropRetained("garadget/Garage/set-threshold", "homeassistant", true, true));
    // Home Assistant birth topic MUST still be honored when retained
    assert(!HaMqttBridge::shouldDropRetained("homeassistant/status", "homeassistant", true, true));
    assert(HaMqttBridge::shouldDropRetained("homeassistant/status", "homeassistant", false, true));

    assert(MqttClient::parsePublishPayload(0x30u, pubBody, sizeof(pubBody),
                                           topic, sizeof(topic), payload, sizeof(payload),
                                           plen, qos, pid, trunc, &retained));
    assert(retained == false);

    // 2. JSON \uXXXX decoding & strict overflow rejection
    struct Capture { char val[128] = {}; } cap;
    auto capCb = [](const char*, const char* v, bool, void* u) -> bool {
        auto* c = static_cast<Capture*>(u);
        std::snprintf(c->val, sizeof(c->val), "%s", v);
        return true;
    };
    const char* asciiUni = "{\"apass\":\"p\\u0040ssword1\"}";
    assert(parseFlatJsonObject(asciiUni, std::strlen(asciiUni), capCb, &cap));
    assert(std::strcmp(cap.val, "p@ssword1") == 0);

    // Non-ASCII \uXXXX and malformed \uXXXX must fail instead of dropping characters
    const char* nonAsciiUni = "{\"apass\":\"pass\\u00e9word\"}";
    assert(!parseFlatJsonObject(nonAsciiUni, std::strlen(nonAsciiUni), capCb, &cap));
    const char* badHexUni = "{\"apass\":\"pass\\u00ZZword\"}";
    assert(!parseFlatJsonObject(badHexUni, std::strlen(badHexUni), capCb, &cap));

    // >127-char string value must fail instead of silently truncating
    char overJson[200];
    std::strcpy(overJson, "{\"nme\":\"");
    std::memset(overJson + 8, 'A', 130);
    std::strcpy(overJson + 138, "\"}");
    assert(!parseFlatJsonObject(overJson, std::strlen(overJson), capCb, &cap));

    // 3. ConfigManager::setParam rejects oversized and non-ASCII passwords/strings
    ConfigManager cfg;
    cfg.resetDefaults();
    assert(cfg.setParam("apass", "ValidPass123!", ConfigScope::Full) == 1);
    assert(std::strcmp(cfg.data().adminPass, "ValidPass123!") == 0);
    // 40-char apass must be rejected (not silently truncated to 31)
    assert(cfg.setParam("apass", "1234567890123456789012345678901234567890", ConfigScope::Full) == -1);
    assert(std::strcmp(cfg.data().adminPass, "ValidPass123!") == 0);
    // Non-ASCII apass must be rejected (not silently stripped)
    assert(cfg.setParam("apass", "Pass\xC3\xA9word1", ConfigScope::Full) == -1);
    assert(std::strcmp(cfg.data().adminPass, "ValidPass123!") == 0);
    // Oversized deviceName (>31) and non-ASCII mqttPass rejected
    assert(cfg.setParam("nme", "ThisDeviceNameIsWayLongerThanThirtyOneChars", ConfigScope::Full) == -1);
    assert(cfg.setParam("mqpw", "bad\x7Fpass", ConfigScope::Full) == -1);

    // 4. Unique hardware-derived MQTT client ID (<= 23 chars MQTT 3.1.1 compliant)
    char cid1[48]{}, cid2[48]{};
    HaMqttBridge::buildClientId("0123456789abcdef11223344", "Garage", cid1, sizeof(cid1));
    HaMqttBridge::buildClientId("0123456789abcdef55667788", "Garage", cid2, sizeof(cid2));
    assert(std::strcmp(cid1, "garadget-cdef11223344") == 0);
    assert(std::strcmp(cid1, cid2) != 0);
    assert(std::strlen(cid1) <= 23);
    HaMqttBridge::buildClientId("", "Double_Garage", cid1, sizeof(cid1));
    assert(std::strcmp(cid1, "garadget-Double_Garag") == 0);
    assert(std::strlen(cid1) <= 23);
}

} // namespace

int main() {
    std::printf("Running Garadget Local Firmware unit tests...\n");
    RUN_TEST(testTimerRollover);
    RUN_TEST(testJsonWriterAndParser);
    RUN_TEST(testTimezoneNorthAndSouth);
    RUN_TEST(testConfigPersistenceAndValidation);
    RUN_TEST(testLaserMathSafety);
    RUN_TEST(testDoorControllerStateMachine);
    RUN_TEST(testAlertEngine);
    RUN_TEST(testMqttAndHaDiscovery);
    RUN_TEST(testOtaValidator);
    RUN_TEST(testHttpSecurityAndAcl);
    RUN_TEST(testHttpRequestParser);
    RUN_TEST(testPhase5aOtaHeaderAndVectors);
    RUN_TEST(testStrictInputAndMqttRetain);
    std::printf("All %d test suites passed!\n", gTestsRun);
    return 0;
}
