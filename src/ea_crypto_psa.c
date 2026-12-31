/* Crypto backend for ESP-IDF: PSA Crypto from mbedtls. */
#include "ea_crypto.h"

#include <string.h>

#include "psa/crypto.h"

int ea_crypto_init(void)
{
    return psa_crypto_init() == PSA_SUCCESS ? 0 : -1;
}

int ea_crypto_sha256(const ea_span_t *parts, size_t count, uint8_t out[32])
{
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    size_t out_len = 0;
    psa_status_t status = psa_hash_setup(&op, PSA_ALG_SHA_256);
    for (size_t i = 0; status == PSA_SUCCESS && i < count; i++) {
        if (parts[i].len) {
            status = psa_hash_update(&op, parts[i].data, parts[i].len);
        }
    }
    if (status == PSA_SUCCESS) {
        status = psa_hash_finish(&op, out, 32, &out_len);
    }
    if (status != PSA_SUCCESS) {
        psa_hash_abort(&op);
        return -1;
    }
    return out_len == 32 ? 0 : -1;
}

static psa_status_t import_x25519(const uint8_t priv[32], psa_key_id_t *key)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_MONTGOMERY));
    psa_set_key_bits(&attr, 255);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
    return psa_import_key(&attr, priv, 32, key);
}

int ea_crypto_x25519_keypair(uint8_t priv[32], uint8_t pub[32])
{
    psa_key_id_t key;
    size_t len = 0;
    if (psa_generate_random(priv, 32) != PSA_SUCCESS || import_x25519(priv, &key) != PSA_SUCCESS) {
        return -1;
    }
    psa_status_t status = psa_export_public_key(key, pub, 32, &len);
    psa_destroy_key(key);
    return status == PSA_SUCCESS && len == 32 ? 0 : -1;
}

int ea_crypto_x25519(const uint8_t priv[32], const uint8_t peer_pub[32], uint8_t shared[32])
{
    psa_key_id_t key;
    size_t len = 0;
    if (import_x25519(priv, &key) != PSA_SUCCESS) {
        return -1;
    }
    psa_status_t status = psa_raw_key_agreement(PSA_ALG_ECDH, key, peer_pub, 32, shared, 32, &len);
    psa_destroy_key(key);
    return status == PSA_SUCCESS && len == 32 ? 0 : -1;
}

static psa_status_t import_chacha(const uint8_t key[32], psa_key_usage_t usage, psa_key_id_t *id)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_CHACHA20);
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, usage);
    psa_set_key_algorithm(&attr, PSA_ALG_CHACHA20_POLY1305);
    return psa_import_key(&attr, key, 32, id);
}

static void make_nonce(uint8_t out[12], uint64_t nonce)
{
    memset(out, 0, 4);
    for (int i = 0; i < 8; i++) {
        out[4 + i] = (uint8_t)(nonce >> (8 * i));
    }
}

int ea_crypto_aead_encrypt(const uint8_t key[32], uint64_t nonce, const uint8_t *ad, size_t ad_len,
                           const uint8_t *in, size_t len, uint8_t *out)
{
    psa_key_id_t id;
    uint8_t iv[12];
    size_t out_len = 0;
    make_nonce(iv, nonce);
    if (import_chacha(key, PSA_KEY_USAGE_ENCRYPT, &id) != PSA_SUCCESS) {
        return -1;
    }
    psa_status_t status = psa_aead_encrypt(id, PSA_ALG_CHACHA20_POLY1305, iv, sizeof(iv), ad, ad_len, in, len, out,
                                           len + EA_AEAD_TAG_LEN, &out_len);
    psa_destroy_key(id);
    return status == PSA_SUCCESS && out_len == len + EA_AEAD_TAG_LEN ? 0 : -1;
}

int ea_crypto_aead_decrypt(const uint8_t key[32], uint64_t nonce, const uint8_t *ad, size_t ad_len,
                           const uint8_t *in, size_t len, uint8_t *out)
{
    psa_key_id_t id;
    uint8_t iv[12];
    uint8_t dummy;
    size_t out_len = 0;
    if (len < EA_AEAD_TAG_LEN) {
        return -1;
    }
    make_nonce(iv, nonce);
    if (import_chacha(key, PSA_KEY_USAGE_DECRYPT, &id) != PSA_SUCCESS) {
        return -1;
    }
    size_t plain_len = len - EA_AEAD_TAG_LEN;
    /* PSA rejects a zero-size output buffer on some versions even when no
     * plaintext is expected, so give it somewhere to point. */
    psa_status_t status = psa_aead_decrypt(id, PSA_ALG_CHACHA20_POLY1305, iv, sizeof(iv), ad, ad_len, in, len,
                                           plain_len ? out : &dummy, plain_len ? plain_len : 1, &out_len);
    psa_destroy_key(id);
    return status == PSA_SUCCESS && out_len == plain_len ? 0 : -1;
}
