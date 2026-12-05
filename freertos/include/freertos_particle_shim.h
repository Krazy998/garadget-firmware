#pragma once

/* Minimal FreeRTOS + LwIP 2.2.1 compatibility shim allowing src/net/mqtt_client.cpp
 * and src/net/ha_mqtt.cpp to compile verbatim on FreeRTOS without duplicating code. */

#include <cstddef>
#include <cstdint>

#include "p1_board.h"
#include "FreeRTOS.h"
#include "task.h"

namespace garadget_rtos {
bool net_dns_resolve_ipv4(const char* host, uint8_t out[4]);
void mqtt_tcp_last_status(char* out, size_t outCap);
}  // namespace garadget_rtos

static inline uint32_t millis() {
    return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

struct ApplicationWatchdog {
    static inline void checkin() { p1_iwdg_feed(); }
};

struct NullLogger {
    void info(const char*, ...) const {}
    void warn(const char*, ...) const {}
    void error(const char*, ...) const {}
};
static inline const NullLogger Log{};

class IPAddress {
public:
    IPAddress() = default;
    IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
        octets_[0] = a; octets_[1] = b; octets_[2] = c; octets_[3] = d;
    }
    explicit operator bool() const {
        return (octets_[0] | octets_[1] | octets_[2] | octets_[3]) != 0u;
    }
    uint8_t operator[](int idx) const { return (idx >= 0 && idx < 4) ? octets_[idx] : 0u; }

private:
    uint8_t octets_[4] = {0, 0, 0, 0};
};

struct WifiResolveShim {
    IPAddress resolve(const char* host) const {
        uint8_t ip[4] = {0, 0, 0, 0};
        if (garadget_rtos::net_dns_resolve_ipv4(host, ip)) {
            return IPAddress(ip[0], ip[1], ip[2], ip[3]);
        }
        return IPAddress();
    }
};
static inline const WifiResolveShim WiFi{};

struct mbedtls_ssl_context;

class TCPClient {
public:
    TCPClient() = default;
    ~TCPClient() { stop(); }

    int  connect(IPAddress ip, uint16_t port);
    bool connected();
    int  available();
    int  read();
    int  write(const uint8_t* buf, size_t len);
    void stop();

private:
    int     sock_ = -1;
    bool    connected_ = false;
    mbedtls_ssl_context* ssl_ = nullptr;
    uint8_t rxBuf_[64]{};
    size_t  rxHead_ = 0;
    size_t  rxTail_ = 0;

    void refillRx();
};
