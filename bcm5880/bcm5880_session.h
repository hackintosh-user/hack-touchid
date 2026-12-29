#ifndef BCM5880_SESSION_H
#define BCM5880_SESSION_H

#include <stddef.h>
#include <stdint.h>

/* Builds one encrypted command into out. Returns its length, or 0 on failure. */
size_t bcm5880_secure_envelope(uint32_t cmd_word, const uint8_t *data, size_t data_len,
                               const uint8_t aes_key[16], uint32_t handle, uint32_t hmac_seq,
                               const uint8_t iv[16], uint8_t *out, size_t out_max);

/* Tester tool: handshake, then open one session. Nothing is enrolled, stored
 * or deleted. Returns 0 on success, 1 on failure, 2 if the sensor is absent. */
int bcm5880_session_run(int debug);

#endif
