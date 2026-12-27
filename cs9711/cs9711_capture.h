/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef CS9711_CAPTURE_H
#define CS9711_CAPTURE_H

/* Capture test for the Chipsailing CS9711: three touches, image statistics
 * only, nothing saved. Returns 0 if all three frames arrived, 1 on failure,
 * 2 if the sensor was not found. */
int cs9711_capture_run(int debug);

#endif
