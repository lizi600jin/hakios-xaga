#ifndef HAKIOS_MT6895_AUDIO_ROUTER_H
#define HAKIOS_MT6895_AUDIO_ROUTER_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    HK_AROUTE_SPEAKER_DUAL = 0,
    HK_AROUTE_HEADSET_3P5  = 1,
    HK_AROUTE_BT_A2DP      = 2,
    HK_AROUTE_USB_DAC      = 3,
} hk_aroute_dev_t;

typedef struct {
    bool     spk_ready;
    bool     headset_plugged;
    bool     bt_a2dp_connected;
    bool     usb_dac_connected;
    int16_t  spk_temp_max_c;
    hk_aroute_dev_t active;
    bool     spkeq_v254_active;   /* true only on dual speaker */
    int16_t  limiter_ceil_mdbfs;  /* -100 = -0.1 dBFS, -1500 = -1.5 dBFS */
    uint32_t switches;
    bool     require_mute_before_switch;
} hk_audio_router_t;

void            hakios_arouter_init(hk_audio_router_t *r);
hk_aroute_dev_t hakios_arouter_recompute(hk_audio_router_t *r, bool spk_ready,
                                         bool headset_plugged, bool bt_a2dp,
                                         bool usb_dac, int16_t spk_temp_max_c);
int16_t         hakios_arouter_effective_gain_mdb(const hk_audio_router_t *r, int16_t req_gain_mdb);
#endif
