#ifndef HAKIOS_MT6895_DISP_VPLL_H
#define HAKIOS_MT6895_DISP_VPLL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HK_VPLL_GRACE_US        2500u
#define HK_VPLL_MAX_JITTER_US   500u

typedef struct {
    uint32_t target_hz;
    uint32_t nom_period_us;
    uint32_t pll_period_us;
    uint64_t last_beat_us;
    uint64_t last_flip_beat_us;
    uint64_t ws_frame_seq;
    uint64_t ws_frame_ts_us;
    uint32_t exact_catches;
    uint32_t late_catches;
    uint32_t jitter_drops;
    uint32_t flips_ok;
    uint32_t flips_blocked_same_refresh;
    uint32_t zero_grace_hits;
    uint32_t grace_waits;
    uint32_t disp_hz_clamp;
    bool     one_a_refresh;
    bool     ws_frame_trust;
    bool     ro_locked;
} hk_disp_vpll_t;

void     hakios_disp_vpll_init(hk_disp_vpll_t *v, uint32_t hz);
bool     hakios_disp_vpll_set_hz(hk_disp_vpll_t *v, uint32_t hz);
bool     hakios_disp_vpll_feed_catch(hk_disp_vpll_t *v, uint64_t ts_us, bool after_sleep);
uint64_t hakios_disp_vpll_last_beat(const hk_disp_vpll_t *v, uint64_t now_us);
void     hakios_disp_vpll_mark_ws_frame(hk_disp_vpll_t *v, uint64_t ts_us);
bool     hakios_disp_vpll_can_show_now(hk_disp_vpll_t *v, uint64_t surf_first_mark_us,
                                       uint64_t gpu_done_us, uint64_t now_us, bool gpu_busy);
bool     hakios_disp_vpll_try_flip(hk_disp_vpll_t *v, uint64_t now_us);
int      hakios_disp_vpll_format_status(const hk_disp_vpll_t *v, char *buf, uint32_t bufsz);

/* Live singleton wired into the xaga display path (TearGuard VFP catch -> PLL -> flip gate). */
void     hakios_disp_vpll_live_init(uint32_t hz);
void     hakios_disp_vpll_live_set_hz(uint32_t hz);
bool     hakios_disp_vpll_live_feed(uint64_t ts_us, bool after_sleep);
bool     hakios_disp_vpll_live_try_flip(uint64_t now_us);
void     hakios_disp_vpll_live_mark_ws_frame(uint64_t ts_us);
uint32_t hakios_disp_vpll_live_period_us(void);
int      hakios_disp_vpll_live_status(char *buf, uint32_t bufsz);

#ifdef __cplusplus
}
#endif
#endif
