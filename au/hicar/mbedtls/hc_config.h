/* mbedtls 3.6.2 configuration for hicar-probe: only what HiChain pairing needs (3072-bit
 * modular exponentiation and 25519 field arithmetic on mbedtls_mpi, SHA-256/512, HMAC,
 * HKDF, AES-128-GCM, AES-128-CTR). No entropy, no PSA, no TLS: the probe draws random bytes from
 * /dev/urandom itself. Selected with -DMBEDTLS_CONFIG_FILE="hc_config.h". */
#ifndef HC_MBEDTLS_CONFIG_H
#define HC_MBEDTLS_CONFIG_H
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_HKDF_C
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_CIPHER_MODE_CTR   /* DMSDP control channel (probe 9) */
#endif
