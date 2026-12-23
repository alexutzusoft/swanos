#ifndef SWANOS_ACPI_I2C_H
#define SWANOS_ACPI_I2C_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACPI_MAX_I2C_CTRLS 8U
#define ACPI_MAX_I2C_HIDS  8U

typedef struct {
    uint64_t mmio_base;
    uint32_t mmio_len;
    char     name[8]; /* e.g. "I2CA", "I2C0" */
} acpi_i2c_ctrl_t;

typedef struct {
    uint16_t slave_addr;     /* 7-bit I2C slave address */
    uint16_t hid_desc_reg;   /* wHIDDescRegister from _DSM (default 0x0001) */
    uint32_t bus_speed_hz;   /* Connection speed from I2cSerialBusV2 */
    int      has_dsm_reg;    /* 1 if extracted from _DSM, 0 if defaulted */
    char     ctrl_hint[16];  /* e.g. "I2C0", "I2CA", or "" */
} acpi_i2c_hid_dev_t;

typedef struct {
    acpi_i2c_ctrl_t    ctrls[ACPI_MAX_I2C_CTRLS];
    uint32_t           ctrl_count;
    acpi_i2c_hid_dev_t hids[ACPI_MAX_I2C_HIDS];
    uint32_t           hid_count;
    uint32_t           tables_scanned;
} acpi_i2c_info_t;

int acpi_i2c_scan(uint64_t rsdp_phys, acpi_i2c_info_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_ACPI_I2C_H */
