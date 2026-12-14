#ifndef HAKIOS_AUDIO_DSP_BRIDGE_H
#define HAKIOS_AUDIO_DSP_BRIDGE_H

#include <stdint.h>
#include "hakios_audio_spkeq_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

int  hakios_audio_dsp_init(uint32_t sample_rate_hz, hakios_audio_route_t route, float volume_0_to_1);
void hakios_audio_dsp_set_route(hakios_audio_route_t route, float volume_0_to_1);
void hakios_audio_dsp_set_atmos_enabled(int enabled);
void hakios_audio_dsp_shutdown(void);
void hakios_audio_dsp_process_s16(int16_t *pcm, uint32_t frames);

#ifdef __cplusplus
}
#endif
#endif
