#ifndef HAKIOS_MT6895_DISP_SOFLATCH_H
#define HAKIOS_MT6895_DISP_SOFLATCH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HK_SOFLATCH_MAX_FALL_US_144  500u
#define HK_SOFLATCH_MAX_FALL_US_60  1500u
#define HK_SOFLATCH_SOC_WALL_MC    105000
#define HK_SOFLATCH_BAT_WALL_MC     55000

typedef enum {
    HK_SL_IDLE = 0,
    HK_SL_COMMITTED_IN_VFP = 1,
    HK_SL_LATCHED_RELEASED = 2,
    HK_SL_FAULT_FALL_TIMEOUT = 3
} hk_soflatch_state_t;

typedef struct {
    hk_soflatch_state_t state;
    uint8_t  front_idx;
    uint8_t  pending_idx;
    uint8_t  recycled_locked;
    uint32_t active_hz;
    uint32_t commit_ts_us;
    uint32_t vfp_fall_last_us;
    uint32_t vfp_fall_max_us;
    uint32_t flips_latched;
    uint32_t early_write_blocked;
    uint32_t fall_timeouts;
    uint32_t dirty_union_syncs;
    uint32_t disp_hz_clamp;
    bool     ro_locked;
} hk_disp_soflatch_t;

void     hakios_disp_soflatch_init(hk_disp_soflatch_t *s, uint32_t hz);
bool     hakios_disp_soflatch_set_hz(hk_disp_soflatch_t *s, uint32_t hz, int32_t soc_mc, int32_t bat_mc);
uint32_t hakios_disp_soflatch_frame_us(uint32_t hz);
uint32_t hakios_disp_soflatch_fall_budget_us(uint32_t hz);
bool     hakios_disp_soflatch_on_commit(hk_disp_soflatch_t *s, uint8_t target_idx, uint32_t now_us, bool vfp_high);
bool     hakios_disp_soflatch_can_write_back(hk_disp_soflatch_t *s);
bool     hakios_disp_soflatch_poll_vfp_fall(hk_disp_soflatch_t *s, uint32_t now_us, bool vfp_high);
void     hakios_disp_soflatch_mark_dirty_union(hk_disp_soflatch_t *s);
int      hakios_disp_soflatch_format(const hk_disp_soflatch_t *s, char *buf, uint32_t sz);

#ifdef __cplusplus
}
#endif
#endif
