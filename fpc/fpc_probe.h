#ifndef __FPC_PROBE_H
#define __FPC_PROBE_H

/* First step of the FPC1022 backend (10a5:9200, GitHub issue #31).
 * Run: sudo hack-touchid --probe-fpc --debug
 * Returns 0 = state read answered, 1 = found but no answer,
 * 2 = not found, 3 = libusb failed. */

#define FPC_VID 0x10a5
#define FPC_PID 0x9200

int fpc_probe_run(int debug);

#endif
