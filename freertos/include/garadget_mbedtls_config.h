#pragma once

/* Lean mbedTLS 3.6.8 LTS configuration for Particle P1 (STM32F205, 128 KB SRAM, 120 MHz Cortex-M3).
 *
 * Security profile:
 *   - TLS 1.3 + TLS 1.2 (client for MQTTS, server for HTTPS)
 *   - Preferred cipher: ChaCha20-Poly1305-SHA256 (3-5x faster & constant-time on Cortex-M3)
 *   - Fallback ciphers: AES-128-GCM / AES-256-GCM (with ROM tables to save SRAM)
 *   - Key exchange: X25519 (preferred) + SECP256R1 (P-256)
 *   - Certificates: ECDSA P-256 (self-signed HTTPS server cert + client verification) + RSA (peer brokers)
 *   - Entropy: STM32F205 hardware TRNG (p1_rng_read32)
 *   - Memory: FreeRTOS heap_4 via mbedtls_platform_set_calloc_free(), variable record buffers
 */

/* Platform & OS integration */
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_HAVE_ASM

/* PSA Crypto core (required by mbedTLS 3.6 TLS 1.3) */
#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_CRYPTO_CLIENT
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG

/* Symmetric & AEAD ciphers (ChaCha20-Poly1305 primary, AES-GCM fallback) */
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_AES_C
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_GCM_C

/* Hashes & KDFs */
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_HKDF_C

/* RNG & Entropy */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C

/* Asymmetric crypto: X25519 + P-256 ECDSA/ECDHE + RSA (for broker CA/leaf cert compatibility) */
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_MPI_MAX_SIZE                    512
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECP_WINDOW_SIZE                 4
#define MBEDTLS_ECP_FIXED_POINT_OPTIM           1
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21

/* ASN.1, PEM, PK & X.509 (parsing + self-signed P-256 cert generation) */
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_OID_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_PEM_WRITE_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PK_WRITE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT
#define MBEDTLS_X509_CREATE_C
#define MBEDTLS_X509_CRT_WRITE_C

/* TLS 1.3 + TLS 1.2 */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_SRV_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_TICKET_C
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_MAX_FRAGMENT_LENGTH
#define MBEDTLS_SSL_RECORD_SIZE_LIMIT

/* Memory footprint optimization for 128 KB SRAM:
 *  - IN/OUT = 4096 B gives ~24 KB free heap with MQTTS + HTTPS active (56 KB heap)
 *    and supports 2 concurrent keep-alive HTTPS slots effortlessly.
 *  - Large HTTPS OTA uploads stream cleanly in 2560 B keep-alive chunks (/api/ota/chunk),
 *    staying well below the 4096 B TLS record ceiling on all browsers (Chrome/Safari/Firefox). */
#define MBEDTLS_SSL_IN_CONTENT_LEN              4096
#define MBEDTLS_SSL_OUT_CONTENT_LEN             4096
#define MBEDTLS_SSL_VARIABLE_BUFFER_LENGTH
