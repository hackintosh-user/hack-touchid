/*
 * fpc_session.c
 *
 * Session setup for the FPC1022 (10a5:9200). Ported to libusb and OpenSSL
 * from src/fpccap.c in github.com/CPAht/macOS-FPC-Fingerprint (MIT),
 * Copyright (c) 2026 CPAht.
 *
 * The sensor hands out its TLS pre-shared key wrapped with two constants,
 * then connects as a TLS client. Its TLS bytes arrive as events on EP 0x82
 * and ours go out in control transfers.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <libusb.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include "fpc_session.h"

#define VID 0x10a5
#define PID 0x9200
#define EP_IN 0x82

#define CMD_INIT      0x01
#define CMD_TLS_INIT  0x05
#define CMD_TLS_DATA  0x06
#define CMD_S_STATE   0x08
#define CMD_TLS_KEY   0x0B
#define CMD_GET_STATE 0x50

#define EVT_INIT_RESULT 0x02
#define EVT_TLS         0x05
#define KEY_MAGIC       0x0DEC0DEDu
#define EVT_HDR         12
#define BUF             8192

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- TLS ---------------------------------------------------------------- */

typedef struct {
    const fpc_io_t *io;
    uint8_t raw[2 * BUF]; size_t raw_len;  /* unparsed record bytes */
    uint8_t in[BUF];      size_t in_len;   /* handshake plaintext */
    uint8_t log[BUF];     size_t log_len;  /* handshake transcript */
    uint8_t cmac[32], smac[32], ckey[16], skey[16];
    int enc_read, have_keys, failed;
} tls_t;

static void mac_record(const uint8_t *key, uint8_t seq, uint8_t type,
                       const uint8_t *data, size_t len, uint8_t out[32]) {
    uint8_t msg[13 + 256] = { 0 };
    unsigned int n = 0;
    msg[7] = seq;
    msg[8] = type;
    msg[9] = 3; msg[10] = 3;
    msg[11] = (uint8_t)(len >> 8); msg[12] = (uint8_t)len;
    memcpy(msg + 13, data, len);
    HMAC(EVP_sha256(), key, 32, msg, 13 + len, out, &n);
}

static int aes_cbc(int enc, const EVP_CIPHER *cipher, const uint8_t *key, const uint8_t *iv,
                   const uint8_t *in, size_t len, uint8_t *out) {
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int n = 0, last = 0, ok = 0;
    if (!c) return 0;
    if (EVP_CipherInit_ex(c, cipher, NULL, key, iv, enc) == 1) {
        EVP_CIPHER_CTX_set_padding(c, 0);
        ok = EVP_CipherUpdate(c, out, &n, in, (int)len) == 1 &&
             EVP_CipherFinal_ex(c, out + n, &last) == 1;
    }
    EVP_CIPHER_CTX_free(c);
    return ok;
}

/* Sends one record of at most 64 bytes. encrypted is only used for our
 * Finished message, the first record under the new keys (sequence 0). */
static int send_record(tls_t *t, uint8_t type, const uint8_t *data, size_t len, int encrypted) {
    uint8_t rec[5 + 16 + 128], plain[128];
    size_t n = len;
    if (len > 64) return -1;
    if (encrypted) {
        size_t used = len + 32, pad = 16 - used % 16;
        memcpy(plain, data, len);
        mac_record(t->smac, 0, type, data, len, plain + len);
        memset(plain + used, (int)pad - 1, pad);
        if (RAND_bytes(rec + 5, 16) != 1 ||
            !aes_cbc(1, EVP_aes_128_cbc(), t->skey, rec + 5, plain, used + pad, rec + 21))
            return -1;
        n = 16 + used + pad;
    } else {
        memcpy(rec + 5, data, len);
    }
    rec[0] = type; rec[1] = 3; rec[2] = 3;
    rec[3] = (uint8_t)(n >> 8); rec[4] = (uint8_t)n;
    return t->io->send(t->io->ctx, rec, 5 + n);
}

/* Turns complete records in raw into handshake plaintext. */
static void parse_records(tls_t *t) {
    static uint8_t plain[BUF];
    while (t->raw_len >= 5 && !t->failed) {
        uint8_t type = t->raw[0];
        size_t len = (size_t)t->raw[3] << 8 | t->raw[4];
        const uint8_t *p = t->raw + 5;
        if (len > BUF) { t->failed = 1; return; }
        if (t->raw_len < 5 + len) return;
        /* The Finished can arrive before the keys exist: leave it queued. */
        if (type != 20 && t->enc_read && !t->have_keys) return;

        if (type == 20) {
            t->enc_read = 1;
        } else if (type != 22) {
            printf("unexpected TLS record type %u\n", type);
            t->failed = 1;
        } else if (!t->enc_read) {
            if (t->in_len + len > BUF) t->failed = 1;
            else { memcpy(t->in + t->in_len, p, len); t->in_len += len; }
        } else {
            /* The only encrypted record here is the client's Finished. */
            uint8_t mac[32];
            if (len < 64 || len % 16 || len > 16 + 256 ||
                !aes_cbc(0, EVP_aes_128_cbc(), t->ckey, p, p + 16, len - 16, plain)) {
                t->failed = 1;
                return;
            }
            size_t m = len - 16, pad = (size_t)plain[m - 1] + 1;
            if (pad + 32 > m || m - pad - 32 > 64) { t->failed = 1; return; }
            size_t content = m - pad - 32;
            mac_record(t->cmac, 0, type, plain, content, mac);
            if (memcmp(mac, plain + content, 32) != 0 || t->in_len + content > BUF) {
                printf("TLS record check failed (wrong key?)\n");
                t->failed = 1;
                return;
            }
            memcpy(t->in + t->in_len, plain, content);
            t->in_len += content;
        }
        memmove(t->raw, t->raw + 5 + len, t->raw_len - 5 - len);
        t->raw_len -= 5 + len;
    }
}

/* Takes the next handshake message (and adds it to the transcript). */
static int next_message(tls_t *t, uint8_t type, uint8_t *out, size_t out_max, size_t *out_len) {
    time_t start = time(NULL);
    for (;;) {
        parse_records(t);
        if (t->in_len >= 4) {
            size_t len = 4 + ((size_t)t->in[1] << 16 | (size_t)t->in[2] << 8 | t->in[3]);
            if (len > BUF) return -1;
            if (t->in_len >= len) {
                if (t->in[0] != type || len > out_max || t->log_len + len > BUF) return -1;
                memcpy(out, t->in, len);
                memcpy(t->log + t->log_len, t->in, len);
                t->log_len += len;
                memmove(t->in, t->in + len, t->in_len - len);
                t->in_len -= len;
                *out_len = len;
                return 0;
            }
        }
        if (t->failed || time(NULL) - start > 6) return -1;
        int n = t->io->recv(t->io->ctx, t->raw + t->raw_len, sizeof(t->raw) - t->raw_len);
        if (n < 0) return -1;
        t->raw_len += (size_t)n;
    }
}

/* TLS 1.2 PRF (P_SHA256). */
static void prf(const uint8_t *secret, size_t secret_len, const char *label,
                const uint8_t *seed, size_t seed_len, uint8_t *out, size_t out_len) {
    uint8_t ls[128], a[32], msg[32 + 128], block[32];
    size_t l = strlen(label), ls_len = l + seed_len, done = 0;
    unsigned int n = 0;
    memcpy(ls, label, l);
    memcpy(ls + l, seed, seed_len);
    HMAC(EVP_sha256(), secret, (int)secret_len, ls, ls_len, a, &n);
    while (done < out_len) {
        memcpy(msg, a, 32);
        memcpy(msg + 32, ls, ls_len);
        HMAC(EVP_sha256(), secret, (int)secret_len, msg, 32 + ls_len, block, &n);
        size_t take = out_len - done < 32 ? out_len - done : 32;
        memcpy(out + done, block, take);
        done += take;
        HMAC(EVP_sha256(), secret, (int)secret_len, a, 32, block, &n);
        memcpy(a, block, 32);
    }
}

int fpc_tls_accept(const fpc_io_t *io, const uint8_t *psk, size_t psk_len) {
    static tls_t t;
    uint8_t msg[2048], client_random[32], seed[64], hash[32], master[48], kb[96];
    uint8_t premaster[4 + 2 * 64], verify[12], finished[16] = { 20, 0, 0, 12 };
    size_t len = 0;

    memset(&t, 0, sizeof(t));
    t.io = io;
    if (!psk_len || psk_len > 64) return -1;

    if (next_message(&t, 1, msg, sizeof(msg), &len) != 0 || len < 38) {
        printf("no ClientHello\n");
        return -1;
    }
    memcpy(client_random, msg + 6, 32);

    uint8_t hello[42] = { 2, 0, 0, 38, 3, 3 };
    if (RAND_bytes(hello + 6, 32) != 1) return -1;
    hello[38] = 0;                   /* no session id */
    hello[39] = 0x00; hello[40] = 0xAE; /* PSK-AES128-CBC-SHA256 */
    hello[41] = 0;                   /* no compression */
    static const uint8_t done_msg[4] = { 14, 0, 0, 0 };
    memcpy(t.log + t.log_len, hello, sizeof(hello)); t.log_len += sizeof(hello);
    memcpy(t.log + t.log_len, done_msg, 4); t.log_len += 4;
    if (send_record(&t, 22, hello, sizeof(hello), 0) != 0 ||
        send_record(&t, 22, done_msg, 4, 0) != 0) return -1;

    if (next_message(&t, 16, msg, sizeof(msg), &len) != 0) {
        printf("no ClientKeyExchange\n");
        return -1;
    }

    /* RFC 4279: len, zeros, len, key */
    memset(premaster, 0, sizeof(premaster));
    premaster[1] = (uint8_t)psk_len;
    premaster[3 + psk_len] = (uint8_t)psk_len;
    memcpy(premaster + 4 + psk_len, psk, psk_len);
    memcpy(seed, client_random, 32);
    memcpy(seed + 32, hello + 6, 32);
    prf(premaster, 4 + 2 * psk_len, "master secret", seed, 64, master, sizeof(master));
    memcpy(seed, hello + 6, 32);
    memcpy(seed + 32, client_random, 32);
    prf(master, sizeof(master), "key expansion", seed, 64, kb, sizeof(kb));
    memcpy(t.cmac, kb, 32);
    memcpy(t.smac, kb + 32, 32);
    memcpy(t.ckey, kb + 64, 16);
    memcpy(t.skey, kb + 80, 16);
    t.have_keys = 1;

    SHA256(t.log, t.log_len, hash);
    prf(master, sizeof(master), "client finished", hash, 32, verify, sizeof(verify));
    if (next_message(&t, 20, msg, sizeof(msg), &len) != 0 || len != 16 ||
        memcmp(msg + 4, verify, 12) != 0) {
        printf("client Finished missing or wrong\n");
        return -1;
    }

    static const uint8_t ccs = 1;
    SHA256(t.log, t.log_len, hash);
    prf(master, sizeof(master), "server finished", hash, 32, finished + 4, 12);
    if (send_record(&t, 20, &ccs, 1, 0) != 0 ||
        send_record(&t, 22, finished, sizeof(finished), 1) != 0) return -1;
    return 0;
}

/* ---- USB ---------------------------------------------------------------- */

typedef struct {
    libusb_device_handle *h;
    uint8_t ev[BUF];
    size_t len;
    int debug;
} usb_t;

static int ctrl_out(usb_t *u, uint8_t req, uint16_t value, const uint8_t *data, uint16_t len) {
    int r = libusb_control_transfer(u->h, 0x40, req, value, 0, (uint8_t *)data, len, 2000);
    if (r != len) {
        printf("control 0x%02x failed: %s\n", req, libusb_error_name(r));
        return -1;
    }
    return 0;
}

/* One event: code and total length (both big endian), 4 more bytes, payload.
 * Returns the payload length, or -1 if no complete event arrived in time. */
static int read_event(usb_t *u, uint32_t *code, uint8_t *payload, size_t max) {
    for (;;) {
        if (u->len >= EVT_HDR) {
            size_t total = be32(u->ev + 4);
            if (total < EVT_HDR || total > BUF) { u->len = 0; return -1; }
            if (u->len >= total) {
                size_t n = total - EVT_HDR;
                if (n > max) return -1;
                *code = be32(u->ev);
                memcpy(payload, u->ev + EVT_HDR, n);
                memmove(u->ev, u->ev + total, u->len - total);
                u->len -= total;
                if (u->debug) printf("  event 0x%02x, %zu bytes\n", *code, n);
                return (int)n;
            }
        }
        uint8_t tmp[4096];
        int got = 0;
        int r = libusb_bulk_transfer(u->h, EP_IN, tmp, sizeof(tmp), &got, 500);
        if (got <= 0 || (r != 0 && r != LIBUSB_ERROR_TIMEOUT)) return -1;
        if (u->len + (size_t)got > BUF) { u->len = 0; return -1; }
        memcpy(u->ev + u->len, tmp, (size_t)got);
        u->len += (size_t)got;
    }
}

static int usb_send(void *ctx, const uint8_t *data, size_t len) {
    return ctrl_out(ctx, CMD_TLS_DATA, 1, data, (uint16_t)len);
}

static int usb_recv(void *ctx, uint8_t *data, size_t max) {
    static uint8_t payload[BUF];
    uint32_t code = 0;
    int n = read_event(ctx, &code, payload, sizeof(payload));
    if (n <= 0 || code != EVT_TLS) return 0;
    if ((size_t)n > max) return -1;
    memcpy(data, payload, (size_t)n);
    return n;
}

/* Checks the wrapped key blob's HMAC and decrypts it. Returns the key length. */
static int unwrap_key(const uint8_t *pkt, size_t done, uint8_t psk[64]) {
    static const char hmac_name[] = "FPC_HMAC_KEY", seal_name[] = "FPC_SEALING_KEY";
    if (done < 28 || le32(pkt) != KEY_MAGIC) return -1;
    size_t ko = le32(pkt + 4), kl = le32(pkt + 8), ao = le32(pkt + 12),
           al = le32(pkt + 16), so = le32(pkt + 20), sl = le32(pkt + 24);
    if (kl == 0 || kl > 64 || kl % 16 || al != 13 || sl != 32 || ko > done - kl ||
        ao > done - al || so > done - sl || memcmp(pkt + ao, "FPC TLS Keys", 13) != 0)
        return -1;

    uint8_t key[32], sig[32], msg[13 + 64], iv[16] = { 0 };
    unsigned int n = 0;
    SHA256((const uint8_t *)hmac_name, sizeof(hmac_name), key); /* NUL included */
    memcpy(msg, pkt + ao, al);
    memcpy(msg + al, pkt + ko, kl);
    HMAC(EVP_sha256(), key, 32, msg, al + kl, sig, &n);
    if (memcmp(sig, pkt + so, 32) != 0) return -1;

    SHA256((const uint8_t *)seal_name, sizeof(seal_name), key);
    return aes_cbc(0, EVP_aes_256_cbc(), key, iv, pkt + ko, kl, psk) ? (int)kl : -1;
}

static int run(usb_t *u) {
    static const uint8_t init[4] = { 0x10, 0x2f, 0x11, 0x17 };
    uint8_t state[72], blob[1000], psk[64], payload[BUF];
    uint32_t code = 0;

    ctrl_out(u, CMD_S_STATE, 0x0010, NULL, 0);
    usleep(150000);
    libusb_control_transfer(u->h, 0xC0, CMD_GET_STATE, 0, 0, state, sizeof(state), 2000);
    if (ctrl_out(u, CMD_INIT, 1, init, sizeof(init)) != 0) return 1;
    int ok = 0;
    for (int i = 0; i < 20 && !ok; i++)
        ok = read_event(u, &code, payload, sizeof(payload)) >= 0 && code == EVT_INIT_RESULT;
    if (!ok) { printf("no answer to init\n"); return 1; }
    printf("init done\n");

    int n = libusb_control_transfer(u->h, 0xC0, CMD_TLS_KEY, 0, 0, blob, sizeof(blob), 2000);
    int psk_len = n > 0 ? unwrap_key(blob, (size_t)n, psk) : -1;
    if (psk_len <= 0) { printf("could not unwrap the TLS key (%d bytes read)\n", n); return 1; }
    printf("key unwrapped (%d bytes, not printed)\n", psk_len);

    if (ctrl_out(u, CMD_TLS_INIT, 1, NULL, 0) != 0) return 1;
    fpc_io_t io = { usb_send, usb_recv, u };
    if (fpc_tls_accept(&io, psk, (size_t)psk_len) != 0) return 1;
    return 0;
}

int fpc_session_run(int debug) {
    static usb_t u;
    libusb_context *ctx = NULL;
    printf("FPC1022 session test (nothing is stored on the sensor)\n");
    if (libusb_init(&ctx) < 0) return 1;
    u.debug = debug;
    u.len = 0;
    u.h = libusb_open_device_with_vid_pid(ctx, VID, PID);
    if (!u.h) {
        printf("sensor 10a5:9200 not found (run with sudo)\n");
        libusb_exit(ctx);
        return 2;
    }
    int cfg = 0, result = 1;
    if (libusb_get_configuration(u.h, &cfg) == 0 && cfg == 0) {
        libusb_set_configuration(u.h, 1);
        usleep(300000);
    }
    int r = libusb_claim_interface(u.h, 0);
    printf("claim interface 0: %s\n", libusb_error_name(r));
    if (r == 0) {
        result = run(&u);
        libusb_release_interface(u.h, 0);
    }
    libusb_close(u.h);
    libusb_exit(ctx);
    printf("result: %s\n", result == 0 ? "TLS session established" : "FAILED, send this whole output");
    return result;
}
