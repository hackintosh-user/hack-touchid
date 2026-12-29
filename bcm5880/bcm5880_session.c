/*
 * bcm5880_session.c
 *
 * Encrypted session for the Broadcom BCM5880 / Dell ControlVault2
 * (0a5c:5834). Ported from Amos Lobianco's MIT licensed
 * github.com/Amossella/controlvault-fingerprint-macos
 * (tools/secure.py, tools/cvcrypto.py, controlvault/controlvault.py),
 * Copyright (c) 2026 Amos Lobianco.
 *
 * Handshake: the reader sends an RSA-2048 public key and a nonce, the host
 * sends its own nonce, then the same nonce RSA encrypted. Both sides derive
 * an AES-128 key from the two nonces. Numbers are little endian on the wire.
 */
#include <stdio.h>
#include <string.h>
#include <libusb.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "bcm5880_session.h"

#define VID        0x0a5c
#define PID        0x5834
#define EP_OUT     0x01
#define EP_IN      0x81
#define EP_INT     0x85
#define TIMEOUT_MS 5000
#define HDR_LEN    44
#define BUF_LEN    4096

#define CMD_INIT     0x00400082u
#define CMD_PUBKEY   0x00410023u
#define CMD_HOSTKEY  0x00410024u
#define CMD_OPEN     0x02410002u

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Header: seq, total, command, counter, handle, status, 16 bytes (the IV for
 * encrypted commands), data length. */
static void header(uint8_t *h, uint32_t total, uint32_t cmd, uint32_t handle,
                   const uint8_t *iv, size_t data_len) {
    memset(h, 0, HDR_LEN);
    put32(h, 1);
    put32(h + 4, total);
    put32(h + 8, cmd);
    put32(h + 12, cmd == CMD_INIT ? 1 : 2);
    put32(h + 16, handle);
    if (iv) memcpy(h + 24, iv, 16);
    put32(h + 40, (uint32_t)data_len);
}

static int aes_cbc(int enc, const uint8_t *key, const uint8_t *iv,
                   const uint8_t *in, size_t len, uint8_t *out) {
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int n = 0, last = 0, ok = 0;
    if (!c) return 0;
    if (EVP_CipherInit_ex(c, EVP_aes_128_cbc(), NULL, key, iv, enc) == 1) {
        EVP_CIPHER_CTX_set_padding(c, 0);
        ok = EVP_CipherUpdate(c, out, &n, in, (int)len) == 1 &&
             EVP_CipherFinal_ex(c, out + n, &last) == 1;
    }
    EVP_CIPHER_CTX_free(c);
    return ok;
}

size_t bcm5880_secure_envelope(uint32_t cmd_word, const uint8_t *data, size_t data_len,
                               const uint8_t aes_key[16], uint32_t handle, uint32_t hmac_seq,
                               const uint8_t iv[16], uint8_t *out, size_t out_max) {
    static const char blob[] = "CV secure session blob"; /* the NUL is hashed too */
    uint8_t mac_key[SHA_DIGEST_LENGTH], msg[HDR_LEN + 1024 + 4], plain[1024 + 64];
    unsigned int mac_len = 0;

    if (data_len > 1024) return 0;
    size_t body = (data_len + SHA_DIGEST_LENGTH + 15) & ~(size_t)15;
    size_t ct_len = body + 16, total = HDR_LEN + ct_len;
    if (total > out_max) return 0;
    header(out, (uint32_t)total, cmd_word, handle, iv, data_len);

    SHA1((const uint8_t *)blob, sizeof(blob), mac_key);
    memcpy(msg, out, HDR_LEN);
    memcpy(msg + HDR_LEN, data, data_len);
    put32(msg + HDR_LEN + data_len, hmac_seq);

    memset(plain, 0, sizeof(plain));
    memcpy(plain, data, data_len);
    if (!HMAC(EVP_sha1(), mac_key, sizeof(mac_key), msg, HDR_LEN + data_len + 4,
              plain + data_len, &mac_len))
        return 0;
    memset(plain + body, 16, 16); /* PKCS7 block */
    return aes_cbc(1, aes_key, iv, plain, ct_len, out + HDR_LEN) ? total : 0;
}

/* RSA PKCS#1 v1.5 with a little endian modulus and result. */
static int rsa_encrypt_le(const uint8_t *msg, size_t len, const uint8_t mod_le[256],
                          uint8_t out_le[256]) {
    uint8_t em[256];
    size_t ps = sizeof(em) - 3 - len;
    em[0] = 0;
    em[1] = 2;
    for (size_t i = 0; i < ps; i++) {
        do {
            if (RAND_bytes(&em[2 + i], 1) != 1) return 0;
        } while (em[2 + i] == 0);
    }
    em[2 + ps] = 0;
    memcpy(em + 3 + ps, msg, len);

    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *n = BN_lebin2bn(mod_le, 256, NULL), *m = BN_bin2bn(em, sizeof(em), NULL);
    BIGNUM *e = BN_new(), *c = BN_new();
    int ok = ctx && n && m && e && c && BN_num_bits(n) >= 2000 && BN_set_word(e, 65537) &&
             BN_mod_exp(c, m, e, n, ctx) && BN_bn2lebinpad(c, out_le, 256) == 256;
    BN_free(n);
    BN_free(m);
    BN_free(e);
    BN_free(c);
    BN_CTX_free(ctx);
    return ok;
}

/* Write a command, read the notification, read the reply. */
static int transact(libusb_device_handle *h, const uint8_t *cmd, size_t len,
                    uint8_t *rsp, int debug) {
    uint8_t notif[16];
    int n = 0, got = 0, want = 512;

    int r = libusb_bulk_transfer(h, EP_OUT, (uint8_t *)cmd, (int)len, &n, TIMEOUT_MS);
    if (r != 0) {
        printf("write failed: %s\n", libusb_error_name(r));
        return -1;
    }
    if (libusb_interrupt_transfer(h, EP_INT, notif, sizeof(notif), &got, TIMEOUT_MS) == 0 &&
        got >= 8)
        want = (int)get32(notif + 4);
    if (want < 64) want = 64;
    if (want > BUF_LEN) want = BUF_LEN;
    r = libusb_bulk_transfer(h, EP_IN, rsp, want, &n, TIMEOUT_MS);
    if (r != 0 || n < 24) {
        printf("read failed: %s (%d bytes)\n", libusb_error_name(r), n);
        return -1;
    }
    printf("  command 0x%08x: %d bytes back, status 0x%08x\n", get32(cmd + 8), n, get32(rsp + 20));
    if (debug) {
        for (int i = 0; i < n; i++) printf("%02x%s", rsp[i], (i % 32 == 31) ? "\n" : " ");
        printf("\n");
    }
    return n;
}

static int plain_cmd(libusb_device_handle *h, uint32_t cmd, uint32_t handle,
                     const uint8_t *data, size_t len, uint8_t *rsp, int debug) {
    uint8_t pkt[HDR_LEN + 256];
    if (len > 256) return -1;
    header(pkt, (uint32_t)(HDR_LEN + len), cmd, handle, NULL, len);
    memcpy(pkt + HDR_LEN, data, len);
    int n = transact(h, pkt, HDR_LEN + len, rsp, debug);
    return (n >= HDR_LEN && get32(rsp + 20) == 0) ? n : -1;
}

static int run(libusb_device_handle *h, int debug) {
    static const uint8_t init_data[12] = { 0,0,0,0, 4,0,0,0, 0,0,0,0 };
    static const uint8_t open_data[36] = {
        0,0,0,0, 4,0,0,0, 0x4d,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0 };
    static uint8_t rsp[BUF_LEN];
    uint8_t nonces[40], nonce_cmd[24] = { 0 }, enc[256], digest[SHA_DIGEST_LENGTH], iv[16], pkt[256];
    uint8_t *dev_nonce = nonces, *host_nonce = nonces + 20;

    printf("init\n");
    if (plain_cmd(h, CMD_INIT, 0, init_data, sizeof(init_data), rsp, debug) < 0) return 1;

    printf("asking for the public key\n");
    if (RAND_bytes(host_nonce, 20) != 1) return 1;
    memcpy(nonce_cmd, host_nonce, 20);
    int n = plain_cmd(h, CMD_PUBKEY, 0, nonce_cmd, sizeof(nonce_cmd), rsp, debug);
    if (n < HDR_LEN + 316) {
        printf("no usable public key in the reply\n");
        return 1;
    }
    uint32_t handle = get32(rsp + 16);
    memcpy(dev_nonce, rsp + HDR_LEN + 296, 20);
    if (!rsa_encrypt_le(host_nonce, 20, rsp + HDR_LEN, enc)) {
        printf("RSA step failed\n");
        return 1;
    }
    printf("sending the encrypted host nonce\n");
    if (plain_cmd(h, CMD_HOSTKEY, handle, enc, sizeof(enc), rsp, debug) < 0) return 1;

    SHA1(nonces, sizeof(nonces), digest); /* first 16 bytes are the AES key */

    printf("opening an encrypted session\n");
    if (RAND_bytes(iv, sizeof(iv)) != 1) return 1;
    size_t len = bcm5880_secure_envelope(CMD_OPEN, open_data, sizeof(open_data), digest,
                                         handle, 0, iv, pkt, sizeof(pkt));
    n = len ? transact(h, pkt, len, rsp, debug) : -1;
    if (n < HDR_LEN + 16 || (n - HDR_LEN) % 16 != 0 || get32(rsp + 20) != 0) return 1;

    static uint8_t plain[BUF_LEN];
    if (!aes_cbc(0, digest, rsp + 24, rsp + HDR_LEN, (size_t)(n - HDR_LEN), plain) ||
        get32(rsp + 40) < 12 || n - HDR_LEN < 12)
        return 1;
    printf("session handle: 0x%08x\n", get32(plain + 8));
    return get32(plain + 8) ? 0 : 1;
}

int bcm5880_session_run(int debug) {
    libusb_context *ctx = NULL;
    printf("BCM5880 session test (nothing is stored on the reader)\n");
    if (libusb_init(&ctx) < 0) return 1;
    libusb_device_handle *h = libusb_open_device_with_vid_pid(ctx, VID, PID);
    if (!h) {
        printf("sensor 0a5c:5834 not found (run with sudo)\n");
        libusb_exit(ctx);
        return 2;
    }
    int result = 1;
    int r = libusb_claim_interface(h, 0);
    printf("claim interface 0: %s\n", libusb_error_name(r));
    if (r == 0) {
        result = run(h, debug);
        libusb_release_interface(h, 0);
    }
    libusb_close(h);
    libusb_exit(ctx);
    printf("result: %s\n", result == 0 ? "session opened" : "FAILED, send this whole output");
    return result;
}
