#ifndef SWANOS_HID_CORE_H
#define SWANOS_HID_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Limits */
#define HID_MAX_FIELDS    48U
#define HID_MAX_KEYS      32U

/* Device roles */
#define HID_ROLE_NONE     0U
#define HID_ROLE_KBD      1U
#define HID_ROLE_MOUSE    2U
#define HID_ROLE_TABLET   3U

/* Parsed field kinds */
#define HID_FK_NONE       0U
#define HID_FK_KBD_MOD    1U /* Variable keyboard modifiers 0xE0..0xE7 */
#define HID_FK_KBD_ARRAY  2U /* Array key codes (6KRO) */
#define HID_FK_KBD_BIT    3U /* Variable key bitmap (NKRO) */
#define HID_FK_BTN        4U /* Mouse/tablet/touchpad buttons */
#define HID_FK_X          5U
#define HID_FK_Y          6U
#define HID_FK_WHEEL      7U
#define HID_FK_LED        8U /* Output LED (Num/Caps/Scroll) */

typedef struct {
    uint8_t  kind;
    uint8_t  is_output;
    uint8_t  report_id;
    uint8_t  flags;
    uint16_t bit_offset;
    uint16_t bit_size;
    uint16_t count;
    uint16_t usage_base;
    int32_t  logical_min;
    int32_t  logical_max;
} hid_field_t;

typedef struct {
    uint8_t     role;
    uint8_t     has_report_id;
    uint8_t     led_report_id;
    uint8_t     led_has_output;
    uint8_t     input_mode_rid; /* Optional PTP Input Mode Feature Report ID */
    uint8_t     has_input_mode; /* 1 if Digitizer Input Mode (0x0D/0x52) seen */
    hid_field_t fields[HID_MAX_FIELDS];
    uint32_t    field_count;

    /* Keyboard previous state */
    uint8_t     prev_mods;
    uint8_t     prev_keys[HID_MAX_KEYS];
    uint8_t     prev_key_count;
} hid_desc_state_t;

/* Shared HID Report Descriptor parser & report decoder (src/drivers/hid_core.c) */
int      hid_core_parse_report_desc(hid_desc_state_t *st, const uint8_t *desc, uint16_t len);
void     hid_core_process_report(hid_desc_state_t *st, const uint8_t *buf, uint16_t len,
                                 uint32_t screen_w, uint32_t screen_h);
void     hid_core_process_boot_kbd(hid_desc_state_t *st, const uint8_t *buf, uint16_t len);
void     hid_core_process_boot_mouse(const uint8_t *buf, uint16_t len);
uint16_t hid_core_pack_leds(const hid_desc_state_t *st, uint8_t led_mask,
                            uint8_t *out, uint16_t max_out, uint16_t *rid_out);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_HID_CORE_H */
