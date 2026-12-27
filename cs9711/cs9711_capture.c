/* SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * cs9711_capture.c -- see cs9711_capture.h.
 *
 * Protocol and frame layout from the libfprint CS9711 driver
 * (github.com/ddlsmurf/libfprint-CS9711, LGPL-2.1-or-later). Commands are
 * 8 bytes: ea <type> 00 00 00 00 <type> ea. A scan returns 8000 + 24 bytes,
 * an interleaved 34x236 buffer that unfolds to a 68x118 8-bit image.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <libusb.h>

#include "cs9711_capture.h"
#include "cs9711_probe.h"

#define EP_OUT      0x01
#define EP_IN       0x81
#define CMD_INIT    1
#define CMD_RESET   2
#define CMD_SCAN    4
#define RAW_W       34
#define RAW_H       236
#define IMG_W       68
#define IMG_H       118
#define BLOCK_1     8000
#define BLOCK_2     24
#define FRAME       (BLOCK_1 + BLOCK_2)
#define TOUCH_MS    20000
#define TOUCHES     3

static int g_debug;

static int send_cmd(libusb_device_handle *h, unsigned char type) {
    unsigned char cmd[8] = { 0xea, type, 0, 0, 0, 0, type, 0xea };
    int n = 0;
    int r = libusb_bulk_transfer(h, EP_OUT, cmd, sizeof(cmd), &n, 1000);
    if (g_debug) printf("  > command %u: %s\n", type, libusb_error_name(r));
    return r == 0 && n == (int)sizeof(cmd) ? 0 : -1;
}

static int read_block(libusb_device_handle *h, unsigned char *buf, int len, int ms) {
    int n = 0;
    int r = libusb_bulk_transfer(h, EP_IN, buf, len, &n, (unsigned)ms);
    if (g_debug) printf("  < %d/%d bytes: %s\n", n, len, libusb_error_name(r));
    return r == 0 && n == len ? 0 : -1;
}

static void unfold(const unsigned char *raw, unsigned char *img) {
    for (int y = 0; y < RAW_H; y++)
        for (int x = 0; x < RAW_W; x++)
            img[(y / 2) * IMG_W + x * 2 + y % 2] = raw[y * RAW_W + x];
}

static void stats(const unsigned char *img) {
    unsigned long sum = 0, diff = 0;
    int lo = 255, hi = 0;
    for (int i = 0; i < FRAME; i++) {
        sum += img[i];
        if (img[i] < lo) lo = img[i];
        if (img[i] > hi) hi = img[i];
        if (i % IMG_W) diff += img[i] > img[i - 1] ? img[i] - img[i - 1] : img[i - 1] - img[i];
    }
    /* A real ridge image has a wide range and a modest neighbour difference;
     * noise or a wrong unfold has a large one. */
    printf("image %dx%d: min=%d max=%d mean=%lu neighbour_diff=%.1f\n",
           IMG_W, IMG_H, lo, hi, sum / FRAME, (double)diff / (FRAME - IMG_H));
}

int cs9711_capture_run(int debug) {
    libusb_context *ctx = NULL;
    libusb_device_handle *h;
    static unsigned char raw[FRAME], img[FRAME];
    unsigned char state[8];
    int rc = 1, good = 0;

    g_debug = debug;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (libusb_init(&ctx) != 0) return 1;
    h = libusb_open_device_with_vid_pid(ctx, CS9711_VID, CS9711_PID_0236);
    if (!h) h = libusb_open_device_with_vid_pid(ctx, CS9711_VID, CS9711_PID_9711);
    if (!h) {
        printf("CS9711 not found, or it cannot be opened.\n");
        libusb_exit(ctx);
        return 2;
    }
    if (libusb_claim_interface(h, 0) != 0) {
        printf("Cannot claim interface 0.\n");
        goto close;
    }

    if (send_cmd(h, CMD_INIT) != 0 || read_block(h, state, sizeof(state), 1000) != 0) {
        printf("No answer to the state query.\n");
        goto release;
    }

    for (int i = 0; i < TOUCHES; i++) {
        usleep(250000);
        printf("\nTouch %d/%d: put your finger on the sensor and hold it...\n", i + 1, TOUCHES);
        if (send_cmd(h, CMD_SCAN) != 0 ||
            read_block(h, raw, BLOCK_1, TOUCH_MS) != 0 ||
            read_block(h, raw + BLOCK_1, BLOCK_2, 1000) != 0) {
            printf("No complete frame.\n");
            (void)send_cmd(h, CMD_RESET);
            break;
        }
        (void)send_cmd(h, CMD_RESET);
        unfold(raw, img);
        stats(img);
        good++;
        printf("Lift your finger.\n");
        sleep(2);
    }
    printf("\nRESULT: %d/%d frames\n", good, TOUCHES);
    rc = good == TOUCHES ? 0 : 1;
    memset(raw, 0, sizeof(raw));
    memset(img, 0, sizeof(img));

release:
    libusb_release_interface(h, 0);
close:
    libusb_close(h);
    libusb_exit(ctx);
    return rc;
}
