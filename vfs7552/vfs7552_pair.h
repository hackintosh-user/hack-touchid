#ifndef __VFS7552_PAIR_H
#define __VFS7552_PAIR_H

/* Pairing for Synaptics VFS7552 (138a:0092). DESTRUCTIVE: factory resets
 * the sensor (Windows Hello prints are lost) and writes a new pairing.
 * Asks for a typed confirmation first. Experimental: the flash layout
 * comes from python-validity's unfinished device/0092 branch.
 *
 * Returns 0 on success, 1 on failure, 2 if the sensor was not found,
 * 3 if the user did not confirm. */
int vfs7552_pair_run(int debug);

/* Uploads the firmware to a paired sensor (flash partition 2). Fetches the
 * file first if needed. Same return codes as above, without 3. */
int vfs7552_upload_fw_run(int debug);

/* Read-only: prints ROM info and sensor type of a paired sensor. */
int vfs7552_identify_run(int debug);

/* Calibrates the sensor (needs pairing and firmware). Nothing is written to
 * its flash. */
int vfs7552_calibrate_run(int debug);

/* One finger capture test (run --calibrate-7552 first). Enrolls nothing. */
int vfs7552_capture_run(int debug);

#endif
