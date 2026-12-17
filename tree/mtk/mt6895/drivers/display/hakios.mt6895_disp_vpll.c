#include "hakios.mt6895_disp_vpll.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

static uint32_t vpll_nom_us(uint32_t hz) {
    if (hz == 60u) return 16667u;
    if (hz == 90u) return 11111u;
    if (hz == 120u) return 8333u;
    if (hz == 144u) return 6944u;
    return 0u;
}
void hakios_disp_vpll_init(hk_disp_vpll_t *v, uint32_t hz) {
    if (!v) return;
    uint32_t p = vpll_nom_us(hz);
    if (!p) { hz = 144u; p = 6944u; }
    *v = (hk_disp_vpll_t){
        .target_hz = hz, .nom_period_us = p, .pll_period_us = p,
        .one_a_refresh = true, .ws_frame_trust = true, .disp_hz_clamp = 0u, .ro_locked = true
    };
}
bool hakios_disp_vpll_set_hz(hk_disp_vpll_t *v, uint32_t hz) {
    if (!v) return false;
    uint32_t p = vpll_nom_us(hz);
    if (!p) return false;
    v->target_hz = hz; v->nom_period_us = p; v->pll_period_us = p;
    v->last_beat_us = 0u; v->last_flip_beat_us = 0u; v->disp_hz_clamp = 0u;
    return true;
}
bool hakios_disp_vpll_feed_catch(hk_disp_vpll_t *v, uint64_t ts_us, bool after_sleep) {
    if (!v || ts_us == 0u) return false;
    if (after_sleep) { v->late_catches++; return false; }
    if (v->last_beat_us == 0u) { v->last_beat_us = ts_us; v->exact_catches++; return true; }
    if (ts_us <= v->last_beat_us) { v->jitter_drops++; return false; }
    uint64_t dt = ts_us - v->last_beat_us; uint32_t nom = v->nom_period_us;
    uint64_t n = (dt + (nom / 2u)) / nom;
    if (n == 0u) { v->jitter_drops++; return false; }
    uint64_t avg = dt / n;
    uint64_t err = (avg > nom) ? (avg - nom) : (nom - avg);
    if (err > HK_VPLL_MAX_JITTER_US) { v->jitter_drops++; return false; }
    uint32_t next_p = (uint32_t)((7u * (uint64_t)v->pll_period_us + avg) / 8u);
    uint32_t lo = nom - (nom / 50u), hi = nom + (nom / 50u);
    if (next_p < lo) next_p = lo;
    if (next_p > hi) next_p = hi;
    v->pll_period_us = next_p; v->last_beat_us = ts_us; v->exact_catches++;
    return true;
}
uint64_t hakios_disp_vpll_last_beat(const hk_disp_vpll_t *v, uint64_t now_us) {
    if (!v || v->last_beat_us == 0u || now_us <= v->last_beat_us) return v ? v->last_beat_us : 0u;
    return v->last_beat_us + ((now_us - v->last_beat_us) / v->pll_period_us) * v->pll_period_us;
}
void hakios_disp_vpll_mark_ws_frame(hk_disp_vpll_t *v, uint64_t ts_us) {
    if (!v) return;
    v->ws_frame_seq++; v->ws_frame_ts_us = ts_us;
}
bool hakios_disp_vpll_can_show_now(hk_disp_vpll_t *v, uint64_t surf_first_mark_us,
                                   uint64_t gpu_done_us, uint64_t now_us, bool gpu_busy) {
    if (!v || gpu_busy) return false;
    if (v->ws_frame_trust && v->ws_frame_seq > 0u &&
        surf_first_mark_us > 0u && surf_first_mark_us <= v->ws_frame_ts_us) {
        v->zero_grace_hits++; return true;
    }
    if (now_us >= gpu_done_us && (now_us - gpu_done_us) >= HK_VPLL_GRACE_US) {
        v->grace_waits++; return true;
    }
    return false;
}
bool hakios_disp_vpll_try_flip(hk_disp_vpll_t *v, uint64_t now_us) {
    if (!v) return false;
    uint64_t beat = hakios_disp_vpll_last_beat(v, now_us);
    if (v->one_a_refresh && beat > 0u && beat == v->last_flip_beat_us) {
        v->flips_blocked_same_refresh++; return false;
    }
    v->last_flip_beat_us = beat; v->flips_ok++;
    return true;
}
int hakios_disp_vpll_format_status(const hk_disp_vpll_t *v, char *buf, uint32_t bufsz) {
    if (!v || !buf || bufsz == 0u) return -1;
    return snprintf(buf, bufsz,
        "disp_vpll: hz=%u pll=%uus exact=%u late=%u jdrop=%u flips=%u blk1=%u zgrace=%u gwait=%u hz_clamp=%u ro=%u\n",
        v->target_hz, v->pll_period_us, v->exact_catches, v->late_catches, v->jitter_drops,
        v->flips_ok, v->flips_blocked_same_refresh, v->zero_grace_hits, v->grace_waits,
        v->disp_hz_clamp, v->ro_locked ? 1u : 0u);
}

/* ---- live singleton (RO lock kept always; disp_hz_clamp is an invariant, never written nonzero) ---- */
static hk_disp_vpll_t gHkVpllLive;
static bool gHkVpllLiveReady;

void hakios_disp_vpll_live_init(uint32_t hz) {
    hakios_disp_vpll_init(&gHkVpllLive, hz);
    gHkVpllLiveReady = true;
}
void hakios_disp_vpll_live_set_hz(uint32_t hz) {
    if (!gHkVpllLiveReady) { hakios_disp_vpll_live_init(hz); return; }
    (void)hakios_disp_vpll_set_hz(&gHkVpllLive, hz);
}
bool hakios_disp_vpll_live_feed(uint64_t ts_us, bool after_sleep) {
    if (!gHkVpllLiveReady) return false;
    return hakios_disp_vpll_feed_catch(&gHkVpllLive, ts_us, after_sleep);
}
bool hakios_disp_vpll_live_try_flip(uint64_t now_us) {
    if (!gHkVpllLiveReady) return true;
    return hakios_disp_vpll_try_flip(&gHkVpllLive, now_us);
}
void hakios_disp_vpll_live_mark_ws_frame(uint64_t ts_us) {
    if (!gHkVpllLiveReady) return;
    hakios_disp_vpll_mark_ws_frame(&gHkVpllLive, ts_us);
}
uint32_t hakios_disp_vpll_live_period_us(void) {
    if (!gHkVpllLiveReady) return 0u;
    return gHkVpllLive.pll_period_us;
}
int hakios_disp_vpll_live_status(char *buf, uint32_t bufsz) {
    if (!buf || bufsz == 0u) return -1;
    if (!gHkVpllLiveReady) return snprintf(buf, bufsz, "ready=0 hz_clamp=0 ro=1");
    return snprintf(buf, bufsz,
        "ready=1 hz=%u pll=%uus exact=%u late=%u jdrop=%u flips=%u blk1=%u zgrace=%u gwait=%u ws=%llu hz_clamp=%u ro=%u",
        gHkVpllLive.target_hz, gHkVpllLive.pll_period_us, gHkVpllLive.exact_catches,
        gHkVpllLive.late_catches, gHkVpllLive.jitter_drops, gHkVpllLive.flips_ok,
        gHkVpllLive.flips_blocked_same_refresh, gHkVpllLive.zero_grace_hits,
        gHkVpllLive.grace_waits, (unsigned long long)gHkVpllLive.ws_frame_seq,
        gHkVpllLive.disp_hz_clamp, gHkVpllLive.ro_locked ? 1u : 0u);
}

#ifdef KERNEL
#include <sys/sysctl.h>

static bool
disp_vpll_model_selftest(void)
{
    hk_disp_vpll_t v;
    char tmp[256];
    hakios_disp_vpll_init(&v, 144u);
    bool ok = (v.target_hz == 144u && v.nom_period_us == 6944u && v.disp_hz_clamp == 0u && v.ro_locked);
    ok = ok && !hakios_disp_vpll_set_hz(&v, 75u);
    ok = ok && hakios_disp_vpll_set_hz(&v, 60u) && v.nom_period_us == 16667u;
    ok = ok && hakios_disp_vpll_set_hz(&v, 90u) && v.nom_period_us == 11111u;
    ok = ok && hakios_disp_vpll_set_hz(&v, 120u) && v.nom_period_us == 8333u;
    ok = ok && hakios_disp_vpll_set_hz(&v, 144u) && v.nom_period_us == 6944u;
    ok = ok && hakios_disp_vpll_feed_catch(&v, 100000u, false);
    ok = ok && !hakios_disp_vpll_feed_catch(&v, 107000u, true);
    ok = ok && !hakios_disp_vpll_feed_catch(&v, 108000u, false);
    ok = ok && hakios_disp_vpll_feed_catch(&v, 106950u, false);
    ok = ok && hakios_disp_vpll_feed_catch(&v, 113895u, false);
    ok = ok && (v.exact_catches == 3u && v.late_catches == 1u && v.jitter_drops == 1u);
    ok = ok && !hakios_disp_vpll_can_show_now(&v, 114000u, 114500u, 115000u, false);
    ok = ok && hakios_disp_vpll_can_show_now(&v, 114000u, 114500u, 117100u, false);
    hakios_disp_vpll_mark_ws_frame(&v, 118000u);
    ok = ok && hakios_disp_vpll_can_show_now(&v, 117900u, 118200u, 118200u, false);
    ok = ok && !hakios_disp_vpll_can_show_now(&v, 117900u, 118200u, 118200u, true);
    ok = ok && hakios_disp_vpll_try_flip(&v, 114000u);
    ok = ok && !hakios_disp_vpll_try_flip(&v, 115000u);
    ok = ok && hakios_disp_vpll_try_flip(&v, 121000u);
    ok = ok && (v.flips_ok == 2u && v.flips_blocked_same_refresh == 1u && v.disp_hz_clamp == 0u);
    ok = ok && (hakios_disp_vpll_format_status(&v, tmp, sizeof(tmp)) > 0);
    return ok;
}

static int
disp_vpll_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    bool model_ok = disp_vpll_model_selftest();
    char live[320];
    if (hakios_disp_vpll_live_status(live, sizeof(live)) < 0) {
        live[0] = '\0';
    }
    char buf[448];
    snprintf(buf, sizeof(buf),
        "disp_vpll: model_ok=%d live(%s) hz_clamp=0 ro=1",
        (int)model_ok, live);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_vpll, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_vpll_sysctl, "A",
    "Wave 59 MT6895 VSync exact-catch PLL + ws_frame handshake + 1-flip-per-refresh gate (RO)");
#endif
