#include "hakios_atmos_spatial.h"
#include <math.h>
#include <string.h>

namespace hakios {
namespace audio {
namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kLimiterCeiling = 0.89125094f;
inline float clampf(float v, float lo, float hi) { return (v < lo) ? lo : ((v > hi) ? hi : v); }
inline float wrap_deg(float d) { while (d > 180.0f) d -= 360.0f; while (d < -180.0f) d += 360.0f; return d; }
constexpr float kBedAz[12] = {-30, 30, 0, 0, -110, 110, -145, 145, -45, 45, -135, 135};
constexpr float kBedEl[12] = {0, 0, 0, 0, 0, 0, 0, 0, 45, 45, 45, 45};
} // namespace

AtmosSpatialEngine::AtmosSpatialEngine()
    : sample_rate_hz_(48000), route_(AtmosOutputRoute::SpeakerStereo),
      layout_(AtmosLayout::Atmos_7_1_4), profile_(AtmosProfile::Movie),
      head_yaw_deg_(0.0f), head_pitch_deg_(0.0f), dialogue_amount_(0.35f),
      virtualizer_strength_(0.65f), volume_leveler_(true), configured_(false),
      delay_wpos_(0), lim_gain_(1.0f) {
    memset(delay_l_, 0, sizeof(delay_l_));
    memset(delay_r_, 0, sizeof(delay_r_));
    memset(&stats_, 0, sizeof(stats_));
}

AtmosCapabilities AtmosSpatialEngine::query_capabilities(AtmosOutputRoute route) {
    AtmosCapabilities c{};
    c.max_bed_channels = 12; c.max_objects = 8; c.supports_dolby_atmos = true;
    if (route == AtmosOutputRoute::Headphone35mm) {
        c.max_sample_rate_hz = 192000; c.supports_head_tracking = false; c.supports_24bit_hires = true;
    } else if (route == AtmosOutputRoute::BluetoothA2DP) {
        c.max_sample_rate_hz = 48000; c.supports_head_tracking = true; c.supports_24bit_hires = false;
    } else {
        c.max_sample_rate_hz = 48000; c.supports_head_tracking = false; c.supports_24bit_hires = false;
    }
    return c;
}

bool AtmosSpatialEngine::configure(uint32_t sr, AtmosOutputRoute route,
                                   AtmosLayout layout, AtmosProfile profile) {
    AtmosCapabilities cap = query_capabilities(route);
    if (sr < 44100 || sr > cap.max_sample_rate_hz) return false;
    uint8_t ch = static_cast<uint8_t>(layout);
    if (ch != 2 && ch != 6 && ch != 8 && ch != 12) return false;
    sample_rate_hz_ = sr; route_ = route; layout_ = layout; profile_ = profile;
    if (profile == AtmosProfile::Movie)      { dialogue_amount_ = 0.45f; virtualizer_strength_ = 0.75f; }
    else if (profile == AtmosProfile::Voice) { dialogue_amount_ = 0.80f; virtualizer_strength_ = 0.25f; }
    else if (profile == AtmosProfile::Music) { dialogue_amount_ = 0.15f; virtualizer_strength_ = 0.45f; }
    else                                     { dialogue_amount_ = 0.35f; virtualizer_strength_ = 0.65f; }
    configured_ = true;
    reset();
    stats_.active_channels = ch;
    return true;
}

void AtmosSpatialEngine::set_head_pose(float yaw, float pitch) {
    head_yaw_deg_ = wrap_deg(yaw);
    head_pitch_deg_ = clampf(pitch, -60.0f, 60.0f);
}
void AtmosSpatialEngine::set_dialogue_enhancer(float a) { dialogue_amount_ = clampf(a, 0.0f, 1.0f); }
void AtmosSpatialEngine::set_virtualizer_strength(float s) { virtualizer_strength_ = clampf(s, 0.0f, 1.0f); }
void AtmosSpatialEngine::set_volume_leveler(bool e) { volume_leveler_ = e; }

void AtmosSpatialEngine::reset() {
    memset(delay_l_, 0, sizeof(delay_l_));
    memset(delay_r_, 0, sizeof(delay_r_));
    delay_wpos_ = 0;
    shadow_l_.reset(); shadow_r_.reset(); lfe_lp_.reset(); dlg_hp_.reset();
    lim_gain_ = 1.0f;
    memset(&stats_, 0, sizeof(stats_));
    stats_.active_channels = static_cast<uint8_t>(layout_);
}

float AtmosSpatialEngine::read_delay(const float* ring, size_t wpos, float d) const {
    float cd = clampf(d, 0.0f, static_cast<float>(kMaxDelaySamples - 2));
    size_t i0 = static_cast<size_t>(cd);
    float frac = cd - static_cast<float>(i0);
    size_t idx0 = (wpos + kMaxDelaySamples - i0) & (kMaxDelaySamples - 1);
    size_t idx1 = (idx0 + kMaxDelaySamples - 1) & (kMaxDelaySamples - 1);
    return ring[idx0] * (1.0f - frac) + ring[idx1] * frac;
}

void AtmosSpatialEngine::apply_speaker_xtc(float in_l, float in_r, float& out_l, float& out_r) {
    delay_l_[delay_wpos_] = in_l;
    delay_r_[delay_wpos_] = in_r;
    float d_samp = 0.00025f * static_cast<float>(sample_rate_hz_); // 0.25 ms near-field XTC
    float dl = read_delay(delay_l_, delay_wpos_, d_samp);
    float dr = read_delay(delay_r_, delay_wpos_, d_samp);
    float k = 0.28f * virtualizer_strength_;
    out_l = in_l - k * dr;
    out_r = in_r - k * dl;
    delay_wpos_ = (delay_wpos_ + 1) & (kMaxDelaySamples - 1);
}

void AtmosSpatialEngine::apply_limiter(float& l, float& r) {
    float peak = fmaxf(fabsf(l), fabsf(r));
    if (peak > kLimiterCeiling) {
        float target = kLimiterCeiling / peak;
        if (target < lim_gain_) lim_gain_ = target;
        stats_.limiter_activations++;
    } else {
        lim_gain_ += 0.002f * (1.0f - lim_gain_);
    }
    l *= lim_gain_; r *= lim_gain_;
    float out_peak = fmaxf(fabsf(l), fabsf(r));
    if (out_peak > stats_.peak_out_linear) stats_.peak_out_linear = out_peak;
}

size_t AtmosSpatialEngine::process_bed(const float* in, size_t nframes, float* out) {
    if (!configured_ || !in || !out || nframes == 0) return 0;
    const uint8_t ch = static_cast<uint8_t>(layout_);
    const float sr = static_cast<float>(sample_rate_hz_);
    const float lfe_a = clampf(2.0f * kPi * 120.0f / sr, 0.001f, 0.5f);
    const float dlg_a = clampf(2.0f * kPi * 300.0f / sr, 0.001f, 0.5f);
    const float shd_a = clampf(2.0f * kPi * 3200.0f / sr, 0.05f, 0.9f);
    double lfe_sq = 0.0;

    for (size_t f = 0; f < nframes; ++f) {
        const float* s = in + f * ch;
        float acc_l = 0.0f, acc_r = 0.0f;
        if (ch == 2) {
            acc_l = s[0]; acc_r = s[1];
        } else {
            float c = s[2];
            float dlg_hp = c - dlg_hp_.process(c, dlg_a);
            float c_enh = c + (0.45f * dialogue_amount_) * dlg_hp;
            float lfe = lfe_lp_.process(s[3], lfe_a);
            lfe_sq += static_cast<double>(lfe) * static_cast<double>(lfe);
            float lfe_g = (route_ == AtmosOutputRoute::SpeakerStereo) ? 0.35f : 0.7071f;
            acc_l = s[0] + 0.7071f * c_enh + lfe_g * lfe;
            acc_r = s[1] + 0.7071f * c_enh + lfe_g * lfe;
            for (uint8_t i = 4; i < ch; ++i) {
                float az = wrap_deg(kBedAz[i] - head_yaw_deg_);
                float el = clampf(kBedEl[i] - head_pitch_deg_, -45.0f, 90.0f);
                float pan = sinf(az * kDegToRad);
                float esc = 0.72f + 0.18f * cosf(el * kDegToRad);
                acc_l += s[i] * (0.5f * (1.0f - pan) * esc);
                acc_r += s[i] * (0.5f * (1.0f + pan) * esc);
            }
        }
        if (route_ == AtmosOutputRoute::SpeakerStereo) {
            float xl = acc_l, xr = acc_r;
            apply_speaker_xtc(acc_l, acc_r, xl, xr);
            acc_l = xl; acc_r = xr;
        } else {
            float sl = shadow_l_.process(acc_l, shd_a);
            float sr_f = shadow_r_.process(acc_r, shd_a);
            float cf = 0.14f * virtualizer_strength_;
            acc_l += cf * sr_f; acc_r += cf * sl;
        }
        if (volume_leveler_) apply_limiter(acc_l, acc_r);
        out[2 * f] = acc_l; out[2 * f + 1] = acc_r;
    }
    stats_.frames_processed += nframes;
    if (ch >= 6) stats_.lfe_rms_linear = sqrtf(static_cast<float>(lfe_sq / static_cast<double>(nframes)));
    return nframes;
}

bool AtmosSpatialEngine::mix_object(const float* mono_in, size_t nframes,
                                    const AtmosObjectMeta& meta, float* stereo_out) {
    if (!configured_ || !mono_in || !stereo_out || nframes == 0) return false;
    float az = wrap_deg(meta.azimuth_deg - head_yaw_deg_);
    float el = clampf(meta.elevation_deg - head_pitch_deg_, -45.0f, 90.0f);
    float dist = clampf(meta.distance, 0.25f, 4.0f);
    float gain = clampf(meta.gain, 0.0f, 2.0f) / dist;
    float pan01 = clampf(0.5f * (1.0f + sinf(az * kDegToRad) * cosf(el * kDegToRad)), 0.0f, 1.0f);
    float gl = cosf(pan01 * 0.5f * kPi) * gain;
    float gr = sinf(pan01 * 0.5f * kPi) * gain;
    for (size_t f = 0; f < nframes; ++f) {
        float l = stereo_out[2 * f]     + mono_in[f] * gl;
        float r = stereo_out[2 * f + 1] + mono_in[f] * gr;
        if (volume_leveler_) apply_limiter(l, r);
        stereo_out[2 * f] = l; stereo_out[2 * f + 1] = r;
    }
    return true;
}

} // namespace audio
} // namespace hakios
