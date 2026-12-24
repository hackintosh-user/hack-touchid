/*
 * fpc_probe.c
 *
 * Read-only probe for the Fingerprint Cards FPC1022 (10a5:9200). Prints the
 * USB descriptors, tries to claim interface 0 and sends one vendor IN
 * request, GET_STATE (0x50). It never sends an OUT request, never reads the
 * TLS key blob and never captures an image.
 *
 * Request numbers from CPAht's MIT licensed
 * github.com/CPAht/macOS-FPC-Fingerprint (Copyright (c) 2026 CPAht).
 */

#include <stdio.h>
#include <libusb.h>

#include "fpc_probe.h"

#define FPC_GET_STATE 0x50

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

int fpc_probe_run(int debug) {
    libusb_context *ctx = NULL;
    printf("FPC1022 probe (10a5:9200), read-only\n");
    if (libusb_init(&ctx) < 0) { printf("libusb_init failed\n"); return 3; }
    libusb_set_option(ctx, LIBUSB_OPTION_LOG_LEVEL,
                      debug ? LIBUSB_LOG_LEVEL_DEBUG : LIBUSB_LOG_LEVEL_NONE);

    libusb_device **list = NULL;
    ssize_t count = libusb_get_device_list(ctx, &list);
    libusb_device *dev = NULL;
    struct libusb_device_descriptor d = {0};
    for (ssize_t i = 0; i < count; i++) {
        if (libusb_get_device_descriptor(list[i], &d) == 0 &&
            d.idVendor == FPC_VID && d.idProduct == FPC_PID) { dev = list[i]; break; }
    }
    if (!dev) {
        printf("sensor 10a5:9200 not found on the USB bus.\n");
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
    int claimed = libusb_claim_interface(h, 0);
    printf("claim interface 0: %s\n", libusb_error_name(claimed));

    unsigned char state[72];
    int n = libusb_control_transfer(h,
        LIBUSB_ENDPOINT_IN | LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_DEVICE,
        FPC_GET_STATE, 0, 0, state, sizeof(state), 2000);
    int result = 1;
    if (n < 0) {
        printf("GET_STATE: %s\n", libusb_error_name(n));
    } else {
        printf("GET_STATE (%d bytes):", n);
        for (int i = 0; i < n; i++) printf("%s%02x ", (i % 16) ? "" : "\n    ", state[i]);
        printf("\n");
        if (n > 0) result = 0;
    }

    if (claimed == 0) libusb_release_interface(h, 0);
    libusb_close(h);
    libusb_exit(ctx);
    printf("probe finished, result: %s\n", result == 0 ? "sensor answered" : "no answer");
    return result;
}
