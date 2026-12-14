#ifndef HAKIOS_ATMOS_SPATIAL_H
#define HAKIOS_ATMOS_SPATIAL_H

#include <stddef.h>
#include <stdint.h>

namespace hakios {
namespace audio {

enum class AtmosOutputRoute : uint8_t {
    SpeakerStereo = 0,     // xaga dual speakers (48 kHz + XTC + v2.5.4 SpkEq)
    Headphone35mm = 1,     // xaga 3.5 mm jack (up to 192 kHz, binaural HRTF)
    BluetoothA2DP = 2      // BT spatial binaural (48 kHz)
};

enum class AtmosLayout : uint8_t {
    Stereo_2_0   = 2,
    Surround_5_1 = 6,
    Surround_7_1 = 8,
    Atmos_7_1_4  = 12      // L, R, C, LFE, Ls, Rs, Lrs, Rrs, Ltf, Rtf, Ltr, Rtr
};

enum class AtmosProfile : uint8_t {
    Dynamic = 0,
    Movie   = 1,
    Music   = 2,
    Voice   = 3
};

struct AtmosObjectMeta {
    float azimuth_deg;     // [-180, +180], 0 = front, +90 = right, -90 = left
    float elevation_deg;   // [-45, +90], 0 = ear level, +90 = overhead
    float distance;        // [0.25, 4.0], 1.0 = nominal unit sphere
    float gain;            // linear [0.0, 2.0]
};

struct AtmosCapabilities {
    uint32_t max_sample_rate_hz;
    uint8_t  max_bed_channels;
    uint8_t  max_objects;
    bool     supports_dolby_atmos;
    bool     supports_head_tracking;
    bool     supports_24bit_hires;
};

struct AtmosRuntimeStats {
    uint64_t frames_processed;
    float    peak_out_linear;
    float    lfe_rms_linear;
    uint32_t limiter_activations;
    uint8_t  active_channels;
};

class AtmosSpatialEngine {
public:
    static constexpr size_t kMaxDelaySamples = 256; // > 1.3 ms at 192 kHz

    AtmosSpatialEngine();

    bool configure(uint32_t sample_rate_hz,
                   AtmosOutputRoute route,
                   AtmosLayout layout,
                   AtmosProfile profile);

    void set_head_pose(float yaw_deg, float pitch_deg);
    void set_dialogue_enhancer(float amount_0_to_1);
    void set_virtualizer_strength(float strength_0_to_1);
    void set_volume_leveler(bool enabled);
    void reset();

    // Render interleaved multi-channel bed into interleaved stereo [L, R]
    size_t process_bed(const float* interleaved_in,
                       size_t num_frames,
                       float* stereo_out);

    // Mix a mono 3D Atmos object additively into stereo_out
    bool mix_object(const float* mono_in,
                    size_t num_frames,
                    const AtmosObjectMeta& meta,
                    float* stereo_out);

    static AtmosCapabilities query_capabilities(AtmosOutputRoute route);
    AtmosRuntimeStats stats() const { return stats_; }

private:
    struct OnePoleLP {
        float y = 0.0f;
        float process(float x, float alpha) {
            y += alpha * (x - y);
            return y;
        }
        void reset() { y = 0.0f; }
    };

    float read_delay(const float* ring, size_t wpos, float delay_samples) const;
    void apply_speaker_xtc(float in_l, float in_r, float& out_l, float& out_r);
    void apply_limiter(float& l, float& r);

    uint32_t sample_rate_hz_;
    AtmosOutputRoute route_;
    AtmosLayout layout_;
    AtmosProfile profile_;
    float head_yaw_deg_;
    float head_pitch_deg_;
    float dialogue_amount_;
    float virtualizer_strength_;
    bool  volume_leveler_;
    bool  configured_;

    // Delay rings for ITD / speaker XTC
    float delay_l_[kMaxDelaySamples];
    float delay_r_[kMaxDelaySamples];
    size_t delay_wpos_;

    // Shadowing & dialogue filters
    OnePoleLP shadow_l_;
    OnePoleLP shadow_r_;
    OnePoleLP lfe_lp_;
    OnePoleLP dlg_hp_;
    float lim_gain_;
    AtmosRuntimeStats stats_;
};

} // namespace audio
} // namespace hakios

#endif // HAKIOS_ATMOS_SPATIAL_H
