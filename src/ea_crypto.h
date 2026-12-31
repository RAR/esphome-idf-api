/* Crypto primitives needed by the Noise transport. One backend per platform:
 * ea_crypto_psa.c (PSA Crypto, as shipped in ESP-IDF's mbedtls) or
 * ea_crypto_openssl.c (host builds). Every function returns 0 on success. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define EA_AEAD_TAG_LEN 16

typedef struct {
    const uint8_t *data;
    size_t len;
} ea_span_t;

int ea_crypto_init(void);

/* SHA-256 over the concatenation of the given parts. */
int ea_crypto_sha256(const ea_span_t *parts, size_t count, uint8_t out[32]);

int ea_crypto_x25519_keypair(uint8_t priv[32], uint8_t pub[32]);
int ea_crypto_x25519(const uint8_t priv[32], const uint8_t peer_pub[32], uint8_t shared[32]);

/* ChaCha20-Poly1305 with the Noise nonce layout: four zero bytes followed by
 * the 64-bit counter, little endian. in and out must not overlap.
 * Encrypt writes len + EA_AEAD_TAG_LEN bytes. Decrypt takes ciphertext and tag
 * (len >= EA_AEAD_TAG_LEN), writes len - EA_AEAD_TAG_LEN bytes and fails if
 * the tag does not verify. */
int ea_crypto_aead_encrypt(const uint8_t key[32], uint64_t nonce, const uint8_t *ad, size_t ad_len,
                           const uint8_t *in, size_t len, uint8_t *out);
int ea_crypto_aead_decrypt(const uint8_t key[32], uint64_t nonce, const uint8_t *ad, size_t ad_len,
                           const uint8_t *in, size_t len, uint8_t *out);
