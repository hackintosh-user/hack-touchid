#ifndef __BCM5880_PROBE_H
#define __BCM5880_PROBE_H

/* First step of the Broadcom BCM5880 / Dell ControlVault2 backend
 * (0a5c:5834, GitHub issue #21). Run: sudo hack-touchid --probe-bcm5880 --debug
 * Returns 0 = init answered, 1 = found but no usable answer,
 * 2 = not found, 3 = libusb failed. */

#define BCM5880_VID 0x0a5c
#define BCM5880_PID 0x5834

int bcm5880_probe_run(int debug);

#endif
