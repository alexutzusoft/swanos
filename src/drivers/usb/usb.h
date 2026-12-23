#ifndef SWANOS_USB_H
#define SWANOS_USB_H

#include <stddef.h>
#include <stdint.h>
#include "drivers/pci.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Limits */
#define USB_MAX_CONTROLLERS 8U
#define USB_MAX_DEVICES     32U
#define USB_MAX_HUBS        8U
#define USB_MAX_HUB_PORTS   16U
#define USB_MAX_HUB_DEPTH   4U
#define USB_MAX_ROOT_PORTS  32U
#define USB_MAX_INTERFACES  8U
#define USB_MAX_ENDPOINTS   8U

/* PCI class/subclass/prog_if for USB host controllers */
#define PCI_CLASS_SERIAL    0x0CU
#define PCI_SUBCLASS_USB    0x03U
#define PCI_PROGIF_UHCI     0x00U
#define PCI_PROGIF_OHCI     0x10U
#define PCI_PROGIF_EHCI     0x20U
#define PCI_PROGIF_XHCI     0x30U

/* Controller types */
#define USB_HC_UHCI 0U
#define USB_HC_OHCI 1U
#define USB_HC_EHCI 2U
#define USB_HC_XHCI 3U

/* USB device speeds */
#define USB_SPEED_LOW   0U /* 1.5 Mbps */
#define USB_SPEED_FULL  1U /* 12 Mbps  */
#define USB_SPEED_HIGH  2U /* 480 Mbps */
#define USB_SPEED_SUPER 3U /* 5 Gbps+  */

/* USB request types */
#define USB_RT_DIR_IN      0x80U
#define USB_RT_DIR_OUT     0x00U
#define USB_RT_TYPE_STD    0x00U
#define USB_RT_TYPE_CLASS  0x20U
#define USB_RT_TYPE_VENDOR 0x40U
#define USB_RT_RECIP_DEV   0x00U
#define USB_RT_RECIP_IFACE 0x01U
#define USB_RT_RECIP_EP    0x02U
#define USB_RT_RECIP_OTHER 0x03U

/* Standard USB requests */
#define USB_REQ_GET_STATUS    0x00U
#define USB_REQ_CLEAR_FEATURE 0x01U
#define USB_REQ_SET_FEATURE   0x03U
#define USB_REQ_SET_ADDRESS   0x05U
#define USB_REQ_GET_DESC      0x06U
#define USB_REQ_SET_CONFIG    0x09U
#define USB_REQ_SET_HUB_DEPTH 0x0CU

/* Descriptor types */
#define USB_DESC_DEVICE    0x01U
#define USB_DESC_CONFIG    0x02U
#define USB_DESC_INTERFACE 0x04U
#define USB_DESC_ENDPOINT  0x05U
#define USB_DESC_HID       0x21U
#define USB_DESC_REPORT    0x22U
#define USB_DESC_HUB       0x29U
#define USB_DESC_SS_HUB    0x2AU

/* Device / Interface classes */
#define USB_CLASS_HID          0x03U
#define USB_CLASS_MSC          0x08U
#define USB_CLASS_HUB          0x09U

/* USB Mass Storage subclass / protocol (BOT) */
#define USB_MSC_SUBCLASS_SCSI  0x06U
#define USB_MSC_PROTO_BOT      0x50U

/* Bulk transfer return codes */
#define USB_BULK_OK            0
#define USB_BULK_ERR          (-1)
#define USB_BULK_STALL        (-2)

/* Endpoint transfer types */
#define USB_EP_TYPE_CONTROL 0U
#define USB_EP_TYPE_ISOC    1U
#define USB_EP_TYPE_BULK    2U
#define USB_EP_TYPE_INTR    3U

/* Hub port feature selectors */
#define USB_HUB_FEAT_PORT_RESET    4U
#define USB_HUB_FEAT_PORT_POWER    8U
#define USB_HUB_FEAT_C_CONNECTION  16U
#define USB_HUB_FEAT_C_ENABLE      17U
#define USB_HUB_FEAT_C_SUSPEND     18U
#define USB_HUB_FEAT_C_OVER_CUR    19U
#define USB_HUB_FEAT_C_RESET       20U
#define USB_HUB_FEAT_BH_PORT_RESET 28U
#define USB_HUB_FEAT_C_PORT_LINK   25U
#define USB_HUB_FEAT_C_BH_RESET    29U

/* Hub port status bits (USB 2.0) */
#define USB_HUB_PS_CONNECTION   (1U << 0)
#define USB_HUB_PS_ENABLE       (1U << 1)
#define USB_HUB_PS_OVER_CUR     (1U << 3)
#define USB_HUB_PS_RESET        (1U << 4)
#define USB_HUB_PS_POWER        (1U << 8)
#define USB_HUB_PS_LOW_SPEED    (1U << 9)
#define USB_HUB_PS_HIGH_SPEED   (1U << 10)

/* Hub port change bits (upper 16 bits of GET_STATUS) */
#define USB_HUB_PC_CONNECTION   (1U << 16)
#define USB_HUB_PC_ENABLE       (1U << 17)
#define USB_HUB_PC_SUSPEND      (1U << 18)
#define USB_HUB_PC_OVER_CUR     (1U << 19)
#define USB_HUB_PC_RESET        (1U << 20)
#define USB_HUB_PC_BH_RESET     (1U << 29)

/* SuperSpeed Hub port status bits */
#define USB_SS_PS_POWER         (1U << 9)
#define USB_SS_PS_SPEED_MASK    (0x7U << 10)

typedef struct __attribute__((packed)) {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} usb_setup_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t bcdUSB;
    uint8_t  bDeviceClass;
    uint8_t  bDeviceSubClass;
    uint8_t  bDeviceProtocol;
    uint8_t  bMaxPacketSize0;
    uint16_t idVendor;
    uint16_t idProduct;
    uint16_t bcdDevice;
    uint8_t  iManufacturer;
    uint8_t  iProduct;
    uint8_t  iSerialNumber;
    uint8_t  bNumConfigurations;
} usb_dev_desc_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint16_t wTotalLength;
    uint8_t  bNumInterfaces;
    uint8_t  bConfigurationValue;
    uint8_t  iConfiguration;
    uint8_t  bmAttributes;
    uint8_t  bMaxPower;
} usb_cfg_desc_t;

typedef struct __attribute__((packed)) {
    uint8_t bLength;
    uint8_t bDescriptorType;
    uint8_t bInterfaceNumber;
    uint8_t bAlternateSetting;
    uint8_t bNumEndpoints;
    uint8_t bInterfaceClass;
    uint8_t bInterfaceSubClass;
    uint8_t bInterfaceProtocol;
    uint8_t iInterface;
} usb_iface_desc_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bEndpointAddress;
    uint8_t  bmAttributes;
    uint16_t wMaxPacketSize;
    uint8_t  bInterval;
} usb_ep_desc_t;

typedef struct __attribute__((packed)) {
    uint8_t  bLength;
    uint8_t  bDescriptorType;
    uint8_t  bNbrPorts;
    uint16_t wHubCharacteristics;
    uint8_t  bPwrOn2PwrGood;
    uint8_t  bHubContrCurrent;
} usb_hub_desc_t;

struct usb_hc;
struct usb_device;
struct usb_hub;

typedef struct {
    uint8_t  addr;       /* Endpoint address (with bit 7 direction) */
    uint8_t  type;       /* USB_EP_TYPE_* */
    uint16_t max_packet;
    uint8_t  interval;
    uint8_t  toggle;     /* DATA0/DATA1 toggle for UHCI */
    void    *hc_priv;    /* Controller-specific endpoint state */
} usb_endpoint_t;

typedef struct usb_hc_ops {
    int  (*reset_port)(struct usb_hc *hc, uint8_t port, uint8_t *speed_out);
    int  (*port_connected)(struct usb_hc *hc, uint8_t port);
    int  (*port_changed)(struct usb_hc *hc, uint8_t port);
    void (*port_clear_change)(struct usb_hc *hc, uint8_t port);
    int  (*alloc_device)(struct usb_hc *hc, struct usb_device *dev);
    void (*free_device)(struct usb_hc *hc, struct usb_device *dev);
    int  (*set_address)(struct usb_hc *hc, struct usb_device *dev, uint8_t addr);
    int  (*update_ep0_mps)(struct usb_hc *hc, struct usb_device *dev, uint16_t mps);
    int  (*configure_ep)(struct usb_hc *hc, struct usb_device *dev, usb_endpoint_t *ep);
    void (*free_ep)(struct usb_hc *hc, struct usb_device *dev, usb_endpoint_t *ep);
    int  (*reset_ep)(struct usb_hc *hc, struct usb_device *dev, usb_endpoint_t *ep);
    int  (*configure_hub)(struct usb_hc *hc, struct usb_device *dev,
                          uint8_t num_ports, int is_mtt);
    int  (*control_xfer)(struct usb_hc *hc, struct usb_device *dev,
                         const usb_setup_t *setup, void *data, uint16_t len);
    int  (*bulk_xfer)(struct usb_hc *hc, struct usb_device *dev,
                      usb_endpoint_t *ep, void *data, uint32_t len,
                      uint32_t *actual_len, uint32_t timeout_ms);
    int  (*start_intr_in)(struct usb_hc *hc, struct usb_device *dev,
                          usb_endpoint_t *ep, void *buf, uint16_t len);
    int  (*poll_intr_in)(struct usb_hc *hc, struct usb_device *dev,
                         usb_endpoint_t *ep, uint16_t *actual_len);
    void (*poll_events)(struct usb_hc *hc);
} usb_hc_ops_t;

typedef struct usb_hc {
    uint8_t             type;
    uint8_t             index;
    uint8_t             num_ports;
    uint8_t             next_addr;
    pci_device_t        pci;
    volatile uint8_t   *mmio;
    uint16_t            io_base;
    const usb_hc_ops_t *ops;
    void               *priv;
    struct usb_device  *root_devs[USB_MAX_ROOT_PORTS];
    uint8_t             root_connected[USB_MAX_ROOT_PORTS];
} usb_hc_t;

typedef struct usb_device {
    uint8_t         used;
    uint8_t         address;
    uint8_t         speed;
    uint8_t         root_port;    /* 1-based root hub port */
    uint8_t         parent_port;  /* 1-based port on parent hub (or root) */
    uint8_t         depth;        /* 0 = root device, 1..4 = behind hub */
    uint8_t         tt_hub_addr;  /* Split-transaction TT hub addr (HS hub) */
    uint8_t         tt_port;      /* 1-based port on TT hub */
    uint8_t         num_ports;    /* If hub: number of downstream ports */
    uint8_t         is_hub;
    uint8_t         hub_idx;
    uint8_t         config_val;
    uint16_t        ep0_mps;
    uint16_t        vendor_id;
    uint16_t        product_id;
    uint32_t        route_string; /* xHCI USB 3.0 Route String */
    usb_hc_t       *hc;
    struct usb_hub *parent_hub;
    void           *hc_priv;
    void           *parent_hc_priv; /* Controller handle for parent hub (xHCI slot) */
} usb_device_t;

typedef struct usb_hub {
    uint8_t       used;
    uint8_t       is_ss;       /* SuperSpeed hub (USB 3.x) */
    uint8_t       num_ports;
    uint8_t       pwr_on_ms;
    usb_device_t *dev;
    usb_device_t *children[USB_MAX_HUB_PORTS];
    uint8_t       connected[USB_MAX_HUB_PORTS];
} usb_hub_t;

typedef struct {
    uint32_t xhci_count;
    uint32_t ehci_count;
    uint32_t ohci_count;
    uint32_t uhci_count;
    uint32_t hubs;
    uint32_t keyboards;
    uint32_t mice;
    uint32_t tablets;
    uint32_t msc_count;
} usb_stats_t;

/* Core public API (src/drivers/usb/usb_core.c) */
int  usb_init(uint32_t screen_w, uint32_t screen_h);
void usb_poll(void);
void usb_get_stats(usb_stats_t *out);

/* Shared helpers for host controller & class drivers */
void    *usb_mmio_map(uint64_t phys, uint64_t size);
uint64_t usb_dma_alloc_page(int require_32bit);
void     usb_dma_free_page(uint64_t phys);
void     usb_delay_ms(uint32_t ms);
int      usb_control_xfer(usb_device_t *dev, uint8_t bmRequestType, uint8_t bRequest,
                          uint16_t wValue, uint16_t wIndex, void *data, uint16_t len);
int      usb_bulk_xfer(usb_device_t *dev, usb_endpoint_t *ep, void *data, uint32_t len,
                       uint32_t *actual_len, uint32_t timeout_ms);
int      usb_clear_halt(usb_device_t *dev, usb_endpoint_t *ep);
int      usb_get_descriptor(usb_device_t *dev, uint8_t desc_type, uint8_t desc_idx,
                            uint16_t iface_or_lang, void *buf, uint16_t len);
int      usb_register_hc(usb_hc_t *hc);

/* Debug logging helpers (COM1) */
void usb_log_str(const char *s);
void usb_log_u32(uint32_t v);
void usb_log_hex32(uint32_t v);

/* Host controller probe functions */
int xhci_probe_all(void);
int ehci_probe_all(void);
int ohci_probe_all(void);
int uhci_probe_all(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_USB_H */
