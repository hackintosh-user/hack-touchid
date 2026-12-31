/*
 * vfs7552_pair.c -- see vfs7552_pair.h.
 *
 * Order (python-validity: factory_reset(), send_init(), init_flash()):
 *   1. factory reset if the flash already has partitions, then reboot
 *   2. init blobs
 *   3. reset blob, partition table + certs, ECDH, private key
 *   4. TLS session, erase partitions, write the identity, reboot
 *
 * TLS, certificates and the partition table packet are shared with the
 * Metallica MIS code. Erase and write are local because 0092 has its own
 * db_write_enable blob.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <limits.h>
#include <stdbool.h>

#include <libusb.h>

#include "metallica_mis_tls.h"
#include "metallica_mis_flash.h"
#include "metallica_mis_init_flash.h"
#include "vfs7552_firmware.h"
#include "vfs7552_pairing_data.h"
#include "mmis_factory_bits.h"
#include "mmis_rom_info.h"
#include "vfs7552_pair.h"
#include "vfs7552_calibrate.h"
#include "vfs7552_probe.h"

#define EP_OUT     0x01
#define EP_IN      0x81
#define TIMEOUT_MS 15000
#define RSP_MAX    (16 * 1024)

/* python-validity's fallback host identity. Fixed on purpose, so an SMBIOS
 * change in OpenCore does not break the pairing. Anything that opens a
 * session with this sensor later must use the same pair. */
#define HOST_PRODUCT "VirtualBox"
#define HOST_SERIAL  "0"

typedef struct {
    libusb_context *ctx;
    libusb_device_handle *h;
} dev_t_7552;

static void dev_close(dev_t_7552 *d) {
    if (d->h) {
        libusb_release_interface(d->h, 0);
        libusb_close(d->h);
        d->h = NULL;
    }
}

static int dev_open(dev_t_7552 *d) {
    d->h = libusb_open_device_with_vid_pid(d->ctx, VFS7552_VID, VFS7552_PID);
    if (!d->h) return -1;
    libusb_set_auto_detach_kernel_driver(d->h, 1);
    if (libusb_claim_interface(d->h, 0) != 0) {
        libusb_close(d->h);
        d->h = NULL;
        return -1;
    }
    return 0;
}

/* The sensor drops off the bus after a reboot. */
static int dev_reopen(dev_t_7552 *d) {
    dev_close(d);
    sleep(2);
    for (int i = 0; i < 30; i++) {
        if (dev_open(d) == 0) return 0;
        usleep(500000);
    }
    return -1;
}

static int transport(void *ctx, const unsigned char *out, size_t out_len,
                     unsigned char *in, size_t in_size) {
    dev_t_7552 *d = ctx;
    int sent = 0, got = 0;
    int r = libusb_bulk_transfer(d->h, EP_OUT, (unsigned char *)out, (int)out_len, &sent, TIMEOUT_MS);
    if (r != 0 || sent != (int)out_len) {
        fprintf(stderr, "vfs7552: USB write failed: %s\n", libusb_error_name(r));
        return -1;
    }
    r = libusb_bulk_transfer(d->h, EP_IN, in, (int)in_size, &got, TIMEOUT_MS);
    if (r != 0) {
        fprintf(stderr, "vfs7552: USB read failed: %s\n", libusb_error_name(r));
        return -1;
    }
    return got;
}

/* Send one command, require status 0x0000. Returns the reply length or -1. */
static int cmd_ok(metallica_mis_tls_t *tls, const unsigned char *cmd, size_t len,
                  unsigned char *rsp, const char *what) {
    int n = metallica_mis_tls_cmd(tls, cmd, len, rsp, RSP_MAX);
    if (n < 2) {
        fprintf(stderr, "vfs7552: %s: no usable reply\n", what);
        return -1;
    }
    unsigned status = rsp[0] | (rsp[1] << 8);
    if (status != 0) {
        fprintf(stderr, "vfs7552: %s: status 0x%04x\n", what, status);
        return -1;
    }
    return n;
}

static int reboot_sensor(metallica_mis_tls_t *tls, unsigned char *rsp) {
    static const unsigned char cmd[] = { 0x05, 0x02, 0x00 };
    return cmd_ok(tls, cmd, sizeof(cmd), rsp, "reboot") < 0 ? -1 : 0;
}

static int send_init(metallica_mis_tls_t *tls, unsigned char *rsp) {
    static const unsigned char rom[] = { 0x01 }, q19[] = { 0x19 }, fw[] = { 0x43, 0x02 };
    if (cmd_ok(tls, rom, sizeof(rom), rsp, "RomInfo") < 0) return -1;
    if (cmd_ok(tls, q19, sizeof(q19), rsp, "query 0x19") < 0) return -1;
    int n = metallica_mis_tls_cmd(tls, fw, sizeof(fw), rsp, RSP_MAX);
    if (n < 2) return -1;
    int no_fwext = (rsp[0] | rsp[1]) != 0;
    if (cmd_ok(tls, vfs7552_init_hardcoded, vfs7552_init_hardcoded_len, rsp, "init blob") < 0)
        return -1;
    /* Status is not checked here, same as python-validity. */
    if (no_fwext &&
        metallica_mis_tls_cmd(tls, vfs7552_init_hardcoded_clean_slate,
                              vfs7552_init_hardcoded_clean_slate_len, rsp, RSP_MAX) < 0)
        return -1;
    return 0;
}

static int partition_count(metallica_mis_tls_t *tls) {
    metallica_mis_flash_info_t info;
    if (metallica_mis_get_flash_info(tls, &info) != 0) return -1;
    int n = (int)info.partition_count;
    metallica_mis_flash_info_free(&info);
    return n;
}

static int factory_reset(metallica_mis_tls_t *tls, unsigned char *rsp) {
    unsigned char wipe[1 + 0x61] = { 0x10 };
    if (cmd_ok(tls, vfs7552_reset_blob, vfs7552_reset_blob_len, rsp, "reset blob") < 0) return -1;
    if (cmd_ok(tls, wipe, sizeof(wipe), rsp, "factory reset") < 0) return -1;
    return reboot_sensor(tls, rsp);
}

static int write_enable(metallica_mis_tls_t *tls, unsigned char *rsp) {
    return cmd_ok(tls, vfs7552_db_write_enable, vfs7552_db_write_enable_len, rsp,
                  "write enable") < 0 ? -1 : 0;
}

static int erase_partition(metallica_mis_tls_t *tls, uint8_t id, unsigned char *rsp) {
    unsigned char cmd[2] = { 0x3f, id };
    if (write_enable(tls, rsp) != 0) return -1;
    int ok = cmd_ok(tls, cmd, sizeof(cmd), rsp, "erase partition") >= 0;
    int clean = metallica_mis_flash_call_cleanups(tls) == 0;
    return ok && clean ? 0 : -1;
}

static int write_identity(metallica_mis_tls_t *tls, const unsigned char *data, size_t len,
                          unsigned char *rsp) {
    /* 0x41, partition 1, 1, 0 (u16), address 0 (u32), length (u32), data */
    unsigned char *cmd = calloc(1, 13 + len);
    if (!cmd) return -1;
    cmd[0] = 0x41; cmd[1] = 1; cmd[2] = 1;
    cmd[9] = len & 0xff; cmd[10] = (len >> 8) & 0xff;
    memcpy(cmd + 13, data, len);
    int ok = write_enable(tls, rsp) == 0 &&
             cmd_ok(tls, cmd, 13 + len, rsp, "write identity") >= 0;
    int clean = metallica_mis_flash_call_cleanups(tls) == 0;
    free(cmd);
    return ok && clean ? 0 : -1;
}

static int pair(metallica_mis_tls_t *tls, metallica_mis_identity_t *id, unsigned char *rsp) {
    int rc = -1;
    EC_KEY *key = NULL;
    unsigned char *enc = NULL;
    size_t enc_len = 0;
    unsigned char psk_enc[METALLICA_MIS_PRF_KEYLEN], psk_val[METALLICA_MIS_PRF_KEYLEN];
    unsigned char tls_flash[0x1000];
    metallica_mis_flash_info_t info;

    if (metallica_mis_get_flash_info(tls, &info) != 0) return -1;

    if (cmd_ok(tls, vfs7552_reset_blob, vfs7552_reset_blob_len, rsp, "reset blob") < 0) goto done;
    key = metallica_mis_generate_client_keypair();
    if (!key) goto done;

    printf("Writing the partition table...\n");
    if (metallica_mis_partition_flash(tls, id, &info, vfs7552_flash_layout,
                                      sizeof(vfs7552_flash_layout) / sizeof(vfs7552_flash_layout[0]),
                                      vfs7552_partition_signature, vfs7552_partition_signature_len,
                                      key) != 0)
        goto done;

    {
        static const unsigned char cmd50[] = { 0x50 };
        int n = cmd_ok(tls, cmd50, sizeof(cmd50), rsp, "read device key");
        int clean = metallica_mis_flash_call_cleanups(tls) == 0;
        if (n < 6 + 400 || !clean) goto done;
        uint32_t l = rsp[2] | (rsp[3] << 8) | ((uint32_t)rsp[4] << 16) | ((uint32_t)rsp[5] << 24);
        if (l != (uint32_t)(n - 2)) {
            fprintf(stderr, "vfs7552: device key reply length mismatch\n");
            goto done;
        }
        if (metallica_mis_handle_ecdh(id, rsp + n - 400, 400) != 0) goto done;
    }

    metallica_mis_set_hwkey(HOST_PRODUCT, HOST_SERIAL, psk_enc, psk_val);
    if (metallica_mis_encrypt_key(key, psk_enc, psk_val, &enc, &enc_len) != 0) goto done;
    if (metallica_mis_handle_priv(id, psk_enc, psk_val, enc, enc_len) != 0) goto done;

    printf("Opening a secure session...\n");
    if (metallica_mis_tls_open(tls, id) != 0) goto done;

    printf("Erasing the new partitions...\n");
    static const uint8_t order[] = { 1, 2, 3, 6, 4 };
    for (size_t i = 0; i < sizeof(order); i++)
        if (erase_partition(tls, order[i], rsp) != 0) goto done;

    printf("Saving the pairing...\n");
    if (metallica_mis_make_tls_flash(id, tls_flash) != 0) goto done;
    if (write_identity(tls, tls_flash, sizeof(tls_flash), rsp) != 0) goto done;
    {
        static unsigned char back[0x1000];
        if (metallica_mis_read_tls_flash(tls, back) != 0 ||
            memcmp(back, tls_flash, sizeof(back)) != 0) {
            fprintf(stderr, "vfs7552: read-back of the pairing data does not match\n");
            goto done;
        }
    }
    rc = 0;

done:
    if (key) EC_KEY_free(key);
    free(enc);
    metallica_mis_flash_info_free(&info);
    return rc;
}

static int confirmed(void) {
    char line[32];
    printf("\nVFS7552 pairing (EXPERIMENTAL, never run on real hardware)\n\n"
           "  - The sensor is factory reset. Every fingerprint on it is ERASED,\n"
           "    including Windows Hello. Set up Windows Hello again afterwards.\n"
           "  - If it fails part way, the sensor stays unpaired until a later run.\n"
           "  - Have your Windows PIN or password ready.\n\n"
           "Type ERASE to continue: ");
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin)) return 0;
    line[strcspn(line, "\r\n")] = '\0';
    return strcmp(line, "ERASE") == 0;
}

int vfs7552_pair_run(int debug) {
    dev_t_7552 d = { 0 };
    metallica_mis_tls_t tls;
    metallica_mis_identity_t id = { 0 };
    unsigned char *rsp = NULL;
    int tls_ready = 0, rc = 1, parts;

    if (libusb_init(&d.ctx) < 0) return 1;
    if (debug) libusb_set_option(d.ctx, LIBUSB_OPTION_LOG_LEVEL, LIBUSB_LOG_LEVEL_DEBUG);
    if (dev_open(&d) != 0) {
        fprintf(stderr, "vfs7552: sensor 138a:0092 not found or busy\n");
        rc = 2;
        goto done;
    }
    if (!confirmed()) {
        printf("Cancelled, nothing was sent to the sensor.\n");
        rc = 3;
        goto done;
    }

    rsp = malloc(RSP_MAX);
    if (!rsp || metallica_mis_tls_init(&tls, transport, &d, HOST_PRODUCT, HOST_SERIAL) != 0) goto done;
    tls_ready = 1;

    if (send_init(&tls, rsp) != 0) {
        /* Usually a stale session: reset the device and try once more. */
        libusb_reset_device(d.h);
        if (dev_reopen(&d) != 0 || send_init(&tls, rsp) != 0) goto done;
    }

    parts = partition_count(&tls);
    if (parts < 0) goto done;
    if (parts > 0) {
        printf("Sensor has %d partitions, factory resetting...\n", parts);
        if (factory_reset(&tls, rsp) != 0 || dev_reopen(&d) != 0 || send_init(&tls, rsp) != 0)
            goto done;
        parts = partition_count(&tls);
        if (parts != 0) {
            fprintf(stderr, "vfs7552: factory reset left %d partitions, stopping\n", parts);
            goto done;
        }
    }

    if (pair(&tls, &id, rsp) != 0) goto done;
    if (reboot_sensor(&tls, rsp) != 0) goto done;
    rc = 0;

done:
    if (rc == 0) printf("\nPairing done. The sensor is rebooting. Firmware upload is the next step.\n");
    else if (rc == 1) fprintf(stderr, "\nPairing FAILED. Send this whole output.\n");
    if (tls_ready) metallica_mis_tls_free(&tls);
    if (id.priv_key) EC_KEY_free(id.priv_key);
    if (id.device_ecdh_pub) EC_KEY_free(id.device_ecdh_pub);
    free(id.priv_blob);
    free(id.ecdh_blob);
    free(id.tls_cert);
    free(rsp);
    dev_close(&d);
    if (d.ctx) libusb_exit(d.ctx);
    return rc;
}

/* ==================== firmware upload ==================== */
/* python-validity: upload_fwext(). Needs a paired sensor. */

#define FW_PARTITION 2
#define FW_SIG_LEN   0x100
#define FW_CHUNK     0x1000

/* Reads the file and points body/sig past the 0x1a header marker. */
static unsigned char *load_fwext(const char *path, const unsigned char **body,
                                 size_t *body_len, const unsigned char **sig) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
    unsigned char *raw = size > 0 ? malloc((size_t)size) : NULL;
    if (!raw || fseek(f, 0, SEEK_SET) != 0 || fread(raw, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(raw);
        return NULL;
    }
    fclose(f);
    unsigned char *mark = memchr(raw, 0x1a, (size_t)size);
    size_t left = mark ? (size_t)size - (size_t)(mark + 1 - raw) : 0;
    if (left <= FW_SIG_LEN) {
        free(raw);
        return NULL;
    }
    *body = mark + 1;
    *body_len = left - FW_SIG_LEN;
    *sig = mark + 1 + *body_len;
    return raw;
}

static int write_fw_chunk(metallica_mis_tls_t *tls, uint32_t addr, const unsigned char *data,
                          size_t len, unsigned char *rsp) {
    unsigned char cmd[13 + FW_CHUNK] = { 0x41, FW_PARTITION, 1 };
    for (int i = 0; i < 4; i++) {
        cmd[5 + i] = (addr >> (8 * i)) & 0xff;
        cmd[9 + i] = ((uint32_t)len >> (8 * i)) & 0xff;
    }
    memcpy(cmd + 13, data, len);
    int ok = write_enable(tls, rsp) == 0 &&
             cmd_ok(tls, cmd, 13 + len, rsp, "write firmware") >= 0;
    int clean = metallica_mis_flash_call_cleanups(tls) == 0;
    return ok && clean ? 0 : -1;
}

/* Returns 1 if it wrote and rebooted, 0 if already loaded, -1 on failure. */
static int upload(metallica_mis_tls_t *tls, const unsigned char *body, size_t body_len,
                  const unsigned char *sig, unsigned char *rsp) {
    bool present = false;
    metallica_mis_fw_info_t fw;
    if (metallica_mis_get_fw_info(tls, FW_PARTITION, &present, &fw) != 0) return -1;
    if (present) {
        printf("Firmware %u.%u is already on the sensor.\n", fw.major, fw.minor);
        metallica_mis_fw_info_free(&fw);
        return 0;
    }

    uint32_t reg = 0;
    if (metallica_mis_write_hw_reg32(tls, 0x8000205c, 7) != 0 ||
        metallica_mis_read_hw_reg32(tls, 0x80002080, &reg) != 0)
        return -1;
    if (reg != 2 && reg != 3) {
        fprintf(stderr, "vfs7552: unexpected register value %u\n", reg);
        return -1;
    }

    printf("Writing firmware (%zu bytes)...\n", body_len);
    for (size_t off = 0; off < body_len; off += FW_CHUNK) {
        size_t n = body_len - off < FW_CHUNK ? body_len - off : FW_CHUNK;
        if (write_fw_chunk(tls, (uint32_t)off, body + off, n, rsp) != 0) return -1;
    }
    if (metallica_mis_write_fw_signature(tls, FW_PARTITION, sig, FW_SIG_LEN) != 0) return -1;

    if (metallica_mis_get_fw_info(tls, FW_PARTITION, &present, &fw) != 0 || !present) {
        fprintf(stderr, "vfs7552: no firmware detected after upload\n");
        return -1;
    }
    printf("Loaded firmware %u.%u, %zu modules.\n", fw.major, fw.minor, fw.module_count);
    metallica_mis_fw_info_free(&fw);
    return reboot_sensor(tls, rsp) == 0 ? 1 : -1;
}

/* Read-only: what capture needs to know about this sensor. */
static int identify(metallica_mis_tls_t *tls, unsigned char *rsp) {
    MmisRomInfo rom;
    if (metallica_mis_rom_info_get(tls, &rom) != 0) return -1;
    mmis_rom_info_print(&rom);

    static const unsigned char cmd[] = { 0x75 };
    int n = cmd_ok(tls, cmd, sizeof(cmd), rsp, "identify sensor");
    if (n < 10) return -1;
    printf("Identify: major 0x%04x, minor 0x%04x\n",
           rsp[8] | (rsp[9] << 8), rsp[6] | (rsp[7] << 8));

    uint32_t type = 0;
    if (!metallica_mis_get_sensor_type(tls, &type)) return -1;
    printf("Sensor type: 0x%x\n", type);
    return 0;
}

/* Opens the paired session, then identifies or uploads. */
typedef enum { JOB_UPLOAD, JOB_IDENTIFY, JOB_CALIBRATE, JOB_CAPTURE } session_job_t;

static int session_run(int debug, session_job_t job) {
    const bool upload_job = job == JOB_UPLOAD;
    dev_t_7552 d = { 0 };
    metallica_mis_tls_t tls;
    metallica_mis_identity_t id = { 0 };
    unsigned char *rsp = NULL, *raw = NULL;
    const unsigned char *body = NULL, *sig = NULL;
    size_t body_len = 0;
    unsigned char psk_enc[METALLICA_MIS_PRF_KEYLEN], psk_val[METALLICA_MIS_PRF_KEYLEN];
    static unsigned char tls_flash[0x1000];
    char path[PATH_MAX];
    int tls_ready = 0, rc = 1;

    if (upload_job) {
        if (!vfs7552_firmware_is_present() && !vfs7552_firmware_fetch()) return 1;
        if (vfs7552_firmware_path(path, sizeof(path)) != 0) return 1;
        raw = load_fwext(path, &body, &body_len, &sig);
    }
    if (upload_job && !raw) {
        fprintf(stderr, "vfs7552: could not read firmware file %s\n", path);
        return 1;
    }

    if (libusb_init(&d.ctx) < 0) goto done;
    if (debug) libusb_set_option(d.ctx, LIBUSB_OPTION_LOG_LEVEL, LIBUSB_LOG_LEVEL_DEBUG);
    if (dev_open(&d) != 0) {
        fprintf(stderr, "vfs7552: sensor 138a:0092 not found or busy\n");
        rc = 2;
        goto done;
    }

    rsp = malloc(RSP_MAX);
    if (!rsp || metallica_mis_tls_init(&tls, transport, &d, HOST_PRODUCT, HOST_SERIAL) != 0) goto done;
    tls_ready = 1;

    if (send_init(&tls, rsp) != 0) {
        libusb_reset_device(d.h);
        if (dev_reopen(&d) != 0 || send_init(&tls, rsp) != 0) goto done;
    }

    metallica_mis_set_hwkey(HOST_PRODUCT, HOST_SERIAL, psk_enc, psk_val);
    if (metallica_mis_read_tls_flash(&tls, tls_flash) != 0 ||
        metallica_mis_parse_tls_flash(&id, psk_enc, psk_val, tls_flash, sizeof(tls_flash)) != 0 ||
        !id.priv_key || !id.device_ecdh_pub) {
        fprintf(stderr, "vfs7552: no usable pairing on the sensor, run --pair-7552 first\n");
        goto done;
    }
    if (metallica_mis_tls_open(&tls, &id) != 0) goto done;

    if (job == JOB_IDENTIFY) {
        if (identify(&tls, rsp) != 0) goto done;
    } else if (job == JOB_CALIBRATE) {
        /* identify() prints the minor/major the tables were chosen for. */
        if (identify(&tls, rsp) != 0 || vfs7552_calibrate(&tls, d.ctx, d.h) != 0) goto done;
    } else if (job == JOB_CAPTURE) {
        if (identify(&tls, rsp) != 0 || vfs7552_capture(&tls, d.h) != 0) goto done;
    } else if (upload(&tls, body, body_len, sig, rsp) < 0) {
        goto done;
    }
    rc = 0;

done:
    if (rc == 0) printf("\nDone.\n");
    else if (rc == 1) fprintf(stderr, "\nFAILED. Send this whole output.\n");
    if (tls_ready) metallica_mis_tls_free(&tls);
    if (id.priv_key) EC_KEY_free(id.priv_key);
    if (id.device_ecdh_pub) EC_KEY_free(id.device_ecdh_pub);
    free(id.priv_blob);
    free(id.ecdh_blob);
    free(id.tls_cert);
    free(rsp);
    free(raw);
    dev_close(&d);
    if (d.ctx) libusb_exit(d.ctx);
    return rc;
}

int vfs7552_upload_fw_run(int debug) {
    return session_run(debug, JOB_UPLOAD);
}

int vfs7552_identify_run(int debug) {
    return session_run(debug, JOB_IDENTIFY);
}

int vfs7552_capture_run(int debug) {
    return session_run(debug, JOB_CAPTURE);
}

int vfs7552_calibrate_run(int debug) {
    return session_run(debug, JOB_CALIBRATE);
}
