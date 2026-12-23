#ifndef SWANOS_STORAGE_PARTITION_H
#define SWANOS_STORAGE_PARTITION_H

#include "drivers/storage/block.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard GPT Partition Type GUIDs in UEFI little-endian byte order. */
extern const uint8_t PART_GUID_SWANFS[16]; /* 5357414E-4653-4F53-0001-5357414E4F53 */
extern const uint8_t PART_GUID_ESP[16];    /* C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
extern const uint8_t PART_GUID_MSFT[16];   /* EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 */

bool part_guid_eq(const uint8_t a[16], const uint8_t b[16]);
bool part_guid_is_zero(const uint8_t g[16]);

/* Parses GPT (primary + backup fallback with CRC32) or MBR/EBR on `disk`.
 * Registers child `<disk->name>pN` block devices.
 * Returns number of partitions registered (>= 0), or -1 on I/O error. */
int part_scan_disk(blkdev_t *disk);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_PARTITION_H */
