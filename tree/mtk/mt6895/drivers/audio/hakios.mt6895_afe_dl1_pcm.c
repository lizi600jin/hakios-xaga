#include "hakios.mt6895_afe_dl1_pcm.h"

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

bool hakios_afe_dl1_init(hakios_afe_dl1_state_t *st, const hakios_afe_dl1_cfg_t *cfg) {
    if (!st || !cfg) return false;
    if ((cfg->dma_base_paddr & (HAKIOS_AFE_DL1_DMA_ALIGN - 1u)) != 0u) return false;
    if (cfg->ring_bytes < 1024u || (cfg->ring_bytes % HAKIOS_AFE_DL1_DMA_ALIGN) != 0u) return false;
    if (cfg->period_bytes == 0u || (cfg->period_bytes % HAKIOS_AFE_DL1_DMA_ALIGN) != 0u) return false;
    if (cfg->period_bytes >= cfg->ring_bytes) return false;
    st->cfg = *cfg;
    if (st->cfg.gain_q15 > HAKIOS_AFE_DL1_Q15_SAFE_MAX) st->cfg.gain_q15 = HAKIOS_AFE_DL1_Q15_SAFE_MAX;
    if (st->cfg.fade_frames == 0u) st->cfg.fade_frames = HAKIOS_AFE_DL1_FADE_FRAMES;
    st->phase = HAKIOS_DL1_STOPPED;
    st->rd_off = st->wr_off = st->fade_pos = 0u;
    st->frames_pushed = st->frames_consumed = st->underruns = st->clipped_samples = 0u;
    st->hw_commit_blocked_ro = 0u;
    st->amp_pwdn_req = true;
    return true;
}

uint32_t hakios_afe_dl1_used_bytes(const hakios_afe_dl1_state_t *st) {
    if (!st || st->cfg.ring_bytes == 0u) return 0u;
    if (st->wr_off >= st->rd_off) return st->wr_off - st->rd_off;
    return st->cfg.ring_bytes - (st->rd_off - st->wr_off);
}

uint32_t hakios_afe_dl1_free_bytes(const hakios_afe_dl1_state_t *st) {
    if (!st || st->cfg.ring_bytes <= HAKIOS_AFE_DL1_FRAME_BYTES) return 0u;
    uint32_t used = hakios_afe_dl1_used_bytes(st);
    uint32_t cap = st->cfg.ring_bytes - HAKIOS_AFE_DL1_FRAME_BYTES;
    return (used >= cap) ? 0u : (cap - used);
}

bool hakios_afe_dl1_start(hakios_afe_dl1_state_t *st) {
    if (!st) return false;
    if (st->cfg.ro_only) st->hw_commit_blocked_ro++;
    st->phase = HAKIOS_DL1_FADE_IN; st->fade_pos = 0u; st->amp_pwdn_req = false;
    return true;
}

bool hakios_afe_dl1_request_stop(hakios_afe_dl1_state_t *st) {
    if (!st) return false;
    if (st->phase == HAKIOS_DL1_STOPPED) { st->amp_pwdn_req = true; return true; }
    st->phase = HAKIOS_DL1_FADE_OUT; st->fade_pos = 0u;
    return true;
}

uint32_t hakios_afe_dl1_process_s16(hakios_afe_dl1_state_t *st,
                                    const int16_t *in_lr,
                                    int16_t *out_lr,
                                    uint32_t frames) {
    if (!st || !out_lr || frames == 0u) return 0u;
    uint32_t max_f = hakios_afe_dl1_free_bytes(st) / HAKIOS_AFE_DL1_FRAME_BYTES;
    uint32_t n = (frames > max_f) ? max_f : frames;
    for (uint32_t i = 0u; i < n; ++i) {
        uint32_t env = HAKIOS_AFE_DL1_Q15_ONE;
        if (st->phase == HAKIOS_DL1_STOPPED) env = 0u;
        else if (st->phase == HAKIOS_DL1_FADE_IN) {
            env = (st->fade_pos * HAKIOS_AFE_DL1_Q15_ONE) / st->cfg.fade_frames;
            if (++st->fade_pos >= st->cfg.fade_frames) st->phase = HAKIOS_DL1_RUNNING;
        } else if (st->phase == HAKIOS_DL1_FADE_OUT) {
            uint32_t rem = (st->fade_pos < st->cfg.fade_frames) ? (st->cfg.fade_frames - st->fade_pos) : 0u;
            env = (rem * HAKIOS_AFE_DL1_Q15_ONE) / st->cfg.fade_frames;
            if (++st->fade_pos >= st->cfg.fade_frames) { st->phase = HAKIOS_DL1_STOPPED; st->amp_pwdn_req = true; }
        }
        uint32_t eff = ((uint32_t)st->cfg.gain_q15 * env) >> 15;
        for (uint32_t ch = 0u; ch < 2u; ++ch) {
            int32_t s = in_lr ? (int32_t)in_lr[i * 2u + ch] : 0;
            int32_t v = (int32_t)(((int64_t)s * (int64_t)eff) >> 15);
            if (v > 32767) { v = 32767; st->clipped_samples++; }
            else if (v < -32768) { v = -32768; st->clipped_samples++; }
            out_lr[i * 2u + ch] = (int16_t)v;
        }
    }
    st->wr_off = (st->wr_off + n * HAKIOS_AFE_DL1_FRAME_BYTES) % st->cfg.ring_bytes;
    st->frames_pushed += n;
    return n;
}

bool hakios_afe_dl1_advance_dma(hakios_afe_dl1_state_t *st, uint32_t consumed_bytes) {
    if (!st || (consumed_bytes % HAKIOS_AFE_DL1_FRAME_BYTES) != 0u) return false;
    uint32_t used = hakios_afe_dl1_used_bytes(st);
    if (consumed_bytes > used) {
        st->underruns++; st->rd_off = st->wr_off;
        st->frames_consumed += used / HAKIOS_AFE_DL1_FRAME_BYTES;
        return false;
    }
    st->rd_off = (st->rd_off + consumed_bytes) % st->cfg.ring_bytes;
    st->frames_consumed += consumed_bytes / HAKIOS_AFE_DL1_FRAME_BYTES;
    return true;
}

int hakios_afe_dl1_format_status(const hakios_afe_dl1_state_t *st, char *buf, size_t len) {
    if (!st || !buf || len == 0u) return -1;
    size_t p = 0u; buf[0] = '\0';
    p = app_s(buf, len, p, "afe_dl1 ph="); p = app_u(buf, len, p, (uint32_t)st->phase);
    p = app_s(buf, len, p, " gain_q15="); p = app_u(buf, len, p, st->cfg.gain_q15);
    p = app_s(buf, len, p, " used="); p = app_u(buf, len, p, hakios_afe_dl1_used_bytes(st));
    p = app_s(buf, len, p, " ur="); p = app_u(buf, len, p, st->underruns);
    p = app_s(buf, len, p, " pwdn="); p = app_u(buf, len, p, st->amp_pwdn_req ? 1u : 0u);
    p = app_s(buf, len, p, " ro="); p = app_u(buf, len, p, st->cfg.ro_only ? 1u : 0u);
    return (int)p;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

static int
afe_dl1_pcm_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    hakios_afe_dl1_state_t st;
    hakios_afe_dl1_cfg_t bad = { 0x1e102004ull, 32768u, 1024u, 32768u, 480u, true };
    bool ok_bad = !hakios_afe_dl1_init(&st, &bad);

    hakios_afe_dl1_cfg_t cfg = { 0x1e102000ull, 32768u, 1024u, 32768u, 8u, true };
    bool ok_init = hakios_afe_dl1_init(&st, &cfg) &&
                   st.cfg.gain_q15 == HAKIOS_AFE_DL1_Q15_SAFE_MAX &&
                   st.amp_pwdn_req;

    bool ok_start = hakios_afe_dl1_start(&st) &&
                    st.phase == HAKIOS_DL1_FADE_IN &&
                    !st.amp_pwdn_req &&
                    st.hw_commit_blocked_ro == 1u;

    int16_t in[32], out[32];
    for (int i = 0; i < 32; ++i) in[i] = 32767;
    uint32_t pushed = hakios_afe_dl1_process_s16(&st, in, out, 16u);
    bool ok_fade_in = (pushed == 16u) && (out[0] == 0) &&
                      (out[16] <= 8192 && out[16] >= 8188) &&
                      (st.phase == HAKIOS_DL1_RUNNING) &&
                      (hakios_afe_dl1_used_bytes(&st) == 64u);

    bool ok_dma = hakios_afe_dl1_advance_dma(&st, 64u) &&
                  (hakios_afe_dl1_used_bytes(&st) == 0u) &&
                  !hakios_afe_dl1_advance_dma(&st, 16u) &&
                  (st.underruns == 1u);

    bool ok_stop = hakios_afe_dl1_request_stop(&st) &&
                   (hakios_afe_dl1_process_s16(&st, in, out, 8u) == 8u) &&
                   (st.phase == HAKIOS_DL1_STOPPED) &&
                   st.amp_pwdn_req &&
                   (out[14] < out[0]);

    char sub[128];
    int nsub = hakios_afe_dl1_format_status(&st, sub, sizeof(sub));
    bool model_ok = ok_bad && ok_init && ok_start && ok_fade_in && ok_dma && ok_stop && (nsub > 0);

    uint16_t rev_l = 0u, rev_r = 0u;
    int le = hakios_mt6895_i2c6_read16_be(0x34u, 0x03u, &rev_l, NULL);
    int re = hakios_mt6895_i2c6_read16_be(0x35u, 0x03u, &rev_r, NULL);

    char buf[320];
    snprintf(buf, sizeof(buf),
        "afe_dl1_pcm: model_ok=%d (%s) dry_run(align=%d cap12db=%d fade=%d ur=%d pwdn=%d blk_ro=%u) "
        "sram=0x1e102000/32K live_tfa(L=0x%04x[e=%d] R=0x%04x[e=%d]) ro=1",
        (int)model_ok, (nsub > 0) ? sub : "err",
        (int)ok_bad, (int)(st.cfg.gain_q15 == HAKIOS_AFE_DL1_Q15_SAFE_MAX),
        (int)(ok_fade_in && ok_stop), (int)ok_dma, (int)st.amp_pwdn_req,
        st.hw_commit_blocked_ro, (unsigned)rev_l, le, (unsigned)rev_r, re);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, afe_dl1_pcm, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, afe_dl1_pcm_sysctl, "A",
    "Wave 50 MT6895 AFE DL1 48kHz stereo PCM DMA ring & -12dB zero-pop envelope model (RO dry-run)");
#endif
