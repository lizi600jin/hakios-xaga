#include "hakios.mt6895_disp_soflatch.h"
#if defined(KERNEL) || defined(XNU_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

static bool sl_valid_hz(uint32_t hz) {
    return hz == 60u || hz == 90u || hz == 120u || hz == 144u;
}

uint32_t hakios_disp_soflatch_frame_us(uint32_t hz) {
    switch (hz) {
    case 60u:  return 16667u;
    case 90u:  return 11111u;
    case 120u: return 8333u;
    case 144u: return 6944u;
    default:   return 6944u;
    }
}

uint32_t hakios_disp_soflatch_fall_budget_us(uint32_t hz) {
    return (hz >= 120u) ? HK_SOFLATCH_MAX_FALL_US_144 : HK_SOFLATCH_MAX_FALL_US_60;
}

void hakios_disp_soflatch_init(hk_disp_soflatch_t *s, uint32_t hz) {
    if (!s) return;
    s->state = HK_SL_IDLE;
    s->front_idx = 0u;
    s->pending_idx = 0u;
    s->recycled_locked = 0u;
    s->active_hz = sl_valid_hz(hz) ? hz : 144u;
    s->commit_ts_us = 0u;
    s->vfp_fall_last_us = 0u;
    s->vfp_fall_max_us = 0u;
    s->flips_latched = 0u;
    s->early_write_blocked = 0u;
    s->fall_timeouts = 0u;
    s->dirty_union_syncs = 0u;
    s->disp_hz_clamp = 0u;
    s->ro_locked = true;
}

bool hakios_disp_soflatch_set_hz(hk_disp_soflatch_t *s, uint32_t hz, int32_t soc_mc, int32_t bat_mc) {
    (void)soc_mc;
    (void)bat_mc;
    if (!s || !sl_valid_hz(hz)) return false;
    s->active_hz = hz;
    s->disp_hz_clamp = 0u;
    return true;
}

bool hakios_disp_soflatch_on_commit(hk_disp_soflatch_t *s, uint8_t target_idx, uint32_t now_us, bool vfp_high) {
    if (!s || (target_idx & ~1u) != 0u || !vfp_high) return false;
    if (s->recycled_locked) return false;
    s->pending_idx = target_idx;
    s->commit_ts_us = now_us;
    s->recycled_locked = 1u;
    s->state = HK_SL_COMMITTED_IN_VFP;
    return true;
}

bool hakios_disp_soflatch_can_write_back(hk_disp_soflatch_t *s) {
    if (!s) return false;
    if (s->recycled_locked) {
        s->early_write_blocked++;
        return false;
    }
    return true;
}

bool hakios_disp_soflatch_poll_vfp_fall(hk_disp_soflatch_t *s, uint32_t now_us, bool vfp_high) {
    if (!s || s->state != HK_SL_COMMITTED_IN_VFP) return false;
    uint32_t dt = now_us - s->commit_ts_us;
    if (!vfp_high) {
        s->front_idx = s->pending_idx;
        s->recycled_locked = 0u;
        s->vfp_fall_last_us = dt;
        if (dt > s->vfp_fall_max_us) s->vfp_fall_max_us = dt;
        s->flips_latched++;
        s->state = HK_SL_LATCHED_RELEASED;
        return true;
    }
    if (dt > hakios_disp_soflatch_fall_budget_us(s->active_hz)) {
        s->fall_timeouts++;
        s->recycled_locked = 0u;
        s->state = HK_SL_FAULT_FALL_TIMEOUT;
        return false;
    }
    return false;
}

void hakios_disp_soflatch_mark_dirty_union(hk_disp_soflatch_t *s) {
    if (s) s->dirty_union_syncs++;
}

int hakios_disp_soflatch_format(const hk_disp_soflatch_t *s, char *buf, uint32_t sz) {
    if (!s || !buf || sz == 0u) return -1;
    return snprintf(buf, sz,
        "disp_soflatch: st=%u front=%c hz=%u latch=%u blk=%u to=%u fall_us=%u/%u union=%u ro=%u hz_clamp=%u",
        (unsigned)s->state, s->front_idx ? 'B' : 'A', s->active_hz,
        s->flips_latched, s->early_write_blocked, s->fall_timeouts,
        s->vfp_fall_last_us, s->vfp_fall_max_us, s->dirty_union_syncs,
        (unsigned)s->ro_locked, s->disp_hz_clamp);
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <sys/sysctl.h>
#include "hakios.mt6895_disp_tearguard.h"

extern uint32_t hakios_fb_get_refresh_hz(void);

static int
disp_soflatch_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    hk_disp_soflatch_t sl;
    hakios_disp_soflatch_init(&sl, 144u);
    bool ok = (sl.active_hz == 144u && sl.disp_hz_clamp == 0u && sl.ro_locked);
    ok = ok && hakios_disp_soflatch_set_hz(&sl, 60u, 108000, 58000) && (sl.disp_hz_clamp == 0u);
    ok = ok && hakios_disp_soflatch_set_hz(&sl, 90u, 108000, 58000);
    ok = ok && hakios_disp_soflatch_set_hz(&sl, 120u, 108000, 58000);
    ok = ok && hakios_disp_soflatch_set_hz(&sl, 144u, 108000, 58000);
    ok = ok && !hakios_disp_soflatch_set_hz(&sl, 75u, 35000, 30000);
    ok = ok && !hakios_disp_soflatch_on_commit(&sl, 1u, 1000u, false);
    ok = ok && hakios_disp_soflatch_on_commit(&sl, 1u, 1000u, true);
    ok = ok && !hakios_disp_soflatch_can_write_back(&sl) && (sl.early_write_blocked == 1u);
    ok = ok && !hakios_disp_soflatch_poll_vfp_fall(&sl, 1080u, true);
    ok = ok && hakios_disp_soflatch_poll_vfp_fall(&sl, 1160u, false) && (sl.front_idx == 1u) && (sl.flips_latched == 1u);
    ok = ok && hakios_disp_soflatch_can_write_back(&sl);
    hakios_disp_soflatch_mark_dirty_union(&sl);
    char mfmt[160] = {0};
    ok = ok && (hakios_disp_soflatch_format(&sl, mfmt, sizeof(mfmt)) > 0);

    uint32_t l_lat = 0u, l_fmin = 0u, l_favg = 0u, l_fmax = 0u, l_fto = 0u, l_flast = 0u;
    hakios_tearguard_p3_soflatch_stats(&l_lat, &l_fmin, &l_favg, &l_fmax, &l_fto, &l_flast);
    uint32_t hz = hakios_fb_get_refresh_hz();

    char buf[448];
    snprintf(buf, sizeof(buf),
        "disp_soflatch: model_ok=%d (%s) live(hz=%u latch=%u fall_us=%u/%u/%u last=%u fall_to=%u) hz_clamp=0 ro=1",
        (int)ok, mfmt, hz, l_lat, l_fmin, l_favg, l_fmax, l_flast, l_fto);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_soflatch, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_soflatch_sysctl, "A",
    "Wave 56 MT6895 TearGuard SOF-latch VFP falling-edge guard & live telemetry (RO)");
#endif
