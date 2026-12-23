#include "arch/irq.h"
#include "drivers/ac97.h"
#include "drivers/i2c/i2c_hid.h"
#include "drivers/ps2.h"
#include "drivers/rtc.h"
#include "drivers/usb/usb.h"
#include "fs/storage_init.h"
#include "gui/gfx.h"
#include "gui/gui.h"
#include "kernel/swanos.h"
#include "mm/heap.h"

// Non-const external pointer table emits genuine DIR64 base relocations in
// .reloc so UEFI image relocation is exercised on every boot.
extern "C" const char *k_cxx_report_labels[4] = {
    "cxx: C/C++ runtime online\n",
    "cxx: free=",
    " mapped=",
    "\n",
};

namespace {

class RuntimeReport {
public:
    constexpr RuntimeReport(uint64_t free_pages, uint64_t mapped_pages)
        : free_pages_(free_pages), mapped_pages_(mapped_pages) {}

    void log(const char *const *labels) const {
        serial_write_str(labels[0]);
        serial_write_str(labels[1]);
        serial_write_hex64(free_pages_);
        serial_write_str(labels[2]);
        serial_write_hex64(mapped_pages_);
        serial_write_str(labels[3]);
    }

private:
    uint64_t free_pages_;
    uint64_t mapped_pages_;
};

class LifecycleProbe {
public:
    LifecycleProbe() : value_(0x12345678U) { ++g_live_count; }
    explicit LifecycleProbe(uint32_t v) : value_(v) { ++g_live_count; }
    ~LifecycleProbe() { --g_live_count; }

    uint32_t value() const { return value_; }

    static int live_count() { return g_live_count; }
    static void reset_count() { g_live_count = 0; }

private:
    uint32_t value_;
    static int g_live_count;
};

int LifecycleProbe::g_live_count = 0;

bool is_aligned_16(const void *p) {
    return ((uintptr_t)p & (HEAP_ALIGN - 1)) == 0;
}

bool ranges_overlap(const void *a, size_t a_size, const void *b, size_t b_size) {
    const uintptr_t a0 = (uintptr_t)a;
    const uintptr_t a1 = a0 + a_size;
    const uintptr_t b0 = (uintptr_t)b;
    const uintptr_t b1 = b0 + b_size;
    return a0 < b1 && b0 < a1;
}

bool run_heap_self_test() {
    heap_stats_t initial = {};
    heap_get_stats(&initial);
    if (initial.base != HEAP_BASE || initial.active_allocs != 0 ||
        initial.used_bytes != 0 || initial.free_bytes == 0) {
        return false;
    }

    // 1. Multiple aligned allocations with distinct non-overlapping patterns.
    uint8_t *a = static_cast<uint8_t *>(kmalloc(24));
    uint8_t *b = static_cast<uint8_t *>(kmalloc(100));
    uint8_t *c = static_cast<uint8_t *>(kmalloc(4096));
    if (!a || !b || !c) {
        kfree(a);
        kfree(b);
        kfree(c);
        return false;
    }
    if (!is_aligned_16(a) || !is_aligned_16(b) || !is_aligned_16(c)) {
        kfree(a);
        kfree(b);
        kfree(c);
        return false;
    }
    if (ranges_overlap(a, 24, b, 100) ||
        ranges_overlap(a, 24, c, 4096) ||
        ranges_overlap(b, 100, c, 4096)) {
        kfree(a);
        kfree(b);
        kfree(c);
        return false;
    }

    for (size_t i = 0; i < 24; ++i) a[i] = static_cast<uint8_t>(0xA0U + i);
    for (size_t i = 0; i < 100; ++i) b[i] = static_cast<uint8_t>(0xB0U ^ i);
    for (size_t i = 0; i < 4096; ++i) c[i] = static_cast<uint8_t>(0x55U + (i & 0x3FU));

    for (size_t i = 0; i < 24; ++i) {
        if (a[i] != static_cast<uint8_t>(0xA0U + i)) return false;
    }
    for (size_t i = 0; i < 100; ++i) {
        if (b[i] != static_cast<uint8_t>(0xB0U ^ i)) return false;
    }
    for (size_t i = 0; i < 4096; ++i) {
        if (c[i] != static_cast<uint8_t>(0x55U + (i & 0x3FU))) return false;
    }

    // 2. Free all three and confirm coalescing reuses space without growing.
    kfree(b);
    kfree(a);
    kfree(c);

    // Combined aligned payloads (32 + 112 + 4096) + 2 merged 32-byte headers = 4304.
    const size_t coalesced_size = 32 + 112 + 4096 + 64;
    void *merged = kmalloc(coalesced_size);
    if (!merged || !is_aligned_16(merged)) {
        kfree(merged);
        return false;
    }
    heap_stats_t after_merge = {};
    heap_get_stats(&after_merge);
    kfree(merged);
    if (after_merge.mapped_bytes != initial.mapped_bytes) {
        return false;
    }

    // 3. kcalloc zero-initialization and overflow guard.
    uint8_t *z = static_cast<uint8_t *>(kcalloc(16, 8));
    if (!z || !is_aligned_16(z)) {
        kfree(z);
        return false;
    }
    for (size_t i = 0; i < 128; ++i) {
        if (z[i] != 0) {
            kfree(z);
            return false;
        }
    }
    kfree(z);
    if (kcalloc(SIZE_MAX, 2) != nullptr) {
        return false;
    }

    // 4. krealloc grow (preserving bytes), shrink (preserving bytes), null/zero.
    uint8_t *r = static_cast<uint8_t *>(krealloc(nullptr, 32));
    if (!r || !is_aligned_16(r)) {
        kfree(r);
        return false;
    }
    for (size_t i = 0; i < 32; ++i) r[i] = static_cast<uint8_t>(0x30U + i);

    r = static_cast<uint8_t *>(krealloc(r, 256));
    if (!r || !is_aligned_16(r)) {
        kfree(r);
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        if (r[i] != static_cast<uint8_t>(0x30U + i)) {
            kfree(r);
            return false;
        }
    }
    for (size_t i = 32; i < 256; ++i) r[i] = static_cast<uint8_t>(i);

    r = static_cast<uint8_t *>(krealloc(r, 48));
    if (!r || !is_aligned_16(r)) {
        kfree(r);
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        if (r[i] != static_cast<uint8_t>(0x30U + i)) {
            kfree(r);
            return false;
        }
    }
    for (size_t i = 32; i < 48; ++i) {
        if (r[i] != static_cast<uint8_t>(i)) {
            kfree(r);
            return false;
        }
    }
    if (krealloc(r, 0) != nullptr) {
        return false;
    }

    // 5. Global C++ operator new/delete and new[]/delete[] with ctor/dtor.
    LifecycleProbe::reset_count();
    LifecycleProbe *single = new LifecycleProbe(0xCAFEBABEU);
    if (!single || !is_aligned_16(single) ||
        single->value() != 0xCAFEBABEU || LifecycleProbe::live_count() != 1) {
        delete single;
        return false;
    }
    delete single;
    if (LifecycleProbe::live_count() != 0) {
        return false;
    }

    LifecycleProbe *arr = new LifecycleProbe[5];
    if (!arr || LifecycleProbe::live_count() != 5) {
        delete[] arr;
        return false;
    }
    for (int i = 0; i < 5; ++i) {
        if (arr[i].value() != 0x12345678U) {
            delete[] arr;
            return false;
        }
    }
    delete[] arr;
    if (LifecycleProbe::live_count() != 0) {
        return false;
    }

    // 6. Double-free safety.
    void *df = kmalloc(64);
    if (!df) {
        return false;
    }
    heap_stats_t before_df = {};
    heap_get_stats(&before_df);
    kfree(df);
    heap_stats_t after_df1 = {};
    heap_get_stats(&after_df1);
    kfree(df);
    heap_stats_t after_df2 = {};
    heap_get_stats(&after_df2);
    if (after_df1.active_allocs != before_df.active_allocs - 1 ||
        after_df2.active_allocs != after_df1.active_allocs ||
        after_df2.used_bytes != after_df1.used_bytes) {
        return false;
    }

    // 7. Automatic heap growth beyond initial 256 KiB.
    const size_t big_size = 300U * 1024U;
    uint8_t *big = static_cast<uint8_t *>(kmalloc(big_size));
    if (!big || !is_aligned_16(big)) {
        kfree(big);
        return false;
    }
    heap_stats_t grown = {};
    heap_get_stats(&grown);
    if (grown.mapped_bytes <= HEAP_INITIAL_PAGES * SWANOS_PAGE_SIZE) {
        kfree(big);
        return false;
    }
    for (size_t off = 0; off < big_size; off += SWANOS_PAGE_SIZE) {
        big[off] = static_cast<uint8_t>((off >> 12) ^ 0x5AU);
    }
    big[big_size - 1] = 0xE7U;
    for (size_t off = 0; off < big_size; off += SWANOS_PAGE_SIZE) {
        if (big[off] != static_cast<uint8_t>((off >> 12) ^ 0x5AU)) {
            kfree(big);
            return false;
        }
    }
    if (big[big_size - 1] != 0xE7U) {
        kfree(big);
        return false;
    }
    kfree(big);

    // 8. Verify zero leaked allocations, zero used bytes, and full coalescing.
    heap_stats_t final_stats = {};
    heap_get_stats(&final_stats);
    return final_stats.active_allocs == 0 && final_stats.used_bytes == 0 &&
           final_stats.block_count == 1;
}

} // namespace

extern "C" void kernel_c_init(void) {
    const RuntimeReport report(pmm_get_free_pages(), vmm_get_mapped_pages());
    report.log(k_cxx_report_labels);

    if (!heap_init()) {
        serial_write_str("heap: init failed\n");
        return;
    }

    heap_stats_t stats = {};
    heap_get_stats(&stats);
    serial_write_str("heap: base=");
    serial_write_hex64(stats.base);
    serial_write_str(" mapped=");
    serial_write_hex64(stats.mapped_bytes);
    serial_write_str(" free=");
    serial_write_hex64(stats.free_bytes);
    serial_write_str("\n");

    if (run_heap_self_test()) {
        serial_write_str("heap: self-test OK\n");
    } else {
        serial_write_str("heap: self-test FAILED\n");
    }

    pic_init();
    irq_install_stubs();
    pit_timer_init(100);
    pic_clear_mask(0);

    // Initialize unified input layer before PS/2 and USB drivers.
    input_init(fb_get_width(), fb_get_height());

    // Initialize 8042 PS/2 controller, keyboard, and mouse before enabling IRQs
    // so device command ACKs are consumed cleanly by polling.
    if (ps2_init(fb_get_width(), fb_get_height())) {
        serial_write_str(ps2_mouse_ready() ? "ps2: keyboard OK, mouse OK\n"
                                           : "ps2: keyboard OK, mouse N/A\n");
    } else {
        serial_write_str("ps2: init failed\n");
    }

    if (rtc_init()) {
        rtc_time_t rtc_now = {};
        char iso_buf[24];
        char cent_buf[16];
        if (rtc_get_time(&rtc_now)) {
            rtc_format_iso(&rtc_now, iso_buf, sizeof(iso_buf));
        } else {
            fmt_copy(iso_buf, sizeof(iso_buf), "0000-00-00 00:00:00");
        }
        fmt_u64_hex(cent_buf, sizeof(cent_buf), rtc_get_century_reg(), true);
        serial_write_str("rtc: ");
        serial_write_str(iso_buf);
        serial_write_str(" UTC (century=");
        serial_write_str(cent_buf);
        serial_write_str(", irq8=UIE)\n");
    } else {
        serial_write_str("rtc: init failed\n");
    }

    irq_enable();

    serial_write_str("irq: PIC remapped (0x20-0x2F), PIT Ch0 100 Hz, sti OK\n");

    const uint64_t t0 = pit_get_ticks();
    uint64_t t_now = t0;
    for (uint32_t iter = 0; iter < 1000U; ++iter) {
        t_now = pit_get_ticks();
        if (t_now >= t0 + 3ULL) {
            break;
        }
        irq_halt_once();
    }

    const uint64_t elapsed = t_now - t0;
    if (elapsed >= 3ULL) {
        serial_write_str("irq: ticks=");
        serial_write_hex64(elapsed);
        serial_write_str(" self-test OK\n");
    } else {
        serial_write_str("irq: self-test FAILED\n");
    }

    if (ac97_init()) {
        char rate_buf[16];
        fmt_u64_dec(rate_buf, sizeof(rate_buf), ac97_get_sample_rate());
        serial_write_str("audio: AC97 ready (");
        serial_write_str(rate_buf);
        serial_write_str(" Hz 16-bit stereo)\n");
        ac97_play_chime();
    } else {
        serial_write_str("audio: AC97 not found\n");
    }

    (void)usb_init(fb_get_width(), fb_get_height());
    {
        usb_stats_t us = {};
        usb_get_stats(&us);
        usb_log_str("usb: xhci=");
        usb_log_u32(us.xhci_count);
        usb_log_str(" ehci=");
        usb_log_u32(us.ehci_count);
        usb_log_str(" ohci=");
        usb_log_u32(us.ohci_count);
        usb_log_str(" uhci=");
        usb_log_u32(us.uhci_count);
        usb_log_str(" hubs=");
        usb_log_u32(us.hubs);
        usb_log_str(" kbd=");
        usb_log_u32(us.keyboards);
        usb_log_str(" mouse=");
        usb_log_u32(us.mice);
        usb_log_str(" tablet=");
        usb_log_u32(us.tablets);
        usb_log_str("\n");
    }

    (void)i2c_hid_init(fb_get_width(), fb_get_height());
    {
        i2c_hid_stats_t is = {};
        i2c_hid_get_stats(&is);
        usb_log_str("i2c: ctrl=");
        usb_log_u32(is.ctrl_count);
        usb_log_str(" intel=");
        usb_log_u32(is.intel_ctrls);
        usb_log_str(" amd=");
        usb_log_u32(is.amd_ctrls);
        usb_log_str(" acpi_dev=");
        usb_log_u32(is.acpi_devices);
        usb_log_str(" hid_ok=");
        usb_log_u32(is.hid_devices);
        usb_log_str("\n");
    }

    (void)storage_init();

    if (gui_init()) {
        serial_write_str("gui: desktop ready\n");
    } else {
        serial_write_str("gui: init failed\n");
    }
}

extern "C" void kernel_c_poll(void) {
    ac97_poll();
    usb_poll();
    storage_poll();
    i2c_hid_poll();
    input_poll();

    key_event_t kev;
    while (kbd_poll_event(&kev)) {
        gui_on_key(&kev);
        if (!kev.pressed) {
            continue;
        }
        char ch[2] = {'.', '\0'};
        if (kev.ascii >= 0x20 && kev.ascii <= 0x7E) {
            ch[0] = kev.ascii;
        }
        serial_write_str("input: key=");
        serial_write_hex64(kev.key);
        serial_write_str(" ch=");
        serial_write_str(ch);
        serial_write_str(" mod=");
        serial_write_hex64(kev.modifiers);
        serial_write_str("\n");
    }

    mouse_event_t mev = {};
    bool had_mouse = false;
    while (mouse_poll_event(&mev)) {
        had_mouse = true;
        gui_on_mouse(mev.x, mev.y, mev.buttons);
    }
    if (had_mouse) {
        serial_write_str("input: mouse x=");
        serial_write_hex64(static_cast<uint64_t>(static_cast<uint32_t>(mev.x)));
        serial_write_str(" y=");
        serial_write_hex64(static_cast<uint64_t>(static_cast<uint32_t>(mev.y)));
        serial_write_str(" btn=");
        serial_write_hex64(mev.buttons);
        serial_write_str("\n");
    }
}

extern "C" void kernel_c_render(void) {
    if (gui_is_active()) {
        gui_render();
    }
}
