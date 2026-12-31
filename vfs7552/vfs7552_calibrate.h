#ifndef VFS7552_CALIBRATE_H
#define VFS7552_CALIBRATE_H

#include <libusb.h>
#include "metallica_mis_tls.h"

/* Calibrates a sensor of type 0x581 over an open TLS session. Writes nothing
 * to the sensor's flash: the results are saved as files in the current
 * directory. Returns 0 on success, -1 on failure. */
int vfs7552_calibrate(metallica_mis_tls_t *tls, libusb_context *ctx, libusb_device_handle *h);

/* Captures one finger on the sensor, using htid-7552-calib-data.bin from the
 * current directory. The image stays on the chip. Nothing is enrolled.
 * Returns 0 on success, -1 on failure. */
int vfs7552_capture(metallica_mis_tls_t *tls, libusb_device_handle *h);

#endif
