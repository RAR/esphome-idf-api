#include "ea_noise.h"

#include <string.h>

#include "ea_crypto.h"

int ea_base64_decode(const char *in, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (; *in && *in != '='; in++) {
        char c = *in;
        uint32_t v;
        if (c >= 'A' && c <= 'Z') {
            v = (uint32_t)(c - 'A');
        } else if (c >= 'a' && c <= 'z') {
            v = (uint32_t)(c - 'a') + 26;
        } else if (c >= '0' && c <= '9') {
            v = (uint32_t)(c - '0') + 52;
        } else if (c == '+') {
            v = 62;
        } else if (c == '/') {
            v = 63;
        } else {
            return -1;
        }
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) {
                return -1;
            }
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    for (; *in; in++) {
        if (*in != '=') {
            return -1;
        }
    }
    return (int)n;
}

static int hmac(const uint8_t key[32], const uint8_t *a, size_t a_len, const uint8_t *b, size_t b_len,
                uint8_t out[32])
{
    uint8_t pad[64];
    uint8_t inner[32];
    memset(pad, 0x36, sizeof(pad));
    for (int i = 0; i < 32; i++) {
        pad[i] ^= key[i];
    }
    ea_span_t in[3] = { { pad, sizeof(pad) }, { a, a_len }, { b, b_len } };
    if (ea_crypto_sha256(in, 3, inner) != 0) {
        return -1;
    }
    memset(pad, 0x5c, sizeof(pad));
    for (int i = 0; i < 32; i++) {
        pad[i] ^= key[i];
    }
    ea_span_t outer[2] = { { pad, sizeof(pad) }, { inner, sizeof(inner) } };
    return ea_crypto_sha256(outer, 2, out);
}

/* Noise HKDF: up to three 32-byte outputs; unused outputs may be NULL. */
static int hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t ikm_len, uint8_t *o1, uint8_t *o2, uint8_t *o3)
{
    uint8_t temp[32], t1[32], t2[32];
    static const uint8_t one = 1, two = 2, three = 3;
    if (hmac(ck, ikm, ikm_len, NULL, 0, temp) != 0 || hmac(temp, &one, 1, NULL, 0, t1) != 0) {
        return -1;
    }
    if (o2 || o3) {
        if (hmac(temp, t1, 32, &two, 1, t2) != 0) {
            return -1;
        }
    }
    if (o3 && hmac(temp, t2, 32, &three, 1, o3) != 0) {
        return -1;
    }
    memcpy(o1, t1, 32);
    if (o2) {
        memcpy(o2, t2, 32);
    }
    return 0;
}

static int mix_hash(uint8_t h[32], const uint8_t *data, size_t len)
{
    ea_span_t in[2] = { { h, 32 }, { data, len } };
    return ea_crypto_sha256(in, 2, h);
}

static int initial_hash(uint8_t h[32])
{
    /* The protocol name is longer than 32 bytes, so it is hashed. */
    ea_span_t name = { (const uint8_t *)EA_NOISE_PROTOCOL, sizeof(EA_NOISE_PROTOCOL) - 1 };
    return ea_crypto_sha256(&name, 1, h);
}

int ea_noise_prologue(const uint8_t *hello, size_t hello_len, uint8_t h[32])
{
    static const char init[] = "NoiseAPIInit";
    uint8_t len[2] = { (uint8_t)(hello_len >> 8), (uint8_t)hello_len };
    uint8_t p[32];
    ea_span_t in[4] = { { h, 32 }, { (const uint8_t *)init, sizeof(init) - 1 }, { len, 2 }, { hello, hello_len } };
    if (initial_hash(h) != 0 || ea_crypto_sha256(in, 4, p) != 0) {
        return -1;
    }
    memcpy(h, p, 32);
    return 0;
}

int ea_noise_respond(const uint8_t h_prologue[32], const uint8_t psk[32], const uint8_t *msg1, size_t msg1_len,
                     uint8_t msg2[EA_NOISE_MSG2_LEN], uint8_t key_rx[32], uint8_t key_tx[32])
{
    uint8_t h[32], ck[32], k[32], temp[32], e_priv[32], dh[32];
    uint8_t unused;
    int ret = -1;

    if (msg1_len != EA_NOISE_MSG1_LEN || initial_hash(ck) != 0) {
        return -1;
    }
    memcpy(h, h_prologue, 32);
    const uint8_t *re = msg1;

    /* -> psk, e */
    if (hkdf(ck, psk, 32, ck, temp, k) != 0 || mix_hash(h, temp, 32) != 0) { /* psk */
        goto out;
    }
    if (mix_hash(h, re, 32) != 0 || hkdf(ck, re, 32, ck, k, NULL) != 0) { /* e, mixed into the key in psk modes */
        goto out;
    }
    if (ea_crypto_aead_decrypt(k, 0, h, 32, msg1 + 32, EA_AEAD_TAG_LEN, &unused) != 0 ||
        mix_hash(h, msg1 + 32, EA_AEAD_TAG_LEN) != 0) {
        goto out;
    }

    /* <- e, ee */
    if (ea_crypto_x25519_keypair(e_priv, msg2) != 0 || mix_hash(h, msg2, 32) != 0 ||
        hkdf(ck, msg2, 32, ck, k, NULL) != 0) {
        goto out;
    }
    if (ea_crypto_x25519(e_priv, re, dh) != 0 || hkdf(ck, dh, 32, ck, k, NULL) != 0) {
        goto out;
    }
    if (ea_crypto_aead_encrypt(k, 0, h, 32, &unused, 0, msg2 + 32) != 0) {
        goto out;
    }

    /* The initiator sends with the first key, the responder with the second. */
    ret = hkdf(ck, NULL, 0, key_rx, key_tx, NULL);
out:
    memset(k, 0, sizeof(k));
    memset(ck, 0, sizeof(ck));
    memset(e_priv, 0, sizeof(e_priv));
    memset(dh, 0, sizeof(dh));
    memset(temp, 0, sizeof(temp));
    return ret;
}
