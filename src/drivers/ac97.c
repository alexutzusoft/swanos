#include "arch/irq.h"
#include "drivers/ac97.h"
#include "drivers/pci.h"
#include "kernel/swanos.h"

#include <stddef.h>

void *memset(void *dst, int value, size_t count);

/* Intel 82801AA AC97 PCI identifiers */
#define AC97_VENDOR_INTEL      0x8086U
#define AC97_DEVICE_82801AA    0x2415U
#define AC97_CLASS_MULTIMEDIA  0x04U
#define AC97_SUBCLASS_AUDIO    0x01U

/* Native Audio Mixer (NAM) registers (16-bit offsets from NAMBAR) */
#define NAM_RESET              0x00U
#define NAM_MASTER_VOLUME      0x02U
#define NAM_PCM_OUT_VOLUME     0x18U
#define NAM_EXT_AUDIO_ID       0x28U
#define NAM_EXT_AUDIO_CTRL     0x2AU
#define NAM_FRONT_DAC_RATE     0x2CU

/* Native Audio Bus Master (NABM) registers (offsets from NABMBAR) */
#define NABM_PO_BDBAR          0x10U
#define NABM_PO_CIV            0x14U
#define NABM_PO_LVI            0x15U
#define NABM_PO_SR             0x16U
#define NABM_PO_CR             0x1BU
#define NABM_GLB_CTRL          0x2CU
#define NABM_GLB_STAT          0x30U

/* NABM PCM Out Control Register bits */
#define NABM_CR_RPBM           (1U << 0)
#define NABM_CR_RR             (1U << 1)

/* NABM PCM Out Status Register bits */
#define NABM_SR_DCH            (1U << 0)
#define NABM_SR_CELV           (1U << 1)
#define NABM_SR_LVBCI          (1U << 2)
#define NABM_SR_BCIS           (1U << 3)
#define NABM_SR_FIFOE          (1U << 4)
#define NABM_SR_W1C_MASK       (NABM_SR_LVBCI | NABM_SR_BCIS | NABM_SR_FIFOE)

/* NABM Global Control / Status bits */
#define NABM_GC_COLD_RESET     (1U << 1)
#define NABM_GS_CODEC_READY    (1U << 8)

/* DMA Buffer Descriptor List geometry */
#define AC97_BDL_ENTRIES       32U
#define AC97_BUF_SAMPLES       2048U   /* 4096 bytes / 2 bytes per 16-bit sample */
#define AC97_BUF_FRAMES        1024U   /* 2048 samples / 2 stereo channels */
#define AC97_RING_FRAMES       (AC97_BDL_ENTRIES * AC97_BUF_FRAMES)
#define AC97_MAX_PLAY_MS       650U
#define AC97_DEFAULT_VOLUME    80U
#define AC97_WAIT_LIMIT        100000U

typedef struct {
    uint32_t phys_addr;
    uint16_t sample_count;
    uint16_t flags;
} ac97_bdl_entry_t;

/* 64-entry signed 16-bit sine lookup table (full cycle) */
static const int16_t g_sin_lut[64] = {
         0,   3212,   6393,   9512,  12539,  15446,  18204,  20787,
     23170,  25329,  27245,  28898,  30273,  31356,  32137,  32609,
     32767,  32609,  32137,  31356,  30273,  28898,  27245,  25329,
     23170,  20787,  18204,  15446,  12539,   9512,   6393,   3212,
         0,  -3212,  -6393,  -9512, -12539, -15446, -18204, -20787,
    -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609,
    -32767, -32609, -32137, -31356, -30273, -28898, -27245, -25329,
    -23170, -20787, -18204, -15446, -12539,  -9512,  -6393,  -3212,
};

static int               g_ready       = 0;
static int               g_playing     = 0;
static uint16_t          g_nambar      = 0;
static uint16_t          g_nabmbar     = 0;
static uint8_t           g_volume_pct  = AC97_DEFAULT_VOLUME;
static uint32_t          g_sample_rate = 48000U;
static uint64_t          g_bdl_phys    = 0;
static uint64_t          g_buf_phys[AC97_BDL_ENTRIES];
static ac97_bdl_entry_t *g_bdl         = 0;

static void ac97_free_dma_pages(void) {
    for (uint32_t i = 0; i < AC97_BDL_ENTRIES; ++i) {
        if (g_buf_phys[i] != 0) {
            pmm_free_page(g_buf_phys[i]);
            g_buf_phys[i] = 0;
        }
    }
    if (g_bdl_phys != 0) {
        pmm_free_page(g_bdl_phys);
        g_bdl_phys = 0;
    }
    g_bdl = 0;
}

static void ac97_reset_po(void) {
    io_outb((uint16_t)(g_nabmbar + NABM_PO_CR), 0x00U);
    io_outb((uint16_t)(g_nabmbar + NABM_PO_CR), NABM_CR_RR);
    for (uint32_t i = 0; i < AC97_WAIT_LIMIT; ++i) {
        if ((io_inb((uint16_t)(g_nabmbar + NABM_PO_CR)) & NABM_CR_RR) == 0U) {
            break;
        }
    }
    io_outw((uint16_t)(g_nabmbar + NABM_PO_SR), NABM_SR_W1C_MASK);
}

static void ac97_write_stereo_frame(uint32_t frame_idx, int16_t sample) {
    uint32_t buf_idx = frame_idx / AC97_BUF_FRAMES;
    uint32_t off = (frame_idx % AC97_BUF_FRAMES) * 2U;
    int16_t *pcm = (int16_t *)(uintptr_t)g_buf_phys[buf_idx];
    pcm[off] = sample;
    pcm[off + 1U] = sample;
}

static uint32_t ac97_render_sine_note(uint32_t start_frame, uint32_t max_frames,
                                      uint32_t freq_hz, uint32_t duration_ms,
                                      uint8_t volume_pct) {
    if (start_frame >= max_frames || freq_hz == 0U || duration_ms == 0U) {
        return 0U;
    }

    uint32_t note_frames = (uint32_t)(((uint64_t)g_sample_rate * duration_ms) / 1000ULL);
    if (note_frames == 0U) {
        return 0U;
    }
    if (start_frame + note_frames > max_frames) {
        note_frames = max_frames - start_frame;
    }

    /* Smooth fade-in / fade-out envelope (up to 10 ms) to prevent clicks. */
    uint32_t fade = g_sample_rate / 100U;
    if (fade > note_frames / 3U) {
        fade = note_frames / 3U;
    }
    if (fade == 0U) {
        fade = 1U;
    }

    uint32_t phase = 0U;
    uint32_t phase_step = (uint32_t)(((uint64_t)freq_hz << 32) / g_sample_rate);
    int32_t  vol = (volume_pct > 100U) ? 100 : (int32_t)volume_pct;

    for (uint32_t i = 0; i < note_frames; ++i) {
        uint32_t idx  = (phase >> 26) & 63U;
        uint32_t next = (idx + 1U) & 63U;
        int32_t  frac = (int32_t)((phase >> 18) & 0xFFU);
        int32_t  s0   = (int32_t)g_sin_lut[idx];
        int32_t  s1   = (int32_t)g_sin_lut[next];
        int32_t  s    = s0 + (((s1 - s0) * frac) >> 8);
        phase += phase_step;

        int32_t env = 256;
        if (i < fade) {
            env = (int32_t)((i * 256U) / fade);
        } else if (i >= note_frames - fade) {
            env = (int32_t)(((note_frames - 1U - i) * 256U) / fade);
        }

        /* Headroom factor ~0.73 (24000/32768) keeps tones warm and unclipped. */
        int32_t amp = (s * 24000) >> 15;
        amp = (amp * env) >> 8;
        amp = (amp * vol) / 100;
        ac97_write_stereo_frame(start_frame + i, (int16_t)amp);
    }

    return note_frames;
}

static void ac97_start_playback(uint32_t total_frames) {
    if (!g_ready || total_frames == 0U) {
        return;
    }
    if (total_frames > AC97_RING_FRAMES) {
        total_frames = AC97_RING_FRAMES;
    }

    uint32_t used_bufs = (total_frames + AC97_BUF_FRAMES - 1U) / AC97_BUF_FRAMES;
    if (used_bufs == 0U) {
        used_bufs = 1U;
    }
    if (used_bufs > AC97_BDL_ENTRIES) {
        used_bufs = AC97_BDL_ENTRIES;
    }

    /* Zero any trailing samples in the last used buffer so playback fades to silence. */
    uint32_t end_frames = used_bufs * AC97_BUF_FRAMES;
    for (uint32_t i = total_frames; i < end_frames; ++i) {
        ac97_write_stereo_frame(i, 0);
    }

    ac97_reset_po();
    io_outl((uint16_t)(g_nabmbar + NABM_PO_BDBAR), (uint32_t)g_bdl_phys);
    io_outb((uint16_t)(g_nabmbar + NABM_PO_LVI), (uint8_t)(used_bufs - 1U));
    io_outb((uint16_t)(g_nabmbar + NABM_PO_CR), NABM_CR_RPBM);
    g_playing = 1;
}

int ac97_init(void) {
    g_ready = 0;
    g_playing = 0;
    g_nambar = 0;
    g_nabmbar = 0;
    g_sample_rate = 48000U;
    g_volume_pct = AC97_DEFAULT_VOLUME;

    pci_device_t dev;
    if (!pci_find_device(AC97_VENDOR_INTEL, AC97_DEVICE_82801AA, &dev)) {
        if (!pci_find_class(AC97_CLASS_MULTIMEDIA, AC97_SUBCLASS_AUDIO, &dev)) {
            return 0;
        }
    }

    /* Verify BAR0 (NAMBAR) and BAR1 (NABMBAR) are valid I/O BARs. */
    if ((dev.bar[0] & 1U) == 0U || (dev.bar[1] & 1U) == 0U) {
        return 0;
    }
    uint32_t nambar = dev.bar[0] & ~3U;
    uint32_t nabmbar = dev.bar[1] & ~3U;
    if (nambar == 0U || nabmbar == 0U || nambar > 0xFFFFU || nabmbar > 0xFFFFU) {
        return 0;
    }

    g_nambar = (uint16_t)nambar;
    g_nabmbar = (uint16_t)nabmbar;
    pci_enable_bus_master_io(&dev);

    /* Release cold reset and wait for primary codec ready (bounded). */
    io_outl((uint16_t)(g_nabmbar + NABM_GLB_CTRL), NABM_GC_COLD_RESET);
    for (uint32_t i = 0; i < AC97_WAIT_LIMIT; ++i) {
        if ((io_inl((uint16_t)(g_nabmbar + NABM_GLB_STAT)) & NABM_GS_CODEC_READY) != 0U) {
            break;
        }
    }

    /* Reset mixer and apply default master + PCM Out volume. */
    io_outw((uint16_t)(g_nambar + NAM_RESET), 0x0000U);
    ac97_set_volume(AC97_DEFAULT_VOLUME);

    /* Enable Variable Rate Audio (VRA) if supported and request 48 kHz DAC rate. */
    uint16_t ext_id = io_inw((uint16_t)(g_nambar + NAM_EXT_AUDIO_ID));
    if ((ext_id & 0x0001U) != 0U) {
        uint16_t ext_ctrl = io_inw((uint16_t)(g_nambar + NAM_EXT_AUDIO_CTRL));
        io_outw((uint16_t)(g_nambar + NAM_EXT_AUDIO_CTRL), (uint16_t)(ext_ctrl | 0x0001U));
        io_outw((uint16_t)(g_nambar + NAM_FRONT_DAC_RATE), 48000U);
        uint16_t actual_rate = io_inw((uint16_t)(g_nambar + NAM_FRONT_DAC_RATE));
        g_sample_rate = (actual_rate != 0U) ? (uint32_t)actual_rate : 48000U;
    } else {
        g_sample_rate = 48000U;
    }

    /* Allocate BDL page (< 4 GiB) and 32 separate 4 KiB DMA buffer pages (< 4 GiB). */
    g_bdl_phys = pmm_alloc_page();
    if (g_bdl_phys == 0 || g_bdl_phys >= 0x100000000ULL) {
        if (g_bdl_phys != 0) {
            pmm_free_page(g_bdl_phys);
            g_bdl_phys = 0;
        }
        return 0;
    }
    memset((void *)(uintptr_t)g_bdl_phys, 0, SWANOS_PAGE_SIZE);
    g_bdl = (ac97_bdl_entry_t *)(uintptr_t)g_bdl_phys;

    for (uint32_t i = 0; i < AC97_BDL_ENTRIES; ++i) {
        uint64_t p = pmm_alloc_page();
        if (p == 0 || p >= 0x100000000ULL) {
            if (p != 0) {
                pmm_free_page(p);
            }
            ac97_free_dma_pages();
            return 0;
        }
        g_buf_phys[i] = p;
        memset((void *)(uintptr_t)p, 0, SWANOS_PAGE_SIZE);
        g_bdl[i].phys_addr = (uint32_t)p;
        g_bdl[i].sample_count = AC97_BUF_SAMPLES;
        g_bdl[i].flags = 0U;
    }

    ac97_reset_po();
    io_outl((uint16_t)(g_nabmbar + NABM_PO_BDBAR), (uint32_t)g_bdl_phys);

    g_ready = 1;
    return 1;
}

int ac97_is_ready(void) {
    return g_ready;
}

int ac97_is_playing(void) {
    return g_playing;
}

uint8_t ac97_get_volume(void) {
    return g_volume_pct;
}

uint32_t ac97_get_sample_rate(void) {
    return g_sample_rate;
}

void ac97_set_volume(uint8_t percent) {
    if (percent > 100U) {
        percent = 100U;
    }
    g_volume_pct = percent;
    if (g_nambar == 0U) {
        return;
    }

    uint16_t reg;
    if (percent == 0U) {
        reg = 0x8000U; /* Mute */
    } else {
        uint16_t atten = (uint16_t)(((100U - (uint32_t)percent) * 31U) / 100U);
        reg = (uint16_t)((atten << 8) | atten);
    }

    io_outw((uint16_t)(g_nambar + NAM_MASTER_VOLUME), reg);
    io_outw((uint16_t)(g_nambar + NAM_PCM_OUT_VOLUME), reg);
}

void ac97_play_tone(uint32_t freq_hz, uint32_t duration_ms, uint8_t volume_pct) {
    if (!g_ready || freq_hz == 0U) {
        return;
    }
    if (duration_ms > AC97_MAX_PLAY_MS) {
        duration_ms = AC97_MAX_PLAY_MS;
    }
    if (duration_ms == 0U) {
        return;
    }

    ac97_stop();
    uint32_t frames = ac97_render_sine_note(0U, AC97_RING_FRAMES, freq_hz, duration_ms, volume_pct);
    ac97_start_playback(frames);
}

void ac97_play_chime(void) {
    if (!g_ready) {
        return;
    }

    ac97_stop();
    uint32_t pos = 0U;
    /* Pleasant 3-note rising SwanOS startup chime: C5 -> E5 -> G5 (~480 ms) */
    pos += ac97_render_sine_note(pos, AC97_RING_FRAMES, 523U, 160U, 85U);
    pos += ac97_render_sine_note(pos, AC97_RING_FRAMES, 659U, 160U, 90U);
    pos += ac97_render_sine_note(pos, AC97_RING_FRAMES, 784U, 160U, 95U);
    ac97_start_playback(pos);
}

void ac97_stop(void) {
    if (!g_ready) {
        return;
    }
    ac97_reset_po();
    g_playing = 0;
}

void ac97_poll(void) {
    if (!g_ready || !g_playing) {
        return;
    }
    uint16_t sr = io_inw((uint16_t)(g_nabmbar + NABM_PO_SR));
    if ((sr & (NABM_SR_LVBCI | NABM_SR_DCH)) != 0U) {
        ac97_stop();
    }
}
