/*
 * mbedTLS 3.6 configuration for Windows CE 6/7 on ARM (CeGCC).
 *
 * TLS 1.2 and 1.3 client only: ECDHE/RSA key exchange, AES-GCM/CBC,
 * ChaCha20-Poly1305, SHA-2, X.509 with a bundled CA set. No file system, no
 * sockets, no timers, no server side: the application provides the transport
 * (BIO callbacks over winsock); mbedtls_ce.c provides entropy (CeGenRandom),
 * the clock and the mutexes. TLS 1.3 needs the PSA crypto core, so call
 * mbedtls_ce_init() (which runs psa_crypto_init) once before anything else.
 * Selected with -DMBEDTLS_CONFIG_FILE='"mbedtls_config_ce.h"'.
 */
#ifndef MBEDTLS_CONFIG_CE_H
#define MBEDTLS_CONFIG_CE_H

/* platform */
#define MBEDTLS_PLATFORM_C                 /* required on mingw (snprintf) */
#define MBEDTLS_PLATFORM_MS_TIME_ALT       /* mbedtls_ms_time(): GetTickCount */
#define MBEDTLS_PLATFORM_GMTIME_R_ALT      /* gmtime(), no gmtime_s on CE */
#define MBEDTLS_PLATFORM_ZEROIZE_ALT       /* no SecureZeroMemory in CeGCC headers */
#define MBEDTLS_HAVE_TIME                  /* time() from the mingw CRT */
#define MBEDTLS_HAVE_TIME_DATE             /* certificate validity checks */
#define MBEDTLS_HAVE_ASM                   /* ARM umlal in bignum */
#define MBEDTLS_NO_PLATFORM_ENTROPY        /* no /dev/urandom, no CryptoAPI header */
#define MBEDTLS_ENTROPY_HARDWARE_ALT       /* mbedtls_hardware_poll() -> CeGenRandom */
#define MBEDTLS_THREADING_C                /* several connections on several threads */
#define MBEDTLS_THREADING_ALT              /* CE critical sections: threading_alt.h, mbedtls_ce.c */
#define MBEDTLS_ERROR_C                    /* mbedtls_strerror for diagnostics */
#define MBEDTLS_DEBUG_C                    /* optional handshake tracing */

/* crypto */
#define MBEDTLS_AES_C
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CIPHER_MODE_CBC
#define MBEDTLS_CIPHER_PADDING_PKCS7
#define MBEDTLS_MD_C
#define MBEDTLS_SHA1_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_GENPRIME
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECDSA_DETERMINISTIC
#define MBEDTLS_HMAC_DRBG_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_SECP521R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_HKDF_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_PSA_CRYPTO_C               /* TLS 1.3 key schedule and key exchange */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PK_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C

/* X.509 */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT    /* TLS 1.3 servers with RSA certificates sign with PSS */
#define MBEDTLS_X509_CHECK_KEY_USAGE
#define MBEDTLS_X509_CHECK_EXTENDED_KEY_USAGE

/* TLS */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
/* session tickets: a second connection to a server resumes the session and
 * skips the certificate chain, which costs seconds on a 400 MHz ARM11 */
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#define MBEDTLS_KEY_EXCHANGE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_ALPN
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_MAX_FRAGMENT_LENGTH
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_RENEGOTIATION
/* 16 KiB records are the TLS maximum and servers rarely honour the MFL
 * extension; keep the input buffer at full size, the output can be smaller. */
#define MBEDTLS_SSL_IN_CONTENT_LEN  16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 4096

#endif /* MBEDTLS_CONFIG_CE_H */
