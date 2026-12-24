/*
 * bcm5880_probe.c
 *
 * Probe for the Broadcom BCM5880 / Dell ControlVault2 (0a5c:5834). Prints the
 * USB descriptors, tries to claim interface 0 and, only if that works, sends
 * one command: the plain init (0x00400082). No session is opened, nothing is
 * enrolled or deleted, and the USB configuration is not changed.
 *
 * Protocol and init bytes from Amos Lobianco's MIT licensed
 * github.com/Amossella/controlvault-fingerprint-macos
 * (Copyright (c) 2026 Amos Lobianco).
 */

#include <stdio.h>
#include <stdint.h>
#include <libusb.h>

#include "bcm5880_probe.h"

#define EP_OUT 0x01
#define EP_IN  0x81
#define EP_INT 0x85
#define TIMEOUT_MS 4000

/* seq=1, length=0x38, command 0x00400082, counter=1, one 4 byte zero param */
static const unsigned char INIT_CMD[56] = {
    0x01,0x00,0x00,0x00, 0x38,0x00,0x00,0x00, 0x82,0x00,0x40,0x00, 0x01,0x00,0x00,0x00,
    0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
    0,0,0,0, 0,0,0,0, 0x0c,0x00,0x00,0x00, 0x00,0x00,0x00,0x00,
    0x04,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
};

static void dump_hex(const char *label, const unsigned char *b, int len) {
    printf("%s (%d bytes):", label, len);
    for (int i = 0; i < len; i++) printf("%s%02x ", (i % 16) ? "" : "\n    ", b[i]);
    printf("\n");
}

static void print_config(libusb_device *dev) {
    struct libusb_config_descriptor *cfg = NULL;
    int r = libusb_get_config_descriptor(dev, 0, &cfg);
    if (r != 0 || !cfg) {
        printf("config descriptor: unavailable (%s)\n", libusb_error_name(r));
        return;
    }
    printf("config: value=%d interfaces=%d\n", cfg->bConfigurationValue, cfg->bNumInterfaces);
    for (int i = 0; i < cfg->bNumInterfaces; i++) {
        const struct libusb_interface_descriptor *alt = &cfg->interface[i].altsetting[0];
        printf("  interface %d: class=0x%02x endpoints=%d\n",
               alt->bInterfaceNumber, alt->bInterfaceClass, alt->bNumEndpoints);
        for (int e = 0; e < alt->bNumEndpoints; e++)
            printf("    endpoint 0x%02x attributes=0x%02x maxPacket=%d\n",
                   alt->endpoint[e].bEndpointAddress, alt->endpoint[e].bmAttributes,
                   alt->endpoint[e].wMaxPacketSize);
    }
    libusb_free_config_descriptor(cfg);
}

static int send_init(libusb_device_handle *h) {
    unsigned char cmd[sizeof(INIT_CMD)], notif[16], rsp[1024];
    int n = 0, r;
    for (size_t i = 0; i < sizeof(cmd); i++) cmd[i] = INIT_CMD[i];

    dump_hex("> init", cmd, sizeof(cmd));
    r = libusb_bulk_transfer(h, EP_OUT, cmd, sizeof(cmd), &n, TIMEOUT_MS);
    if (r != 0) { printf("write failed: %s\n", libusb_error_name(r)); return 1; }

    r = libusb_interrupt_transfer(h, EP_INT, notif, sizeof(notif), &n, TIMEOUT_MS);
    if (r != 0) printf("interrupt read: %s\n", libusb_error_name(r));
    else dump_hex("< notification", notif, n);

    r = libusb_bulk_transfer(h, EP_IN, rsp, sizeof(rsp), &n, TIMEOUT_MS);
    if (r != 0) { printf("read failed: %s\n", libusb_error_name(r)); return 1; }
    dump_hex("< reply", rsp, n);
    if (n < 24) return 1;
    uint32_t status = (uint32_t)rsp[20] | (uint32_t)rsp[21] << 8 |
                      (uint32_t)rsp[22] << 16 | (uint32_t)rsp[23] << 24;
    printf("status: 0x%08x\n", status);
    return status == 0 ? 0 : 1;
}

int bcm5880_probe_run(int debug) {
    libusb_context *ctx = NULL;
    printf("BCM5880 probe (0a5c:5834), one init command only\n");
    if (libusb_init(&ctx) < 0) { printf("libusb_init failed\n"); return 3; }
    libusb_set_option(ctx, LIBUSB_OPTION_LOG_LEVEL,
                      debug ? LIBUSB_LOG_LEVEL_DEBUG : LIBUSB_LOG_LEVEL_NONE);

    libusb_device **list = NULL;
    ssize_t count = libusb_get_device_list(ctx, &list);
    libusb_device *dev = NULL;
    struct libusb_device_descriptor d = {0};
    for (ssize_t i = 0; i < count; i++) {
        if (libusb_get_device_descriptor(list[i], &d) == 0 &&
            d.idVendor == BCM5880_VID && d.idProduct == BCM5880_PID) { dev = list[i]; break; }
    }
    if (!dev) {
        printf("sensor 0a5c:5834 not found on the USB bus.\n");
        libusb_free_device_list(list, 1);
        libusb_exit(ctx);
        return 2;
    }
    printf("device: %04x:%04x bcdDevice=0x%04x configs=%d\n",
           d.idVendor, d.idProduct, d.bcdDevice, d.bNumConfigurations);
    print_config(dev);

    libusb_device_handle *h = NULL;
    int r = libusb_open(dev, &h);
    libusb_free_device_list(list, 1);
    if (r != 0 || !h) {
        printf("open failed: %s (run with sudo)\n", libusb_error_name(r));
        libusb_exit(ctx);
        return 1;
    }
    int active = -1;
    r = libusb_get_configuration(h, &active);
    printf("active configuration: %d (%s)\n", active, libusb_error_name(r));

    int result = 1;
    r = libusb_claim_interface(h, 0);
    printf("claim interface 0: %s\n", libusb_error_name(r));
    if (r == 0) {
        result = send_init(h);
        libusb_release_interface(h, 0);
    } else {
        printf("Older firmware reports configuration 0 and may need a helper kext. Send this log as it is.\n");
    }
    libusb_close(h);
    libusb_exit(ctx);
    printf("probe finished, result: %s\n", result == 0 ? "sensor answered init" : "no usable answer");
    return result;
}
