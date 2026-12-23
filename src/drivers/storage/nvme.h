#ifndef SWANOS_STORAGE_NVME_H
#define SWANOS_STORAGE_NVME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Scans PCI for NVMe controllers (0x01/0x08/0x02), initializes Admin & I/O
 * queues, identifies active namespaces, and registers BLK_BUS_NVME devices.
 * Returns the number of NVMe namespace block devices registered. */
uint32_t nvme_init(void);

uint32_t nvme_get_controller_count(void);
uint32_t nvme_get_drive_count(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_NVME_H */
