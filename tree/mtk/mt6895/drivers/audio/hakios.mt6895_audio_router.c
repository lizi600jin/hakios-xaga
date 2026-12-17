#include "hakios.mt6895_audio_router.h"

void hakios_arouter_init(hk_audio_router_t *r) {
    if (!r) return;
    for (uint32_t i = 0; i < sizeof(*r); i++) ((uint8_t *)r)[i] = 0u;
    r->active = HK_AROUTE_SPEAKER_DUAL;
    r->limiter_ceil_mdbfs = -300; /* -0.3 dBFS default speaker ceiling */
    r->require_mute_before_switch = true;
}

hk_aroute_dev_t hakios_arouter_recompute(hk_audio_router_t *r, bool spk_ready,
                                         bool headset_plugged, bool bt_a2dp,
                                         bool usb_dac, int16_t spk_temp_max_c) {
    if (!r) return HK_AROUTE_SPEAKER_DUAL;
    r->spk_ready = spk_ready;
    r->headset_plugged = headset_plugged;
    r->bt_a2dp_connected = bt_a2dp;
    r->usb_dac_connected = usb_dac;
    r->spk_temp_max_c = spk_temp_max_c;

    /* Priority: USB DAC > 3.5mm Headset > BT A2DP > Dual TFA9873 Speaker */
    hk_aroute_dev_t next = HK_AROUTE_SPEAKER_DUAL;
    if (usb_dac)              next = HK_AROUTE_USB_DAC;
    else if (headset_plugged) next = HK_AROUTE_HEADSET_3P5;
    else if (bt_a2dp)         next = HK_AROUTE_BT_A2DP;
    else                      next = HK_AROUTE_SPEAKER_DUAL;

    if (next != r->active) {
        r->active = next;
        r->switches++;
        r->require_mute_before_switch = true;
    }

    if (r->active == HK_AROUTE_SPEAKER_DUAL && spk_ready) {
        r->spkeq_v254_active = true;
        if (spk_temp_max_c >= 75)      r->limiter_ceil_mdbfs = -3000; /* -3.0 dBFS coil protect */
        else if (spk_temp_max_c >= 65) r->limiter_ceil_mdbfs = -1500; /* -1.5 dBFS warm guard */
        else                           r->limiter_ceil_mdbfs = -300;  /* -0.3 dBFS normal */
    } else {
        r->spkeq_v254_active = false;
        r->limiter_ceil_mdbfs = -100; /* -0.1 dBFS clean bypass for headphones/DAC/BT */
    }
    return r->active;
}

int16_t hakios_arouter_effective_gain_mdb(const hk_audio_router_t *r, int16_t req_gain_mdb) {
    if (!r) return -6000;
    if (r->active == HK_AROUTE_SPEAKER_DUAL && !r->spk_ready) return -9600;
    return (req_gain_mdb > r->limiter_ceil_mdbfs) ? r->limiter_ceil_mdbfs : req_gain_mdb;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <sys/hakios.power.h>
#include <sys/sysctl.h>

static int
audio_router_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    /* Live RO TFA9873 presence feeds spk_ready */
    uint16_t rev_l = 0u, rev_r = 0u;
    int le = hakios_mt6895_i2c6_read16_be(0x34u, 0x03u, &rev_l, NULL);
    int re = hakios_mt6895_i2c6_read16_be(0x35u, 0x03u, &rev_r, NULL);
    bool live_spk_ready = (le == 0 && re == 0 && rev_l == 0x0b73u && rev_r == 0x0b73u);

    hk_audio_router_t r;
    hakios_arouter_init(&r);
    bool s0 = (hakios_arouter_recompute(&r, live_spk_ready, false, false, false, 35) == HK_AROUTE_SPEAKER_DUAL) &&
              r.spkeq_v254_active == live_spk_ready &&
              (live_spk_ready ? (r.limiter_ceil_mdbfs == -300 && hakios_arouter_effective_gain_mdb(&r, 0) == -300) : true);
    bool s1 = (hakios_arouter_recompute(&r, true, false, false, false, 78) == HK_AROUTE_SPEAKER_DUAL) &&
              (r.limiter_ceil_mdbfs == -3000) && (hakios_arouter_effective_gain_mdb(&r, -500) == -3000);
    bool s2 = (hakios_arouter_recompute(&r, true, false, true, false, 35) == HK_AROUTE_BT_A2DP) &&
              !r.spkeq_v254_active && (r.switches == 1u);
    bool s3 = (hakios_arouter_recompute(&r, true, true, true, false, 35) == HK_AROUTE_HEADSET_3P5) &&
              (hakios_arouter_recompute(&r, true, true, true, true, 35) == HK_AROUTE_USB_DAC) &&
              (r.switches == 3u) && (r.limiter_ceil_mdbfs == -100) && r.require_mute_before_switch;
    bool model_ok = live_spk_ready && s0 && s1 && s2 && s3;

    char buf[320];
    snprintf(buf, sizeof(buf),
        "audio_router: model_ok=%d live_spk_ready=%d(rev=0x%04x/0x%04x) "
        "dry_run(spk_eq=%d lim78=%d bt=%d prio_usb=%d sw=%u mute_req=%d) ro=1",
        (int)model_ok, (int)live_spk_ready, (unsigned)rev_l, (unsigned)rev_r,
        (int)s0, (int)s1, (int)s2, (int)s3, r.switches, (int)r.require_mute_before_switch);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, audio_router, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, audio_router_sysctl, "A",
    "Wave 44 MT6895 multi-output audio router, SpkEq v2.5.4 gate & coil limiter verifier");
#endif
