#ifndef SWANOS_DW_I2C_H
#define SWANOS_DW_I2C_H

#include <stdint.h>
#include "drivers/i2c/acpi_i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DW_I2C_MAX_CTRLS 8U

typedef struct {
    volatile uint8_t *mmio;
    uint32_t          mmio_len;
    uint8_t           is_amd;
    uint8_t           speed_fast; /* 1 = 400 kHz, 0 = 100 kHz */
    char              name[8];
} dw_i2c_ctrl_t;

int  dw_i2c_discover(const acpi_i2c_info_t *acpi,
                     uint32_t *intel_count_out,
                     uint32_t *amd_count_out);
uint32_t       dw_i2c_get_count(void);
dw_i2c_ctrl_t *dw_i2c_get_ctrl(uint32_t idx);

/* Low-level polled master transfers (return 1 on success, 0 on NACK/abort/timeout) */
int dw_i2c_init_mmio(dw_i2c_ctrl_t *c, volatile uint8_t *mmio, uint32_t mmio_len,
                     int is_intel_lpss, int is_amd, const char *name);
int dw_i2c_write(dw_i2c_ctrl_t *c, uint16_t addr7, const uint8_t *buf, uint16_t len);
int dw_i2c_read(dw_i2c_ctrl_t *c, uint16_t addr7, uint8_t *buf, uint16_t len);
int dw_i2c_write_read(dw_i2c_ctrl_t *c, uint16_t addr7,
                      const uint8_t *wbuf, uint16_t wlen,
                      uint8_t *rbuf, uint16_t rlen);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_DW_I2C_H */
