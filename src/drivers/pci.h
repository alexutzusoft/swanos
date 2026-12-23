#ifndef SWANOS_PCI_H
#define SWANOS_PCI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint32_t bar[6];
} pci_device_t;

/* Type 1 PCI configuration space access (ports 0xCF8 / 0xCFC) */
uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);
uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t value);
uint8_t  pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t value);

/* Bus enumeration helpers */
int  pci_find_device(uint16_t vendor_id, uint16_t device_id, pci_device_t *out);
int  pci_find_class(uint8_t class_code, uint8_t subclass, pci_device_t *out);
int  pci_find_class_progif(uint8_t class_code, uint8_t subclass, uint8_t prog_if,
                           pci_device_t *out, int max_out);
int  pci_read_bar(const pci_device_t *dev, uint8_t bar_index,
                  uint64_t *base_out, uint64_t *size_out, int *is_io_out);
void pci_enable_bus_master_io(const pci_device_t *dev);
void pci_enable_bus_master_mmio(const pci_device_t *dev);
void pci_ensure_d0(const pci_device_t *dev);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_PCI_H */
