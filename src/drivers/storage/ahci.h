#ifndef SWANOS_STORAGE_AHCI_H
#define SWANOS_STORAGE_AHCI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Scans PCI for AHCI controllers (0x01/0x06/0x01), initializes SATA drives,
 * and registers them with the block device registry.
 * Returns the number of SATA block devices registered. */
uint32_t ahci_init(void);

uint32_t ahci_get_controller_count(void);
uint32_t ahci_get_drive_count(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_AHCI_H */
