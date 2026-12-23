#ifndef SWANOS_I2C_HID_H
#define SWANOS_I2C_HID_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t ctrl_count;
    uint32_t intel_ctrls;
    uint32_t amd_ctrls;
    uint32_t acpi_devices;
    uint32_t hid_devices;
} i2c_hid_stats_t;

int  i2c_hid_init(uint32_t screen_w, uint32_t screen_h);
void i2c_hid_poll(void);
void i2c_hid_get_stats(i2c_hid_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_I2C_HID_H */
