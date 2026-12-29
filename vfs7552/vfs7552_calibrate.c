/*
 * Calibration for sensor type 0x581 (138a:0092), ported from
 * validitysensor/sensor.py on python-validity's device/0092 branch (MIT).
 * The scale factor and the way passes are combined differ from 0x199/0xdb,
 * so they live here. The command builder and frame average are shared.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>

#include "vfs7552_calibrate.h"
#include "vfs7552_type0581_tables.h"
#include "mmis_factory_bits.h"
#include "mmis_timeslot.h"

#define EP_DATA   0x82
#define CALIB_MAX 16384

static uint8_t scale(uint8_t in) {
    int x = ((int)in - 0x80) * VFS7552_TYPE0581_SCALE_MUL / VFS7552_TYPE0581_SCALE_DIV;
    if (x < -128) x = -128;
    if (x > 127) x = 127;
    return (uint8_t)x;
}

static uint8_t add(uint8_t l, uint8_t r) {
    int x = (int8_t)scale(l) + (int8_t)scale(r);
    if (x < -128) x = -128;
    if (x > 127) x = 127;
    return (uint8_t)x;
}

/* First pass: scale this frame. Later passes: scale the previous and the
 * current frame and add them. The first 8 bytes of each line are kept (from
 * the previous frame when there is one). */
static void combine(const uint8_t *prev, const uint8_t *cur, size_t len, uint8_t *out) {
    for (size_t i = 0; i < len; i++) {
        if (i % VFS7552_TYPE0581_BYTES_PER_LINE < 8) out[i] = prev ? prev[i] : cur[i];
        else out[i] = prev ? add(prev[i], cur[i]) : scale(cur[i]);
    }
}

static void LIBUSB_CALL read_done(struct libusb_transfer *x) {
    *(int *)x->user_data = 1;
}

/* Sends one capture command and returns the number of image bytes read, or -1.
 * The read is queued before the command so no lines are lost. */
static int capture(metallica_mis_tls_t *tls, libusb_context *ctx, libusb_device_handle *h,
                   const uint8_t *cmd, size_t cmd_len, uint8_t *raw, size_t raw_max) {
    static uint8_t reply[16384];
    int done = 0, ret = -1;
    struct libusb_transfer *x = libusb_alloc_transfer(0);
    if (!x) return -1;
    libusb_fill_bulk_transfer(x, h, EP_DATA, raw, (int)raw_max, read_done, &done, 10000);
    if (libusb_submit_transfer(x) != 0) {
        libusb_free_transfer(x);
        return -1;
    }

    int n = metallica_mis_tls_cmd(tls, cmd, cmd_len, reply, sizeof(reply));
    int ok = n >= 2 && reply[0] == 0 && reply[1] == 0;
    if (!ok) {
        fprintf(stderr, "vfs7552: capture command refused (len %d, status 0x%02x%02x)\n",
                n, n >= 2 ? reply[1] : 0, n >= 2 ? reply[0] : 0);
        libusb_cancel_transfer(x);
    }

    struct timeval tv = { 0, 100000 };
    while (!done) {
        int r = libusb_handle_events_timeout_completed(ctx, &tv, &done);
        if (r != 0 && r != LIBUSB_ERROR_INTERRUPTED) break;
    }
    if (ok && done && x->status == LIBUSB_TRANSFER_COMPLETED) ret = x->actual_length;
    else if (ok) fprintf(stderr, "vfs7552: image read failed\n");
    if (done) libusb_free_transfer(x);
    return ret;
}

static int save(const char *name, const uint8_t *data, size_t len) {
    FILE *f = fopen(name, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    if (fclose(f) != 0 || w != len) return -1;
    printf("  saved %s (%zu bytes)\n", name, len);
    return 0;
}

int vfs7552_calibrate(metallica_mis_tls_t *tls, libusb_context *ctx, libusb_device_handle *h) {
    static uint8_t cmd[32768], scratch[65536], raw[262144], fcv[4096];
    static uint8_t calib[CALIB_MAX], cooked[CALIB_MAX], prev[CALIB_MAX], blank[CALIB_MAX];
    uint8_t prog[VFS7552_TYPE0581_PROG_MAX_LEN];
    size_t prog_len = 0, lines = 0, fcv_len = 0, calib_len = 0, len = 0;

    vfs7552_type0581_build_prog(prog, &prog_len);
    if (!mmis_get_lines_per_frame(prog, prog_len, VFS7552_TYPE0581_REPEAT_MULTIPLIER, &lines)) {
        fprintf(stderr, "vfs7552: bad capture program\n");
        return -1;
    }
    if (!metallica_mis_get_factory_calibration_values(tls, fcv, sizeof(fcv), &fcv_len)) {
        fprintf(stderr, "vfs7552: could not read the factory calibration values\n");
        return -1;
    }
    printf("lines per frame: %zu, factory values: %zu bytes\n", lines, fcv_len);

    /* The last round is the blank image (the "clean slate"). */
    for (int i = 0; i <= VFS7552_TYPE0581_CALIBRATION_ITERATIONS; i++) {
        int is_blank = i == VFS7552_TYPE0581_CALIBRATION_ITERATIONS;
        printf(is_blank ? "blank image...\n" : "calibration pass %d...\n", i + 1);

        size_t cmd_len = mmis_build_cmd_02(
            MMIS_CAPTURE_CALIBRATE, prog, prog_len,
            VFS7552_TYPE0581_BYTES_PER_LINE, VFS7552_TYPE0581_CALIBRATION_FRAMES, lines,
            VFS7552_TYPE0581_REPEAT_MULTIPLIER, VFS7552_TYPE0581_KEY_CALIBRATION_LINE,
            fcv, fcv_len, calib, calib_len,
            VFS7552_TYPE0581_LINES_PER_CALIBRATION_DATA, VFS7552_TYPE0581_LINE_WIDTH,
            VFS7552_TYPE0581_CALIB_BLOB, sizeof(VFS7552_TYPE0581_CALIB_BLOB),
            cmd, sizeof(cmd), scratch, sizeof(scratch));
        if (!cmd_len) {
            fprintf(stderr, "vfs7552: could not build the capture command\n");
            return -1;
        }

        int n = capture(tls, ctx, h, cmd, cmd_len, raw, sizeof(raw));
        if (n < 0) return -1;
        printf("  got %d image bytes\n", n);

        if (!mmis_average(raw, (size_t)n, lines, VFS7552_TYPE0581_BYTES_PER_LINE,
                          VFS7552_TYPE0581_LINES_PER_CALIBRATION_DATA,
                          is_blank ? blank : cooked, CALIB_MAX, &len)) {
            fprintf(stderr, "vfs7552: unexpected image size\n");
            save("htid-7552-calib-raw.bin", raw, (size_t)n);
            return -1;
        }
        if (is_blank) break;

        combine(i ? prev : NULL, cooked, len, calib);
        memcpy(prev, cooked, len);
        calib_len = len;
    }

    if (save("htid-7552-calib-data.bin", calib, calib_len) != 0 ||
        save("htid-7552-calib-blank.bin", blank, len) != 0) {
        fprintf(stderr, "vfs7552: could not save the results\n");
        return -1;
    }
    return 0;
}
