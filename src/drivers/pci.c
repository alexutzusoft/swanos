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
#define PCI_CMD_MEM_SPACE   (1U << 1)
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

void pci_write8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint8_t value) {
    uint8_t aligned = (uint8_t)(offset & 0xFCU);
    uint32_t shift = (uint32_t)(offset & 3U) * 8U;
    uint32_t dword = pci_read32(bus, slot, func, aligned);
    dword &= ~(0xFFU << shift);
    dword |= ((uint32_t)value << shift);
    pci_write32(bus, slot, func, aligned, dword);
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

int pci_find_class_progif(uint8_t class_code, uint8_t subclass, uint8_t prog_if,
                          pci_device_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return 0;
    }

    int count = 0;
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

                uint8_t cc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_CLASS_CODE);
                uint8_t sc = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_SUBCLASS);
                uint8_t pi = pci_read8((uint8_t)bus, (uint8_t)slot, (uint8_t)func, PCI_REG_PROG_IF);
                if (cc == class_code && sc == subclass && pi == prog_if) {
                    pci_fill_device((uint8_t)bus, (uint8_t)slot, (uint8_t)func, v, &out[count]);
                    ++count;
                    if (count >= max_out) {
                        return count;
                    }
                }
            }
        }
    }
    return count;
}

int pci_read_bar(const pci_device_t *dev, uint8_t bar_index,
                 uint64_t *base_out, uint64_t *size_out, int *is_io_out) {
    if (!dev || bar_index >= 6U) {
        return 0;
    }

    uint8_t reg = (uint8_t)(PCI_REG_BAR0 + bar_index * 4U);
    uint32_t lo = pci_read32(dev->bus, dev->slot, dev->func, reg);
    if (lo == 0U && ((lo & 1U) == 0U)) {
        return 0;
    }

    int is_io = (lo & 1U) != 0U;
    uint16_t orig_cmd = pci_read16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND);
    uint64_t base = 0;
    uint64_t size = 0;

    if (is_io) {
        base = (uint64_t)(lo & ~0x03U);
        if (size_out) {
            pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND,
                        (uint16_t)(orig_cmd & ~(PCI_CMD_IO_SPACE | PCI_CMD_MEM_SPACE)));
            pci_write32(dev->bus, dev->slot, dev->func, reg, 0xFFFFFFFFU);
            uint32_t mask = pci_read32(dev->bus, dev->slot, dev->func, reg) & ~0x03U;
            pci_write32(dev->bus, dev->slot, dev->func, reg, lo);
            pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, orig_cmd);
            if (mask != 0U) {
                size = (uint64_t)(~mask + 1U);
            }
        }
    } else {
        uint8_t type = (uint8_t)((lo >> 1) & 0x03U);
        if (type == 0x02U && bar_index < 5U) {
            uint8_t reg_hi = (uint8_t)(reg + 4U);
            uint32_t hi = pci_read32(dev->bus, dev->slot, dev->func, reg_hi);
            base = ((uint64_t)hi << 32) | (uint64_t)(lo & ~0x0FU);
            if (size_out) {
                pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND,
                            (uint16_t)(orig_cmd & ~(PCI_CMD_IO_SPACE | PCI_CMD_MEM_SPACE)));
                pci_write32(dev->bus, dev->slot, dev->func, reg, 0xFFFFFFFFU);
                pci_write32(dev->bus, dev->slot, dev->func, reg_hi, 0xFFFFFFFFU);
                uint32_t m_lo = pci_read32(dev->bus, dev->slot, dev->func, reg) & ~0x0FU;
                uint32_t m_hi = pci_read32(dev->bus, dev->slot, dev->func, reg_hi);
                pci_write32(dev->bus, dev->slot, dev->func, reg, lo);
                pci_write32(dev->bus, dev->slot, dev->func, reg_hi, hi);
                pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, orig_cmd);
                uint64_t mask = ((uint64_t)m_hi << 32) | (uint64_t)m_lo;
                if (mask != 0ULL) {
                    size = (~mask) + 1ULL;
                }
            }
        } else {
            base = (uint64_t)(lo & ~0x0FU);
            if (size_out) {
                pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND,
                            (uint16_t)(orig_cmd & ~(PCI_CMD_IO_SPACE | PCI_CMD_MEM_SPACE)));
                pci_write32(dev->bus, dev->slot, dev->func, reg, 0xFFFFFFFFU);
                uint32_t mask = pci_read32(dev->bus, dev->slot, dev->func, reg) & ~0x0FU;
                pci_write32(dev->bus, dev->slot, dev->func, reg, lo);
                pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, orig_cmd);
                if (mask != 0U) {
                    size = (uint64_t)(~mask + 1U);
                }
            }
        }
    }

    if (base_out) *base_out = base;
    if (size_out) *size_out = size;
    if (is_io_out) *is_io_out = is_io;
    return base != 0ULL;
}

void pci_enable_bus_master_io(const pci_device_t *dev) {
    if (!dev) {
        return;
    }
    uint16_t cmd = pci_read16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND);
    cmd |= (uint16_t)(PCI_CMD_IO_SPACE | PCI_CMD_BUS_MASTER);
    pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, cmd);
}

void pci_enable_bus_master_mmio(const pci_device_t *dev) {
    if (!dev) {
        return;
    }
    uint16_t cmd = pci_read16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND);
    cmd |= (uint16_t)(PCI_CMD_MEM_SPACE | PCI_CMD_BUS_MASTER);
    pci_write16(dev->bus, dev->slot, dev->func, PCI_REG_COMMAND, cmd);
}

/*
 * Wake a PCI function from D1/D2/D3hot into D0 via the standard
 * Power Management capability (ID 0x01). Safe no-op if unsupported.
 */
void pci_ensure_d0(const pci_device_t *dev) {
    if (!dev) {
        return;
    }
    uint16_t status = pci_read16(dev->bus, dev->slot, dev->func, 0x06U);
    if ((status & (1U << 4)) == 0U) {
        return; /* No capabilities list */
    }

    uint8_t cap = (uint8_t)(pci_read8(dev->bus, dev->slot, dev->func, 0x34U) & 0xFCU);
    for (uint32_t iter = 0; iter < 48U && cap >= 0x40U; ++iter) {
        uint8_t id = pci_read8(dev->bus, dev->slot, dev->func, cap);
        if (id == 0x01U) {
            uint8_t pmcsr_off = (uint8_t)(cap + 4U);
            uint16_t pmcsr = pci_read16(dev->bus, dev->slot, dev->func, pmcsr_off);
            if ((pmcsr & 0x03U) != 0U) {
                pci_write16(dev->bus, dev->slot, dev->func, pmcsr_off,
                            (uint16_t)(pmcsr & ~0x03U));
                /* Standard PCI PM D3->D0 recovery delay (~10 ms). */
                if (pit_get_hz() != 0U) {
                    uint64_t target = pit_get_uptime_ms() + 10ULL;
                    for (uint32_t spin = 0; spin < 200000U; ++spin) {
                        if (pit_get_uptime_ms() >= target) break;
                        __asm__ volatile("pause");
                    }
                } else {
                    for (volatile uint32_t spin = 0; spin < 200000U; ++spin) {
                        __asm__ volatile("pause");
                    }
                }
            }
            return;
        }
        uint8_t next = (uint8_t)(pci_read8(dev->bus, dev->slot, dev->func,
                                           (uint8_t)(cap + 1U)) & 0xFCU);
        if (next == 0U || next == cap) {
            break;
        }
        cap = next;
    }
}
