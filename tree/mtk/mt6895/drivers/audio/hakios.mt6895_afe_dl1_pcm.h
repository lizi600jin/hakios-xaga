#ifndef HAKIOS_MT6895_AFE_DL1_PCM_H
#define HAKIOS_MT6895_AFE_DL1_PCM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_AFE_DL1_RATE_HZ         48000u
#define HAKIOS_AFE_DL1_CHANNELS        2u
#define HAKIOS_AFE_DL1_FRAME_BYTES     4u     /* S16_LE stereo */
#define HAKIOS_AFE_DL1_DMA_ALIGN       16u    /* MT6895 AFE 16B alignment */
#define HAKIOS_AFE_DL1_Q15_ONE         32768u
#define HAKIOS_AFE_DL1_Q15_SAFE_MAX    8192u  /* Hard -12 dB ceiling (0.25x) */
#define HAKIOS_AFE_DL1_FADE_FRAMES     480u   /* 10 ms @ 48 kHz */

typedef enum {
    HAKIOS_DL1_STOPPED = 0,
    HAKIOS_DL1_FADE_IN = 1,
    HAKIOS_DL1_RUNNING = 2,
    HAKIOS_DL1_FADE_OUT = 3
} hakios_afe_dl1_phase_t;

typedef struct {
    uint64_t dma_base_paddr;
    uint32_t ring_bytes;
    uint32_t period_bytes;
    uint16_t gain_q15;        /* Clamped to <= HAKIOS_AFE_DL1_Q15_SAFE_MAX */
    uint16_t fade_frames;
    bool     ro_only;
} hakios_afe_dl1_cfg_t;

typedef struct {
    hakios_afe_dl1_cfg_t cfg;
    hakios_afe_dl1_phase_t phase;
    uint32_t rd_off;
    uint32_t wr_off;
    uint32_t fade_pos;
    uint32_t frames_pushed;
    uint32_t frames_consumed;
    uint32_t underruns;
    uint32_t clipped_samples;
    uint32_t hw_commit_blocked_ro;
    bool     amp_pwdn_req;
} hakios_afe_dl1_state_t;

bool hakios_afe_dl1_init(hakios_afe_dl1_state_t *st, const hakios_afe_dl1_cfg_t *cfg);
uint32_t hakios_afe_dl1_used_bytes(const hakios_afe_dl1_state_t *st);
uint32_t hakios_afe_dl1_free_bytes(const hakios_afe_dl1_state_t *st);
bool hakios_afe_dl1_start(hakios_afe_dl1_state_t *st);
bool hakios_afe_dl1_request_stop(hakios_afe_dl1_state_t *st);
uint32_t hakios_afe_dl1_process_s16(hakios_afe_dl1_state_t *st,
                                    const int16_t *in_lr,
                                    int16_t *out_lr,
                                    uint32_t frames);
bool hakios_afe_dl1_advance_dma(hakios_afe_dl1_state_t *st, uint32_t consumed_bytes);
int hakios_afe_dl1_format_status(const hakios_afe_dl1_state_t *st, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MT6895_AFE_DL1_PCM_H */
