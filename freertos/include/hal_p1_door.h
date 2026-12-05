#pragma once

#include <cstdint>

#include "core/door_controller.h"

namespace garadget_rtos {

// STM32F205 + FreeRTOS V11.3.3 DoorHardware implementation with an independent
// high-priority FreeRTOS software timer safety cutoff for the opener relay.
class FreeRtosDoorHardware : public garadget::DoorHardware {
public:
    void init(garadget::SensorMode initialMode);
    void configureSensorMode(garadget::SensorMode mode);
    void setMaxRelayPulseMs(uint32_t ms);

    void setRelay(bool active) override;
    garadget::SensorReading readSensor(garadget::SensorMode mode, uint8_t samples) override;

private:
    garadget::SensorMode activeMode_ = garadget::SensorMode::Laser;
    bool initialized_ = false;
    uint32_t maxRelayPulseMs_ = 350;
};

}  // namespace garadget_rtos
