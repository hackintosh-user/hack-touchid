/*
 * cs9711_probe.c
 *
 * See cs9711_probe.h. Read-only probe for the Chipsailing CS9711 USB
 * fingerprint dongle (2541:0236, also 2541:9711). Only needs libusb.
 *
 * Copyright (C) 2026 Mohammad
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * Where the protocol comes from: the Linux libfprint CS9711 driver (LGPL 2.1
 * or later), which talks to the dongle with 8 byte commands on bulk OUT 0x01
 * and reads on bulk IN 0x81. A command is EA, the command type, four zero
 * bytes, the type again, EA. This file is a fresh implementation of that
 * framing, nothing is copied from it.
 *
 * What it checks, in order:
 *   1. the sensor enumerates (2541:0236 or 2541:9711) and what its device and
 *      interface/endpoint descriptors look like;
 *   2. interface 0 can be claimed;
 *   3. the state query (type 0x01) gets an answer on bulk IN, and whether
 *      that answer is the 8 bytes the Linux driver expects as "ready".
 *
 * The state query is the ONLY command this file ever sends. There is
 * deliberately no code path that builds the reset (0x02) or scan (0x04)
 * command.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include <libusb.h>

#include "cs9711_probe.h"

#define PROBE_EP_OUT_DEFAULT   0x01
#define PROBE_EP_IN_DEFAULT    0x81
#define PROBE_CMD_LEN          8
#define PROBE_IN_BUF_SIZE      8000   /* the Linux driver reads up to this much */
#define PROBE_TIMEOUT_MS       1000
#define PROBE_CTRL_TIMEOUT_MS  1000

#define CS9711_CMD_STATE       0x01   /* "init", the only command sent */

static const unsigned char CS9711_STATE_READY[PROBE_CMD_LEN] =
    { 0xea, 0x01, 0x62, 0xa0, 0x00, 0x00, 0xc3, 0xea };

static int g_dbg = 0;

static void dump_hex(const char *label, const unsigned char *buf, int len) {
    int limit = len;
    if (g_dbg < 2 && limit > 64) limit = 64;
    printf("%s (%d bytes):", label, len);
    for (int i = 0; i < limit; i++) {
        if (i % 16 == 0) printf("\n    ");
        printf("%02x ", buf[i]);
    }
    if (limit < len) printf("\n    ... (%d more bytes, use --debug-full to see all)", len - limit);
    printf("\n");
}

static const char *xfer_name(uint8_t attr) {
    switch (attr & LIBUSB_TRANSFER_TYPE_MASK) {
        case LIBUSB_TRANSFER_TYPE_CONTROL:     return "control";
        case LIBUSB_TRANSFER_TYPE_ISOCHRONOUS: return "isochronous";
        case LIBUSB_TRANSFER_TYPE_BULK:        return "bulk";
        case LIBUSB_TRANSFER_TYPE_INTERRUPT:   return "interrupt";
        default:                               return "?";
    }
}

/* Prints every interface/endpoint and picks the first bulk OUT and bulk IN
 * endpoint of interface 0. Leaves the defaults in place for whatever is not
 * found. */
static void print_config(libusb_device *dev, uint8_t *ep_out, uint8_t *ep_in) {
    struct libusb_config_descriptor *cfg = NULL;
    int r = libusb_get_active_config_descriptor(dev, &cfg);
    if (r != 0) r = libusb_get_config_descriptor(dev, 0, &cfg);
    if (r != 0 || !cfg) {
        printf("config descriptor: unavailable (%s)\n", libusb_error_name(r));
        return;
    }
    printf("config: value=%d interfaces=%d maxPower=%d mA\n",
           cfg->bConfigurationValue, cfg->bNumInterfaces, cfg->MaxPower * 2);
    int found_out = 0, found_in = 0;
    for (int i = 0; i < cfg->bNumInterfaces; i++) {
        const struct libusb_interface *ifc = &cfg->interface[i];
        for (int a = 0; a < ifc->num_altsetting; a++) {
            const struct libusb_interface_descriptor *alt = &ifc->altsetting[a];
            printf("  interface %d alt %d: class=0x%02x subclass=0x%02x protocol=0x%02x endpoints=%d\n",
                   alt->bInterfaceNumber, alt->bAlternateSetting, alt->bInterfaceClass,
                   alt->bInterfaceSubClass, alt->bInterfaceProtocol, alt->bNumEndpoints);
            for (int e = 0; e < alt->bNumEndpoints; e++) {
                const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
                printf("    endpoint 0x%02x %s %s maxPacket=%d interval=%d\n",
                       ep->bEndpointAddress,
                       (ep->bEndpointAddress & 0x80) ? "IN " : "OUT",
                       xfer_name(ep->bmAttributes), ep->wMaxPacketSize, ep->bInterval);
                if (alt->bInterfaceNumber != 0 || a != 0) continue;
                int type = ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK;
                int is_in = (ep->bEndpointAddress & 0x80) != 0;
                if (type == LIBUSB_TRANSFER_TYPE_BULK && !is_in && !found_out) { *ep_out = ep->bEndpointAddress; found_out = 1; }
                if (type == LIBUSB_TRANSFER_TYPE_BULK && is_in && !found_in)   { *ep_in = ep->bEndpointAddress; found_in = 1; }
            }
        }
    }
    libusb_free_config_descriptor(cfg);
    if (!found_out || !found_in)
        printf("note: no bulk IN/OUT pair found on interface 0, falling back to 0x%02x / 0x%02x\n",
               *ep_out, *ep_in);
    else if (*ep_out != PROBE_EP_OUT_DEFAULT || *ep_in != PROBE_EP_IN_DEFAULT)
        printf("note: bulk endpoints differ from the Linux driver's 0x%02x / 0x%02x\n",
               PROBE_EP_OUT_DEFAULT, PROBE_EP_IN_DEFAULT);
}

static void print_strings(libusb_device_handle *h, const struct libusb_device_descriptor *d) {
    unsigned char s[128];
    if (d->iManufacturer && libusb_get_string_descriptor_ascii(h, d->iManufacturer, s, sizeof(s)) > 0)
        printf("manufacturer string: %s\n", (char *)s);
    if (d->iProduct && libusb_get_string_descriptor_ascii(h, d->iProduct, s, sizeof(s)) > 0)
        printf("product string: %s\n", (char *)s);
    /* The serial number string is left out on purpose. */
}

int cs9711_probe_run(int debug) {
    g_dbg = debug;
    printf("CS9711 probe (2541:0236 or 2541:9711), read-only, one state query, nothing else is sent\n");

    libusb_context *ctx = NULL;
    if (libusb_init(&ctx) < 0) {
        printf("libusb_init failed\n");
        return 3;
    }
    libusb_set_option(ctx, LIBUSB_OPTION_LOG_LEVEL,
                      debug ? LIBUSB_LOG_LEVEL_DEBUG : LIBUSB_LOG_LEVEL_NONE);

    libusb_device **list = NULL;
    ssize_t n = libusb_get_device_list(ctx, &list);
    libusb_device *found = NULL;
    for (ssize_t i = 0; i < n; i++) {
        struct libusb_device_descriptor d;
        if (libusb_get_device_descriptor(list[i], &d) != 0) continue;
        if (d.idVendor == CS9711_VID &&
            (d.idProduct == CS9711_PID_0236 || d.idProduct == CS9711_PID_9711)) { found = list[i]; break; }
    }
    if (!found) {
        printf("sensor 2541:0236 / 2541:9711 not found on the USB bus.\n"
               "Check that it shows up in System Information > USB.\n");
        libusb_free_device_list(list, 1);
        libusb_exit(ctx);
        return 2;
    }

    struct libusb_device_descriptor d;
    libusb_get_device_descriptor(found, &d);
    printf("device: %04x:%04x bcdUSB=%x.%02x bcdDevice=0x%04x class=0x%02x subclass=0x%02x protocol=0x%02x "
           "maxPacket0=%d configs=%d\n",
           d.idVendor, d.idProduct, d.bcdUSB >> 8, d.bcdUSB & 0xff, d.bcdDevice,
           d.bDeviceClass, d.bDeviceSubClass, d.bDeviceProtocol, d.bMaxPacketSize0, d.bNumConfigurations);

    uint8_t ep_out = PROBE_EP_OUT_DEFAULT, ep_in = PROBE_EP_IN_DEFAULT;
    print_config(found, &ep_out, &ep_in);

    libusb_device_handle *h = NULL;
    int r = libusb_open(found, &h);
    libusb_free_device_list(list, 1);
    if (r != 0 || !h) {
        printf("\nopen failed: %s (run with sudo, and close anything else using the sensor)\n",
               libusb_error_name(r));
        libusb_exit(ctx);
        return 1;
    }
    libusb_set_auto_detach_kernel_driver(h, 1);
    print_strings(h, &d);

    int cfg_value = 0;
    if (libusb_get_configuration(h, &cfg_value) == 0 && cfg_value == 0) {
        printf("\nno active configuration, selecting configuration 1: %s\n",
               libusb_error_name(libusb_set_configuration(h, 1)));
    }

    r = libusb_claim_interface(h, 0);
    printf("\nclaim interface 0: %s\n", libusb_error_name(r));
    if (r != 0) {
        printf("The interface could not be claimed. Something else may own the dongle.\n"
               "Send this log as it is.\n");
        libusb_close(h);
        libusb_exit(ctx);
        return 1;
    }

    unsigned char cmd[PROBE_CMD_LEN] = { 0xea, CS9711_CMD_STATE, 0, 0, 0, 0, CS9711_CMD_STATE, 0xea };
    unsigned char *rsp = malloc(PROBE_IN_BUF_SIZE);
    int result = 1;
    if (rsp) {
        int sent = 0, got = 0;
        printf("\n> state query (type 0x01, the first command the Linux driver sends)\n");
        dump_hex("  sent", cmd, PROBE_CMD_LEN);
        r = libusb_bulk_transfer(h, ep_out, cmd, PROBE_CMD_LEN, &sent, PROBE_TIMEOUT_MS);
        if (r != 0) {
            printf("  write failed: %s\n", libusb_error_name(r));
        } else {
            r = libusb_bulk_transfer(h, ep_in, rsp, PROBE_IN_BUF_SIZE, &got, PROBE_TIMEOUT_MS);
            if (r != 0) {
                printf("  read failed: %s\n", libusb_error_name(r));
            } else {
                dump_hex("  reply", rsp, got);
                if (got == PROBE_CMD_LEN && memcmp(rsp, CS9711_STATE_READY, PROBE_CMD_LEN) == 0) {
                    printf("  matches the 8 bytes the Linux driver expects as ready\n");
                    result = 0;
                } else if (got == PROBE_CMD_LEN && rsp[0] == 0xea && rsp[PROBE_CMD_LEN - 1] == 0xea) {
                    printf("  right framing (EA ... EA), but different content than the Linux driver expects\n");
                    result = 0;
                } else {
                    printf("  not the 8 byte EA ... EA framing (the Linux notes say the dongle sometimes\n"
                           "  answers out of sequence, so run it again once before reading too much into this)\n");
                }
            }
        }
        free(rsp);
    }

    libusb_release_interface(h, 0);
    libusb_close(h);
    libusb_exit(ctx);
    printf("\nprobe finished, result: %s\n",
           result == 0 ? "sensor answered the state query" : "no usable answer to the state query");
    return result;
}
