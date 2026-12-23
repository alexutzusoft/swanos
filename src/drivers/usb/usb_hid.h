#ifndef SWANOS_USB_HID_H
#define SWANOS_USB_HID_H

#include <stdint.h>
#include "drivers/usb/usb.h"

#ifdef __cplusplus
extern "C" {
#endif

void usb_hid_init(uint32_t screen_w, uint32_t screen_h);
int  usb_hid_attach(usb_device_t *dev, const usb_iface_desc_t *iface,
                    const usb_ep_desc_t *ep_in, uint16_t report_desc_len);
void usb_hid_detach_device(usb_device_t *dev);
void usb_hid_poll(void);
void usb_hid_get_stats(uint32_t *keyboards, uint32_t *mice, uint32_t *tablets);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_USB_HID_H */
