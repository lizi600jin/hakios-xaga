#ifndef HAKIOS_MT6895_DISP_HZ_H
#define HAKIOS_MT6895_DISP_HZ_H
#include <stdint.h>
#include <stdbool.h>

#define MT6895_DSI0_BASE           0x14017000ULL
#define MT6895_DSI_START           0x000U
#define MT6895_DSI_INTSTA          0x00CU
#define MT6895_DSI_MODE_CTRL       0x014U
#define MT6895_DSI_VSA_NL          0x020U
#define MT6895_DSI_VBP_NL          0x024U
#define MT6895_DSI_VFP_NL          0x028U
#define MT6895_DSI_VACT_NL         0x02CU
#define MT6895_DSI_VFP_EARLYSTOP   0x048U
#define MT6895_DSI_HSA_WC          0x050U
#define MT6895_DSI_HBP_WC          0x054U
#define MT6895_DSI_HFP_WC          0x058U
#define MT6895_DSI_VM_CMD_CON      0x200U

#define MT6895_DISP_HZ_THERM_CLAMP_MC 84000 /* 84.0 C -> clamp to 60 Hz */

typedef enum {
    MT6895_HZ_60  = 60,
    MT6895_HZ_90  = 90,
    MT6895_HZ_120 = 120,
    MT6895_HZ_144 = 144
} mt6895_disp_hz_t;

typedef struct {
    uint32_t hz;
    uint32_t vfp_nl;
    uint32_t vtotal;
    uint32_t vsync_period_ns;
    uint32_t cadisplay_rate_16_16;
    uint32_t min_dvfsrc_opp;
    bool require_disp_ultra;
} mt6895_disp_hz_timing_t;

typedef struct {
    bool initialized;
    uint32_t vact;
    uint32_t vsa;
    uint32_t vbp;
    uint32_t base_hz;
    uint32_t base_vtotal;
    uint32_t user_target_hz;
    uint32_t active_hz;
    bool thermal_clamped;
    uint32_t switch_count;
    uint32_t rollback_count;
    mt6895_disp_hz_timing_t active_timing;
} mt6895_disp_hz_state_t;

bool mt6895_disp_hz_is_supported(uint32_t hz);
int mt6895_disp_hz_init(mt6895_disp_hz_state_t *st, uint32_t vact, uint32_t vsa, uint32_t vbp, uint32_t boot_vfp, uint32_t boot_hz);
int mt6895_disp_hz_plan(const mt6895_disp_hz_state_t *st, uint32_t target_hz, mt6895_disp_hz_timing_t *out);
int mt6895_disp_hz_apply(mt6895_disp_hz_state_t *st, uint32_t target_hz, int32_t soc_temp_mc, bool dsi_commit_ok);
#endif
