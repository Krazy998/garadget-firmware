#pragma once

#include <cstddef>
#include <cstdint>

struct mbedtls_ssl_context;
struct mbedtls_ssl_config;

namespace garadget_rtos {

constexpr const char* kServerCertPath = "/server.crt";
constexpr const char* kServerKeyPath  = "/server.key";
constexpr const char* kCaCertPath     = "/ca.pem";

struct TlsInfo {
    bool ready;
    bool serverCertLoaded;
    bool caCertLoaded;
    char certFingerprint[65]; /* SHA-256 hex of active HTTPS server cert */
    char certSubject[48];
    char lastHttpsProto[16];
    char lastHttpsCipher[48];
    uint32_t lastHttpsHsMs;
    char lastMqttsProto[16];
    char lastMqttsCipher[48];
};

/* Initialize mbedTLS 3.6 + PSA Crypto + Hardware TRNG, optional /ca.pem, and
 * (only when enableHttps is true) load or auto-generate the ECDSA P-256 HTTPS cert/key. */
bool tls_init(bool enableHttps);
bool tls_is_ready();

/* Ensure HTTPS server cert/key is loaded in RAM (loads from LittleFS or generates if absent). */
bool tls_ensure_server_cert();
/* Free HTTPS server cert/key from RAM when HTTPS server is disabled (keeps LittleFS files). */
void tls_unload_server_cert();

/* Regenerate fresh ECDSA P-256 self-signed HTTPS cert & key in LittleFS. */
bool tls_regenerate_server_cert();

/* Validate & persist a PEM CA bundle for MQTTS (/ca.pem); pass empty/null to clear. */
bool tls_set_ca_cert_pem(const char* pem, size_t len);
bool tls_has_ca_cert();

/* Serialize HTTPS & MQTTS handshakes so peak crypto RAM never overlaps. */
void tls_handshake_lock();
void tls_handshake_unlock();

/* Access pre-configured SSL configs & record negotiated protocol/cipher telemetry. */
const mbedtls_ssl_config* tls_server_config();
const mbedtls_ssl_config* tls_client_config(bool insecureSkipVerify);

void tls_note_https_session(const mbedtls_ssl_context* ssl, uint32_t handshakeMs);
void tls_note_mqtts_session(const mbedtls_ssl_context* ssl);
void tls_get_info(TlsInfo* out);

/* Custom LwIP socket BIO callbacks for mbedTLS (with IWDG feed & unified errno). */
int tls_bio_send(void* ctx, const unsigned char* buf, size_t len);
int tls_bio_recv(void* ctx, unsigned char* buf, size_t len);
int tls_bio_recv_timeout(void* ctx, unsigned char* buf, size_t len, uint32_t timeoutMs);

}  // namespace garadget_rtos
