#include "arch/irq.h"
#include "drivers/pci.h"

#define PCI_CONFIG_ADDR 0x0CF8U
#define PCI_CONFIG_DATA 0x0CFCU

#define PCI_REG_VENDOR_ID   0x00U
#define PCI_REG_DEVICE_ID   0x02U
#define PCI_REG_COMMAND     0x04U
#define PCI_REG_PROG_IF     0x09U
#define PCI_REG_SUBCLASS    0x0AU
#define PCI_REG_CLASS_CODE  0x0BU
#define PCI_REG_HEADER_TYPE 0x0EU
#define PCI_REG_BAR0        0x10U

#define PCI_CMD_IO_SPACE    (1U << 0)
#define PCI_CMD_BUS_MASTER  (1U << 2)

static uint32_t pci_config_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (1U << 31) |
           ((uint32_t)bus << 16) |
           ((uint32_t)(slot & 0x1FU) << 11) |
           ((uint32_t)(func & 0x07U) << 8) |
           ((uint32_t)offset & 0xFCU);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    io_outl(PCI_CONFIG_ADDR, pci_config_addr(bus, slot, func, offset));
    return io_inl(PCI_CONFIG_DATA);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    io_outl(PCI_CONFIG_ADDR, pci_config_addr(bus, slot, func, offset));
    io_outl(PCI_CONFIG_DATA, value);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t dword = pci_read32(bus, slot, func, (uint8_t)(offset & 0xFCU));
    return (uint16_t)((dword >> ((offset & 2U) * 8U)) & 0xFFFFU);
}

void pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t value) {
    uint8_t aligned = (uint8_t)(offset & 0xFCU);
    uint32_t shift = (uint32_t)(offset & 2U) * 8U;
    uint32_t dword = pci_read32(bus, slot, func, aligned);
    dword &= ~(0xFFFFU << shift);
    dword |= ((uint32_t)value << shift);
    pci_write32(bus, slot, func, aligned, dword);
}

uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t dword = pci_read32(bus, slot, func, (uint8_t)(offset & 0xFCU));
    return (uint8_t)((dword >> ((offset & 3U) * 8U)) & 0xFFU);
}

static void pci_fill_device(uint8_t bus, uint8_t slot, uint8_t func,
                            uint16_t vendor_id, pci_device_t *out) {
    out->bus = bus;
    out->slot = slot;
    out->func = func;
    out->vendor_id = vendor_id;
    out->device_id = pci_read16(bus, slot, func, PCI_REG_DEVICE_ID);
    out->prog_if = pci_read8(bus, slot, func, PCI_REG_PROG_IF);
    out->subclass = pci_read8(bus, slot, func, PCI_REG_SUBCLASS);
    out->class_code = pci_read8(bus, slot, func, PCI_REG_CLASS_CODE);
    for (uint8_t i = 0; i < 6; ++i) {
        out->bar[i] = pci_read32(bus, slot, func, (uint8_t)(PCI_REG_BAR0 + i * 4U));
    }
}

static int pci_scan(int match_class, uint16_t vendor_id, uint16_t device_id,
                    uint8_t class_code, uint8_t subclass, pci_device_t *out) {
    if (!out) {
        return 0;
    }

    for (uint32_t bus = 0; bus < 256U; ++bus) {
        for (uint32_t slot = 0; slot < 32U; ++slot) {
            uint16_t v0 = pci_read16((uint8_t)bus, (uint8_t)slot, 0, PCI_REG_VENDOR_ID);
            if (v0 == 0xFFFFU) {
                continue;
            }
            uint8_t hdr = pci_read8((uint8_t)bus, (uint8_t)slot, 0, PCI_REG_HEADER_TYPE);
            uint32_t max_funcs = (hdr & 0x80U) ? 8U : 1U;

            for (uint32_t func = 0; func < max_funcs; ++func) {
                uint16_t v = (func == 0)
                    ? v0
                    : pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_VENDOR_ID);
                if (v == 0xFFFFU) {
                    continue;
                }

                if (match_class) {
                    uint8_t cc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_CLASS_CODE);
                    uint8_t sc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_SUBCLASS);
                    if (cc == class_code && sc == subclass) {
                        pci_fill_device((uint8_t)bus, (uint8_t)slot, (uint8_t)func, v, out);
                        return 1;
                    }
                } else {
                    uint16_t d = pci_read16((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_DEVICE_ID);
                    if (v == vendor_id && d == device_id) {
                        pci_fill_device((uint8_t)bus, (uint8_t)slot, (uint8_t)func, v, out);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

int pci_find_device(uint16_t vendor_id, uint16_t device_id, pci_device_t *out) {
    return pci_scan(0, vendor_id, device_id, 0, 0, out);
}

int pci_find_class(uint8_t class_code, uint8_t subclass, pci_device_t *out) {
    return pci_scan(1, 0, 0, class_code, subclass, out);
}

void pci_enable_bus_master_io(const pci_device_t *dev) {
    if (!dev) {
        return;
    }
    uint16_t cmd = pci_read16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND);
    cmd |= (uint16_t)(PCI_CMD_IO_SPACE | PCI_CMD_BUS_MASTER);
    pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, cmd);
}
