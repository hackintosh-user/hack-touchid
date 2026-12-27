/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef ELANMOC2_TEST_H
#define ELANMOC2_TEST_H

/* Enroll and verify test for ELAN match-on-chip sensors 04f3:0c4c and
 * 04f3:0c00. Adds one print to the sensor after a typed confirmation. Never
 * deletes or wipes. Returns 0 on success, 1 on failure, 2 if the sensor was
 * not found, 3 if cancelled. */
int elanmoc2_test_run(int debug);

#endif
