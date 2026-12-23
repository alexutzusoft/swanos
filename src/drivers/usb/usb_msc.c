#include "drivers/usb/usb_msc.h"
#include "drivers/storage/block.h"
#include "mm/heap.h"

#include <stdbool.h>
#include <stddef.h>

extern void *memcpy(void *dst, const void *src, size_t count);
extern void *memset(void *dst, int value, size_t count);

#define MSC_MAX_DEVICES        8U
#define MSC_CBW_SIG            0x43425355U /* "USBC" */
#define MSC_CSW_SIG            0x53425355U /* "USBS" */
#define MSC_CBW_FLAG_IN        0x80U
#define MSC_CBW_FLAG_OUT       0x00U
#define MSC_CSW_OK             0x00U
#define MSC_CSW_FAIL           0x01U
#define MSC_CSW_PHASE_ERROR    0x02U

/* BOT class-specific control requests */
#define MSC_REQ_RESET          0xFFU
#define MSC_REQ_GET_MAX_LUN    0xFEU

/* SCSI opcodes */
#define SCSI_TEST_UNIT_READY   0x00U
#define SCSI_REQUEST_SENSE     0x03U
#define SCSI_INQUIRY           0x12U
#define SCSI_READ_CAPACITY_10  0x25U
#define SCSI_READ_10           0x28U
#define SCSI_WRITE_10          0x2AU
#define SCSI_SYNC_CACHE_10     0x35U

#define MSC_MAX_XFER_BYTES     (32U * 1024U)
#define MSC_CMD_TIMEOUT_MS     5000U

typedef struct __attribute__((packed)) {
    uint32_t sig;
    uint32_t tag;
    uint32_t data_len;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  cb_len;
    uint8_t  cb[16];
} msc_cbw_t;

typedef struct __attribute__((packed)) {
    uint32_t sig;
    uint32_t tag;
    uint32_t residue;
    uint8_t  status;
} msc_csw_t;

typedef struct {
    bool           used;
    bool           registered;
    bool           pending_reg;
    bool           detached;
    uint8_t        slot_idx;
    uint8_t        iface_num;
    uint8_t        lun;
    uint32_t       next_tag;
    uint32_t       sector_size;
    uint64_t       sector_count;
    usb_device_t  *usb_dev;
    usb_endpoint_t ep_in;
    usb_endpoint_t ep_out;
    blkdev_t      *blk;
} msc_drive_t;

static msc_drive_t g_msc_devs[MSC_MAX_DEVICES];
static bool        g_storage_ready = false;

static void format_usb_name(uint8_t idx, char *out, size_t cap) {
    if (!out || cap < 6) {
        return;
    }
    out[0] = 'u';
    out[1] = 's';
    out[2] = 'b';
    out[3] = (char)('0' + (idx % 10U));
    out[4] = '\0';
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFU);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void msc_bot_reset(msc_drive_t *msc) {
    if (!msc || !msc->usb_dev) {
        return;
    }
    (void)usb_control_xfer(msc->usb_dev,
                           USB_RT_DIR_OUT | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                           MSC_REQ_RESET, 0U, msc->iface_num, NULL, 0U);
    usb_delay_ms(10U);
    (void)usb_clear_halt(msc->usb_dev, &msc->ep_in);
    (void)usb_clear_halt(msc->usb_dev, &msc->ep_out);
}

static int msc_bot_cmd(msc_drive_t *msc, const uint8_t *cdb, uint8_t cdb_len,
                       bool dir_in, void *data, uint32_t data_len,
                       uint32_t *actual_out) {
    if (actual_out) {
        *actual_out = 0U;
    }
    if (!msc || !msc->used || msc->detached || !msc->usb_dev || !cdb ||
        cdb_len == 0U || cdb_len > 16U) {
        return -1;
    }

    uint32_t tag = ++msc->next_tag;
    if (tag == 0U) {
        tag = ++msc->next_tag;
    }

    msc_cbw_t cbw;
    memset(&cbw, 0, sizeof(cbw));
    cbw.sig = MSC_CBW_SIG;
    cbw.tag = tag;
    cbw.data_len = data_len;
    cbw.flags = dir_in ? MSC_CBW_FLAG_IN : MSC_CBW_FLAG_OUT;
    cbw.lun = msc->lun;
    cbw.cb_len = cdb_len;
    memcpy(cbw.cb, cdb, cdb_len);

    uint32_t xferred = 0U;
    int rc = usb_bulk_xfer(msc->usb_dev, &msc->ep_out, &cbw, sizeof(cbw),
                           &xferred, MSC_CMD_TIMEOUT_MS);
    if (rc != USB_BULK_OK || xferred != sizeof(cbw)) {
        msc_bot_reset(msc);
        return -1;
    }

    if (data_len > 0U && data) {
        usb_endpoint_t *dep = dir_in ? &msc->ep_in : &msc->ep_out;
        uint32_t dx = 0U;
        rc = usb_bulk_xfer(msc->usb_dev, dep, data, data_len, &dx, MSC_CMD_TIMEOUT_MS);
        if (rc == USB_BULK_STALL) {
            (void)usb_clear_halt(msc->usb_dev, dep);
        } else if (rc != USB_BULK_OK) {
            msc_bot_reset(msc);
            return -1;
        }
        if (actual_out) {
            *actual_out = dx;
        }
    }

    msc_csw_t csw;
    memset(&csw, 0, sizeof(csw));
    uint32_t cx = 0U;
    rc = usb_bulk_xfer(msc->usb_dev, &msc->ep_in, &csw, sizeof(csw),
                       &cx, MSC_CMD_TIMEOUT_MS);
    if (rc == USB_BULK_STALL) {
        (void)usb_clear_halt(msc->usb_dev, &msc->ep_in);
        cx = 0U;
        rc = usb_bulk_xfer(msc->usb_dev, &msc->ep_in, &csw, sizeof(csw),
                           &cx, MSC_CMD_TIMEOUT_MS);
    }
    if (rc != USB_BULK_OK || cx != sizeof(csw) ||
        csw.sig != MSC_CSW_SIG || csw.tag != tag) {
        msc_bot_reset(msc);
        return -1;
    }
    if (csw.status == MSC_CSW_PHASE_ERROR) {
        msc_bot_reset(msc);
        return -1;
    }
    if (csw.status != MSC_CSW_OK) {
        return 1; /* SCSI CHECK CONDITION / command failed */
    }
    return 0;
}

static int scsi_request_sense(msc_drive_t *msc, uint8_t *sense_key_out) {
    uint8_t cdb[6];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_REQUEST_SENSE;
    cdb[4] = 18U;

    uint8_t sense[18];
    memset(sense, 0, sizeof(sense));
    uint32_t got = 0U;
    int rc = msc_bot_cmd(msc, cdb, 6U, true, sense, sizeof(sense), &got);
    if (rc == 0 && got >= 3U && sense_key_out) {
        *sense_key_out = (uint8_t)(sense[2] & 0x0FU);
    }
    return rc;
}

static int scsi_test_unit_ready(msc_drive_t *msc) {
    uint8_t cdb[6];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_TEST_UNIT_READY;
    int rc = msc_bot_cmd(msc, cdb, 6U, false, NULL, 0U, NULL);
    if (rc == 1) {
        uint8_t sk = 0U;
        (void)scsi_request_sense(msc, &sk);
    }
    return rc;
}

static int scsi_inquiry(msc_drive_t *msc, uint8_t *out36) {
    uint8_t cdb[6];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_INQUIRY;
    cdb[4] = 36U;
    uint32_t got = 0U;
    int rc = msc_bot_cmd(msc, cdb, 6U, true, out36, 36U, &got);
    return (rc == 0 && got >= 36U) ? 0 : -1;
}

static int scsi_read_capacity10(msc_drive_t *msc, uint64_t *sectors_out,
                                uint32_t *sec_size_out) {
    uint8_t cdb[10];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_READ_CAPACITY_10;

    uint8_t resp[8];
    memset(resp, 0, sizeof(resp));
    uint32_t got = 0U;
    int rc = msc_bot_cmd(msc, cdb, 10U, true, resp, sizeof(resp), &got);
    if (rc == 1) {
        uint8_t sk = 0U;
        (void)scsi_request_sense(msc, &sk);
        return 1;
    }
    if (rc != 0 || got < 8U) {
        return -1;
    }
    uint32_t last_lba = be32(resp + 0);
    uint32_t blk_len = be32(resp + 4);
    if (blk_len != 512U && blk_len != 1024U && blk_len != 2048U && blk_len != 4096U) {
        return -1;
    }
    *sectors_out = (uint64_t)last_lba + 1ULL;
    *sec_size_out = blk_len;
    return 0;
}

static int scsi_rw10(msc_drive_t *msc, uint64_t lba, uint32_t count,
                     void *buf, bool is_write) {
    if (!msc || msc->detached || !msc->usb_dev || msc->sector_size == 0U) {
        return -1;
    }
    if (lba > 0xFFFFFFFFULL) {
        return -1;
    }

    uint32_t max_secs = MSC_MAX_XFER_BYTES / msc->sector_size;
    if (max_secs == 0U) max_secs = 1U;
    if (max_secs > 65535U) max_secs = 65535U;

    uint8_t *ptr = (uint8_t *)buf;
    uint32_t rem = count;
    uint64_t cur_lba = lba;

    while (rem > 0U) {
        if (msc->detached) {
            return -1;
        }
        uint32_t chunk = (rem > max_secs) ? max_secs : rem;
        uint32_t bytes = chunk * msc->sector_size;
        if (cur_lba > 0xFFFFFFFFULL) {
            return -1;
        }

        uint8_t cdb[10];
        memset(cdb, 0, sizeof(cdb));
        cdb[0] = is_write ? SCSI_WRITE_10 : SCSI_READ_10;
        put_be32(cdb + 2, (uint32_t)cur_lba);
        put_be16(cdb + 7, (uint16_t)chunk);

        int rc = -1;
        for (int attempt = 0; attempt < 2; ++attempt) {
            uint32_t got = 0U;
            rc = msc_bot_cmd(msc, cdb, 10U, !is_write, ptr, bytes, &got);
            if (rc == 0 && got == bytes) {
                break;
            }
            if (rc == 1) {
                uint8_t sk = 0U;
                (void)scsi_request_sense(msc, &sk);
                if (sk == 0x06U) { /* UNIT ATTENTION: retry once */
                    continue;
                }
            }
            rc = -1;
            break;
        }
        if (rc != 0) {
            return -1;
        }

        ptr += bytes;
        cur_lba += chunk;
        rem -= chunk;
    }
    return 0;
}

static int msc_blk_read(blkdev_t *dev, uint64_t lba, uint32_t count, void *buf) {
    msc_drive_t *msc = (msc_drive_t *)dev->priv;
    return scsi_rw10(msc, lba, count, buf, false);
}

static int msc_blk_write(blkdev_t *dev, uint64_t lba, uint32_t count, const void *buf) {
    msc_drive_t *msc = (msc_drive_t *)dev->priv;
    return scsi_rw10(msc, lba, count, (void *)buf, true);
}

static int msc_blk_flush(blkdev_t *dev) {
    msc_drive_t *msc = (msc_drive_t *)dev->priv;
    if (!msc || msc->detached || !msc->usb_dev) {
        return -1;
    }
    uint8_t cdb[10];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = SCSI_SYNC_CACHE_10;
    int rc = msc_bot_cmd(msc, cdb, 10U, false, NULL, 0U, NULL);
    if (rc == 1) {
        /* Some USB sticks don't implement SYNCHRONIZE CACHE (10). */
        uint8_t sk = 0U;
        (void)scsi_request_sense(msc, &sk);
        if (sk == 0x05U) { /* ILLEGAL REQUEST */
            return 0;
        }
    }
    return (rc == 0) ? 0 : -1;
}

static const blkdev_ops_t g_msc_ops = {
    .read    = msc_blk_read,
    .write   = msc_blk_write,
    .flush   = msc_blk_flush,
    .destroy = NULL,
};

static bool msc_register_blkdev(msc_drive_t *msc) {
    if (!msc || !msc->used || msc->detached || msc->registered) {
        return false;
    }
    blkdev_t *dev = (blkdev_t *)kcalloc(1, sizeof(blkdev_t));
    if (!dev) {
        return false;
    }
    format_usb_name(msc->slot_idx, dev->name, sizeof(dev->name));
    dev->bus_type = BLK_BUS_USB;
    dev->sector_size = msc->sector_size;
    dev->sector_count = msc->sector_count;
    dev->flags = BLK_FLAG_REMOVABLE;
    dev->ops = &g_msc_ops;
    dev->priv = msc;

    if (blk_register(dev) != 0) {
        kfree(dev);
        return false;
    }
    msc->blk = dev;
    msc->registered = true;
    msc->pending_reg = false;
    return true;
}

void usb_msc_init(void) {
    memset(g_msc_devs, 0, sizeof(g_msc_devs));
    g_storage_ready = false;
}

int usb_msc_attach(usb_device_t *dev, const usb_iface_desc_t *iface,
                   const usb_ep_desc_t *ep_in, const usb_ep_desc_t *ep_out) {
    if (!dev || !iface || !ep_in || !ep_out || !dev->hc || !dev->hc->ops) {
        return 0;
    }
    if (!dev->hc->ops->bulk_xfer) {
        return 0;
    }

    msc_drive_t *msc = NULL;
    uint8_t idx = 0U;
    for (uint32_t i = 0; i < MSC_MAX_DEVICES; ++i) {
        if (!g_msc_devs[i].used) {
            msc = &g_msc_devs[i];
            idx = (uint8_t)i;
            break;
        }
    }
    if (!msc) {
        return 0;
    }

    memset(msc, 0, sizeof(*msc));
    msc->used = true;
    msc->slot_idx = idx;
    msc->iface_num = iface->bInterfaceNumber;
    msc->lun = 0U;
    msc->usb_dev = dev;
    msc->next_tag = 1U;

    msc->ep_in.addr = ep_in->bEndpointAddress;
    msc->ep_in.type = USB_EP_TYPE_BULK;
    msc->ep_in.max_packet = (uint16_t)(ep_in->wMaxPacketSize & 0x07FFU);
    if (msc->ep_in.max_packet == 0U) msc->ep_in.max_packet = 64U;
    msc->ep_in.toggle = 0U;

    msc->ep_out.addr = ep_out->bEndpointAddress;
    msc->ep_out.type = USB_EP_TYPE_BULK;
    msc->ep_out.max_packet = (uint16_t)(ep_out->wMaxPacketSize & 0x07FFU);
    if (msc->ep_out.max_packet == 0U) msc->ep_out.max_packet = 64U;
    msc->ep_out.toggle = 0U;

    if (dev->hc->ops->configure_ep) {
        if (!dev->hc->ops->configure_ep(dev->hc, dev, &msc->ep_in) ||
            !dev->hc->ops->configure_ep(dev->hc, dev, &msc->ep_out)) {
            if (dev->hc->ops->free_ep) {
                dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_in);
                dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_out);
            }
            memset(msc, 0, sizeof(*msc));
            return 0;
        }
    }

    /* Optional GET_MAX_LUN (ignore STALL for single-LUN devices). */
    uint8_t max_lun = 0U;
    (void)usb_control_xfer(dev,
                           USB_RT_DIR_IN | USB_RT_TYPE_CLASS | USB_RT_RECIP_IFACE,
                           MSC_REQ_GET_MAX_LUN, 0U, msc->iface_num, &max_lun, 1U);

    uint8_t inq[36];
    memset(inq, 0, sizeof(inq));
    if (scsi_inquiry(msc, inq) != 0) {
        msc_bot_reset(msc);
        if (scsi_inquiry(msc, inq) != 0) {
            goto fail;
        }
    }
    /* Accept only Direct Access Block Devices (peripheral type 0x00). */
    if ((inq[0] & 0x1FU) != 0x00U) {
        goto fail;
    }

    bool ready = false;
    for (int t = 0; t < 5; ++t) {
        if (scsi_test_unit_ready(msc) == 0) {
            ready = true;
            break;
        }
        usb_delay_ms(20U);
    }
    if (!ready) {
        /* Some QEMU sticks report ready right on READ CAPACITY. */
    }

    uint64_t sectors = 0ULL;
    uint32_t sec_size = 0U;
    int cap_rc = -1;
    for (int t = 0; t < 4; ++t) {
        cap_rc = scsi_read_capacity10(msc, &sectors, &sec_size);
        if (cap_rc == 0) {
            break;
        }
        usb_delay_ms(20U);
    }
    if (cap_rc != 0 || sectors == 0ULL) {
        goto fail;
    }

    msc->sector_count = sectors;
    msc->sector_size = sec_size;

    usb_log_str("usb: MSC attached (addr=");
    usb_log_u32(dev->address);
    usb_log_str(", sec=");
    usb_log_u32((uint32_t)(sectors & 0xFFFFFFFFULL));
    usb_log_str("x");
    usb_log_u32(sec_size);
    usb_log_str(")\n");

    if (g_storage_ready) {
        (void)msc_register_blkdev(msc);
    } else {
        msc->pending_reg = true;
    }
    return 1;

fail:
    if (dev->hc && dev->hc->ops && dev->hc->ops->free_ep) {
        dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_in);
        dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_out);
    }
    memset(msc, 0, sizeof(*msc));
    return 0;
}

void usb_msc_detach_device(usb_device_t *dev) {
    if (!dev) {
        return;
    }
    for (uint32_t i = 0; i < MSC_MAX_DEVICES; ++i) {
        msc_drive_t *msc = &g_msc_devs[i];
        if (!msc->used || msc->usb_dev != dev) {
            continue;
        }
        msc->detached = true;
        if (msc->registered && msc->blk) {
            blkdev_t *b = msc->blk;
            msc->blk = NULL;
            msc->registered = false;
            blk_unregister(b);
            kfree(b);
        }
        if (dev->hc && dev->hc->ops && dev->hc->ops->free_ep) {
            dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_in);
            dev->hc->ops->free_ep(dev->hc, dev, &msc->ep_out);
        }
        memset(msc, 0, sizeof(*msc));
    }
}

uint32_t usb_msc_register_pending(void) {
    g_storage_ready = true;
    uint32_t count = 0U;
    for (uint32_t i = 0; i < MSC_MAX_DEVICES; ++i) {
        msc_drive_t *msc = &g_msc_devs[i];
        if (msc->used && !msc->detached) {
            if (msc->pending_reg && !msc->registered) {
                (void)msc_register_blkdev(msc);
            }
            if (msc->registered) {
                ++count;
            }
        }
    }
    return count;
}

uint32_t usb_msc_get_drive_count(void) {
    uint32_t count = 0U;
    for (uint32_t i = 0; i < MSC_MAX_DEVICES; ++i) {
        if (g_msc_devs[i].used && !g_msc_devs[i].detached) {
            ++count;
        }
    }
    return count;
}
