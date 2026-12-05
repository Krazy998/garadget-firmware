#pragma once

#include <cstdint>

#include "core/alert_engine.h"
#include "core/config.h"
#include "core/door_controller.h"
#include "net/ha_mqtt.h"
#include "net/wifi_manager.h"

#include "FreeRTOS.h"
#include "semphr.h"

namespace garadget_rtos {

struct WebServerContext {
    garadget::ConfigManager*     config;
    garadget::ConfigStorage*     storage;
    garadget::DoorController*    door;
    garadget::AlertEngine*       alerts;
    garadget::WifiManager*       wifi;
    garadget::HaMqttBridge*      mqtt;
    SemaphoreHandle_t            appMutex;
    garadget::ConfigSavedCallback  onConfigSaved;
    garadget::SystemActionCallback onSystemAction;
    void*                          hookCtx;
};

/* Starts the dedicated FreeRTOS LwIP 2.2.1 HTTP server task on port 80. */
void web_server_start(const WebServerContext& ctx);

/* Returns true once the HTTP server socket is actively bound and listening. */
bool web_server_is_ready();

}  // namespace garadget_rtos
