/* SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * elanmoc2_test.c -- see elanmoc2_test.h.
 *
 * Command layout from the elanmoc2 work by Davide Depau
 * (github.com/depau/Elan-Fingerprint-0c4c-PoC). This is a fresh
 * implementation of that framing. The sensor matches on chip, so no image
 * or template ever reaches the computer.
 *
 * Deliberately absent: delete (40 ff 05), wipe (40 ff 99), mode change
 * (40 ff 14) and USB reset. The print store is shared with Windows Hello.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include <libusb.h>

#include "elanmoc2_test.h"

#define EP_OUT       0x01
#define EP_IN        0x83
#define EP_TOUCH_IN  0x84 /* replies to commands that wait for a finger */
#define CMD_MS       5000
#define TOUCH_MS     20000
#define STAGES       8
#define MAX_PRINTS   10
#define MAX_RETRIES  20

#define ST_NOT_ENROLLED 0xfd

static volatile sig_atomic_t stopped;
static void on_signal(int s) { (void)s; stopped = 1; }
static int g_debug;
static libusb_device_handle *g_h;

static void dump(const char *dir, const unsigned char *p, int n) {
    if (!g_debug) return;
    printf("  %s", dir);
    for (int i = 0; i < n; i++) printf(" %02x", p[i]);
    printf("\n");
}

static void send_abort(void) {
    unsigned char cmd[3] = { 0x40, 0xff, 0x02 }, rsp[64];
    int n = 0;
    if (libusb_bulk_transfer(g_h, EP_OUT, cmd, sizeof(cmd), &n, CMD_MS) == 0)
        (void)libusb_bulk_transfer(g_h, EP_IN, rsp, sizeof(rsp), &n, 1000);
}

/* Sends 40 ff <code> [args] and reads the reply. Returns the reply length or
 * -1. A wait for a finger is polled so Control+C works. */
static int xfer(unsigned char code, const unsigned char *args, int nargs,
                int total_len, unsigned char ep, int timeout_ms, unsigned char *rsp) {
    unsigned char cmd[80] = { 0x40, 0xff, code };
    int sent = 0, got = 0;
    if (nargs > 0) memcpy(cmd + 3, args, (size_t)nargs);
    int r = libusb_bulk_transfer(g_h, EP_OUT, cmd, total_len, &sent, CMD_MS);
    dump(">", cmd, total_len);
    if (r != 0 || sent != total_len) {
        printf("USB write failed: %s\n", libusb_error_name(r));
        return -1;
    }
    for (int waited = 0; waited < timeout_ms && !stopped; waited += 500) {
        r = libusb_bulk_transfer(g_h, ep, rsp, 64, &got, 500);
        if (r != LIBUSB_ERROR_TIMEOUT) break;
    }
    if (stopped || r != 0) {
        if (!stopped) printf("USB read failed: %s\n", libusb_error_name(r));
        send_abort();
        return -1;
    }
    dump("<", rsp, got);
    if (got < 2) {
        printf("Reply too short (%d bytes)\n", got);
        return -1;
    }
    return got;
}

static const char *status_text(unsigned char s) {
    switch (s) {
        case 0x41: return "move your finger slightly down";
        case 0x42: return "move your finger slightly right";
        case 0x43: return "move your finger slightly up";
        case 0x44: return "move your finger slightly left";
        case 0xfb: return "sensor or finger is dirty or wet";
        case 0xfd: return "no match";
        case 0xfe: return "cover more of the sensor";
        case 0xdd: return "the sensor's print store is full";
        default:   return "unknown status";
    }
}

static int enrolled_count(void) {
    unsigned char rsp[64];
    if (xfer(0x04, NULL, 0, 3, EP_IN, CMD_MS, rsp) < 0) return -1;
    return rsp[1];
}

/* One touch. Returns the status byte (matched slot, or an error code), or -1. */
static int identify(void) {
    unsigned char rsp[64];
    printf("Touch the sensor...\n");
    if (xfer(0x03, NULL, 0, 3, EP_TOUCH_IN, TOUCH_MS, rsp) < 0) return -1;
    return rsp[1];
}

/* Returns how many of `rounds` touches matched `slot`, or -1. */
static int verify_round(int slot, int rounds, const char *label) {
    int hits = 0;
    for (int i = 0; i < rounds; i++) {
        printf("\n%s %d/%d\n", label, i + 1, rounds);
        int s = identify();
        if (s < 0) return -1;
        if ((s & 0xf0) == 0) {
            printf("MATCH, slot %d%s\n", s, s == slot ? " (the new print)" : " (an older print)");
            if (s == slot) hits++;
        } else {
            printf("status 0x%02x: %s\n", s, status_text((unsigned char)s));
        }
    }
    return hits;
}

static int run(void) {
    char line[32];
    unsigned char rsp[64];
    int count = enrolled_count();
    if (count < 0) return 1;
    printf("Prints already on the sensor: %d\n", count);
    if (count >= MAX_PRINTS - 1) {
        printf("The print store is almost full, stopping.\n");
        return 1;
    }
    printf("\nThis ADDS one fingerprint to the sensor. Nothing is deleted.\n"
           "The store is shared with Windows, so use a finger that is NOT\n"
           "enrolled in Windows Hello.\n"
           "Type ENROLL to continue: ");
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin)) return 3;
    line[strcspn(line, "\r\n")] = '\0';
    if (strcmp(line, "ENROLL") != 0) {
        printf("Cancelled.\n");
        return 3;
    }

    printf("\nFirst check that this finger is new.\n");
    int s = identify();
    if (s < 0) return 1;
    if ((s & 0xf0) == 0) {
        printf("This finger is already enrolled (slot %d). Run again with another finger.\n", s);
        return 1;
    }
    if (s != ST_NOT_ENROLLED) {
        printf("status 0x%02x: %s. Run again.\n", s, status_text((unsigned char)s));
        return 1;
    }

    int done = 0, retries = 0;
    while (done < STAGES) {
        unsigned char args[4] = { (unsigned char)count, STAGES, (unsigned char)done, 0 };
        printf("\nEnroll %d/%d: lift, then touch the same finger.\n", done + 1, STAGES);
        if (xfer(0x01, args, sizeof(args), 7, EP_TOUCH_IN, TOUCH_MS, rsp) < 0) return 1;
        if (rsp[1] == 0x00) { done++; continue; }
        printf("status 0x%02x: %s\n", rsp[1], status_text(rsp[1]));
        if (rsp[1] == 0xdd || ++retries > MAX_RETRIES) { send_abort(); return 1; }
    }

    if (xfer(0x10, NULL, 0, 3, EP_IN, CMD_MS, rsp) < 0) return 1;
    if (rsp[1] != 0x00) {
        printf("The sensor reports a collision with an existing print, not saving.\n");
        send_abort();
        return 1;
    }

    /* 40 ff 11, slot byte, then the user id, zero padded to 72 bytes. "FP"
     * is the prefix libfprint uses, so Linux can recognise the print. */
    unsigned char commit[69] = { 0 };
    commit[0] = (unsigned char)(0xf0 | (count + 5));
    memcpy(commit + 1, "FP-HTID-TEST", 12);
    if (xfer(0x11, commit, sizeof(commit), 72, EP_IN, CMD_MS, rsp) < 0) return 1;
    if (rsp[1] != 0x00) {
        printf("Saving failed, status 0x%02x\n", rsp[1]);
        return 1;
    }
    int after = enrolled_count();
    printf("Saved. Prints on the sensor: %d -> %d\n", count, after);
    if (after != count + 1)
        printf("WARNING: the count did not go up, the sensor may not have kept the print.\n");

    int same = verify_round(count, 5, "Same finger");
    if (same < 0) return 1;
    printf("\nNow use fingers that are not enrolled.\n");
    int other = verify_round(count, 3, "Other finger");
    if (other < 0) return 1;
    printf("\nRESULT: same finger matched %d/5, other fingers matched the new print %d/3\n",
           same, other);
    return 0;
}

int elanmoc2_test_run(int debug) {
    libusb_context *ctx = NULL;
    int rc = 2;
    g_debug = debug;
    stopped = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (libusb_init(&ctx) != 0) return 1;

    g_h = libusb_open_device_with_vid_pid(ctx, 0x04f3, 0x0c4c);
    if (!g_h) g_h = libusb_open_device_with_vid_pid(ctx, 0x04f3, 0x0c00);
    if (!g_h) {
        printf("Sensor 04f3:0c4c / 0c00 not found, or it cannot be opened.\n");
    } else if (libusb_claim_interface(g_h, 0) != 0) {
        printf("Cannot claim interface 0, is something else using the sensor?\n");
        rc = 1;
    } else {
        void (*old_int)(int) = signal(SIGINT, on_signal);
        rc = run();
        signal(SIGINT, old_int);
        libusb_release_interface(g_h, 0);
    }
    if (g_h) libusb_close(g_h);
    g_h = NULL;
    libusb_exit(ctx);
    return rc;
}
