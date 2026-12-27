/* SPDX-License-Identifier: LGPL-2.1-or-later
 * ELAN 04f3:0c6e enroll and verify test, adapted from
 * github.com/s17765152890-gif/elan-fingerprint-macos (src/elan_match_test.c).
 * Matcher: elanpress by Filip Spanne, unmodified, see elanpress/.
 *
 * Diagnostic only. Templates stay in memory and are wiped on exit. No image
 * is saved, no password is read and nothing is installed. */
#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libusb.h>

#include "elan_capture.h"
#include "elanpress-match.h"

#define ENROLL_TOUCHES   8
#define VERIFY_TOUCHES   5
#define FRAMES_PER_TOUCH 10
#define BG_FRAMES        12
#define TOUCH_TIMEOUT_S  90

static volatile sig_atomic_t cancelled;
static void on_signal(int s) { (void)s; cancelled = 1; }

static int read_frame(elan_capture_device *dev, unsigned short *out) {
    if (cancelled) return 0;
    int rc = elan_capture_frame(dev, out, ELAN_PIXELS, 3000);
    if (rc != 0) {
        fprintf(stderr, "Capture failed: %s\n", libusb_error_name(rc));
        return 0;
    }
    usleep(80000);
    return !cancelled;
}

static int calibrate(elan_capture_device *dev, unsigned short *bg) {
    unsigned short frame[ELAN_PIXELS];
    static unsigned long sum[ELAN_PIXELS];
    printf("Keep your finger off the sensor, reading the background...\n");
    for (int i = 0; i < BG_FRAMES; i++) {
        if (!read_frame(dev, frame)) return 0;
        for (int j = 0; j < ELAN_PIXELS; j++) sum[j] += frame[j];
    }
    for (int j = 0; j < ELAN_PIXELS; j++) bg[j] = (unsigned short)(sum[j] / BG_FRAMES);
    return 1;
}

/* One touch: wait for a clear pad, collect frames while touched, extract
 * features. Returns NULL on timeout, error or a poor image (*retry = 1). */
static ElanpressFeatures *capture(elan_capture_device *dev, const unsigned short *bg,
                                  int *retry) {
    unsigned short frame[ELAN_PIXELS];
    GSList *list = NULL;
    int n = 0, clear = 0, started = 0;
    time_t deadline = time(NULL) + TOUCH_TIMEOUT_S;
    ElanpressFeatures *features = NULL;
    *retry = 0;

    while (!cancelled && time(NULL) < deadline) {
        if (!read_frame(dev, frame)) break;
        ElanpressTouchStats stats;
        int touched = elanpress_frame_has_touch(frame, bg, ELAN_PIXELS, &stats);
        if (!started) {
            if (!touched) {
                if (++clear == 4) printf("Touch the sensor lightly and hold...\n");
                continue;
            }
            if (clear < 4) { clear = 0; continue; }
            started = 1;
        }
        if (!touched) continue;

        GSList *node = calloc(1, sizeof(*node));
        if (node) node->data = malloc(sizeof(frame));
        if (!node || !node->data) { free(node); break; }
        memcpy(node->data, frame, sizeof(frame));
        node->next = list;
        list = node;
        if (++n < FRAMES_PER_TOUCH) continue;

        unsigned char *img = elanpress_process_frames(list, n, bg, ELAN_PIXELS);
        if (img) {
            double quality = elanpress_image_quality(img, ELAN_PIXELS);
            features = elanpress_image_features(img, ELAN_WIDTH, ELAN_HEIGHT);
            printf("Lift your finger. contrast=%.1f keypoints=%u\n",
                   quality, features ? features->n : 0);
            if (quality < ELANPRESS_MIN_QUALITY_STDDEV || !features ||
                features->n < ELANPRESS_MATCH_MIN_PAIRS) {
                printf("Poor image, try this one again.\n");
                if (features) elanpress_features_free(features);
                features = NULL;
                *retry = 1;
            }
            memset(img, 0, ELAN_PIXELS);
            free(img);
        }
        break;
    }

    while (list) {
        GSList *next = list->next;
        memset(list->data, 0, sizeof(frame));
        free(list->data);
        free(list);
        list = next;
    }
    return features;
}

static ElanpressFeatures *capture_good(elan_capture_device *dev, const unsigned short *bg) {
    ElanpressFeatures *f = NULL;
    int retry = 1;
    for (int tries = 0; tries < 3 && !f && retry && !cancelled; tries++)
        f = capture(dev, bg, &retry);
    return f;
}

static int wait_return(const char *msg) {
    printf("\n%s Press Return to continue.\n", msg);
    int c;
    do { c = getchar(); if (c == EOF) return 0; } while (c != '\n');
    return !cancelled;
}

/* Returns the number of touches accepted, or -1 if a capture failed. */
static int verify_round(elan_capture_device *dev, const unsigned short *bg,
                        ElanpressFeatures **enrolled, const char *label) {
    int accepted = 0;
    for (int i = 0; i < VERIFY_TOUCHES; i++) {
        printf("\n%s %d/%d\n", label, i + 1, VERIFY_TOUCHES);
        ElanpressFeatures *f = capture_good(dev, bg);
        if (!f) return -1;
        unsigned best = 0;
        for (int j = 0; j < ENROLL_TOUCHES; j++) {
            unsigned score = elanpress_match_features(f, enrolled[j]);
            if (score > best) best = score;
        }
        elanpress_features_free(f);
        int match = best >= ELANPRESS_MATCH_MIN_PAIRS;
        printf("score=%u threshold=%d %s\n", best, ELANPRESS_MATCH_MIN_PAIRS,
               match ? "MATCH" : "no match");
        accepted += match;
    }
    return accepted;
}

static int self_test(void) {
    static unsigned char a[ELAN_PIXELS], b[ELAN_PIXELS], blank[ELAN_PIXELS];
    unsigned x = 13, y = 999;
    for (int i = 0; i < ELAN_PIXELS; i++) {
        x = x * 1664525u + 1013904223u;
        y = y * 1664525u + 1013904223u;
        a[i] = x >> 24;
        b[i] = y >> 24;
    }
    ElanpressFeatures *fa = elanpress_image_features(a, ELAN_WIDTH, ELAN_HEIGHT);
    ElanpressFeatures *fb = elanpress_image_features(b, ELAN_WIDTH, ELAN_HEIGHT);
    ElanpressFeatures *fz = elanpress_image_features(blank, ELAN_WIDTH, ELAN_HEIGHT);
    unsigned same = elanpress_match_features(fa, fa);
    unsigned other = elanpress_match_features(fa, fb);
    unsigned zero = elanpress_match_features(fa, fz);
    printf("self-test: keypoints=%u same=%u unrelated=%u blank=%u\n", fa->n, same, other, zero);
    int ok = same >= ELANPRESS_MATCH_MIN_PAIRS && other < ELANPRESS_MATCH_MIN_PAIRS && zero == 0;
    elanpress_features_free(fa);
    elanpress_features_free(fb);
    elanpress_features_free(fz);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test")) return self_test();
    if (argc != 1) {
        printf("Usage: %s [--self-test]\nEnroll and verify test, nothing is saved.\n", argv[0]);
        return argc == 2 && !strcmp(argv[1], "--help") ? 0 : 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    elan_capture_device *dev = NULL;
    static unsigned short bg[ELAN_PIXELS];
    ElanpressFeatures *enrolled[ENROLL_TOUCHES] = { 0 };
    int rc = 1, genuine, other;

    printf("ELAN 04f3:0c6e enroll and verify test. Control+C stops it.\n");
    if (!wait_return("Take your finger off the sensor.")) return 1;
    int open_rc = elan_capture_open(&dev);
    if (open_rc != 0) {
        fprintf(stderr, "Cannot open the sensor: %s\n", libusb_error_name(open_rc));
        return 1;
    }
    if (!calibrate(dev, bg)) goto done;

    printf("\nEnroll ONE finger %d times, changing the angle a little each time.\n", ENROLL_TOUCHES);
    for (int i = 0; i < ENROLL_TOUCHES; i++) {
        printf("\nEnroll %d/%d\n", i + 1, ENROLL_TOUCHES);
        if (!(enrolled[i] = capture_good(dev, bg))) goto done;
    }
    if (!wait_return("Now verify with the SAME finger.")) goto done;
    if ((genuine = verify_round(dev, bg, enrolled, "Same finger")) < 0) goto done;
    if (!wait_return("Now use OTHER fingers, not the enrolled one.")) goto done;
    if ((other = verify_round(dev, bg, enrolled, "Other finger")) < 0) goto done;

    printf("\nRESULT: same finger accepted %d/%d, other fingers accepted %d/%d\n",
           genuine, VERIFY_TOUCHES, other, VERIFY_TOUCHES);
    rc = 0;

done:
    for (int i = 0; i < ENROLL_TOUCHES; i++)
        if (enrolled[i]) {
            memset(enrolled[i]->kp, 0, enrolled[i]->n * sizeof(ElanpressKeypoint));
            elanpress_features_free(enrolled[i]);
        }
    memset(bg, 0, sizeof(bg));
    elan_capture_close(dev);
    return rc;
}
