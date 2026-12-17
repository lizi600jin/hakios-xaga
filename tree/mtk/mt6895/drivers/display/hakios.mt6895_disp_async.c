#include "hakios.mt6895_disp_async.h"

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

void hakios_disp_async_init(hakios_disp_async_state_t *st, const hakios_disp_async_cfg_t *cfg) {
    if (!st) return;
    st->cfg.refresh_hz = 144u;
    st->cfg.rdma_fifo_min = HAKIOS_ASYNC_RDMA_FIFO_LOW;
    st->cfg.use_gce_eof = true;
    st->cfg.ro_only = true;
    if (cfg) {
        hakios_disp_async_set_hz(st, cfg->refresh_hz);
        if (cfg->rdma_fifo_min > 0u) st->cfg.rdma_fifo_min = cfg->rdma_fifo_min;
        st->cfg.use_gce_eof = cfg->use_gce_eof;
        st->cfg.ro_only = cfg->ro_only;
    }
    st->front_idx = 0u; st->pending_idx = 0u; st->pending_valid = false;
    st->submitted = st->coalesced = st->committed_in_win = 0u;
    st->left_fifo_alerts = st->ovl4_irq_anomalies = 0u;
    st->disp_hz_clamp = 0u;
    st->last_rdma0_ff = 0x3fffu; st->last_rdma2_ff = 0x3fffu;
    st->last_ovl4_int = 0u; st->last_ovl6_int = 0u;
}

bool hakios_disp_async_set_hz(hakios_disp_async_state_t *st, uint16_t hz) {
    if (!st) return false;
    if (hz != 60u && hz != 90u && hz != 120u && hz != 144u) return false;
    st->cfg.refresh_hz = hz; st->disp_hz_clamp = 0u;
    return true;
}

bool hakios_disp_async_submit(hakios_disp_async_state_t *st, uint8_t target_idx) {
    if (!st || target_idx > 1u) return false;
    if (st->pending_valid) st->coalesced++;
    st->pending_idx = target_idx; st->pending_valid = true; st->submitted++;
    return true;
}

bool hakios_disp_async_on_vfp_eof(hakios_disp_async_state_t *st, bool in_vfp_wait_sof, hakios_disp_async_commit_t *out) {
    if (!st) return false;
    if (out) {
        out->ovl4_pa = (st->front_idx == 0u) ? HAKIOS_ASYNC_FLIP_BUF_A_PA : HAKIOS_ASYNC_FLIP_BUF_B_PA;
        out->ovl6_pa = out->ovl4_pa + HAKIOS_ASYNC_FLIP_RIGHT_OFF;
        out->gce_event = st->cfg.use_gce_eof ? HAKIOS_ASYNC_FLIP_GCE_EOF_EVT : 0u;
        out->committed = false; out->dry_run = st->cfg.ro_only;
    }
    if (!st->pending_valid || !in_vfp_wait_sof) return false;
    st->front_idx = st->pending_idx; st->pending_valid = false;
    st->committed_in_win++; st->disp_hz_clamp = 0u;
    if (out) {
        out->ovl4_pa = (st->front_idx == 0u) ? HAKIOS_ASYNC_FLIP_BUF_A_PA : HAKIOS_ASYNC_FLIP_BUF_B_PA;
        out->ovl6_pa = out->ovl4_pa + HAKIOS_ASYNC_FLIP_RIGHT_OFF;
        out->committed = true;
    }
    return true;
}

bool hakios_disp_async_sample_pipes(hakios_disp_async_state_t *st,
                                    uint16_t rdma0_ff, uint16_t rdma2_ff,
                                    uint32_t ovl4_int, uint32_t ovl6_int) {
    if (!st) return false;
    st->last_rdma0_ff = rdma0_ff; st->last_rdma2_ff = rdma2_ff;
    st->last_ovl4_int = ovl4_int; st->last_ovl6_int = ovl6_int;
    bool healthy = true;
    if (rdma0_ff < st->cfg.rdma_fifo_min && rdma2_ff >= st->cfg.rdma_fifo_min) {
        st->left_fifo_alerts++; healthy = false;
    }
    if (((ovl4_int ^ ovl6_int) & 0x3cu) != 0u) {
        st->ovl4_irq_anomalies++; healthy = false;
    }
    st->disp_hz_clamp = 0u;
    return healthy;
}

int hakios_disp_async_format_status(const hakios_disp_async_state_t *st, char *buf, size_t len) {
    if (!st || !buf || len == 0u) return -1;
    size_t p = 0u; buf[0] = '\0';
    p = app_s(buf, len, p, "disp_async hz="); p = app_u(buf, len, p, st->cfg.refresh_hz);
    p = app_s(buf, len, p, " sub="); p = app_u(buf, len, p, st->submitted);
    p = app_s(buf, len, p, " coal="); p = app_u(buf, len, p, st->coalesced);
    p = app_s(buf, len, p, " com="); p = app_u(buf, len, p, st->committed_in_win);
    p = app_s(buf, len, p, " lff_alrt="); p = app_u(buf, len, p, st->left_fifo_alerts);
    p = app_s(buf, len, p, " o4_anom="); p = app_u(buf, len, p, st->ovl4_irq_anomalies);
    p = app_s(buf, len, p, " hz_clamp="); p = app_u(buf, len, p, st->disp_hz_clamp);
    return (int)p;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/sysctl.h>
#include "hakios.mt6895_disp_tearguard.h"

extern uint32_t hakios_fb_get_refresh_hz(void);
extern void hakios_fb_async_stats(uint32_t *enabled, uint32_t *submitted,
                                  uint32_t *coalesced, uint32_t *done,
                                  uint32_t *idle_syncs, uint32_t *copy_avg_us,
                                  uint32_t *copy_max_us);

static bool
disp_async_model_selftest(void)
{
    hakios_disp_async_state_t st;
    hakios_disp_async_commit_t c;
    hakios_disp_async_init(&st, NULL);
    if (!hakios_disp_async_set_hz(&st, 90u) || !hakios_disp_async_set_hz(&st, 120u) ||
        !hakios_disp_async_set_hz(&st, 144u) || hakios_disp_async_set_hz(&st, 75u)) {
        return false;
    }
    if (!hakios_disp_async_submit(&st, 1u) || !hakios_disp_async_submit(&st, 0u) ||
        st.coalesced != 1u || st.submitted != 2u) {
        return false;
    }
    if (hakios_disp_async_on_vfp_eof(&st, false, &c) || c.committed) return false;
    if (!hakios_disp_async_on_vfp_eof(&st, true, &c) || !c.committed ||
        c.gce_event != HAKIOS_ASYNC_FLIP_GCE_EOF_EVT || !c.dry_run) {
        return false;
    }
    if (!hakios_disp_async_sample_pipes(&st, 0x3fffu, 0x3fffu, 0x7fc003u, 0x7fc003u)) return false;
    if (hakios_disp_async_sample_pipes(&st, 0x0482u, 0x3fffu, 0x7fc037u, 0x7fc003u)) return false;
    char tmp[160];
    if (hakios_disp_async_format_status(&st, tmp, sizeof(tmp)) <= 0) return false;
    return st.left_fifo_alerts == 1u && st.ovl4_irq_anomalies == 1u && st.disp_hz_clamp == 0u;
}

static int
disp_async_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    bool model_ok = disp_async_model_selftest();
    uint32_t hz = hakios_fb_get_refresh_hz();
    uint32_t a_en = 0u, a_sub = 0u, a_coal = 0u, a_done = 0u, a_idle = 0u, a_cavg = 0u, a_cmax = 0u;
    hakios_fb_async_stats(&a_en, &a_sub, &a_coal, &a_done, &a_idle, &a_cavg, &a_cmax);

    uint32_t o4_ista = 0u, o6_ista = 0u, r0_ff = 0u, r2_ff = 0u;
    uint32_t o4_min = 0u, o6_min = 0u, o4_urg = 0u, o6_urg = 0u;
    hakios_tearguard_p3_pipe_stats(&o4_ista, &o6_ista, &r0_ff, &r2_ff,
                                   &o4_min, &o6_min, &o4_urg, &o6_urg);

    hakios_disp_async_state_t live;
    hakios_disp_async_init(&live, NULL);
    (void)hakios_disp_async_set_hz(&live, (uint16_t)hz);
    bool pipes_ok = hakios_disp_async_sample_pipes(&live, (uint16_t)r0_ff, (uint16_t)r2_ff, o4_ista, o6_ista);

    char buf[448];
    snprintf(buf, sizeof(buf),
        "disp_async: model_ok=%d hz=%u async(en=%u sub=%u coal=%u done=%u idle=%u copy=%u/%uus) "
        "pipes(ok=%d o4=0x%x o6=0x%x r0_ff=0x%x r2_ff=0x%x o4_min=0x%x o6_min=0x%x urg=%u/%u "
        "lff_alrt=%u o4_anom=%u) hz_clamp=%u ro=1",
        (int)model_ok, hz, a_en, a_sub, a_coal, a_done, a_idle, a_cavg, a_cmax,
        (int)pipes_ok, o4_ista, o6_ista, r0_ff, r2_ff, o4_min, o6_min, o4_urg, o6_urg,
        live.left_fifo_alerts, live.ovl4_irq_anomalies, live.disp_hz_clamp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_async, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_async_sysctl, "A",
    "Wave 51 MT6895 non-blocking async TearGuard flip & dual-pipe symmetry telemetry (RO)");
#endif
