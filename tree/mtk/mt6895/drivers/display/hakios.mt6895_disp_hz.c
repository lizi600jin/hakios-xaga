#include "hakios.mt6895_disp_hz.h"
#include <stddef.h>

bool mt6895_disp_hz_is_supported(uint32_t hz) {
    return hz == MT6895_HZ_60 || hz == MT6895_HZ_90 || hz == MT6895_HZ_120 || hz == MT6895_HZ_144;
}

static uint32_t opp_floor_for_hz(uint32_t hz) {
    if (hz >= MT6895_HZ_144) return 6U;
    if (hz >= MT6895_HZ_120) return 5U;
    if (hz >= MT6895_HZ_90)  return 3U;
    return 1U;
}

int mt6895_disp_hz_init(mt6895_disp_hz_state_t *st, uint32_t vact, uint32_t vsa, uint32_t vbp, uint32_t boot_vfp, uint32_t boot_hz) {
    if (!st || vact == 0 || !mt6895_disp_hz_is_supported(boot_hz)) return -1;
    st->initialized = true;
    st->vact = vact;
    st->vsa = vsa;
    st->vbp = vbp;
    st->base_hz = boot_hz;
    st->base_vtotal = vact + vsa + vbp + boot_vfp;
    st->user_target_hz = boot_hz;
    st->active_hz = boot_hz;
    st->thermal_clamped = false;
    st->switch_count = 0;
    st->rollback_count = 0;
    return mt6895_disp_hz_plan(st, boot_hz, &st->active_timing);
}

int mt6895_disp_hz_plan(const mt6895_disp_hz_state_t *st, uint32_t target_hz, mt6895_disp_hz_timing_t *out) {
    if (!st || !st->initialized || !out || !mt6895_disp_hz_is_supported(target_hz)) return -1;
    uint32_t fixed_v = st->vact + st->vsa + st->vbp;
    uint64_t num = (uint64_t)st->base_vtotal * (uint64_t)st->base_hz + (uint64_t)(target_hz / 2U);
    uint32_t vtotal = (uint32_t)(num / (uint64_t)target_hz);
    if (vtotal <= fixed_v + 8U) return -2;
    out->hz = target_hz;
    out->vtotal = vtotal;
    out->vfp_nl = vtotal - fixed_v;
    out->vsync_period_ns = (uint32_t)((1000000000ULL + (target_hz / 2U)) / target_hz);
    out->cadisplay_rate_16_16 = target_hz << 16;
    out->min_dvfsrc_opp = opp_floor_for_hz(target_hz);
    out->require_disp_ultra = (target_hz >= MT6895_HZ_90);
    return 0;
}

int mt6895_disp_hz_apply(mt6895_disp_hz_state_t *st, uint32_t target_hz, int32_t soc_temp_mc, bool dsi_commit_ok) {
    if (!st || !st->initialized || !mt6895_disp_hz_is_supported(target_hz)) return -1;
    st->user_target_hz = target_hz;
    uint32_t eff_hz = target_hz;
    if (soc_temp_mc >= MT6895_DISP_HZ_THERM_CLAMP_MC && eff_hz > MT6895_HZ_60) {
        eff_hz = MT6895_HZ_60;
        st->thermal_clamped = true;
    } else {
        st->thermal_clamped = false;
    }
    mt6895_disp_hz_timing_t next;
    int rc = mt6895_disp_hz_plan(st, eff_hz, &next);
    if (rc != 0) return rc;
    if (!dsi_commit_ok) {
        st->rollback_count++;
        mt6895_disp_hz_timing_t fb;
        if (mt6895_disp_hz_plan(st, MT6895_HZ_60, &fb) == 0) {
            st->active_hz = MT6895_HZ_60;
            st->active_timing = fb;
        }
        return -3;
    }
    st->active_hz = eff_hz;
    st->active_timing = next;
    st->switch_count++;
    return 0;
}

#ifdef KERNEL
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <mach/mach_time.h>
#include <string.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern uint32_t hakios_fb_get_refresh_hz(void);
extern void hakios_fb_set_refresh_hz(uint32_t hz);

static inline uint32_t
hz_rd32(vm_offset_t base, uint32_t off)
{
    uint32_t v = *(volatile uint32_t *)(base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static inline void
hz_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
    __asm__ volatile("dsb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

/*
 * Verified xaga CSOT panel (l16_42_02_0a_dsc_vdo, panel_opt=0x53, NT36672E DSC 3:1 video mode)
 * hardware timing table extracted from stock vendor_boot panel-l16-42-02-0a-dsc-vdo.ko and
 * mediatek-drm.ko (mtk_dsi_calc_vdo_timing: hfp_wc = (3 * hfp - 9) & ~3, data_rate = 1100 Mbps):
 *   - 60 Hz : VFP=1330 (0x532), HFP_WC=972 (0x3cc), DDIC page 0x25 reg 0x18 = 0x22 (LK boot default)
 *   - 90 Hz : VFP=60   (0x03c), HFP_WC=972 (0x3cc), DDIC page 0x25 reg 0x18 = 0x22 (pure VFP!)
 *   - 120 Hz: VFP=60   (0x03c), HFP_WC=380 (0x17c), DDIC page 0x25 reg 0x18 = 0x21 (VFP+HFP+DCS)
 *   - 144 Hz: VFP=60   (0x03c), HFP_WC=80  (0x050), DDIC page 0x25 reg 0x18 = 0x20 (VFP+HFP+DCS)
 */
typedef struct {
    uint32_t hz;
    uint32_t vfp_nl;
    uint32_t hfp_wc;
    uint8_t  ddic_reg18;
} csot_l16_mode_t;

static const csot_l16_mode_t gCsotModes[] = {
    { MT6895_HZ_60,  1330u, 972u, 0x22u },
    { MT6895_HZ_90,    60u, 972u, 0x22u },
    { MT6895_HZ_120,   60u, 380u, 0x21u },
    { MT6895_HZ_144,   60u,  80u, 0x20u },
};

static vm_offset_t gHzSpmVa, gHzDsi0Va, gHzRdma0Va, gHzDvfsrcVa;
static bool gHzHwReady;
static mt6895_disp_hz_state_t gHzState;
static uint32_t gHzBootVact, gHzBootVsa, gHzBootVbp, gHzBootVfp, gHzBootHfp;
static uint8_t  gHzCurDdic18 = 0x22u;
static uint32_t gHzLastMeasX10;
static uint32_t gHzHwEnable = 1u;     /* 1 = commit to DSI0 HW, 0 = model+FB only */
static int32_t  gHzTestTempMc = 35000; /* mC; >=84000 triggers thermal 60Hz clamp */

static const csot_l16_mode_t *
csot_find_mode(uint32_t hz)
{
    for (size_t i = 0; i < sizeof(gCsotModes) / sizeof(gCsotModes[0]); i++) {
        if (gCsotModes[i].hz == hz) return &gCsotModes[i];
    }
    return NULL;
}

static bool
hz_hw_ensure_init(void)
{
    if (gHzHwReady) return true;
    if (!gHzSpmVa)    gHzSpmVa    = ml_io_map(0x1c001000ull, 0x1000u);
    if (!gHzDvfsrcVa) gHzDvfsrcVa = ml_io_map(0x1c00f000ull, 0x1000u);
    if (!gHzSpmVa) return false;
    uint32_t f34 = hz_rd32(gHzSpmVa, 0xf34u);
    uint32_t f38 = hz_rd32(gHzSpmVa, 0xf38u);
    if ((f34 & 0x0e000000u) != 0x0e000000u || (f38 & 0x0e000000u) != 0x0e000000u) {
        return false;
    }
    if (!gHzDsi0Va)  gHzDsi0Va  = ml_io_map(MT6895_DSI0_BASE, 0x1000u);
    if (!gHzRdma0Va) gHzRdma0Va = ml_io_map(0x14006000ull, 0x1000u);
    if (!gHzDsi0Va || !gHzRdma0Va) return false;

    uint32_t mode = hz_rd32(gHzDsi0Va, MT6895_DSI_MODE_CTRL);
    uint32_t vact = hz_rd32(gHzDsi0Va, MT6895_DSI_VACT_NL);
    uint32_t vsa  = hz_rd32(gHzDsi0Va, MT6895_DSI_VSA_NL);
    uint32_t vbp  = hz_rd32(gHzDsi0Va, MT6895_DSI_VBP_NL);
    uint32_t vfp  = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
    uint32_t hfp  = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);
    if (vact == 0u || (mode & 0x3u) == 0u) return false;

    gHzBootVact = vact;
    gHzBootVsa  = vsa;
    gHzBootVbp  = vbp;
    gHzBootVfp  = vfp;
    gHzBootHfp  = hfp;
    gHzCurDdic18 = 0x22u;
    /* Virtual 144Hz-base 60Hz vfp (3620 lines, from ext_params_144hz) lets mt6895_disp_hz_plan cover 60..144 */
    (void)mt6895_disp_hz_init(&gHzState, vact, vsa ? vsa : 8u, vbp ? vbp : 12u, 3620u, MT6895_HZ_60);
    gHzHwReady = true;
    return true;
}

static bool
hz_wait_vblank(uint32_t vact, uint32_t timeout_us)
{
    for (uint32_t t = 0; t < timeout_us; t += 25u) {
        uint32_t y = hz_rd32(gHzRdma0Va, 0x12cu) & 0x1fffu;
        if (y >= vact) return true;
        delay(25);
    }
    return false;
}

static bool
hz_wait_active_then_vblank(uint32_t vact, uint32_t timeout_us)
{
    uint32_t elapsed = 0;
    while (elapsed < timeout_us) {
        uint32_t y = hz_rd32(gHzRdma0Va, 0x12cu) & 0x1fffu;
        if (y > 0u && y < (vact - 200u)) break;
        delay(50);
        elapsed += 50u;
    }
    while (elapsed < timeout_us) {
        uint32_t y = hz_rd32(gHzRdma0Va, 0x12cu) & 0x1fffu;
        if (y >= vact) return true;
        delay(25);
        elapsed += 25u;
    }
    return false;
}

/* Measure actual physical scanout refresh rate (Hz * 10) by counting RDMA0 mid-frame crossings */
static uint32_t
hz_measure_rdma0_x10(uint32_t window_ms)
{
    if (!gHzRdma0Va || gHzBootVact < 100u) return 0u;
    uint32_t vact = gHzBootVact;
    uint32_t half = vact / 2u;
    uint64_t t_start, t_now, t_first = 0, t_last = 0, ns = 0;
    uint32_t edges = 0;
    bool seen_lo = false;

    t_start = mach_absolute_time();
    for (;;) {
        uint32_t y = hz_rd32(gHzRdma0Va, 0x12cu) & 0x1fffu;
        t_now = mach_absolute_time();
        if (y < half) {
            seen_lo = true;
        } else if (seen_lo && y >= half) {
            seen_lo = false;
            if (edges == 0u) t_first = t_now;
            t_last = t_now;
            edges++;
        }
        absolutetime_to_nanoseconds(t_now - t_start, &ns);
        if (ns >= (uint64_t)window_ms * 1000000ull) break;
        delay(50);
    }
    if (edges < 2u || t_last <= t_first) return 0u;
    absolutetime_to_nanoseconds(t_last - t_first, &ns);
    if (ns == 0u) return 0u;
    uint64_t hz_x10 = ((uint64_t)(edges - 1u) * 10000000000ull + ns / 2u) / ns;
    return (uint32_t)hz_x10;
}

/* Send one 2-byte MIPI DCS short write (type 0x15) in Video Mode VFP via DSI_VM_CMD_CON (+0x200) */
static bool
hz_dsi_send_vm_dcs2(uint8_t d0, uint8_t d1)
{
    uint32_t vm_cmd = 0x21u | (0x15u << 8) | ((uint32_t)d0 << 16) | ((uint32_t)d1 << 24);
    hz_wr32(gHzDsi0Va, MT6895_DSI_VM_CMD_CON, vm_cmd);
    uint32_t intsta = hz_rd32(gHzDsi0Va, MT6895_DSI_INTSTA);
    hz_wr32(gHzDsi0Va, MT6895_DSI_INTSTA, intsta & ~0x20u);
    uint32_t st = hz_rd32(gHzDsi0Va, MT6895_DSI_START);
    hz_wr32(gHzDsi0Va, MT6895_DSI_START, st & ~0x10000u);
    hz_wr32(gHzDsi0Va, MT6895_DSI_START, st | 0x10000u);
    /* Wait for one clean VFP transmission window so the packet goes out before the next write */
    bool ok = hz_wait_active_then_vblank(gHzBootVact, 30000u);
    return ok;
}

static bool
hz_dsi_send_ddic_reg18(uint8_t reg18_val)
{
    const uint8_t seq[5][2] = {
        { 0xffu, 0x25u },
        { 0xfbu, 0x01u },
        { 0x18u, reg18_val },
        { 0xffu, 0x10u },
        { 0xfbu, 0x01u },
    };
    for (unsigned i = 0; i < 5u; i++) {
        if (!hz_dsi_send_vm_dcs2(seq[i][0], seq[i][1])) {
            /* Cleanly disarm VM_CMD before returning failure */
            hz_wr32(gHzDsi0Va, MT6895_DSI_START, hz_rd32(gHzDsi0Va, MT6895_DSI_START) & ~0x10000u);
            hz_wr32(gHzDsi0Va, MT6895_DSI_VM_CMD_CON, 0u);
            return false;
        }
    }
    /* Disarm VM_CMD so it does not re-transmit on subsequent frames */
    hz_wr32(gHzDsi0Va, MT6895_DSI_START, hz_rd32(gHzDsi0Va, MT6895_DSI_START) & ~0x10000u);
    hz_wr32(gHzDsi0Va, MT6895_DSI_VM_CMD_CON, 0u);
    gHzCurDdic18 = reg18_val;
    return true;
}

static uint32_t
hz_read_dvfsrc_hw_opp(void)
{
    if (!gHzDvfsrcVa) return 0u;
    uint32_t lv = hz_rd32(gHzDvfsrcVa, 0x5f0u) & 0x3fu;
    return (lv < 27u) ? (26u - lv) : 0u;
}

static bool
hz_hw_commit_csot(uint32_t eff_hz)
{
    const csot_l16_mode_t *m = csot_find_mode(eff_hz);
    if (!m || !gHzHwReady) return false;
    if (!gHzHwEnable) return true;

    /* Check DVFSRC bandwidth floor before stepping above 60 Hz */
    uint32_t opp_need = opp_floor_for_hz(eff_hz);
    uint32_t hw_opp = hz_read_dvfsrc_hw_opp();
    if (eff_hz > MT6895_HZ_60 && hw_opp < opp_need) {
        return false;
    }

    /* 1. If DDIC base timing (0x22=60/90, 0x21=120, 0x20=144) changed, send 5 short DCS cmds */
    if (m->ddic_reg18 != gHzCurDdic18) {
        if (!hz_dsi_send_ddic_reg18(m->ddic_reg18)) {
            return false;
        }
    }

    /* 2. Latch DSI_VFP_NL (+0x28) and DSI_HFP_WC (+0x58) inside VBLANK */
    (void)hz_wait_vblank(gHzBootVact, 25000u);
    hz_wr32(gHzDsi0Va, MT6895_DSI_VFP_NL, m->vfp_nl);
    hz_wr32(gHzDsi0Va, MT6895_DSI_HFP_WC, m->hfp_wc);

    uint32_t rb_vfp = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
    uint32_t rb_hfp = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);
    if (rb_vfp != m->vfp_nl || rb_hfp != m->hfp_wc) {
        goto rollback;
    }

    /* 3. Verify live RDMA0 scanout is alive after porch switch (~180ms window) */
    uint32_t meas = hz_measure_rdma0_x10(180u);
    gHzLastMeasX10 = meas;
    if (meas < 250u || meas > 1650u) {
        goto rollback;
    }
    return true;

rollback:
    if (gHzCurDdic18 != 0x22u) {
        (void)hz_dsi_send_ddic_reg18(0x22u);
    }
    (void)hz_wait_vblank(gHzBootVact, 25000u);
    hz_wr32(gHzDsi0Va, MT6895_DSI_VFP_NL, gHzBootVfp);
    hz_wr32(gHzDsi0Va, MT6895_DSI_HFP_WC, gHzBootHfp);
    gHzLastMeasX10 = hz_measure_rdma0_x10(150u);
    return false;
}

static int
display_hz_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    if (!hz_hw_ensure_init()) {
        uint32_t cur = hakios_fb_get_refresh_hz();
        if (req->newptr == USER_ADDR_NULL) {
            return SYSCTL_OUT(req, &cur, sizeof(cur));
        }
        return EAGAIN;
    }
    uint32_t val = gHzState.active_hz;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err != 0 || req->newptr == USER_ADDR_NULL) {
        return err;
    }
    if (!mt6895_disp_hz_is_supported(val)) {
        return EINVAL;
    }
    uint32_t eff = (gHzTestTempMc >= MT6895_DISP_HZ_THERM_CLAMP_MC && val > MT6895_HZ_60)
                       ? MT6895_HZ_60
                       : val;
    bool hw_ok = hz_hw_commit_csot(eff);
    int rc = mt6895_disp_hz_apply(&gHzState, val, gHzTestTempMc, hw_ok);
    if (rc != 0) {
        hakios_fb_set_refresh_hz(gHzState.active_hz);
        return EIO;
    }
    hakios_fb_set_refresh_hz(gHzState.active_hz);
    return 0;
}

static int
disp_hz_diag_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    /* Offline Wave 32 state-machine self-test (60/90/120/144 + 84C clamp + rollback + invalid) */
    mt6895_disp_hz_state_t st;
    int r0 = mt6895_disp_hz_init(&st, 2460u, 8u, 12u, 3620u, MT6895_HZ_60);
    int r90 = mt6895_disp_hz_apply(&st, MT6895_HZ_90, 35000, true);
    int r120 = mt6895_disp_hz_apply(&st, MT6895_HZ_120, 35000, true);
    int r144 = mt6895_disp_hz_apply(&st, MT6895_HZ_144, 35000, true);
    uint32_t opp144 = st.active_timing.min_dvfsrc_opp;
    bool ult144 = st.active_timing.require_disp_ultra;
    int rhot = mt6895_disp_hz_apply(&st, MT6895_HZ_144, 85000, true);
    bool hot_ok = (rhot == 0 && st.active_hz == MT6895_HZ_60 && st.thermal_clamped);
    int rrb = mt6895_disp_hz_apply(&st, MT6895_HZ_120, 35000, false);
    bool rb_ok = (rrb == -3 && st.active_hz == MT6895_HZ_60 && st.rollback_count == 1u);
    int rinv = mt6895_disp_hz_apply(&st, 75u, 35000, true);
    bool model_ok = (r0 == 0 && r90 == 0 && r120 == 0 && r144 == 0 &&
                     opp144 == 6u && ult144 && hot_ok && rb_ok && rinv == -1);

    bool hw = hz_hw_ensure_init();
    uint32_t vact = 0, vsa = 0, vbp = 0, vfp = 0, hsa = 0, hbp = 0, hfp = 0, mode = 0, vm = 0;
    uint32_t meas = 0, hw_opp = 0;
    if (hw) {
        mode = hz_rd32(gHzDsi0Va, MT6895_DSI_MODE_CTRL);
        vsa  = hz_rd32(gHzDsi0Va, MT6895_DSI_VSA_NL);
        vbp  = hz_rd32(gHzDsi0Va, MT6895_DSI_VBP_NL);
        vfp  = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
        vact = hz_rd32(gHzDsi0Va, MT6895_DSI_VACT_NL);
        hsa  = hz_rd32(gHzDsi0Va, MT6895_DSI_HSA_WC);
        hbp  = hz_rd32(gHzDsi0Va, MT6895_DSI_HBP_WC);
        hfp  = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);
        vm   = hz_rd32(gHzDsi0Va, MT6895_DSI_VM_CMD_CON);
        hw_opp = hz_read_dvfsrc_hw_opp();
        meas = hz_measure_rdma0_x10(200u);
        gHzLastMeasX10 = meas;
    }

    char buf[512];
    snprintf(buf, sizeof(buf),
        "disp_hz: model_ok=%d(opp144=%u hot=%d rb=%d inv=%d) hw=%d panel=csot_l16_42_02_0a "
        "active=%u target=%u fb_hz=%u meas=%u.%uHz therm_mc=%d clamp=%d sw=%u rb=%u "
        "dsi0=(mode=%u vact=%u vsa=%u vbp=%u vfp=0x%x(%u) hsa=0x%x hbp=0x%x hfp=0x%x(%u) vm=0x%x ddic18=0x%02x) dvfsrc_opp=%u",
        (int)model_ok, opp144, (int)hot_ok, (int)rb_ok, rinv, (int)hw,
        gHzState.active_hz, gHzState.user_target_hz, hakios_fb_get_refresh_hz(),
        meas / 10u, meas % 10u, gHzTestTempMc, (int)gHzState.thermal_clamped,
        gHzState.switch_count, gHzState.rollback_count,
        mode, vact, vsa, vbp, vfp, vfp, hsa, hbp, hfp, hfp, vm, (unsigned)gHzCurDdic18, hw_opp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, display_hz,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, display_hz_sysctl, "I", "MT6895 CSOT dynamic display refresh rate (60/90/120/144 Hz)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_hz,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_hz_diag_sysctl, "A", "MT6895 Wave32 dynamic refresh rate self-test and live DSI0 readout");
SYSCTL_INT(_kern_hakios, OID_AUTO, disp_hz_hw, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gHzHwEnable, 0, "Enable DSI0 hardware commit on display_hz writes");
SYSCTL_INT(_kern_hakios, OID_AUTO, disp_hz_temp_mc, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gHzTestTempMc, 0, "SoC temperature (mC) fed to display_hz thermal clamp (>=84000 -> 60Hz)");
#endif
