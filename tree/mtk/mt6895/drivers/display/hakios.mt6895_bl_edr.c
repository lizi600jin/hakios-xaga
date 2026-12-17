#include "hakios.mt6895_bl_edr.h"

static uint32_t u32_diff(uint32_t a, uint32_t b) { return (a >= b) ? (a - b) : (b - a); }

static size_t app_s(char *b, size_t n, size_t p, const char *s) {
    while (*s && p + 1u < n) b[p++] = *s++;
    if (n > 0u) b[p] = '\0';
    return p;
}

static size_t app_u(char *b, size_t n, size_t p, uint32_t v) {
    char t[16]; size_t k = 0u;
    if (v == 0u) t[k++] = '0';
    else while (v > 0u && k < sizeof(t)) { t[k++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (k > 0u && p + 1u < n) b[p++] = t[--k];
    if (n > 0u) b[p] = '\0';
    return p;
}

void hakios_bl_edr_init(hakios_bl_edr_state_t *st, const hakios_bl_edr_cfg_t *cfg) {
    if (!st) return;
    st->cfg.min_on_code = HAKIOS_BL_EDR_MIN_ON_CODE;
    st->cfg.max_code = HAKIOS_BL_EDR_MAX_CODE;
    st->cfg.max_step_up = 96u;
    st->cfg.max_step_down = 64u;
    st->cfg.als_hyst_pct = 12u;
    st->cfg.als_min_delta_lux = 15u;
    st->cfg.ro_only = true;
    if (cfg) {
        if (cfg->min_on_code > 0u && cfg->min_on_code < HAKIOS_BL_EDR_MAX_CODE) st->cfg.min_on_code = cfg->min_on_code;
        if (cfg->max_code >= st->cfg.min_on_code && cfg->max_code <= HAKIOS_BL_EDR_MAX_CODE) st->cfg.max_code = cfg->max_code;
        if (cfg->max_step_up > 0u) st->cfg.max_step_up = cfg->max_step_up;
        if (cfg->max_step_down > 0u) st->cfg.max_step_down = cfg->max_step_down;
        if (cfg->als_hyst_pct <= 50u) st->cfg.als_hyst_pct = cfg->als_hyst_pct;
        st->cfg.als_min_delta_lux = cfg->als_min_delta_lux;
        st->cfg.ro_only = cfg->ro_only;
    }
    st->panel_on = true;
    st->als_filtered_lux = 200u;
    st->user_norm_q12 = 2048u;
    st->edr_headroom_q8 = HAKIOS_BL_EDR_Q8_ONE;
    st->target_code = hakios_bl_edr_perceptual_to_code(st->user_norm_q12);
    st->current_code = st->target_code;
    st->soc_temp_mc = 40000;
    st->batt_temp_mc = 32000;
    st->therm_state = HAKIOS_BL_THERM_NORMAL;
    st->disp_hz_clamp = 0u;
    st->ramp_steps = st->als_updates = st->als_suppressed = 0u;
    st->hw_write_attempts = st->hw_write_blocked_ro = 0u;
}

uint16_t hakios_bl_edr_perceptual_to_code(uint16_t norm_q12) {
    if (norm_q12 == 0u) return 0u;
    if (norm_q12 >= HAKIOS_BL_EDR_MAX_CODE) return HAKIOS_BL_EDR_MAX_CODE;
    uint64_t x = (uint64_t)norm_q12;
    uint64_t sq = (x * x) / 4095ull;
    uint64_t cu = (sq * x) / 4095ull;
    uint64_t out = (sq * 4ull + cu) / 5ull;
    if (out < HAKIOS_BL_EDR_MIN_ON_CODE) out = HAKIOS_BL_EDR_MIN_ON_CODE;
    if (out > HAKIOS_BL_EDR_MAX_CODE) out = HAKIOS_BL_EDR_MAX_CODE;
    return (uint16_t)out;
}

bool hakios_bl_edr_update_als(hakios_bl_edr_state_t *st, uint32_t raw_lux) {
    if (!st) return false;
    uint32_t cur = st->als_filtered_lux;
    uint32_t pct = (cur * st->cfg.als_hyst_pct) / 100u;
    uint32_t th = (pct > st->cfg.als_min_delta_lux) ? pct : st->cfg.als_min_delta_lux;
    if (u32_diff(raw_lux, cur) < th) { st->als_suppressed++; return false; }
    st->als_filtered_lux = (cur * 3u + raw_lux) / 4u;
    st->als_updates++;
    return true;
}

static uint16_t calc_tgt(const hakios_bl_edr_state_t *st) {
    if (!st->panel_on) return 0u;
    uint32_t base = (uint32_t)hakios_bl_edr_perceptual_to_code(st->user_norm_q12);
    uint32_t sdr = (base * HAKIOS_BL_EDR_SDR_MAX_NIT) / HAKIOS_BL_EDR_PEAK_NIT;
    uint32_t v = (sdr * (uint32_t)st->edr_headroom_q8) / HAKIOS_BL_EDR_Q8_ONE;
    uint32_t cap = st->cfg.max_code;
    if (st->therm_state == HAKIOS_BL_THERM_WALL_CAP) cap = (st->cfg.max_code * 65u) / 100u;
    else if (st->therm_state == HAKIOS_BL_THERM_SOFT_CAP) cap = (st->cfg.max_code * 85u) / 100u;
    if (v > cap) v = cap;
    if (v < st->cfg.min_on_code) v = st->cfg.min_on_code;
    return (uint16_t)v;
}

void hakios_bl_edr_set_thermal(hakios_bl_edr_state_t *st, int32_t soc_mc, int32_t batt_mc) {
    if (!st) return;
    st->soc_temp_mc = soc_mc; st->batt_temp_mc = batt_mc;
    if (soc_mc >= HAKIOS_BL_EDR_SOC_WALL_MC || batt_mc >= HAKIOS_BL_EDR_BATT_WALL_MC) st->therm_state = HAKIOS_BL_THERM_WALL_CAP;
    else if (soc_mc >= HAKIOS_BL_EDR_SOC_SOFT_MC || batt_mc >= HAKIOS_BL_EDR_BATT_SOFT_MC) st->therm_state = HAKIOS_BL_THERM_SOFT_CAP;
    else st->therm_state = HAKIOS_BL_THERM_NORMAL;
    st->disp_hz_clamp = 0u;
    st->target_code = calc_tgt(st);
}

void hakios_bl_edr_set_user_and_edr(hakios_bl_edr_state_t *st, bool panel_on, uint16_t user_norm_q12, uint16_t edr_q8) {
    if (!st) return;
    st->panel_on = panel_on;
    st->user_norm_q12 = (user_norm_q12 > HAKIOS_BL_EDR_MAX_CODE) ? HAKIOS_BL_EDR_MAX_CODE : user_norm_q12;
    if (edr_q8 < HAKIOS_BL_EDR_Q8_ONE) edr_q8 = HAKIOS_BL_EDR_Q8_ONE;
    if (edr_q8 > HAKIOS_BL_EDR_Q8_MAX_HEADROOM) edr_q8 = HAKIOS_BL_EDR_Q8_MAX_HEADROOM;
    st->edr_headroom_q8 = edr_q8;
    st->disp_hz_clamp = 0u;
    st->target_code = calc_tgt(st);
}

uint16_t hakios_bl_edr_step(hakios_bl_edr_state_t *st, hakios_bl_edr_cmd_t *out) {
    if (!st) return 0u;
    if (!st->panel_on) st->current_code = 0u;
    else if (st->current_code < st->target_code) {
        uint32_t d = (uint32_t)(st->target_code - st->current_code);
        st->current_code = (uint16_t)(st->current_code + (d > st->cfg.max_step_up ? st->cfg.max_step_up : d));
        st->ramp_steps++;
    } else if (st->current_code > st->target_code) {
        uint32_t d = (uint32_t)(st->current_code - st->target_code);
        st->current_code = (uint16_t)(st->current_code - (d > st->cfg.max_step_down ? st->cfg.max_step_down : d));
        st->ramp_steps++;
    }
    st->disp_hz_clamp = 0u;
    st->hw_write_attempts++;
    if (st->cfg.ro_only) st->hw_write_blocked_ro++;
    if (out) {
        out->i2c_addr = HAKIOS_BL_EDR_I2C_ADDR; out->dcs_cmd = 0x51u; out->code = st->current_code;
        out->msb = (uint8_t)((st->current_code >> 8) & 0x0fu); out->lsb = (uint8_t)(st->current_code & 0xffu);
        out->dry_run = st->cfg.ro_only;
    }
    return st->current_code;
}

int hakios_bl_edr_format_status(const hakios_bl_edr_state_t *st, char *buf, size_t len) {
    if (!st || !buf || len == 0u) return -1;
    size_t p = 0u; buf[0] = '\0';
    p = app_s(buf, len, p, "bl_edr cur="); p = app_u(buf, len, p, st->current_code);
    p = app_s(buf, len, p, " tgt="); p = app_u(buf, len, p, st->target_code);
    p = app_s(buf, len, p, " edr_q8="); p = app_u(buf, len, p, st->edr_headroom_q8);
    p = app_s(buf, len, p, " therm="); p = app_u(buf, len, p, (uint32_t)st->therm_state);
    p = app_s(buf, len, p, " hz_clamp="); p = app_u(buf, len, p, st->disp_hz_clamp);
    p = app_s(buf, len, p, " ro="); p = app_u(buf, len, p, st->cfg.ro_only ? 1u : 0u);
    return (int)p;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

static int
bl_edr_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    hakios_bl_edr_state_t st;
    hakios_bl_edr_cmd_t cmd;
    hakios_bl_edr_init(&st, NULL);
    bool s0 = st.cfg.ro_only && (st.disp_hz_clamp == 0u) &&
              (hakios_bl_edr_perceptual_to_code(0u) == 0u) &&
              (hakios_bl_edr_perceptual_to_code(1u) == HAKIOS_BL_EDR_MIN_ON_CODE) &&
              (hakios_bl_edr_perceptual_to_code(4095u) == 4095u);
    bool s1 = !hakios_bl_edr_update_als(&st, 210u) && hakios_bl_edr_update_als(&st, 600u) &&
              (st.als_filtered_lux == 300u);
    hakios_bl_edr_set_user_and_edr(&st, true, 4095u, HAKIOS_BL_EDR_Q8_ONE);
    bool s2 = (st.target_code == 3150u);
    hakios_bl_edr_set_user_and_edr(&st, true, 4095u, HAKIOS_BL_EDR_Q8_MAX_HEADROOM);
    bool s3 = (st.target_code == 4095u);
    (void)hakios_bl_edr_step(&st, &cmd);
    bool s4 = cmd.dry_run && (st.hw_write_blocked_ro == 1u) && (st.disp_hz_clamp == 0u);
    hakios_bl_edr_set_thermal(&st, 45000, 55000);
    bool s5 = (st.therm_state == HAKIOS_BL_THERM_WALL_CAP) &&
              (st.target_code == (4095u * 65u) / 100u) && (st.disp_hz_clamp == 0u);
    bool model_ok = s0 && s1 && s2 && s3 && s4 && s5;

    uint8_t bl_id = 0u;
    int bl_err = hakios_mt6895_i2c6_read8(HAKIOS_BL_EDR_I2C_ADDR, 0x01u, &bl_id, NULL);

    char stbuf[128];
    (void)hakios_bl_edr_format_status(&st, stbuf, sizeof(stbuf));
    char buf[320];
    snprintf(buf, sizeof(buf),
        "bl_edr: model_ok=%d (%s) blocked_ro=%u live_bl(0x11 err=%d id=0x%02x ok=%d)",
        (int)model_ok, stbuf, st.hw_write_blocked_ro, bl_err, (unsigned)bl_id,
        (int)(bl_err == 0 && bl_id == HAKIOS_BL_EDR_CHIP_ID));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, bl_edr, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, bl_edr_sysctl, "A",
    "Wave 48 MT6895 KTZ8863A perceptual backlight & HDR10 EDR curve (RO dry-run)");
#endif
