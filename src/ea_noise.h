/* Responder side of Noise_NNpsk0_25519_ChaChaPoly_SHA256, as ESPHome uses it. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define EA_NOISE_PROTOCOL "Noise_NNpsk0_25519_ChaChaPoly_SHA256"
#define EA_NOISE_MSG1_LEN 48 /* e, encrypted empty payload */
#define EA_NOISE_MSG2_LEN 48 /* e, encrypted empty payload */

/* Decodes standard base64. Returns the decoded length, or -1 if the input is
 * malformed or does not fit. */
int ea_base64_decode(const char *in, uint8_t *out, size_t cap);

/* Handshake hash after mixing in the prologue, which covers the payload of
 * the client's hello frame. Returns 0 on success. */
int ea_noise_prologue(const uint8_t *hello, size_t hello_len, uint8_t h[32]);

/* Processes the client's handshake message and produces the reply and the
 * two transport keys. Returns -1 if the message does not verify, which is
 * what a wrong pre-shared key looks like. */
int ea_noise_respond(const uint8_t h_prologue[32], const uint8_t psk[32], const uint8_t *msg1, size_t msg1_len,
                     uint8_t msg2[EA_NOISE_MSG2_LEN], uint8_t key_rx[32], uint8_t key_tx[32]);
