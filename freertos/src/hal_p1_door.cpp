#include "hal_p1_door.h"
#include "p1_board.h"

#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"

namespace garadget_rtos {

namespace {

StaticTimer_t g_relay_safety_timer_buf;
TimerHandle_t g_relay_safety_timer = nullptr;

// Independent high-priority FreeRTOS Timer Service task callback:
// guarantees PB4 (opener relay) de-energizes even if DoorTask stalls.
void on_relay_safety_timeout(TimerHandle_t xTimer) {
    (void)xTimer;
    p1_relay_force_off();
}

}  // namespace

void FreeRtosDoorHardware::init(garadget::SensorMode initialMode) {
    p1_relay_force_off();
    p1_laser_force_off();

    if (g_relay_safety_timer == nullptr) {
        g_relay_safety_timer = xTimerCreateStatic(
            "relay_safe",
            pdMS_TO_TICKS(maxRelayPulseMs_),
            pdFALSE, /* one-shot */
            nullptr,
            on_relay_safety_timeout,
            &g_relay_safety_timer_buf);
    }

    initialized_ = true;
    configureSensorMode(initialMode);
}

void FreeRtosDoorHardware::configureSensorMode(garadget::SensorMode mode) {
    activeMode_ = mode;
    if (!initialized_) {
        return;
    }

    p1_laser_force_off();
    p1_switch_configure(mode != garadget::SensorMode::Laser);
}

void FreeRtosDoorHardware::setMaxRelayPulseMs(uint32_t ms) {
    if (ms < garadget::kMinRelayOnMs + 50u) ms = garadget::kMinRelayOnMs + 50u;
    if (ms > garadget::kMaxRelayOnMs + 50u) ms = garadget::kMaxRelayOnMs + 50u;
    maxRelayPulseMs_ = ms;
}

void FreeRtosDoorHardware::setRelay(bool active) {
    if (active) {
        if (g_relay_safety_timer != nullptr &&
            xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            xTimerChangePeriod(g_relay_safety_timer, pdMS_TO_TICKS(maxRelayPulseMs_), portMAX_DELAY);
        }
        p1_set_relay(true);
    } else {
        p1_relay_force_off();
        if (g_relay_safety_timer != nullptr &&
            xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            xTimerStop(g_relay_safety_timer, portMAX_DELAY);
        }
    }
}

garadget::SensorReading FreeRtosDoorHardware::readSensor(garadget::SensorMode mode, uint8_t samples) {
    if (mode != activeMode_) {
        configureSensorMode(mode);
    }

    garadget::SensorReading reading{};
    if (mode == garadget::SensorMode::SwitchNO) {
        reading.reflectionPct = p1_switch_read_low() ? 100 : 0;
        reading.rawBase = p1_adc_read_photo();
        reading.brightnessPct = garadget::DoorController::computeAmbientBrightness(reading.rawBase);
        return reading;
    }

    if (mode == garadget::SensorMode::SwitchNC) {
        reading.reflectionPct = p1_switch_read_low() ? 0 : 100;
        reading.rawBase = p1_adc_read_photo();
        reading.brightnessPct = garadget::DoorController::computeAmbientBrightness(reading.rawBase);
        return reading;
    }

    // Laser optical reflection scan (matches Particle P1 timing)
    if (samples < garadget::kMinSensorReads) samples = garadget::kMinSensorReads;
    if (samples > garadget::kMaxSensorReads) samples = garadget::kMaxSensorReads;

    int32_t baseSamples[garadget::kMaxSensorReads];
    int32_t litSamples[garadget::kMaxSensorReads];
    uint16_t lastBase = 0;

    for (uint8_t i = 0; i < samples; ++i) {
        lastBase = p1_adc_read_photo();
        baseSamples[i] = static_cast<int32_t>(lastBase);
        p1_set_laser(true);
        vTaskDelay(pdMS_TO_TICKS(1));
        litSamples[i] = static_cast<int32_t>(p1_adc_read_photo());
        p1_set_laser(false);
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    reading.rawBase = lastBase;
    reading.reflectionPct = garadget::DoorController::computeLaserReflection(
        baseSamples, litSamples, samples, garadget::kSensorBias);
    reading.brightnessPct = garadget::DoorController::computeAmbientBrightness(reading.rawBase);
    return reading;
}

}  // namespace garadget_rtos
