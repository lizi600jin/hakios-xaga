#ifndef HAKIOS_MT6895_AUDIO_PACE_H
#define HAKIOS_MT6895_AUDIO_PACE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_PACE_OUT_RATE_HZ        48000u
#define HAKIOS_PACE_PREFILL_FRAMES     2880u  /* 60 ms @ 48 kHz before HW start */
#define HAKIOS_PACE_LOW_WATER_FRAMES   960u   /* 20 ms */
#define HAKIOS_PACE_CAP_FRAMES         16384u /* ~341 ms ring capacity */
#define HAKIOS_PACE_MAX_DRIFT_PPM      100000 /* +-10% clock-drift window */

typedef enum {
    HAKIOS_PACE_IDLE = 0,
    HAKIOS_PACE_PREFILLING = 1,
    HAKIOS_PACE_STREAMING = 2,
    HAKIOS_PACE_DRAINING = 3
} hakios_audio_pace_phase_t;

typedef struct {
    uint32_t prefill_frames;
    uint32_t low_water_frames;
    uint32_t cap_frames;
    bool     ro_only;
} hakios_audio_pace_cfg_t;

typedef struct {
    hakios_audio_pace_cfg_t cfg;
    hakios_audio_pace_phase_t phase;
    uint32_t buffered_frames;
    uint32_t prod_rate_hz;       /* Estimated producer fps */
    uint32_t ratio_q16;          /* Resample step in Q16 (65536 = 1.0x) */
    uint32_t frac_q16;
    int16_t  last_l;
    int16_t  last_r;
    uint32_t start_count;
    uint32_t conceal_frames;
    uint32_t backpressure_waits;
    bool     hw_dl1_ready;       /* True only after prefill threshold */
    bool     pwdn_req;
} hakios_audio_pace_state_t;

void hakios_audio_pace_init(hakios_audio_pace_state_t *st, const hakios_audio_pace_cfg_t *cfg);
bool hakios_audio_pace_set_prod_rate(hakios_audio_pace_state_t *st, uint32_t prod_fps);
uint32_t hakios_audio_pace_enqueue(hakios_audio_pace_state_t *st,
                                   const int16_t *in_lr,
                                   uint32_t in_frames,
                                   int16_t *out_lr,
                                   uint32_t out_cap_frames);
uint32_t hakios_audio_pace_consume_dma(hakios_audio_pace_state_t *st, uint32_t dma_frames);
void hakios_audio_pace_finish(hakios_audio_pace_state_t *st);
int hakios_audio_pace_format_status(const hakios_audio_pace_state_t *st, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MT6895_AUDIO_PACE_H */
