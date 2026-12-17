#ifndef HAKIOS_MT6895_BL_EDR_H
#define HAKIOS_MT6895_BL_EDR_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HAKIOS_BL_EDR_MAX_CODE          4095u
#define HAKIOS_BL_EDR_MIN_ON_CODE       48u    /* Flicker-free DC floor */
#define HAKIOS_BL_EDR_SDR_MAX_NIT       500u
#define HAKIOS_BL_EDR_PEAK_NIT          650u   /* CSOT L16 peak HDR10 */
#define HAKIOS_BL_EDR_Q8_ONE            256u
#define HAKIOS_BL_EDR_Q8_MAX_HEADROOM   410u   /* ~1.60x */
#define HAKIOS_BL_EDR_SOC_SOFT_MC       95000  /* 95.0 C */
#define HAKIOS_BL_EDR_SOC_WALL_MC       105000 /* 105.0 C */
#define HAKIOS_BL_EDR_BATT_SOFT_MC      50000  /* 50.0 C */
#define HAKIOS_BL_EDR_BATT_WALL_MC      55000  /* 55.0 C */
#define HAKIOS_BL_EDR_I2C_ADDR          0x11u
#define HAKIOS_BL_EDR_CHIP_ID           0x12u

typedef enum {
    HAKIOS_BL_THERM_NORMAL = 0,
    HAKIOS_BL_THERM_SOFT_CAP = 1,
    HAKIOS_BL_THERM_WALL_CAP = 2
} hakios_bl_therm_state_t;

typedef struct {
    uint16_t min_on_code;
    uint16_t max_code;
    uint16_t max_step_up;
    uint16_t max_step_down;
    uint32_t als_hyst_pct;       /* Hysteresis percent (e.g. 12%) */
    uint32_t als_min_delta_lux;  /* Minimum lux change to break deadband */
    bool     ro_only;            /* Dry-run RO safety lock */
} hakios_bl_edr_cfg_t;

typedef struct {
    hakios_bl_edr_cfg_t cfg;
    bool     panel_on;
    uint32_t als_filtered_lux;
    uint16_t user_norm_q12;      /* 0..4095 perceptual slider */
    uint16_t edr_headroom_q8;    /* 256 (1.0x) .. 410 (1.6x) */
    uint16_t target_code;
    uint16_t current_code;
    int32_t  soc_temp_mc;
    int32_t  batt_temp_mc;
    hakios_bl_therm_state_t therm_state;
    uint32_t disp_hz_clamp;      /* Invariant: ALWAYS 0 */
    uint32_t ramp_steps;
    uint32_t als_updates;
    uint32_t als_suppressed;
    uint32_t hw_write_attempts;
    uint32_t hw_write_blocked_ro;
} hakios_bl_edr_state_t;

typedef struct {
    uint8_t  i2c_addr;
    uint8_t  dcs_cmd;     /* 0x51 Write Display Brightness */
    uint8_t  msb;         /* code >> 8 (4-bit) */
    uint8_t  lsb;         /* code & 0xff */
    uint16_t code;
    bool     dry_run;
} hakios_bl_edr_cmd_t;

void hakios_bl_edr_init(hakios_bl_edr_state_t *st, const hakios_bl_edr_cfg_t *cfg);
uint16_t hakios_bl_edr_perceptual_to_code(uint16_t norm_q12);
bool hakios_bl_edr_update_als(hakios_bl_edr_state_t *st, uint32_t raw_lux);
void hakios_bl_edr_set_thermal(hakios_bl_edr_state_t *st, int32_t soc_mc, int32_t batt_mc);
void hakios_bl_edr_set_user_and_edr(hakios_bl_edr_state_t *st,
                                    bool panel_on,
                                    uint16_t user_norm_q12,
                                    uint16_t edr_headroom_q8);
uint16_t hakios_bl_edr_step(hakios_bl_edr_state_t *st, hakios_bl_edr_cmd_t *out_cmd);
int hakios_bl_edr_format_status(const hakios_bl_edr_state_t *st, char *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MT6895_BL_EDR_H */
