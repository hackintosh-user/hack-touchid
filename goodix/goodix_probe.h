#ifndef __GOODIX_PROBE_H
#define __GOODIX_PROBE_H

/*
 * goodix_probe.h
 *
 * First base of the Goodix USB backend (27c6:5125, GitHub issue #22, reporter
 * has a Huawei MateBook 16). This is a READ-ONLY, LISTEN-ONLY probe: it finds
 * the sensor, prints its USB descriptors, claims interface 0 and then only
 * listens on the bulk IN endpoint for a short while. It sends NOTHING to the
 * sensor over bulk, never resets it and never writes to it. Its job is to
 * tell us whether macOS lets libusb open and claim this reader (no kernel
 * driver in the way), what its endpoints look like, and whether it stays
 * quiet when idle, which is what the Linux driver expects before it starts
 * talking. The first query (identity read) comes in a later step, once this
 * has run on real hardware.
 *
 * Run through the client:  sudo hack-touchid --probe-goodix --debug
 *
 * Licensed under the GNU LGPL 2.1 or later, see goodix_probe.c.
 */

#define GOODIX_VID       0x27c6
#define GOODIX_PID_5125  0x5125

/* Returns 0 if the sensor was opened and claimed, 1 if it was found but could
 * not be opened or claimed, 2 if it was not found at all, 3 on a libusb
 * initialisation failure. `debug` follows --debug / --debug-full: 0 = normal,
 * 1 = libusb transfer log on stderr, 2 = never truncate dumps. */
int goodix_probe_run(int debug);

#endif /* __GOODIX_PROBE_H */
