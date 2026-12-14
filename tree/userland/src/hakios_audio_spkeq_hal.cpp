#include "hakios_audio_spkeq_hal.h"
#include "spkeq_v254/spkeq_dsp.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

struct hakios_spkeq_hal {
    spkeq::SpkEqEngine engine;
    double fs = 48000.0;
    std::vector<float> tmp_in, tmp_out;
};

static uint32_t fill_xaga_peq(spkeq::SpkEqBiquadSpec *d, int m, bool land) {
    uint32_t n = 0;
    auto add = [&](float f, float g, float q) {
        if (n < spkeq::SPKEQ_MAX_BIQUADS) d[n++] = {f, g, q, spkeq::SPKEQ_FILT_PK};
    };
    if (m == 1) {
        add(600.f, 2.8f, 1.05f); add(1120.f, 4.2f, 1.15f); add(2550.f, 1.5f, 1.80f);
        add(3180.f, -5.2f, 2.60f); add(5200.f, 3.2f, 1.35f); add(9200.f, 4.4f, 1.25f);
        add(15200.f, -3.4f, 2.00f);
        if (!land) { add(650.f, -2.5f, 1.10f); add(2000.f, -1.5f, 1.60f); add(4100.f, -2.2f, 1.15f); }
    } else if (m == 2) {
        add(580.f, 2.4f, 1.10f); add(1150.f, -1.8f, 1.20f); add(2950.f, 2.0f, 1.60f);
        add(6300.f, -1.8f, 1.80f); add(9800.f, -2.0f, 1.50f);
        if (!land) { add(680.f, -1.8f, 1.15f); add(3800.f, -3.0f, 1.05f); }
    }
    return n;
}

static spkeq::SpkEqParamBlock build_preset(hakios_audio_route_t route, float vol) {
    spkeq::SpkEqParamBlock p{};
    p.magic = spkeq::SPKEQ_PARAM_MAGIC; p.version = spkeq::SPKEQ_PARAM_VERSION; p.seq = 1u;
    vol = std::max(0.0f, std::min(1.0f, vol));
    if (route == HAKIOS_AUDIO_ROUTE_HEADSET) {
        p.flags = spkeq::SPKEQ_FLAG_ENABLED; p.reserved = 2u;
        p.checksum = spkeq::spkeq_fnv1a32(&p, sizeof(p) - 4u); return p;
    }
    bool land = (route == HAKIOS_AUDIO_ROUTE_SPEAKER_LANDSCAPE || route == HAKIOS_AUDIO_ROUTE_SPEAKER_LAND_SWAP);
    bool swap = (route == HAKIOS_AUDIO_ROUTE_SPEAKER_LAND_SWAP);
    int mL = swap ? 2 : 1, mR = swap ? 1 : 2;
    float hi = (vol > 0.65f) ? ((vol - 0.65f) / 0.35f) : 0.0f;
    p.flags = spkeq::SPKEQ_FLAG_ENABLED | spkeq::SPKEQ_FLAG_MBC | spkeq::SPKEQ_FLAG_LIMITER |
              spkeq::SPKEQ_FLAG_SPEAKER | (land ? spkeq::SPKEQ_FLAG_LANDSCAPE : 0u);
    float tT = land ? 1.8f : 1.1f, bT = land ? -1.6f : -1.3f;
    p.inputGainDbL = (mL == 1) ? tT : bT; p.inputGainDbR = (mR == 1) ? tT : bT;
    p.hpfHzL = (mL == 1) ? 230.f : 110.f; p.hpfHzR = (mR == 1) ? 230.f : 110.f;
    p.vbassAmount = 0.15f; p.vbassWeightL = (mL == 1) ? 0.25f : 1.0f; p.vbassWeightR = (mR == 1) ? 0.25f : 1.0f;
    p.widthAmount = land ? 0.30f : 0.0f;
    p.limThresholdDb = -1.2f; p.limAttackMs = 1.5f; p.limReleaseMs = 55.f; p.limRatio = 10.f;
    p.limCeilDbL = (mL == 1) ? (-1.5f - 1.5f * hi) : (-0.4f - 0.8f * hi);
    p.limCeilDbR = (mR == 1) ? (-1.5f - 1.5f * hi) : (-0.4f - 0.8f * hi);
    p.eqCountL = fill_xaga_peq(p.eqL, mL, land); p.eqCountR = fill_xaga_peq(p.eqR, mR, land);
    p.mbcCount = 5u;
    p.mbc[0] = {260.f, -17.f, 2.2f, 6.f, 65.f, 8.f, 0.f, 1.8f};
    p.mbc[1] = {880.f, -22.f, 2.5f, 8.f, 80.f, 8.f, 0.f, 0.0f};
    p.mbc[2] = {2950.f, -16.5f, 2.f, 6.f, 75.f, 10.f, 0.f, 2.2f};
    p.mbc[3] = {6400.f, -19.f, 3.f, 2.2f, 45.f, 6.f, 0.f, 1.0f};
    p.mbc[4] = {24000.f, -21.f, 2.f, 4.f, 60.f, 8.f, 0.f, 1.5f};
    p.checksum = spkeq::spkeq_fnv1a32(&p, sizeof(p) - 4u);
    return p;
}

extern "C" {
hakios_spkeq_hal_t *hakios_spkeq_create(double sr) {
    auto *h = new hakios_spkeq_hal();
    h->fs = (sr >= 8000.0 && sr <= 192000.0) ? sr : 48000.0;
    h->engine.prepare(h->fs);
    auto p = build_preset(HAKIOS_AUDIO_ROUTE_SPEAKER_PORTRAIT, 0.7f);
    h->engine.applyParams(p, true);
    return h;
}
void hakios_spkeq_destroy(hakios_spkeq_hal_t *h) { delete h; }
int hakios_spkeq_set_route(hakios_spkeq_hal_t *h, hakios_audio_route_t r, float v) {
    if (!h) return -1;
    auto p = build_preset(r, v);
    if (!spkeq::spkeq_validate_params(&p)) return -2;
    h->engine.applyParams(p, false);
    return 0;
}
void hakios_spkeq_process_f32(hakios_spkeq_hal_t *h, const float *i, float *o, size_t n) {
    if (h && i && o && n) h->engine.processStereo(i, o, n);
}
void hakios_spkeq_process_s16(hakios_spkeq_hal_t *h, const int16_t *in_lr, int16_t *out_lr, size_t n) {
    if (!h || !in_lr || !out_lr || !n) return;
    h->tmp_in.resize(n * 2); h->tmp_out.resize(n * 2);
    for (size_t i = 0; i < n * 2; ++i) h->tmp_in[i] = (float)in_lr[i] / 32768.0f;
    h->engine.processStereo(h->tmp_in.data(), h->tmp_out.data(), n);
    for (size_t i = 0; i < n * 2; ++i) {
        long s = std::lround(std::max(-1.0f, std::min(1.0f, h->tmp_out[i])) * 32767.0f);
        out_lr[i] = (int16_t)std::max(-32768L, std::min(32767L, s));
    }
}
}
