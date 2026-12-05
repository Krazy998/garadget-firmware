#include "freertos_particle_shim.h"
#include "net_p1.h"

#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace garadget_rtos {

namespace {
char g_last_tcp_status[64] = "idle";
void (*g_pre_block_hook)()  = nullptr;
void (*g_post_block_hook)() = nullptr;
}  // namespace

void mqtt_set_io_yield_hooks(void (*pre_block)(), void (*post_block)()) {
    g_pre_block_hook  = pre_block;
    g_post_block_hook = post_block;
}

void mqtt_tcp_last_status(char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    std::snprintf(out, outCap, "%s", g_last_tcp_status);
}

bool net_dns_resolve_ipv4(const char* host, uint8_t out[4]) {
    if (!host || !out) return false;
    char ipStr[16] = {};
    if (g_pre_block_hook) g_pre_block_hook();
    const bool ok = net_dns_resolve(host, ipStr);
    if (g_post_block_hook) g_post_block_hook();
    if (!ok) {
        return false;
    }
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (std::sscanf(ipStr, "%u.%u.%u.%u", &a, &b, &c, &d) != 4 ||
        a > 255 || b > 255 || c > 255 || d > 255) {
        return false;
    }
    out[0] = static_cast<uint8_t>(a);
    out[1] = static_cast<uint8_t>(b);
    out[2] = static_cast<uint8_t>(c);
    out[3] = static_cast<uint8_t>(d);
    return true;
}

}  // namespace garadget_rtos

int TCPClient::connect(IPAddress ip, uint16_t port) {
    stop();
    if (!ip || port == 0) {
        return 0;
    }

    const int s = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "socket_err(%d)", errno);
        return 0;
    }

    /* Non-blocking connect with bounded 2.5s select() timeout so MQTT never stalls */
    int flags = lwip_fcntl(s, F_GETFL, 0);
    lwip_fcntl(s, F_SETFL, flags | O_NONBLOCK);

    int nodelay = 1;
    lwip_setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = lwip_htons(port);
    char ipStr[16];
    std::snprintf(ipStr, sizeof(ipStr), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    lwip_inet_pton(AF_INET, ipStr, &dst.sin_addr);

    errno = 0;
    const int rc = lwip_connect(s, reinterpret_cast<const struct sockaddr*>(&dst), sizeof(dst));
    if (rc < 0 && errno != EINPROGRESS) {
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "connect_err(%d) %s:%u", errno, ipStr, static_cast<unsigned>(port));
        lwip_close(s);
        return 0;
    }

    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s, &wfds);
        struct timeval tv{};
        tv.tv_sec  = 2;
        tv.tv_usec = 500000;
        p1_iwdg_feed();
        if (garadget_rtos::g_pre_block_hook) garadget_rtos::g_pre_block_hook();
        const int sel = lwip_select(s + 1, nullptr, &wfds, nullptr, &tv);
        if (garadget_rtos::g_post_block_hook) garadget_rtos::g_post_block_hook();
        p1_iwdg_feed();
        if (sel <= 0) {
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "connect_timeout %s:%u", ipStr, static_cast<unsigned>(port));
            lwip_close(s);
            return 0;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (lwip_getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "so_error(%d) %s:%u", so_err, ipStr, static_cast<unsigned>(port));
            lwip_close(s);
            return 0;
        }
    }

    std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                  "connected %s:%u", ipStr, static_cast<unsigned>(port));
    sock_ = s;
    connected_ = true;
    rxHead_ = 0;
    rxTail_ = 0;
    return 1;
}

void TCPClient::refillRx() {
    if (!connected_ || sock_ < 0 || rxHead_ < rxTail_) {
        return;
    }
    rxHead_ = 0;
    rxTail_ = 0;
    errno = 0;
    const int n = lwip_recv(sock_, rxBuf_, sizeof(rxBuf_), MSG_DONTWAIT);
    if (n > 0) {
        rxTail_ = static_cast<size_t>(n);
    } else if (n == 0) {
        /* Peer closed TCP cleanly */
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "peer_closed");
        stop();
    } else if (errno != EWOULDBLOCK && errno != EAGAIN) {
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "recv_err(%d)", errno);
        stop();
    }
}

bool TCPClient::connected() {
    if (!connected_ || sock_ < 0) {
        return false;
    }
    if (rxHead_ == rxTail_) {
        refillRx();
    }
    return connected_;
}

int TCPClient::available() {
    if (!connected_ || sock_ < 0) {
        return 0;
    }
    if (rxHead_ == rxTail_) {
        refillRx();
    }
    return static_cast<int>(rxTail_ - rxHead_);
}

int TCPClient::read() {
    if (available() <= 0) {
        return -1;
    }
    return static_cast<int>(rxBuf_[rxHead_++]);
}

int TCPClient::write(const uint8_t* buf, size_t len) {
    if (!connected_ || sock_ < 0 || !buf || len == 0) {
        return -1;
    }
    size_t sent = 0;
    const uint32_t start = millis();
    while (sent < len) {
        p1_iwdg_feed();
        const int n = lwip_send(sock_, buf + sent, len - sent, MSG_DONTWAIT);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) {
            if ((millis() - start) >= 2000u) {
                stop();
                return -1;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        stop();
        return -1;
    }
    return static_cast<int>(sent);
}

void TCPClient::stop() {
    if (sock_ >= 0) {
        lwip_close(sock_);
        sock_ = -1;
    }
    connected_ = false;
    rxHead_ = 0;
    rxTail_ = 0;
}
