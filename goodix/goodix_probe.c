/*
 * goodix_probe.c
 *
 * See goodix_probe.h. Read-only, listen-only probe for the Goodix USB
 * fingerprint reader 27c6:5125. Only needs libusb.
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
 * Where the facts come from: the public notes of the Linux 27c6:5125 work
 * list bulk OUT 0x01, bulk IN 0x81 (64 byte
 * packets) and an interrupt IN 0x82. A real unit (issue #22) has the bulk pair
 * on interface 1 (CDC data) and the interrupt endpoint on interface 0, and say a clean start waits for a quiet
 * receive path first. This file only checks those facts against the real
 * descriptors. No code or tables were taken from that project (it is
 * GPL-2.0-or-later, this probe is its own LGPL implementation), and no
 * protocol command is built or sent here.
 *
 * What it checks, in order:
 *   1. the sensor enumerates (27c6:5125) and what its device and
 *      interface/endpoint descriptors look like;
 *   2. interface 0 and the bulk IN interface can be claimed (the first thing that can go wrong on
 *      macOS if something else owns the reader);
 *   3. the standard GET_STATUS control read (IN direction, allowed to fail);
 *   4. a short passive listen on the bulk IN endpoint. A timeout with no data
 *      is the good, expected result for an idle reader.
 * There is deliberately no code path that writes to the sensor.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include <libusb.h>

#include "goodix_probe.h"

#define PROBE_EP_IN_DEFAULT    0x81
#define PROBE_EP_INT_DEFAULT   0x82
#define PROBE_LISTEN_MS        500
#define PROBE_CTRL_TIMEOUT_MS  1000
#define PROBE_IN_BUF_SIZE      4096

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

/* Prints every interface/endpoint and picks the first bulk IN endpoint and
 * its interface. Leaves the default in place if none is found. */
static void print_config(libusb_device *dev, uint8_t *ep_in, int *ep_in_ifc) {
    struct libusb_config_descriptor *cfg = NULL;
    int r = libusb_get_active_config_descriptor(dev, &cfg);
    if (r != 0) r = libusb_get_config_descriptor(dev, 0, &cfg);
    if (r != 0 || !cfg) {
        printf("config descriptor: unavailable (%s)\n", libusb_error_name(r));
        return;
    }
    printf("config: value=%d interfaces=%d maxPower=%d mA\n",
           cfg->bConfigurationValue, cfg->bNumInterfaces, cfg->MaxPower * 2);
    int found_in = 0;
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
                if (a != 0) continue;
                int type = ep->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK;
                int is_in = (ep->bEndpointAddress & 0x80) != 0;
                if (type == LIBUSB_TRANSFER_TYPE_BULK && is_in && !found_in) {
                    *ep_in = ep->bEndpointAddress;
                    *ep_in_ifc = alt->bInterfaceNumber;
                    found_in = 1;
                }
            }
        }
    }
    libusb_free_config_descriptor(cfg);
    if (!found_in)
        printf("note: no bulk IN endpoint found on any interface, falling back to 0x%02x\n", *ep_in);
    else if (*ep_in != PROBE_EP_IN_DEFAULT)
        printf("note: bulk IN endpoint differs from the Linux notes' 0x%02x\n", PROBE_EP_IN_DEFAULT);
}

static void print_strings(libusb_device_handle *h, const struct libusb_device_descriptor *d) {
    unsigned char s[128];
    if (d->iManufacturer && libusb_get_string_descriptor_ascii(h, d->iManufacturer, s, sizeof(s)) > 0)
        printf("manufacturer string: %s\n", (char *)s);
    if (d->iProduct && libusb_get_string_descriptor_ascii(h, d->iProduct, s, sizeof(s)) > 0)
        printf("product string: %s\n", (char *)s);
    /* The serial number string is left out on purpose. */
}

int goodix_probe_run(int debug) {
    g_dbg = debug;
    printf("Goodix probe (27c6:5125), read-only and listen-only, nothing is sent to the sensor\n");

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
        if (d.idVendor == GOODIX_VID && d.idProduct == GOODIX_PID_5125) { found = list[i]; break; }
    }
    if (!found) {
        printf("sensor 27c6:5125 not found on the USB bus.\n"
               "Check that it shows up in System Information > USB and is powered in your USBMap.\n");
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

    uint8_t ep_in = PROBE_EP_IN_DEFAULT;
    int ep_in_ifc = 0;
    print_config(found, &ep_in, &ep_in_ifc);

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
        printf("The interface could not be claimed. Something else may own the reader\n"
               "(a macOS driver or another program). Send this log as it is.\n");
        libusb_close(h);
        libusb_exit(ctx);
        return 1;
    }

    if (ep_in_ifc != 0) {
        r = libusb_claim_interface(h, ep_in_ifc);
        printf("claim interface %d: %s\n", ep_in_ifc, libusb_error_name(r));
        if (r != 0) {
            printf("The data interface could not be claimed. Send this log as it is.\n");
            libusb_release_interface(h, 0);
            libusb_close(h);
            libusb_exit(ctx);
            return 1;
        }
    }

    /* Standard GET_STATUS, device recipient. Allowed to fail. */
    unsigned char st[2];
    printf("\n> control read: GET_STATUS (device)\n");
    r = libusb_control_transfer(h, 0x80, 0x00, 0, 0, st, sizeof(st), PROBE_CTRL_TIMEOUT_MS);
    if (r < 0) printf("  failed: %s (this one is allowed to fail)\n", libusb_error_name(r));
    else dump_hex("  reply", st, r);

    /* Passive listen. One bulk IN read, nothing is written first. */
    unsigned char *buf = malloc(PROBE_IN_BUF_SIZE);
    int got = 0, result = 0;
    if (buf) {
        printf("\n> passive listen on bulk IN 0x%02x for %d ms (nothing is sent)\n", ep_in, PROBE_LISTEN_MS);
        r = libusb_bulk_transfer(h, ep_in, buf, PROBE_IN_BUF_SIZE, &got, PROBE_LISTEN_MS);
        if (r == LIBUSB_ERROR_TIMEOUT && got == 0) {
            printf("  quiet: no data arrived (expected for an idle reader)\n");
        } else if (r == 0 || got > 0) {
            printf("  the reader sent data on its own:\n");
            dump_hex("  data", buf, got);
        } else {
            printf("  read failed: %s\n", libusb_error_name(r));
        }
        free(buf);
    }

    if (ep_in_ifc != 0) libusb_release_interface(h, ep_in_ifc);
    libusb_release_interface(h, 0);
    libusb_close(h);
    libusb_exit(ctx);
    printf("\nprobe finished, result: sensor opened and claimed\n");
    return result;
}
