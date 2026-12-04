#ifndef __CS9711_PROBE_H
#define __CS9711_PROBE_H

/*
 * cs9711_probe.h
 *
 * First base of the Chipsailing CS9711 backend (2541:0236, GitHub issue #24,
 * an external USB fingerprint dongle). This is a READ-ONLY probe: it finds
 * the sensor, prints its USB descriptors, claims interface 0 and sends ONE
 * 8 byte command, the state query ("init") that the Linux libfprint CS9711
 * driver sends first on every open, then reads the 8 byte answer. It never
 * sends the reset or the scan command, never captures an image and never
 * writes anything to the sensor. Its job is to tell us whether the dongle
 * answers that query on macOS the way it does on Linux.
 *
 * The Linux driver also lists the PID 2541:9711 for the same family, so
 * either ID is accepted.
 *
 * Run through the client:  sudo hack-touchid --probe-cs9711 --debug
 *
 * Licensed under the GNU LGPL 2.1 or later, see cs9711_probe.c.
 */

#define CS9711_VID        0x2541
#define CS9711_PID_0236   0x0236
#define CS9711_PID_9711   0x9711

/* Returns 0 if the sensor answered the state query with the expected 8 bytes,
 * 1 if it was found but did not answer as expected (or could not be opened or
 * claimed), 2 if it was not found at all, 3 on a libusb initialisation
 * failure. `debug` follows --debug / --debug-full: 0 = normal, 1 = libusb
 * transfer log on stderr, 2 = never truncate dumps. */
int cs9711_probe_run(int debug);

#endif /* __CS9711_PROBE_H */
