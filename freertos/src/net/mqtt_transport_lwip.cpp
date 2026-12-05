#include "freertos_particle_shim.h"
#include "net_p1.h"
#include "tls_p1.h"

#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include "mbedtls/ssl.h"

#include "FreeRTOS.h"
#include "task.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace garadget_rtos {

namespace {
char g_last_tcp_status[80] = "idle";
void (*g_pre_block_hook)()  = nullptr;
void (*g_post_block_hook)() = nullptr;

bool g_mqtt_tls_enabled  = false;
bool g_mqtt_tls_insecure = false;
char g_mqtt_sni_host[64] = {};
}  // namespace

bool is_ipv4_literal(const char* s) {
    if (!s || s[0] == '\0') return false;
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (!((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) {
            return false;
        }
    }
    return true;
}

void mqtt_set_io_yield_hooks(void (*pre_block)(), void (*post_block)()) {
    g_pre_block_hook  = pre_block;
    g_post_block_hook = post_block;
}

void mqtt_set_tls_options(bool enabled, bool insecure, const char* sniHost) {
    g_mqtt_tls_enabled  = enabled;
    g_mqtt_tls_insecure = insecure;
    std::snprintf(g_mqtt_sni_host, sizeof(g_mqtt_sni_host), "%s", sniHost ? sniHost : "");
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

    sock_ = s;

    /* Optional MQTTS TLS 1.3 / 1.2 handshake (ChaCha20-Poly1305 + X25519 preferred) */
    if (garadget_rtos::g_mqtt_tls_enabled) {
        const bool insecure = garadget_rtos::g_mqtt_tls_insecure;
        if (!insecure && !garadget_rtos::tls_has_ca_cert()) {
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "tls_no_ca (upload /ca.pem or enable skip-verify)");
            lwip_close(s);
            sock_ = -1;
            return 0;
        }

        const mbedtls_ssl_config* conf = garadget_rtos::tls_client_config(insecure);
        if (!conf) {
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "tls_not_ready");
            lwip_close(s);
            sock_ = -1;
            return 0;
        }

        auto* ssl = static_cast<mbedtls_ssl_context*>(pvPortMalloc(sizeof(mbedtls_ssl_context)));
        if (!ssl) {
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "tls_oom");
            lwip_close(s);
            sock_ = -1;
            return 0;
        }
        mbedtls_ssl_init(ssl);
        if (mbedtls_ssl_setup(ssl, conf) != 0) {
            mbedtls_ssl_free(ssl);
            vPortFree(ssl);
            lwip_close(s);
            sock_ = -1;
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "tls_setup_err");
            return 0;
        }

        /* RFC 6066 forbids literal IPv4 addresses in TLS SNI; only set hostname for DNS names */
        if (garadget_rtos::g_mqtt_sni_host[0] != '\0' &&
            !garadget_rtos::is_ipv4_literal(garadget_rtos::g_mqtt_sni_host)) {
            mbedtls_ssl_set_hostname(ssl, garadget_rtos::g_mqtt_sni_host);
        }
        mbedtls_ssl_set_bio(ssl, &sock_,
                            garadget_rtos::tls_bio_send,
                            garadget_rtos::tls_bio_recv,
                            garadget_rtos::tls_bio_recv_timeout);

        /* Release APP_LOCK and serialize handshakes so peak RAM stays bounded */
        if (garadget_rtos::g_pre_block_hook) garadget_rtos::g_pre_block_hook();
        garadget_rtos::tls_handshake_lock();

        int hrc = 0;
        const uint32_t hsStart = millis();
        do {
            p1_iwdg_feed();
            hrc = mbedtls_ssl_handshake(ssl);
            if (hrc == MBEDTLS_ERR_SSL_WANT_READ || hrc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if ((millis() - hsStart) >= 5000u) {
                    hrc = MBEDTLS_ERR_SSL_TIMEOUT;
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        } while (hrc == MBEDTLS_ERR_SSL_WANT_READ || hrc == MBEDTLS_ERR_SSL_WANT_WRITE);

        garadget_rtos::tls_handshake_unlock();
        if (garadget_rtos::g_post_block_hook) garadget_rtos::g_post_block_hook();

        if (hrc != 0) {
            const uint32_t vflags = mbedtls_ssl_get_verify_result(ssl);
            const unsigned alertCode = (hrc == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE && ssl->MBEDTLS_PRIVATE(in_msg))
                                           ? static_cast<unsigned>(ssl->MBEDTLS_PRIVATE(in_msg)[1])
                                           : 0u;
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          "tls_hs_err(-0x%04X alert=%u vf=0x%lX)",
                          static_cast<unsigned>(-hrc),
                          alertCode,
                          static_cast<unsigned long>(vflags));
            mbedtls_ssl_free(ssl);
            vPortFree(ssl);
            lwip_close(s);
            sock_ = -1;
            return 0;
        }

        ssl_ = ssl;
        /* Switch BIO to pure non-blocking (no select timeout) after handshake so
         * refillRx() returns WANT_READ in microseconds instead of blocking 3s under APP_LOCK! */
        mbedtls_ssl_set_bio(ssl_, &sock_,
                            garadget_rtos::tls_bio_send,
                            garadget_rtos::tls_bio_recv,
                            nullptr);
        garadget_rtos::tls_note_mqtts_session(ssl_);
        const char* ver = mbedtls_ssl_get_version(ssl_);
        const char* cs  = mbedtls_ssl_get_ciphersuite(ssl_);
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "tls %s %.32s", ver ? ver : "?", cs ? cs : "?");
    } else {
        std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                      "connected %s:%u", ipStr, static_cast<unsigned>(port));
    }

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

    if (ssl_) {
        for (;;) {
            const int n = mbedtls_ssl_read(ssl_, rxBuf_, sizeof(rxBuf_));
            if (n > 0) {
                rxTail_ = static_cast<size_t>(n);
                return;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                return;
            }
            if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
                continue;
            }
            std::snprintf(garadget_rtos::g_last_tcp_status, sizeof(garadget_rtos::g_last_tcp_status),
                          (n == 0 || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) ? "tls_peer_closed" : "tls_rx_err(-0x%04X)",
                          static_cast<unsigned>(n < 0 ? -n : 0));
            stop();
            return;
        }
    }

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
        if (ssl_) {
            const int n = mbedtls_ssl_write(ssl_, buf + sent, len - sent);
            if (n > 0) {
                sent += static_cast<size_t>(n);
                continue;
            }
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) {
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

        errno = 0;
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
    if (ssl_) {
        mbedtls_ssl_close_notify(ssl_);
        mbedtls_ssl_free(ssl_);
        vPortFree(ssl_);
        ssl_ = nullptr;
    }
    if (sock_ >= 0) {
        lwip_close(sock_);
        sock_ = -1;
    }
    connected_ = false;
    rxHead_ = 0;
    rxTail_ = 0;
}
