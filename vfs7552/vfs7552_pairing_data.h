#ifndef __VFS7552_PAIRING_DATA_H
#define __VFS7552_PAIRING_DATA_H

/* Pairing inputs for Synaptics VFS7552 (138a:0092). Data only, nothing
 * here talks to the sensor. */

#include <stddef.h>
#include "metallica_mis_init_flash.h" /* metallica_mis_partition_info_t */

extern const unsigned char vfs7552_reset_blob[];
extern const size_t vfs7552_reset_blob_len;
extern const unsigned char vfs7552_init_hardcoded[];
extern const size_t vfs7552_init_hardcoded_len;
extern const unsigned char vfs7552_init_hardcoded_clean_slate[];
extern const size_t vfs7552_init_hardcoded_clean_slate_len;
extern const unsigned char vfs7552_db_write_enable[];
extern const size_t vfs7552_db_write_enable_len;
extern const unsigned char vfs7552_partition_signature[];
extern const size_t vfs7552_partition_signature_len;

extern const metallica_mis_partition_info_t vfs7552_flash_layout[5];

#endif
