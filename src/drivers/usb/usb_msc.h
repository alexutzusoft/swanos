#ifndef SWANOS_USB_MSC_H
#define SWANOS_USB_MSC_H

#include <stdint.h>
#include "drivers/usb/usb.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initializes USB Mass Storage (Bulk-Only Transport + SCSI) class state. */
void usb_msc_init(void);

/* Attaches a USB MSC BOT interface discovered during USB enumeration. */
int  usb_msc_attach(usb_device_t *dev, const usb_iface_desc_t *iface,
                    const usb_ep_desc_t *ep_in, const usb_ep_desc_t *ep_out);

/* Detaches any USB MSC drives belonging to a disconnected USB device. */
void usb_msc_detach_device(usb_device_t *dev);

/* Called by storage_init() once blk_init() has run: registers all MSC drives
 * that were discovered during usb_init() and marks the block layer ready for
 * subsequent live hot-plug registrations. Returns count registered so far. */
uint32_t usb_msc_register_pending(void);

/* Returns the number of currently active USB MSC drives. */
uint32_t usb_msc_get_drive_count(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_USB_MSC_H */
