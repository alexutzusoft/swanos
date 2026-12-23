#include "drivers/i2c/acpi_i2c.h"

#ifndef SWANOS_HOST_TEST
#include "kernel/swanos.h"
#endif

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

typedef struct __attribute__((packed)) {
    char     signature[8]; /* "RSD PTR " */
    uint8_t  checksum;
    char     oem_id[6];
    uint8_t  revision;
    uint32_t rsdt_addr;
    uint32_t length;
    uint64_t xsdt_addr;
    uint8_t  ext_checksum;
    uint8_t  reserved[3];
} acpi_rsdp_t;

typedef struct __attribute__((packed)) {
    char     signature[4];
    uint32_t length;
    uint8_t  revision;
    uint8_t  checksum;
    char     oem_id[6];
    char     oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_rev;
} acpi_sdt_hdr_t;

/* Microsoft HID-over-I2C _DSM UUID: 3cdff6f7-4267-4555-ad05-b30a3d8938de */
static const uint8_t k_i2c_hid_uuid[16] = {
    0xF7, 0xF6, 0xDF, 0x3C, 0x67, 0x42, 0x55, 0x45,
    0xAD, 0x05, 0xB3, 0x0A, 0x3D, 0x89, 0x38, 0xDE,
};

/* EISAID("PNP0C50") = 0x500CD041 (little-endian: 41 D0 0C 50) */
static const uint8_t k_eisa_pnp0c50[4] = {0x41, 0xD0, 0x0C, 0x50};

static int bytes_eq(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int acpi_checksum_ok(const uint8_t *buf, uint32_t len) {
    uint8_t sum = 0U;
    for (uint32_t i = 0; i < len; ++i) {
        sum = (uint8_t)(sum + buf[i]);
    }
    return sum == 0U;
}

static int ensure_mapped(uint64_t phys, uint64_t len) {
#ifdef SWANOS_HOST_TEST
    (void)phys;
    (void)len;
    return phys != 0ULL && len != 0ULL;
#else
    if (phys == 0ULL || len == 0ULL || len > (4ULL * 1024ULL * 1024ULL)) {
        return 0;
    }
    uint64_t start = phys & ~(SWANOS_PAGE_SIZE - 1ULL);
    uint64_t end   = (phys + len + SWANOS_PAGE_SIZE - 1ULL) & ~(SWANOS_PAGE_SIZE - 1ULL);
    for (uint64_t a = start; a < end; a += SWANOS_PAGE_SIZE) {
        if (vmm_virt_to_phys(a) == 0ULL) {
            if (!vmm_map_page(a, a, VMM_PTE_PRESENT | VMM_PTE_WRITABLE)) {
                return 0;
            }
        }
    }
    return 1;
#endif
}

static uint16_t read_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_u64(const uint8_t *p) {
    return (uint64_t)read_u32(p) | ((uint64_t)read_u32(p + 4) << 32);
}

static void extract_ctrl_hint(const uint8_t *src, uint32_t max_len, char out[16]) {
    out[0] = '\0';
    if (max_len == 0U) {
        return;
    }
    /* Copy last path segment (after final '.') if present */
    uint32_t len = 0U;
    while (len < max_len && src[len] != 0U) {
        ++len;
    }
    uint32_t start = 0U;
    for (uint32_t i = 0; i < len; ++i) {
        if (src[i] == '.' || src[i] == '\\') {
            start = i + 1U;
        }
    }
    uint32_t j = 0U;
    for (uint32_t i = start; i < len && j < 15U; ++i) {
        uint8_t c = src[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out[j++] = (char)c;
        }
    }
    out[j] = '\0';
}

static void scan_aml_for_amd_i2c(const uint8_t *aml, uint32_t len, acpi_i2c_info_t *info) {
    for (uint32_t i = 0; i + 8U < len && info->ctrl_count < ACPI_MAX_I2C_CTRLS; ++i) {
        if (!bytes_eq(aml + i, (const uint8_t *)"AMDI0010", 8U) &&
            !bytes_eq(aml + i, (const uint8_t *)"AMDI0019", 8U)) {
            continue;
        }

        /* Scan forward within device body for Memory32Fixed (0x86, len=0x0009) */
        uint32_t limit = i + 512U;
        if (limit > len) limit = len;
        for (uint32_t j = i + 8U; j + 12U <= limit; ++j) {
            if (aml[j] == 0x5BU && aml[j + 1U] == 0x82U) {
                break; /* Next DeviceOp */
            }
            if (aml[j] == 0x86U && aml[j + 1U] == 0x09U && aml[j + 2U] == 0x00U) {
                uint32_t base = read_u32(aml + j + 4U);
                uint32_t sz   = read_u32(aml + j + 8U);
                if (base >= 0xF0000000U && sz >= 0x100U && (base & 0xFFU) == 0U) {
                    int dup = 0;
                    for (uint32_t k = 0; k < info->ctrl_count; ++k) {
                        if (info->ctrls[k].mmio_base == base) {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup) {
                        acpi_i2c_ctrl_t *c = &info->ctrls[info->ctrl_count++];
                        c->mmio_base = base;
                        c->mmio_len  = sz;
                        c->name[0] = 'A';
                        c->name[1] = 'M';
                        c->name[2] = 'D';
                        c->name[3] = (char)('0' + (info->ctrl_count - 1U));
                        c->name[4] = '\0';
                    }
                    break;
                }
            }
        }
    }
}

static int parse_dsm_hid_reg(const uint8_t *aml, uint32_t start, uint32_t limit,
                             uint16_t *reg_out) {
    /* Look for Microsoft HID-over-I2C UUID inside device window */
    for (uint32_t i = start; i + 16U <= limit; ++i) {
        if (!bytes_eq(aml + i, k_i2c_hid_uuid, 16U)) {
            continue;
        }
        uint32_t wend = i + 16U + 128U;
        if (wend > limit) wend = limit;

        /*
         * Inside _DSM, Function 0 returns Buffer { 0x03 } (0x11 ...),
         * Function 1 returns integer wHIDDescRegister via ReturnOp (0xA4).
         * Skip any Return(Zero) (0xA4 0x00) or Return(Buffer) (0xA4 0x11).
         */
        for (uint32_t j = i + 16U; j + 2U <= wend; ++j) {
            if (aml[j] != 0xA4U) {
                continue;
            }
            uint8_t op = aml[j + 1U];
            if (op == 0x11U) {
                continue; /* BufferOp (Func 0) */
            }
            if (op == 0x01U) {
                *reg_out = 0x0001U; /* OneOp */
                return 1;
            }
            if (op == 0x0AU && j + 3U <= wend) {
                *reg_out = (uint16_t)aml[j + 2U]; /* BytePrefix */
                return 1;
            }
            if (op == 0x0BU && j + 4U <= wend) {
                *reg_out = read_u16(aml + j + 2U); /* WordPrefix */
                return 1;
            }
        }
    }
    return 0;
}

static void scan_aml_for_pnp0c50(const uint8_t *aml, uint32_t len, acpi_i2c_info_t *info) {
    for (uint32_t i = 0; i + 8U < len && info->hid_count < ACPI_MAX_I2C_HIDS; ++i) {
        int hit = 0;
        uint32_t skip = 0U;

        if (i + 5U <= len && aml[i] == 0x0CU && bytes_eq(aml + i + 1U, k_eisa_pnp0c50, 4U)) {
            hit = 1;
            skip = 5U;
        } else if (i + 7U <= len && bytes_eq(aml + i, (const uint8_t *)"PNP0C50", 7U)) {
            hit = 1;
            skip = 7U;
        } else if (i + 8U <= len && bytes_eq(aml + i, (const uint8_t *)"ACPI0C50", 8U)) {
            hit = 1;
            skip = 8U;
        }
        if (!hit) {
            continue;
        }

        uint32_t limit = i + 2048U;
        if (limit > len) limit = len;

        /* Find end of this device block (next DeviceOp) */
        uint32_t dev_end = limit;
        for (uint32_t k = i + skip; k + 2U <= limit; ++k) {
            if (aml[k] == 0x5BU && aml[k + 1U] == 0x82U) {
                dev_end = k;
                break;
            }
        }

        /* Look for I2cSerialBusV2 large resource descriptor (0x8E) */
        int found_bus = 0;
        uint16_t slave_addr = 0U;
        uint32_t speed_hz = 400000U;
        char ctrl_hint[16];
        ctrl_hint[0] = '\0';

        for (uint32_t j = i + skip; j + 18U <= dev_end; ++j) {
            if (aml[j] != 0x8EU) {
                continue;
            }
            uint16_t dlen = read_u16(aml + j + 1U);
            if (dlen < 16U || j + 3U + dlen > dev_end) {
                continue;
            }
            uint8_t bus_type = aml[j + 5U];
            uint16_t tflags  = read_u16(aml + j + 7U);
            uint16_t tdata   = read_u16(aml + j + 10U);
            if (bus_type != 0x01U || (tflags & 1U) != 0U || tdata < 6U) {
                continue; /* Not 7-bit I2C */
            }
            if (12U + 6U > 3U + dlen) {
                continue;
            }
            uint32_t spd  = read_u32(aml + j + 12U);
            uint16_t addr = read_u16(aml + j + 16U);
            if (addr < 0x08U || addr > 0x77U) {
                continue;
            }
            slave_addr = addr;
            speed_hz = (spd >= 10000U && spd <= 1000000U) ? spd : 400000U;
            uint32_t src_off = 12U + tdata;
            if (src_off < 3U + dlen) {
                extract_ctrl_hint(aml + j + src_off, (uint32_t)(3U + dlen) - src_off, ctrl_hint);
            }
            found_bus = 1;
            break;
        }

        if (!found_bus) {
            continue;
        }

        uint16_t desc_reg = 0x0001U;
        int has_dsm = parse_dsm_hid_reg(aml, i + skip, dev_end, &desc_reg);

        /* Deduplicate identical (addr, reg, hint) */
        int dup = 0;
        for (uint32_t k = 0; k < info->hid_count; ++k) {
            if (info->hids[k].slave_addr == slave_addr &&
                info->hids[k].hid_desc_reg == desc_reg) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            continue;
        }

        acpi_i2c_hid_dev_t *hd = &info->hids[info->hid_count++];
        hd->slave_addr = slave_addr;
        hd->hid_desc_reg = desc_reg;
        hd->bus_speed_hz = speed_hz;
        hd->has_dsm_reg = has_dsm;
        for (uint32_t c = 0; c < sizeof(hd->ctrl_hint); ++c) {
            hd->ctrl_hint[c] = ctrl_hint[c];
        }
    }
}

static void scan_sdt_aml(uint64_t table_phys, acpi_i2c_info_t *info) {
    if (!ensure_mapped(table_phys, sizeof(acpi_sdt_hdr_t))) {
        return;
    }
    const acpi_sdt_hdr_t *hdr = (const acpi_sdt_hdr_t *)(uintptr_t)table_phys;
    if (hdr->length < sizeof(acpi_sdt_hdr_t) || hdr->length > (4U * 1024U * 1024U)) {
        return;
    }
    if (!ensure_mapped(table_phys, hdr->length)) {
        return;
    }
    const uint8_t *raw = (const uint8_t *)(uintptr_t)table_phys;
    if (!acpi_checksum_ok(raw, hdr->length)) {
        return;
    }

    info->tables_scanned++;
    const uint8_t *aml = raw + sizeof(acpi_sdt_hdr_t);
    uint32_t aml_len = hdr->length - (uint32_t)sizeof(acpi_sdt_hdr_t);

    scan_aml_for_amd_i2c(aml, aml_len, info);
    scan_aml_for_pnp0c50(aml, aml_len, info);
}

int acpi_i2c_scan(uint64_t rsdp_phys, acpi_i2c_info_t *out) {
    if (!out) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    if (rsdp_phys == 0ULL) {
        return 0;
    }

    if (!ensure_mapped(rsdp_phys, 36ULL)) {
        return 0;
    }
    const acpi_rsdp_t *rsdp = (const acpi_rsdp_t *)(uintptr_t)rsdp_phys;
    if (!bytes_eq((const uint8_t *)rsdp->signature, (const uint8_t *)"RSD PTR ", 8U)) {
        return 0;
    }
    if (!acpi_checksum_ok((const uint8_t *)rsdp, 20U)) {
        return 0;
    }

    uint64_t root_phys = 0ULL;
    int is_xsdt = 0;
    if (rsdp->revision >= 2U && rsdp->length >= 36U &&
        acpi_checksum_ok((const uint8_t *)rsdp, rsdp->length) &&
        rsdp->xsdt_addr != 0ULL) {
        root_phys = rsdp->xsdt_addr;
        is_xsdt = 1;
    } else if (rsdp->rsdt_addr != 0U) {
        root_phys = (uint64_t)rsdp->rsdt_addr;
    } else {
        return 0;
    }

    if (!ensure_mapped(root_phys, sizeof(acpi_sdt_hdr_t))) {
        return 0;
    }
    const acpi_sdt_hdr_t *root = (const acpi_sdt_hdr_t *)(uintptr_t)root_phys;
    if (root->length < sizeof(acpi_sdt_hdr_t) || root->length > 65536U) {
        return 0;
    }
    if (!ensure_mapped(root_phys, root->length)) {
        return 0;
    }
    const uint8_t *root_raw = (const uint8_t *)(uintptr_t)root_phys;
    if (!acpi_checksum_ok(root_raw, root->length)) {
        return 0;
    }

    uint32_t entry_sz = is_xsdt ? 8U : 4U;
    uint32_t body_len = root->length - (uint32_t)sizeof(acpi_sdt_hdr_t);
    uint32_t count = body_len / entry_sz;

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *ep = root_raw + sizeof(acpi_sdt_hdr_t) + i * entry_sz;
        uint64_t tbl = is_xsdt ? read_u64(ep) : (uint64_t)read_u32(ep);
        if (tbl == 0ULL || !ensure_mapped(tbl, sizeof(acpi_sdt_hdr_t))) {
            continue;
        }
        const acpi_sdt_hdr_t *hdr = (const acpi_sdt_hdr_t *)(uintptr_t)tbl;
        if (hdr->length < sizeof(acpi_sdt_hdr_t)) {
            continue;
        }

        if (bytes_eq((const uint8_t *)hdr->signature, (const uint8_t *)"FACP", 4U)) {
            if (!ensure_mapped(tbl, hdr->length)) {
                continue;
            }
            const uint8_t *fadt = (const uint8_t *)(uintptr_t)tbl;
            uint64_t dsdt = 0ULL;
            if (hdr->length >= 148U) {
                dsdt = read_u64(fadt + 140U); /* X_DSDT */
            }
            if (dsdt == 0ULL && hdr->length >= 44U) {
                dsdt = (uint64_t)read_u32(fadt + 40U); /* DSDT */
            }
            if (dsdt != 0ULL) {
                scan_sdt_aml(dsdt, out);
            }
        } else if (bytes_eq((const uint8_t *)hdr->signature, (const uint8_t *)"SSDT", 4U)) {
            scan_sdt_aml(tbl, out);
        }
    }

    return out->tables_scanned > 0U;
}
