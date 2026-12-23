#ifndef SWANOS_AC97_H
#define SWANOS_AC97_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Intel 82801AA AC97 real PCM audio driver (16-bit stereo, 48 kHz DMA) */
int      ac97_init(void);
int      ac97_is_ready(void);
int      ac97_is_playing(void);
uint8_t  ac97_get_volume(void);
uint32_t ac97_get_sample_rate(void);
void     ac97_set_volume(uint8_t percent);
void     ac97_play_tone(uint32_t freq_hz, uint32_t duration_ms, uint8_t volume_pct);
void     ac97_play_chime(void);
void     ac97_stop(void);
void     ac97_poll(void);

#ifdef __cplusplus
}
#endif

#endif /* SWANOS_AC97_H */
