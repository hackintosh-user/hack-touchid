#ifndef FPC_SESSION_H
#define FPC_SESSION_H

#include <stddef.h>
#include <stdint.h>

/* The host is the TLS server, the sensor is the client. */
typedef struct {
    /* Sends bytes to the peer. Returns 0 on success. */
    int (*send)(void *ctx, const uint8_t *data, size_t len);
    /* Receives some bytes. Returns the count, 0 if none yet, -1 on error. */
    int (*recv)(void *ctx, uint8_t *data, size_t max);
    void *ctx;
} fpc_io_t;

/* TLS 1.2 PSK-AES128-CBC-SHA256 handshake. Returns 0 on success. */
int fpc_tls_accept(const fpc_io_t *io, const uint8_t *psk, size_t psk_len);

/* Tester tool: init, unwrap the key, TLS handshake. Nothing is stored on the
 * sensor. Returns 0 on success, 1 on failure, 2 if the sensor is absent. */
int fpc_session_run(int debug);

#endif
