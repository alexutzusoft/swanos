#ifndef SWANOS_STORAGE_ATA_PIO_H
#define SWANOS_STORAGE_ATA_PIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Scans PCI IDE controllers (0x01/0x01) and legacy primary/secondary channels
 * (0x1F0/0x3F6, 0x170/0x376), skips ATAPI/floating-bus/AHCI-owned drives,
 * and registers BLK_BUS_IDE block devices.
 * Returns the number of IDE block devices registered. */
uint32_t ata_pio_init(void);

uint32_t ata_pio_get_drive_count(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_STORAGE_ATA_PIO_H */
