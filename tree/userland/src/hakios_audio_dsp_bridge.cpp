#include "hakios_audio_dsp_bridge.h"
#include "hakios_atmos_spatial.h"

#include <stddef.h>

using hakios::audio::AtmosLayout;
using hakios::audio::AtmosOutputRoute;
using hakios::audio::AtmosProfile;
using hakios::audio::AtmosSpatialEngine;

namespace {
constexpr uint32_t kChunkFrames = 512;

AtmosSpatialEngine g_atmos;
hakios_spkeq_hal_t *g_spkeq = nullptr;
uint32_t g_sample_rate = 48000;
hakios_audio_route_t g_route = HAKIOS_AUDIO_ROUTE_SPEAKER_PORTRAIT;
bool g_initialized = false;
bool g_auto_init_done = false;
bool g_atmos_enabled = true;

inline AtmosOutputRoute map_route(hakios_audio_route_t r) {
    return (r == HAKIOS_AUDIO_ROUTE_HEADSET)
        ? AtmosOutputRoute::Headphone35mm
        : AtmosOutputRoute::SpeakerStereo;
}

inline int16_t f32_to_s16(float x) {
    if (x > 1.0f) x = 1.0f;
    else if (x < -1.0f) x = -1.0f;
    float s = x * 32767.0f;
    return static_cast<int16_t>(s >= 0.0f ? (s + 0.5f) : (s - 0.5f));
}
} // namespace

extern "C" {

int hakios_audio_dsp_init(uint32_t sr, hakios_audio_route_t route, float vol) {
    if (g_spkeq != nullptr) { hakios_spkeq_destroy(g_spkeq); g_spkeq = nullptr; }
    if (!g_atmos.configure(sr, map_route(route), AtmosLayout::Stereo_2_0, AtmosProfile::Movie)) {
        g_initialized = false;
        return -1;
    }
    g_spkeq = hakios_spkeq_create(static_cast<double>(sr));
    if (g_spkeq == nullptr) { g_initialized = false; return -1; }
    g_sample_rate = sr;
    g_route = route;
    hakios_spkeq_set_route(g_spkeq, route, vol);
    g_initialized = true;
    g_auto_init_done = true;
    return 0;
}

void hakios_audio_dsp_set_route(hakios_audio_route_t route, float vol) {
    if (!g_initialized) return;
    g_route = route;
    g_atmos.configure(g_sample_rate, map_route(route), AtmosLayout::Stereo_2_0, AtmosProfile::Movie);
    hakios_spkeq_set_route(g_spkeq, route, vol);
}

void hakios_audio_dsp_set_atmos_enabled(int enabled) { g_atmos_enabled = (enabled != 0); }

void hakios_audio_dsp_shutdown(void) {
    g_initialized = false;
    g_auto_init_done = true;
    if (g_spkeq != nullptr) { hakios_spkeq_destroy(g_spkeq); g_spkeq = nullptr; }
    g_atmos.reset();
}

void hakios_audio_dsp_process_s16(int16_t *pcm, uint32_t frames) {
    if (!g_initialized && !g_auto_init_done) {
        g_auto_init_done = true;
        (void)hakios_audio_dsp_init(48000, HAKIOS_AUDIO_ROUTE_SPEAKER_PORTRAIT, 1.0f);
    }
    if (!g_initialized || !pcm || frames == 0) return;
    float in_buf[kChunkFrames * 2];
    float mid_buf[kChunkFrames * 2];
    float out_buf[kChunkFrames * 2];
    uint32_t offset = 0;
    while (offset < frames) {
        uint32_t n = frames - offset;
        if (n > kChunkFrames) n = kChunkFrames;
        int16_t *cur = pcm + static_cast<size_t>(offset) * 2;
        for (uint32_t i = 0; i < n * 2; ++i) in_buf[i] = static_cast<float>(cur[i]) * (1.0f / 32768.0f);
        const float *eq_in = in_buf;
        if (g_atmos_enabled) { g_atmos.process_bed(in_buf, n, mid_buf); eq_in = mid_buf; }
        if (g_route == HAKIOS_AUDIO_ROUTE_HEADSET) {
            for (uint32_t i = 0; i < n * 2; ++i) out_buf[i] = eq_in[i];
        } else {
            hakios_spkeq_process_f32(g_spkeq, eq_in, out_buf, n);
        }
        for (uint32_t i = 0; i < n * 2; ++i) cur[i] = f32_to_s16(out_buf[i]);
        offset += n;
    }
}

} // extern "C"
