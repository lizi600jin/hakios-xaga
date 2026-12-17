#include "hakios.mt6895_audio_pace.h"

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

void hakios_audio_pace_init(hakios_audio_pace_state_t *st, const hakios_audio_pace_cfg_t *cfg) {
    if (!st) return;
    st->cfg.prefill_frames = HAKIOS_PACE_PREFILL_FRAMES;
    st->cfg.low_water_frames = HAKIOS_PACE_LOW_WATER_FRAMES;
    st->cfg.cap_frames = HAKIOS_PACE_CAP_FRAMES;
    st->cfg.ro_only = true;
    if (cfg) {
        if (cfg->prefill_frames >= 480u && cfg->prefill_frames < HAKIOS_PACE_CAP_FRAMES) st->cfg.prefill_frames = cfg->prefill_frames;
        if (cfg->low_water_frames >= 240u && cfg->low_water_frames < st->cfg.prefill_frames) st->cfg.low_water_frames = cfg->low_water_frames;
        if (cfg->cap_frames > st->cfg.prefill_frames) st->cfg.cap_frames = cfg->cap_frames;
        st->cfg.ro_only = cfg->ro_only;
    }
    st->phase = HAKIOS_PACE_IDLE; st->buffered_frames = 0u;
    st->prod_rate_hz = HAKIOS_PACE_OUT_RATE_HZ; st->ratio_q16 = 65536u; st->frac_q16 = 0u;
    st->last_l = st->last_r = 0;
    st->start_count = st->conceal_frames = st->backpressure_waits = 0u;
    st->hw_dl1_ready = false; st->pwdn_req = true;
}

bool hakios_audio_pace_set_prod_rate(hakios_audio_pace_state_t *st, uint32_t prod_fps) {
    if (!st || prod_fps < 8000u || prod_fps > 96000u) return false;
    st->prod_rate_hz = prod_fps;
    uint64_t r = ((uint64_t)prod_fps << 16) / HAKIOS_PACE_OUT_RATE_HZ;
    if (r < 1024u) r = 1024u;
    if (r > (4u << 16)) r = (4u << 16);
    st->ratio_q16 = (uint32_t)r;
    return true;
}

uint32_t hakios_audio_pace_enqueue(hakios_audio_pace_state_t *st, const int16_t *in_lr,
                                   uint32_t in_frames, int16_t *out_lr, uint32_t out_cap_frames) {
    if (!st || !in_lr || !out_lr || in_frames == 0u || out_cap_frames == 0u) return 0u;
    if (st->buffered_frames >= st->cfg.cap_frames) { st->backpressure_waits++; return 0u; }
    if (st->phase == HAKIOS_PACE_IDLE || st->phase == HAKIOS_PACE_DRAINING) {
        st->phase = HAKIOS_PACE_PREFILLING; st->pwdn_req = false;
    }
    uint32_t room = st->cfg.cap_frames - st->buffered_frames;
    uint32_t lim = (room < out_cap_frames) ? room : out_cap_frames;
    uint32_t prod = 0u;
    while (prod < lim) {
        uint32_t idx = st->frac_q16 >> 16;
        if (idx >= in_frames) break;
        uint32_t f = st->frac_q16 & 0xffffu;
        int32_t l0 = (idx == 0u) ? st->last_l : in_lr[(idx - 1u) * 2u];
        int32_t r0 = (idx == 0u) ? st->last_r : in_lr[(idx - 1u) * 2u + 1u];
        int32_t l1 = in_lr[idx * 2u], r1 = in_lr[idx * 2u + 1u];
        out_lr[prod * 2u] = (int16_t)(l0 + (((l1 - l0) * (int32_t)f) >> 16));
        out_lr[prod * 2u + 1u] = (int16_t)(r0 + (((r1 - r0) * (int32_t)f) >> 16));
        prod++; st->frac_q16 += st->ratio_q16;
    }
    st->frac_q16 -= (in_frames << 16);
    st->last_l = in_lr[(in_frames - 1u) * 2u]; st->last_r = in_lr[(in_frames - 1u) * 2u + 1u];
    st->buffered_frames += prod;
    if (st->phase == HAKIOS_PACE_PREFILLING && st->buffered_frames >= st->cfg.prefill_frames) {
        st->phase = HAKIOS_PACE_STREAMING; st->hw_dl1_ready = true; st->start_count++;
    }
    return prod;
}

uint32_t hakios_audio_pace_consume_dma(hakios_audio_pace_state_t *st, uint32_t dma_frames) {
    if (!st || dma_frames == 0u || !st->hw_dl1_ready) return 0u;
    if (st->buffered_frames >= dma_frames) { st->buffered_frames -= dma_frames; return dma_frames; }
    uint32_t avail = st->buffered_frames;
    st->buffered_frames = 0u; st->conceal_frames += (dma_frames - avail);
    if (st->phase == HAKIOS_PACE_DRAINING) { st->phase = HAKIOS_PACE_IDLE; st->hw_dl1_ready = false; st->pwdn_req = true; }
    return avail;
}

void hakios_audio_pace_finish(hakios_audio_pace_state_t *st) {
    if (!st) return;
    if (st->buffered_frames == 0u) { st->phase = HAKIOS_PACE_IDLE; st->hw_dl1_ready = false; st->pwdn_req = true; }
    else st->phase = HAKIOS_PACE_DRAINING;
}

int hakios_audio_pace_format_status(const hakios_audio_pace_state_t *st, char *buf, size_t len) {
    if (!st || !buf || len == 0u) return -1;
    size_t p = 0u; buf[0] = '\0';
    p = app_s(buf, len, p, "audio_pace ph="); p = app_u(buf, len, p, (uint32_t)st->phase);
    p = app_s(buf, len, p, " buf="); p = app_u(buf, len, p, st->buffered_frames);
    p = app_s(buf, len, p, " ready="); p = app_u(buf, len, p, st->hw_dl1_ready ? 1u : 0u);
    p = app_s(buf, len, p, " st="); p = app_u(buf, len, p, st->start_count);
    p = app_s(buf, len, p, " cnc="); p = app_u(buf, len, p, st->conceal_frames);
    p = app_s(buf, len, p, " pwdn="); p = app_u(buf, len, p, st->pwdn_req ? 1u : 0u);
    return (int)p;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/sysctl.h>

extern void hakios_mt6895_ca_sink_live_stats(uint32_t *running, uint32_t *starts, uint32_t *stops,
    uint32_t *prefill_ready, uint32_t *prefill_waits, uint32_t *ratio_q16,
    uint32_t *do_edges, uint64_t *frames_out, uint64_t *conceal_frames,
    uint32_t *q15_out, uint32_t *peak_out);

static bool
audio_pace_model_selftest(char *fmt_out, size_t fmt_sz)
{
    hakios_audio_pace_state_t st;
    static int16_t in_pcm[512 * 2];
    static int16_t out_pcm[600 * 2];
    for (uint32_t i = 0u; i < 512u; i++) {
        in_pcm[i * 2u] = (int16_t)(i * 16u);
        in_pcm[i * 2u + 1u] = (int16_t)(-(int32_t)(i * 16u));
    }
    hakios_audio_pace_init(&st, NULL);
    if (hakios_audio_pace_set_prod_rate(&st, 4000u)) return false;
    if (!hakios_audio_pace_set_prod_rate(&st, 47005u)) return false;
    /* Must NOT assert hw_dl1_ready until >= 2880 frames (60 ms) buffered */
    uint32_t p1 = hakios_audio_pace_enqueue(&st, in_pcm, 512u, out_pcm, 600u);
    if (p1 <= 512u || st.hw_dl1_ready || st.phase != HAKIOS_PACE_PREFILLING) return false;
    for (uint32_t k = 0u; k < 5u; k++) {
        (void)hakios_audio_pace_enqueue(&st, in_pcm, 512u, out_pcm, 600u);
    }
    if (!st.hw_dl1_ready || st.phase != HAKIOS_PACE_STREAMING || st.start_count != 1u) return false;
    if (hakios_audio_pace_consume_dma(&st, 960u) != 960u) return false;
    hakios_audio_pace_finish(&st);
    if (st.phase != HAKIOS_PACE_DRAINING) return false;
    (void)hakios_audio_pace_consume_dma(&st, 4096u);
    if (st.phase != HAKIOS_PACE_IDLE || st.hw_dl1_ready || !st.pwdn_req) return false;
    return hakios_audio_pace_format_status(&st, fmt_out, fmt_sz) > 0;
}

static int
audio_pace_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char mfmt[128] = {0};
    bool model_ok = audio_pace_model_selftest(mfmt, sizeof(mfmt));
    uint32_t run = 0u, starts = 0u, stops = 0u, pfr = 0u, pfw = 0u, rq = 0u, doe = 0u, q15 = 0u, pk = 0u;
    uint64_t fout = 0ull, cnc = 0ull;
    hakios_mt6895_ca_sink_live_stats(&run, &starts, &stops, &pfr, &pfw, &rq, &doe, &fout, &cnc, &q15, &pk);

    char buf[416];
    snprintf(buf, sizeof(buf),
        "audio_pace: model_ok=%d (%s) live(prefill=%u/%u thr=%u ratio_q16=%u cnc=%llu out=%llu do=%u run=%u) hz_clamp=0 ro=1",
        (int)model_ok, mfmt, pfr, pfw, HAKIOS_PACE_PREFILL_FRAMES, rq,
        (unsigned long long)cnc, (unsigned long long)fout, doe, run);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, audio_pace, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, audio_pace_sysctl, "A",
    "Wave 53 MT6895 CoreAudio 60ms/2880-frame prefill & Q16 drift pacing telemetry (RO)");
#endif
