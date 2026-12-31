/* Crypto backend for host builds: OpenSSL 3. */
#include "ea_crypto.h"

#include <string.h>

#include <openssl/evp.h>
#include <openssl/rand.h>

int ea_crypto_init(void)
{
    return 0;
}

int ea_crypto_sha256(const ea_span_t *parts, size_t count, uint8_t out[32])
{
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    unsigned int len = 0;
    int ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    for (size_t i = 0; ok && i < count; i++) {
        ok = EVP_DigestUpdate(ctx, parts[i].data, parts[i].len);
    }
    ok = ok && EVP_DigestFinal_ex(ctx, out, &len) && len == 32;
    EVP_MD_CTX_free(ctx);
    return ok ? 0 : -1;
}

int ea_crypto_x25519_keypair(uint8_t priv[32], uint8_t pub[32])
{
    if (RAND_bytes(priv, 32) != 1) {
        return -1;
    }
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, priv, 32);
    size_t len = 32;
    int ok = key && EVP_PKEY_get_raw_public_key(key, pub, &len) && len == 32;
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
}

int ea_crypto_x25519(const uint8_t priv[32], const uint8_t peer_pub[32], uint8_t shared[32])
{
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, priv, 32);
    EVP_PKEY *peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer_pub, 32);
    EVP_PKEY_CTX *ctx = key ? EVP_PKEY_CTX_new(key, NULL) : NULL;
    size_t len = 32;
    int ok = ctx && peer && EVP_PKEY_derive_init(ctx) > 0 && EVP_PKEY_derive_set_peer(ctx, peer) > 0 &&
             EVP_PKEY_derive(ctx, shared, &len) > 0 && len == 32;
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(peer);
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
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
    uint8_t iv[12];
    uint8_t unused[1];
    int n = 0;
    make_nonce(iv, nonce);
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int ok = ctx && EVP_EncryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, key, iv);
    if (ok && ad_len) {
        ok = EVP_EncryptUpdate(ctx, NULL, &n, ad, (int)ad_len);
    }
    if (ok && len) {
        ok = EVP_EncryptUpdate(ctx, out, &n, in, (int)len);
    }
    ok = ok && EVP_EncryptFinal_ex(ctx, unused, &n) &&
         EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, EA_AEAD_TAG_LEN, out + len);
    EVP_CIPHER_CTX_free(ctx);
    return ok ? 0 : -1;
}

int ea_crypto_aead_decrypt(const uint8_t key[32], uint64_t nonce, const uint8_t *ad, size_t ad_len,
                           const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t iv[12];
    uint8_t unused[1];
    int n = 0;
    if (len < EA_AEAD_TAG_LEN) {
        return -1;
    }
    size_t plain_len = len - EA_AEAD_TAG_LEN;
    make_nonce(iv, nonce);
    EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
    int ok = ctx && EVP_DecryptInit_ex(ctx, EVP_chacha20_poly1305(), NULL, key, iv);
    if (ok && ad_len) {
        ok = EVP_DecryptUpdate(ctx, NULL, &n, ad, (int)ad_len);
    }
    if (ok && plain_len) {
        ok = EVP_DecryptUpdate(ctx, out, &n, in, (int)plain_len);
    }
    ok = ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, EA_AEAD_TAG_LEN, (void *)(in + plain_len)) &&
         EVP_DecryptFinal_ex(ctx, unused, &n) > 0;
    EVP_CIPHER_CTX_free(ctx);
    return ok ? 0 : -1;
}
