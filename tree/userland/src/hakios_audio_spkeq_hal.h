#ifndef HAKIOS_AUDIO_SPKEQ_HAL_H
#define HAKIOS_AUDIO_SPKEQ_HAL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    HAKIOS_AUDIO_ROUTE_SPEAKER_PORTRAIT  = 0,
    HAKIOS_AUDIO_ROUTE_SPEAKER_LANDSCAPE = 1,
    HAKIOS_AUDIO_ROUTE_SPEAKER_LAND_SWAP = 2,
    HAKIOS_AUDIO_ROUTE_HEADSET           = 3,
} hakios_audio_route_t;
typedef struct hakios_spkeq_hal hakios_spkeq_hal_t;
hakios_spkeq_hal_t *hakios_spkeq_create(double sample_rate);
void hakios_spkeq_destroy(hakios_spkeq_hal_t *h);
int  hakios_spkeq_set_route(hakios_spkeq_hal_t *h, hakios_audio_route_t route, float volume_0_to_1);
void hakios_spkeq_process_f32(hakios_spkeq_hal_t *h, const float *in_lr, float *out_lr, size_t frames);
void hakios_spkeq_process_s16(hakios_spkeq_hal_t *h, const int16_t *in_lr, int16_t *out_lr, size_t frames);
#ifdef __cplusplus
}
#endif
#endif
