#include "tls_p1.h"

#include "fs_p1.h"
#include "p1_board.h"

#include "lwip/sockets.h"

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_ciphersuites.h"
#include "mbedtls/ssl_ticket.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

/* Hardware TRNG hooks required by mbedTLS 3.6 (MBEDTLS_ENTROPY_HARDWARE_ALT & MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG) */
extern "C" {

int mbedtls_hardware_poll(void* data, unsigned char* output, size_t len, size_t* olen) {
    (void)data;
    if (!output || !olen) {
        return -1;
    }
    size_t produced = 0;
    while (produced < len) {
        uint32_t word = 0;
        if (!p1_rng_read32(&word)) {
            return -1;
        }
        const size_t chunk = ((len - produced) >= 4u) ? 4u : (len - produced);
        std::memcpy(output + produced, &word, chunk);
        produced += chunk;
    }
    *olen = produced;
    return 0;
}

psa_status_t mbedtls_psa_external_get_random(mbedtls_psa_external_random_context_t* context,
                                             uint8_t* output, size_t output_size,
                                             size_t* output_length) {
    (void)context;
    size_t olen = 0;
    if (mbedtls_hardware_poll(nullptr, output, output_size, &olen) != 0) {
        return PSA_ERROR_HARDWARE_FAILURE;
    }
    *output_length = olen;
    return PSA_SUCCESS;
}

}  // extern "C"

namespace garadget_rtos {

namespace {

void* tls_calloc(size_t nmemb, size_t size) {
    if (nmemb == 0 || size == 0) {
        return nullptr;
    }
    if (nmemb > (SIZE_MAX / size)) {
        return nullptr;
    }
    const size_t total = nmemb * size;
    void* ptr = pvPortMalloc(total);
    if (ptr) {
        std::memset(ptr, 0, total);
    }
    return ptr;
}

void tls_free(void* ptr) {
    if (ptr) {
        vPortFree(ptr);
    }
}

/* HTTPS server ciphersuites: enforce ChaCha20-Poly1305 (3-5x faster & constant-time on Cortex-M3;
 * supported by all modern browsers, preventing x86 Chrome from picking slow software AES-GCM). */
const int kServerCiphersuites[] = {
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    0
};

/* MQTTS client ciphersuites: ChaCha20-Poly1305 first, AES-GCM fallback for legacy brokers. */
const int kClientCiphersuites[] = {
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    0
};

/* Preferred key exchange groups: X25519 first, P-256 second, P-384 fallback */
const uint16_t kPreferredGroups[] = {
    MBEDTLS_SSL_IANA_TLS_GROUP_X25519,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1,
    0
};

StaticSemaphore_t g_hs_mutex_buf;
SemaphoreHandle_t g_hs_mutex = nullptr;

mbedtls_entropy_context  g_entropy;
mbedtls_ctr_drbg_context g_drbg;
mbedtls_x509_crt         g_srv_crt;
mbedtls_pk_context       g_srv_key;
mbedtls_x509_crt         g_ca_crt;
mbedtls_ssl_config         g_srv_conf;
mbedtls_ssl_config         g_cli_conf_verify;
mbedtls_ssl_config         g_cli_conf_insecure;
mbedtls_ssl_ticket_context g_ticket_ctx;

bool g_tls_ready    = false;
bool g_srv_loaded   = false;
bool g_ca_loaded    = false;

TlsInfo g_info{};

void compute_cert_fingerprint(const mbedtls_x509_crt* crt, char outHex[65]) {
    if (!crt || crt->raw.p == nullptr || crt->raw.len == 0) {
        outHex[0] = '\0';
        return;
    }
    uint8_t digest[32];
    if (mbedtls_sha256(crt->raw.p, crt->raw.len, digest, 0) != 0) {
        outHex[0] = '\0';
        return;
    }
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        outHex[i * 2]     = kHex[(digest[i] >> 4) & 0x0Fu];
        outHex[i * 2 + 1] = kHex[digest[i] & 0x0Fu];
    }
    outHex[64] = '\0';
}

bool generate_and_save_self_signed_cert() {
    p1_iwdg_feed();

    mbedtls_pk_context key;
    mbedtls_x509write_cert crt;
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt);

    bool ok = false;
    unsigned char* pemBuf = static_cast<unsigned char*>(pvPortMalloc(2048));
    if (!pemBuf) {
        goto cleanup;
    }

    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
        goto cleanup;
    }
    p1_iwdg_feed();
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key),
                            mbedtls_ctr_drbg_random, &g_drbg) != 0) {
        goto cleanup;
    }
    p1_iwdg_feed();

    char uid[25];
    p1_unique_id_hex(uid);
    char subject[64];
    std::snprintf(subject, sizeof(subject), "CN=garadget-%.12s,O=Garadget Local", uid);

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);

    if (mbedtls_x509write_crt_set_subject_name(&crt, subject) != 0 ||
        mbedtls_x509write_crt_set_issuer_name(&crt, subject) != 0) {
        goto cleanup;
    }

    uint8_t serial[12];
    if (mbedtls_ctr_drbg_random(&g_drbg, serial, sizeof(serial)) != 0) {
        goto cleanup;
    }
    serial[0] &= 0x7Fu;
    serial[0] |= 0x01u;
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial)) != 0) {
        goto cleanup;
    }
    if (mbedtls_x509write_crt_set_validity(&crt, "20250101000000", "20351231235959") != 0) {
        goto cleanup;
    }
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) != 0 ||
        mbedtls_x509write_crt_set_key_usage(&crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) != 0) {
        goto cleanup;
    }

    /* Write private key PEM */
    std::memset(pemBuf, 0, 2048);
    if (mbedtls_pk_write_key_pem(&key, pemBuf, 2048) != 0) {
        goto cleanup;
    }
    if (!fs_write_file(kServerKeyPath, pemBuf, std::strlen(reinterpret_cast<const char*>(pemBuf)))) {
        goto cleanup;
    }

    /* Write certificate PEM */
    p1_iwdg_feed();
    std::memset(pemBuf, 0, 2048);
    if (mbedtls_x509write_crt_pem(&crt, pemBuf, 2048, mbedtls_ctr_drbg_random, &g_drbg) != 0) {
        goto cleanup;
    }
    if (!fs_write_file(kServerCertPath, pemBuf, std::strlen(reinterpret_cast<const char*>(pemBuf)))) {
        goto cleanup;
    }

    ok = true;

cleanup:
    if (pemBuf) {
        std::memset(pemBuf, 0, 2048);
        vPortFree(pemBuf);
    }
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);
    p1_iwdg_feed();
    return ok;
}

bool load_server_cert_locked() {
    mbedtls_x509_crt_free(&g_srv_crt);
    mbedtls_pk_free(&g_srv_key);
    mbedtls_x509_crt_init(&g_srv_crt);
    mbedtls_pk_init(&g_srv_key);
    g_srv_loaded = false;

    auto* buf = static_cast<unsigned char*>(pvPortMalloc(2048));
    if (!buf) {
        return false;
    }

    bool ok = false;
    size_t len = 0;
    if (fs_read_file(kServerCertPath, buf, 2047, &len) && len > 0) {
        buf[len] = '\0';
        if (mbedtls_x509_crt_parse(&g_srv_crt, buf, len + 1) == 0) {
            len = 0;
            if (fs_read_file(kServerKeyPath, buf, 2047, &len) && len > 0) {
                buf[len] = '\0';
                if (mbedtls_pk_parse_key(&g_srv_key, buf, len + 1, nullptr, 0,
                                         mbedtls_ctr_drbg_random, &g_drbg) == 0) {
                    ok = true;
                }
            }
        }
    }

    std::memset(buf, 0, 2048);
    vPortFree(buf);

    if (ok) {
        if (mbedtls_ssl_conf_own_cert(&g_srv_conf, &g_srv_crt, &g_srv_key) == 0) {
            g_srv_loaded = true;
            compute_cert_fingerprint(&g_srv_crt, g_info.certFingerprint);
            char subj[sizeof(g_info.certSubject)] = {};
            mbedtls_x509_dn_gets(subj, sizeof(subj), &g_srv_crt.subject);
            std::memcpy(g_info.certSubject, subj, sizeof(g_info.certSubject));
            return true;
        }
    }

    mbedtls_x509_crt_free(&g_srv_crt);
    mbedtls_pk_free(&g_srv_key);
    mbedtls_x509_crt_init(&g_srv_crt);
    mbedtls_pk_init(&g_srv_key);
    return false;
}

void load_ca_cert_locked() {
    mbedtls_x509_crt_free(&g_ca_crt);
    mbedtls_x509_crt_init(&g_ca_crt);
    g_ca_loaded = false;

    auto* buf = static_cast<unsigned char*>(pvPortMalloc(6144));
    if (!buf) {
        return;
    }
    size_t len = 0;
    if (fs_read_file(kCaCertPath, buf, 6143, &len) && len > 0) {
        buf[len] = '\0';
        if (mbedtls_x509_crt_parse(&g_ca_crt, buf, len + 1) == 0) {
            mbedtls_ssl_conf_ca_chain(&g_cli_conf_verify, &g_ca_crt, nullptr);
            g_ca_loaded = true;
        }
    }
    vPortFree(buf);

    if (!g_ca_loaded) {
        mbedtls_ssl_conf_ca_chain(&g_cli_conf_verify, nullptr, nullptr);
    }
}

void apply_common_ssl_config(mbedtls_ssl_config* conf, const int* suites) {
    mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, &g_drbg);
    mbedtls_ssl_conf_min_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(conf, suites);
    mbedtls_ssl_conf_groups(conf, kPreferredGroups);
}

}  // namespace

bool tls_init(bool enableHttps) {
    if (g_tls_ready) {
        return true;
    }

    if (g_hs_mutex == nullptr) {
        g_hs_mutex = xSemaphoreCreateMutexStatic(&g_hs_mutex_buf);
    }

    /* Route all mbedTLS heap allocations to FreeRTOS heap_4 */
    mbedtls_platform_set_calloc_free(tls_calloc, tls_free);

    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }

    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_drbg);
    mbedtls_x509_crt_init(&g_srv_crt);
    mbedtls_pk_init(&g_srv_key);
    mbedtls_x509_crt_init(&g_ca_crt);
    mbedtls_ssl_config_init(&g_srv_conf);
    mbedtls_ssl_config_init(&g_cli_conf_verify);
    mbedtls_ssl_config_init(&g_cli_conf_insecure);
    mbedtls_ssl_ticket_init(&g_ticket_ctx);

    static const unsigned char kPers[] = "garadget-p1-freertos-tls";
    if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy,
                              kPers, sizeof(kPers) - 1) != 0) {
        return false;
    }

    /* HTTPS Server config */
    if (mbedtls_ssl_config_defaults(&g_srv_conf, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    apply_common_ssl_config(&g_srv_conf, kServerCiphersuites);
    mbedtls_ssl_conf_authmode(&g_srv_conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_read_timeout(&g_srv_conf, 750);
    if (mbedtls_ssl_ticket_setup(&g_ticket_ctx, mbedtls_ctr_drbg_random, &g_drbg,
                                 MBEDTLS_CIPHER_CHACHA20_POLY1305, 86400u) == 0) {
        mbedtls_ssl_conf_session_tickets_cb(&g_srv_conf,
                                            mbedtls_ssl_ticket_write,
                                            mbedtls_ssl_ticket_parse,
                                            &g_ticket_ctx);
        mbedtls_ssl_conf_new_session_tickets(&g_srv_conf, 2);
    }

    /* MQTTS Client config (strict CA verify) */
    if (mbedtls_ssl_config_defaults(&g_cli_conf_verify, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    apply_common_ssl_config(&g_cli_conf_verify, kClientCiphersuites);
    mbedtls_ssl_conf_authmode(&g_cli_conf_verify, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_read_timeout(&g_cli_conf_verify, 3500);

    /* MQTTS Client config (explicit insecure/self-signed LAN mode) */
    if (mbedtls_ssl_config_defaults(&g_cli_conf_insecure, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        return false;
    }
    apply_common_ssl_config(&g_cli_conf_insecure, kClientCiphersuites);
    mbedtls_ssl_conf_authmode(&g_cli_conf_insecure, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_read_timeout(&g_cli_conf_insecure, 3500);

    /* Only load/auto-generate HTTPS server cert if opt-in HTTPS is enabled */
    if (enableHttps) {
        if (!load_server_cert_locked()) {
            if (generate_and_save_self_signed_cert()) {
                load_server_cert_locked();
            }
        }
    }

    /* Load optional MQTTS CA bundle (/ca.pem) */
    load_ca_cert_locked();

    g_tls_ready = true;
    g_info.ready = true;
    g_info.serverCertLoaded = g_srv_loaded;
    g_info.caCertLoaded = g_ca_loaded;
    return true;
}

bool tls_is_ready() {
    return g_tls_ready && g_srv_loaded;
}

bool tls_ensure_server_cert() {
    if (!g_tls_ready) {
        return false;
    }
    if (g_srv_loaded) {
        return true;
    }
    tls_handshake_lock();
    bool ok = load_server_cert_locked();
    if (!ok) {
        if (generate_and_save_self_signed_cert()) {
            ok = load_server_cert_locked();
        }
    }
    g_info.serverCertLoaded = g_srv_loaded;
    tls_handshake_unlock();
    return ok;
}

void tls_unload_server_cert() {
    if (!g_tls_ready || !g_srv_loaded) {
        return;
    }
    tls_handshake_lock();
    mbedtls_x509_crt_free(&g_srv_crt);
    mbedtls_pk_free(&g_srv_key);
    mbedtls_x509_crt_init(&g_srv_crt);
    mbedtls_pk_init(&g_srv_key);
    g_srv_loaded = false;
    g_info.serverCertLoaded = false;
    g_info.certFingerprint[0] = '\0';
    g_info.certSubject[0] = '\0';
    tls_handshake_unlock();
}

bool tls_regenerate_server_cert() {
    if (!g_tls_ready) {
        return false;
    }
    tls_handshake_lock();
    const bool genOk = generate_and_save_self_signed_cert();
    const bool loadOk = genOk && load_server_cert_locked();
    g_info.serverCertLoaded = g_srv_loaded;
    tls_handshake_unlock();
    return loadOk;
}

bool tls_set_ca_cert_pem(const char* pem, size_t len) {
    if (!g_tls_ready) {
        return false;
    }
    tls_handshake_lock();
    if (!pem || len == 0) {
        fs_remove_file(kCaCertPath);
        load_ca_cert_locked();
        g_info.caCertLoaded = g_ca_loaded;
        tls_handshake_unlock();
        return true;
    }
    if (len > 6000u) {
        tls_handshake_unlock();
        return false;
    }

    /* Validate PEM parses cleanly before persisting to LittleFS */
    auto* tmp = static_cast<unsigned char*>(pvPortMalloc(len + 1));
    if (!tmp) {
        tls_handshake_unlock();
        return false;
    }
    std::memcpy(tmp, pem, len);
    tmp[len] = '\0';

    mbedtls_x509_crt check;
    mbedtls_x509_crt_init(&check);
    const int rc = mbedtls_x509_crt_parse(&check, tmp, len + 1);
    mbedtls_x509_crt_free(&check);
    vPortFree(tmp);

    if (rc != 0) {
        tls_handshake_unlock();
        return false;
    }

    const bool saved = fs_write_file(kCaCertPath, pem, len);
    if (saved) {
        load_ca_cert_locked();
        g_info.caCertLoaded = g_ca_loaded;
    }
    tls_handshake_unlock();
    return saved && g_ca_loaded;
}

bool tls_has_ca_cert() {
    return g_ca_loaded;
}

void tls_handshake_lock() {
    if (g_hs_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreTake(g_hs_mutex, portMAX_DELAY);
    }
}

void tls_handshake_unlock() {
    if (g_hs_mutex && xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        xSemaphoreGive(g_hs_mutex);
    }
}

const mbedtls_ssl_config* tls_server_config() {
    return (g_tls_ready && g_srv_loaded) ? &g_srv_conf : nullptr;
}

const mbedtls_ssl_config* tls_client_config(bool insecureSkipVerify) {
    if (!g_tls_ready) {
        return nullptr;
    }
    return insecureSkipVerify ? &g_cli_conf_insecure : &g_cli_conf_verify;
}

void tls_note_https_session(const mbedtls_ssl_context* ssl, uint32_t handshakeMs) {
    if (!ssl) return;
    const char* ver = mbedtls_ssl_get_version(ssl);
    const char* cs  = mbedtls_ssl_get_ciphersuite(ssl);
    std::snprintf(g_info.lastHttpsProto, sizeof(g_info.lastHttpsProto), "%s", ver ? ver : "-");
    std::snprintf(g_info.lastHttpsCipher, sizeof(g_info.lastHttpsCipher), "%s", cs ? cs : "-");
    g_info.lastHttpsHsMs = handshakeMs;
}

void tls_note_mqtts_session(const mbedtls_ssl_context* ssl) {
    if (!ssl) return;
    const char* ver = mbedtls_ssl_get_version(ssl);
    const char* cs  = mbedtls_ssl_get_ciphersuite(ssl);
    std::snprintf(g_info.lastMqttsProto, sizeof(g_info.lastMqttsProto), "%s", ver ? ver : "-");
    std::snprintf(g_info.lastMqttsCipher, sizeof(g_info.lastMqttsCipher), "%s", cs ? cs : "-");
}

void tls_get_info(TlsInfo* out) {
    if (!out) return;
    *out = g_info;
    out->ready = g_tls_ready;
    out->serverCertLoaded = g_srv_loaded;
    out->caCertLoaded = g_ca_loaded;
}

int tls_bio_send(void* ctx, const unsigned char* buf, size_t len) {
    const int sock = *static_cast<const int*>(ctx);
    if (sock < 0) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    p1_iwdg_feed();
    errno = 0;
    const int n = lwip_send(sock, buf, len, 0);
    if (n >= 0) {
        return n;
    }
    if (errno == EWOULDBLOCK || errno == EAGAIN) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_SSL_CONN_EOF;
}

int tls_bio_recv(void* ctx, unsigned char* buf, size_t len) {
    const int sock = *static_cast<const int*>(ctx);
    if (sock < 0) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    p1_iwdg_feed();
    errno = 0;
    const int n = lwip_recv(sock, buf, len, 0);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    if (errno == EWOULDBLOCK || errno == EAGAIN) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return MBEDTLS_ERR_SSL_CONN_EOF;
}

int tls_bio_recv_timeout(void* ctx, unsigned char* buf, size_t len, uint32_t timeoutMs) {
    const int sock = *static_cast<const int*>(ctx);
    if (sock < 0) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock, &rfds);
    struct timeval tv{};
    const uint32_t ms = (timeoutMs == 0u) ? 3000u : timeoutMs;
    tv.tv_sec  = static_cast<long>(ms / 1000u);
    tv.tv_usec = static_cast<long>((ms % 1000u) * 1000u);
    p1_iwdg_feed();
    const int sel = lwip_select(sock + 1, &rfds, nullptr, nullptr, &tv);
    p1_iwdg_feed();
    if (sel == 0) {
        return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    if (sel < 0) {
        return MBEDTLS_ERR_SSL_CONN_EOF;
    }
    return tls_bio_recv(ctx, buf, len);
}

}  // namespace garadget_rtos
