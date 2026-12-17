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
    (void)soc_temp_mc;
    uint32_t eff_hz = target_hz;
    st->thermal_clamped = false;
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

/*
 * Verified xaga CSOT panel (l16_42_02_0a_dsc_vdo, panel_opt=0x53, NT36672E DSC 3:1 video mode)
 * hardware timing table extracted from stock vendor_boot panel-l16-42-02-0a-dsc-vdo.ko and
 * mediatek-drm.ko (mtk_dsi_calc_vdo_timing: hfp_wc = (3 * hfp - 9) & ~3, pll_clk = 550 MHz,
 * data_rate = 1100 Mbps identical across all 4 modes):
 *   - 60 Hz : VFP=1330 (0x532), HFP_WC=972 (0x3cc), DDIC page 0x25 reg 0x18 = 0x22 (LK boot default)
 *   - 90 Hz : VFP=60   (0x03c), HFP_WC=972 (0x3cc), DDIC page 0x25 reg 0x18 = 0x22 (pure VFP!)
 *   - 120 Hz: VFP=60   (0x03c), HFP_WC=380 (0x17c), DDIC page 0x25 reg 0x18 = 0x21 (VFP+HFP+DCS)
 *   - 144 Hz: VFP=60   (0x03c), HFP_WC=80  (0x050), DDIC page 0x25 reg 0x18 = 0x20 (VFP+HFP+DCS)
 */
static const mt6895_csot_l16_mode_t gCsotModes[] = {
    { MT6895_HZ_60,  1330u, 972u, 0x22u },
    { MT6895_HZ_90,    60u, 972u, 0x22u },
    { MT6895_HZ_120,   60u, 380u, 0x21u },
    { MT6895_HZ_144,   60u,  80u, 0x20u },
};

const mt6895_csot_l16_mode_t *
mt6895_disp_hz_csot_mode(uint32_t hz)
{
    for (size_t i = 0; i < sizeof(gCsotModes) / sizeof(gCsotModes[0]); i++) {
        if (gCsotModes[i].hz == hz) return &gCsotModes[i];
    }
    return NULL;
}

uint64_t
mt6895_disp_hz_q0_32_min_interval(uint32_t hz)
{
    if (hz == 0u) return 0u;
    return ((1ULL << 32) + (uint64_t)(hz / 2u)) / (uint64_t)hz;
}

static bool
io_wait_vblank(const mt6895_disp_hz_io_t *io, void *ctx, uint32_t vact, uint32_t timeout_us)
{
    for (uint32_t t = 0; t < timeout_us; t += 25u) {
        uint32_t y = io->rd32(ctx, MT6895_HZ_BLK_RDMA0, MT6895_RDMA_IN_P_CNT) & 0x1fffu;
        if (y >= vact) return true;
        io->udelay(ctx, 25u);
    }
    return false;
}

static bool
io_wait_active_scan(const mt6895_disp_hz_io_t *io, void *ctx, uint32_t vact, uint32_t timeout_us)
{
    uint32_t margin = (vact > 200u) ? (vact - 200u) : (vact / 2u);
    for (uint32_t t = 0; t < timeout_us; t += 25u) {
        uint32_t y = io->rd32(ctx, MT6895_HZ_BLK_RDMA0, MT6895_RDMA_IN_P_CNT) & 0x1fffu;
        if (y > 0u && y < margin) return true;
        io->udelay(ctx, 25u);
    }
    return false;
}

static bool
io_wait_active_then_vblank(const mt6895_disp_hz_io_t *io, void *ctx, uint32_t vact, uint32_t timeout_us)
{
    uint32_t elapsed = 0u;
    uint32_t margin = (vact > 200u) ? (vact - 200u) : (vact / 2u);
    while (elapsed < timeout_us) {
        uint32_t y = io->rd32(ctx, MT6895_HZ_BLK_RDMA0, MT6895_RDMA_IN_P_CNT) & 0x1fffu;
        if (y > 0u && y < margin) break;
        io->udelay(ctx, 50u);
        elapsed += 50u;
    }
    while (elapsed < timeout_us) {
        uint32_t y = io->rd32(ctx, MT6895_HZ_BLK_RDMA0, MT6895_RDMA_IN_P_CNT) & 0x1fffu;
        if (y >= vact) return true;
        io->udelay(ctx, 25u);
        elapsed += 25u;
    }
    return false;
}

/* Exact stock mediatek-drm.ko mtk_dsi_poll_for_idle (0x8e610): poll DSI_INTSTA bit 31 (DSI_BUSY) == 0 */
static bool
io_dsi_poll_idle(const mt6895_disp_hz_io_t *io, void *ctx, uint32_t timeout_us)
{
    for (uint32_t t = 0; t <= timeout_us; t += 10u) {
        uint32_t st = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_INTSTA);
        if ((st & MT6895_DSI_INT_BUSY) == 0u) return true;
        io->udelay(ctx, 10u);
    }
    return false;
}

/*
 * Exact stock mediatek-drm.ko mtk_dsi_cmdq (0xaaa50..0xaaac8) + mipi_dsi_dcs_write_gce_dyn (0x926f8):
 * send one 2-byte MIPI DCS short write (Data ID 0x15) via DSI_CMDQ0 (+0xd00) while DSI0 is idle in CMD mode.
 */
static bool
io_dsi_send_cmdq_dcs2(const mt6895_disp_hz_io_t *io, void *ctx, uint8_t d0, uint8_t d1,
                      mt6895_disp_hz_hw_ctx_t *hw)
{
    if (!io_dsi_poll_idle(io, ctx, 5000u)) {
        hw->busy_timeouts++;
        return false;
    }
    uint32_t pkt = (0x15u << 8) | ((uint32_t)d0 << 16) | ((uint32_t)d1 << 24);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_CMDQ0, pkt);

    uint32_t sz = (io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_CMDQ_SIZE) & ~0xffu) | 1u;
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_CMDQ_SIZE, sz);
    sz = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_CMDQ_SIZE) | MT6895_DSI_CMDQ_SIZE_SEL;
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_CMDQ_SIZE, sz);

    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, 0u);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, MT6895_DSI_START_EN);

    if (!io_dsi_poll_idle(io, ctx, 5000u)) {
        hw->busy_timeouts++;
        return false;
    }
    return true;
}

static void
io_dsi_restore_vdo(const mt6895_disp_hz_io_t *io, void *ctx, uint32_t saved_mode)
{
    /* Exact stock mediatek-drm.ko mtk_dsi_io_cmd (0xa5020..0xa5108):
     * DSI_START=0 -> DSI_MODE_CTRL=saved_mode -> DISP_MUTEX0_EN=1 (+ DISP1_MUTEX0_EN=1 if live) -> DSI_START=1 */
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, 0u);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_MODE_CTRL, saved_mode);
    io->wr32(ctx, MT6895_HZ_BLK_MUTEX0, MT6895_DISP_MUTEX0_EN, 1u);
    if ((io->rd32(ctx, MT6895_HZ_BLK_MUTEX1, MT6895_DISP_MUTEX0_CTL) & 0x3fu) != 0u) {
        io->wr32(ctx, MT6895_HZ_BLK_MUTEX1, MT6895_DISP_MUTEX0_EN, 1u);
    }
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, MT6895_DSI_START_EN);
}

/*
 * Stock mediatek-drm.ko mtk_dsi_io_cmd "change HFP" (0xa4298 -> 0xa4a98 -> 0xa4ac8 -> 0xa5020..0xa5108):
 * stop VDO mode cleanly at VBLANK -> write DSI_VFP_NL + DSI_HFP_WC -> transmit 5 DFPS DCS commands
 * via DSI_CMDQ0 (+0xd00) -> restore VDO mode + dual-pipe MUTEX0_EN -> restart DSI0.
 */
static bool
io_commit_cmdq_stop_vdo(const mt6895_disp_hz_io_t *io, void *ctx, mt6895_disp_hz_hw_ctx_t *hw,
                        const mt6895_csot_l16_mode_t *m)
{
    const uint8_t seq[5][2] = {
        { 0xffu, 0x25u },
        { 0xfbu, 0x01u },
        { 0x18u, m->ddic_reg18 },
        { 0xffu, 0x10u },
        { 0xfbu, 0x01u },
    };
    uint32_t saved_mode = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_MODE_CTRL);
    if ((saved_mode & 0x3u) == 0u) {
        return false;
    }

    (void)io_wait_active_then_vblank(io, ctx, hw->vact, 30000u);

    /* mtk_dsi_stop_vdo_mode (0x93938): DSI_MODE_CTRL=0, DSI_START=0, poll DSI_BUSY==0 */
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_MODE_CTRL, 0u);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, 0u);
    if (!io_dsi_poll_idle(io, ctx, 25000u)) {
        hw->busy_timeouts++;
        io_dsi_restore_vdo(io, ctx, saved_mode);
        return false;
    }

    /* Latch VFP_NL and HFP_WC while DSI0 is stopped & idle in CMD mode */
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL, m->vfp_nl);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_HFP_WC, m->hfp_wc);

    bool dcs_ok = true;
    for (unsigned i = 0; i < 5u; i++) {
        if (!io_dsi_send_cmdq_dcs2(io, ctx, seq[i][0], seq[i][1], hw)) {
            if (i >= 2u) hw->cur_ddic18 = 0xffu; /* unknown DDIC state -> force full DCS rollback */
            dcs_ok = false;
            break;
        }
    }

    /* Always restore VDO mode even if a DCS packet timed out so the display never stays halted */
    io_dsi_restore_vdo(io, ctx, saved_mode);
    if (!dcs_ok) {
        return false;
    }

    uint32_t rb_vfp = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL);
    uint32_t rb_hfp = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_HFP_WC);
    if (rb_vfp != m->vfp_nl || rb_hfp != m->hfp_wc) {
        return false;
    }
    hw->cur_vfp = m->vfp_nl;
    hw->cur_hfp = m->hfp_wc;
    hw->cur_ddic18 = m->ddic_reg18;
    hw->cmdq_commits++;
    hw->last_path = MT6895_HZ_PATH_CMDQ_STOPVDO;
    return true;
}

/*
 * Alternate path (disp_hz_hw=2): Video-Mode VFP DCS via DSI_VM_CMD_CON (+0x200) with strict
 * VM_CMD_DONE (DSI_INTSTA bit 5) polling, W0C clear, and same-VFP HFP_WC/VFP_NL commit right
 * after the {0x18, reg18_val} command completes.
 */
static bool
io_dsi_send_vm_dcs2_sync(const mt6895_disp_hz_io_t *io, void *ctx, mt6895_disp_hz_hw_ctx_t *hw,
                         uint8_t d0, uint8_t d1,
                         bool latch_porch_on_done, uint32_t vfp_nl, uint32_t hfp_wc)
{
    /* Wait for active scan before arming VM_CMD so it always fires cleanly in the next VFP */
    (void)io_wait_active_scan(io, ctx, hw->vact, 25000u);

    /* W0C clear ONLY bit 5 (VM_CMD_DONE_INT_FLAG) before starting VM command */
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_INTSTA, ~MT6895_DSI_INT_VM_CMD_DONE);

    uint32_t vm_cmd = 0x21u | (0x15u << 8) | ((uint32_t)d0 << 16) | ((uint32_t)d1 << 24);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VM_CMD_CON, vm_cmd);

    uint32_t st = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, st & ~MT6895_DSI_START_VM_CMD);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, st | MT6895_DSI_START_VM_CMD);

    bool done = false;
    for (uint32_t t = 0; t <= 30000u; t += 25u) {
        uint32_t intsta = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_INTSTA);
        if ((intsta & MT6895_DSI_INT_VM_CMD_DONE) != 0u) {
            done = true;
            break;
        }
        io->udelay(ctx, 25u);
    }

    if (done && latch_porch_on_done) {
        /* Commit VFP_NL + HFP_WC immediately inside the exact same VFP where DDIC latched reg 0x18 */
        io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL, vfp_nl);
        io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_HFP_WC, hfp_wc);
    }

    /* Disarm VM_CMD and clear VM_CMD_DONE so it never retransmits on subsequent frames */
    st = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_START, st & ~MT6895_DSI_START_VM_CMD);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VM_CMD_CON, 0u);
    io->wr32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_INTSTA, ~MT6895_DSI_INT_VM_CMD_DONE);

    if (!done) {
        hw->vm_done_timeouts++;
    }
    return done;
}

static bool
io_commit_vm_sync(const mt6895_disp_hz_io_t *io, void *ctx, mt6895_disp_hz_hw_ctx_t *hw,
                  const mt6895_csot_l16_mode_t *m)
{
    const uint8_t seq[5][2] = {
        { 0xffu, 0x25u },
        { 0xfbu, 0x01u },
        { 0x18u, m->ddic_reg18 },
        { 0xffu, 0x10u },
        { 0xfbu, 0x01u },
    };
    for (unsigned i = 0; i < 5u; i++) {
        bool latch_now = (i == 2u);
        if (!io_dsi_send_vm_dcs2_sync(io, ctx, hw, seq[i][0], seq[i][1],
                                      latch_now, m->vfp_nl, m->hfp_wc)) {
            if (i >= 2u) hw->cur_ddic18 = 0xffu; /* unknown DDIC state -> force full DCS rollback */
            return false;
        }
    }
    uint32_t rb_vfp = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL);
    uint32_t rb_hfp = io->rd32(ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_HFP_WC);
    if (rb_vfp != m->vfp_nl || rb_hfp != m->hfp_wc) {
        return false;
    }
    hw->cur_vfp = m->vfp_nl;
    hw->cur_hfp = m->hfp_wc;
    hw->cur_ddic18 = m->ddic_reg18;
    hw->vm_commits++;
    hw->last_path = MT6895_HZ_PATH_VM_SYNC;
    return true;
}

bool
mt6895_disp_hz_commit_csot_io(const mt6895_disp_hz_io_t *io, void *io_ctx,
                              mt6895_disp_hz_hw_ctx_t *hw,
                              uint32_t target_hz, uint32_t hw_mode)
{
    if (!io || !io->rd32 || !io->wr32 || !io->udelay || !hw || hw->vact == 0u) {
        return false;
    }
    const mt6895_csot_l16_mode_t *m = mt6895_disp_hz_csot_mode(target_hz);
    if (!m) return false;
    if (hw_mode == MT6895_HZ_HW_OFF) {
        hw->last_path = MT6895_HZ_PATH_NONE;
        return true;
    }

    /* Fast path: when HFP_WC and DDIC 0x18 are unchanged (e.g. 60 <-> 90 Hz), update VFP_NL in VBLANK */
    if (m->hfp_wc == hw->cur_hfp && m->ddic_reg18 == hw->cur_ddic18) {
        (void)io_wait_vblank(io, io_ctx, hw->vact, 25000u);
        io->wr32(io_ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL, m->vfp_nl);
        uint32_t rb_vfp = io->rd32(io_ctx, MT6895_HZ_BLK_DSI0, MT6895_DSI_VFP_NL);
        if (rb_vfp != m->vfp_nl) {
            return false;
        }
        hw->cur_vfp = m->vfp_nl;
        hw->vfp_fast_commits++;
        hw->last_path = MT6895_HZ_PATH_VFP_FAST;
        return true;
    }

    if (hw_mode == MT6895_HZ_HW_VM) {
        return io_commit_vm_sync(io, io_ctx, hw, m);
    }
    return io_commit_cmdq_stop_vdo(io, io_ctx, hw, m);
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

static vm_offset_t gHzSpmVa, gHzDsi0Va, gHzRdma0Va, gHzDvfsrcVa, gHzMutex0Va, gHzMutex1Va;
static bool gHzHwReady;
static mt6895_disp_hz_state_t gHzState;
static mt6895_disp_hz_hw_ctx_t gHzHwCtx;
static uint32_t gHzBootVact, gHzBootVsa, gHzBootVbp, gHzBootVfp, gHzBootHfp;
static uint32_t gHzLastMeasX10;
static uint32_t gHzHwEnable = MT6895_HZ_HW_CMDQ; /* 1 = stock stop-VDO CMDQ, 2 = VM_CMD+DONE, 0 = model+FB */
static int32_t  gHzTestTempMc = 35000;           /* mC; thermal refresh clamping disabled by policy */

static uint32_t
hz_kern_rd32(void *ctx, uint32_t block, uint32_t off)
{
    (void)ctx;
    vm_offset_t base = 0;
    switch (block) {
    case MT6895_HZ_BLK_DSI0:   base = gHzDsi0Va; break;
    case MT6895_HZ_BLK_RDMA0:  base = gHzRdma0Va; break;
    case MT6895_HZ_BLK_MUTEX0: base = gHzMutex0Va; break;
    case MT6895_HZ_BLK_MUTEX1: base = gHzMutex1Va; break;
    default: return 0u;
    }
    return base ? hz_rd32(base, off) : 0u;
}

static void
hz_kern_wr32(void *ctx, uint32_t block, uint32_t off, uint32_t val)
{
    (void)ctx;
    vm_offset_t base = 0;
    switch (block) {
    case MT6895_HZ_BLK_DSI0:   base = gHzDsi0Va; break;
    case MT6895_HZ_BLK_RDMA0:  base = gHzRdma0Va; break;
    case MT6895_HZ_BLK_MUTEX0: base = gHzMutex0Va; break;
    case MT6895_HZ_BLK_MUTEX1: base = gHzMutex1Va; break;
    default: return;
    }
    if (base) {
        hz_wr32(base, off, val);
    }
}

static void
hz_kern_udelay(void *ctx, uint32_t usec)
{
    (void)ctx;
    delay((int)usec);
}

static const mt6895_disp_hz_io_t gHzKernIo = {
    .rd32   = hz_kern_rd32,
    .wr32   = hz_kern_wr32,
    .udelay = hz_kern_udelay,
};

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
    if (!gHzDsi0Va)   gHzDsi0Va   = ml_io_map(MT6895_DSI0_BASE, 0x1000u);
    if (!gHzRdma0Va)  gHzRdma0Va  = ml_io_map(MT6895_RDMA0_BASE, 0x1000u);
    if (!gHzMutex0Va) gHzMutex0Va = ml_io_map(MT6895_DISP_MUTEX0_BASE, 0x1000u);
    if (!gHzMutex1Va) gHzMutex1Va = ml_io_map(MT6895_DISP1_MUTEX0_BASE, 0x1000u);
    if (!gHzDsi0Va || !gHzRdma0Va || !gHzMutex0Va) return false;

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
    memset(&gHzHwCtx, 0, sizeof(gHzHwCtx));
    gHzHwCtx.vact = vact;
    gHzHwCtx.cur_vfp = vfp;
    gHzHwCtx.cur_hfp = hfp;
    gHzHwCtx.cur_ddic18 = 0x22u;
    /* Virtual 144Hz-base 60Hz vfp (3620 lines, from ext_params_144hz) lets mt6895_disp_hz_plan cover 60..144 */
    (void)mt6895_disp_hz_init(&gHzState, vact, vsa ? vsa : 8u, vbp ? vbp : 12u, 3620u, MT6895_HZ_60);
    gHzHwReady = true;
    return true;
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
        uint32_t y = hz_rd32(gHzRdma0Va, MT6895_RDMA_IN_P_CNT) & 0x1fffu;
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
    if (!gHzHwReady || !mt6895_disp_hz_csot_mode(eff_hz)) return false;
    uint32_t hw_mode = gHzHwEnable;
    if (hw_mode == MT6895_HZ_HW_OFF) return true;

    /* Check DVFSRC bandwidth floor before stepping above 60 Hz */
    uint32_t opp_need = opp_floor_for_hz(eff_hz);
    uint32_t hw_opp = hz_read_dvfsrc_hw_opp();
    if (eff_hz > MT6895_HZ_60 && hw_opp < opp_need) {
        return false;
    }

    /* Refresh cur_vfp/cur_hfp from live DSI0 registers before choosing fast vs HFP path */
    gHzHwCtx.cur_vfp = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
    gHzHwCtx.cur_hfp = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);

    if (!mt6895_disp_hz_commit_csot_io(&gHzKernIo, NULL, &gHzHwCtx, eff_hz, hw_mode)) {
        goto rollback;
    }

    /* Verify live RDMA0 scanout is alive after porch switch (~180ms window) */
    uint32_t meas = hz_measure_rdma0_x10(180u);
    gHzLastMeasX10 = meas;
    if (meas < 250u || meas > 1650u) {
        goto rollback;
    }
    return true;

rollback:
    /* Restore LK boot 60 Hz state (ddic_reg18=0x22, boot VFP/HFP) safely */
    gHzHwCtx.cur_vfp = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
    gHzHwCtx.cur_hfp = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);
    if (!mt6895_disp_hz_commit_csot_io(&gHzKernIo, NULL, &gHzHwCtx, MT6895_HZ_60, hw_mode)) {
        (void)io_wait_vblank(&gHzKernIo, NULL, gHzBootVact, 25000u);
        hz_wr32(gHzDsi0Va, MT6895_DSI_VFP_NL, gHzBootVfp);
        hz_wr32(gHzDsi0Va, MT6895_DSI_HFP_WC, gHzBootHfp);
        gHzHwCtx.cur_vfp = gHzBootVfp;
        gHzHwCtx.cur_hfp = gHzBootHfp;
    }
    gHzLastMeasX10 = hz_measure_rdma0_x10(150u);
    return false;
}

/*
 * Boot-time 3-layer refresh sync (DSI0 hardware == kern.hakios.display_hz == kern.hakios.fb_hz):
 * Called right after DVFSRC/SMI QoS/OVL L1 setup during boot so boot-args fb_hz=144 matches
 * physical CSOT DSI0 and Settings UI from the very first frame (no boot 60-vs-144 desync).
 */
void
hakios_disp_hz_boot_sync(void)
{
    if (!hz_hw_ensure_init()) {
        printf("disp_hz: boot_sync skipped (hw not ready)\n");
        return;
    }
    uint32_t boot_fb_hz = hakios_fb_get_refresh_hz();
    if (!mt6895_disp_hz_is_supported(boot_fb_hz)) {
        boot_fb_hz = MT6895_HZ_60;
    }
    if (boot_fb_hz == gHzState.active_hz) {
        hakios_fb_set_refresh_hz(gHzState.active_hz);
        printf("disp_hz: boot_sync already aligned at %u Hz\n", gHzState.active_hz);
        return;
    }
    bool hw_ok = hz_hw_commit_csot(boot_fb_hz);
    (void)mt6895_disp_hz_apply(&gHzState, boot_fb_hz, gHzTestTempMc, hw_ok);
    hakios_fb_set_refresh_hz(gHzState.active_hz);
    printf("disp_hz: boot_sync target=%u -> active=%u fb_hz=%u ok=%d meas=%u.%uHz\n",
        boot_fb_hz, gHzState.active_hz, hakios_fb_get_refresh_hz(), (int)hw_ok,
        gHzLastMeasX10 / 10u, gHzLastMeasX10 % 10u);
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
    uint32_t eff = val;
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
fb_hz_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    uint32_t cur = hakios_fb_get_refresh_hz();
    return SYSCTL_OUT(req, &cur, sizeof(cur));
}

static int
disp_hz_diag_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    /* Offline Wave 32 state-machine self-test (60/90/120/144 + no-thermal-clamp + rollback + invalid) */
    mt6895_disp_hz_state_t st;
    int r0 = mt6895_disp_hz_init(&st, 2460u, 8u, 12u, 3620u, MT6895_HZ_60);
    int r90 = mt6895_disp_hz_apply(&st, MT6895_HZ_90, 35000, true);
    int r120 = mt6895_disp_hz_apply(&st, MT6895_HZ_120, 35000, true);
    int r144 = mt6895_disp_hz_apply(&st, MT6895_HZ_144, 35000, true);
    uint32_t opp144 = st.active_timing.min_dvfsrc_opp;
    bool ult144 = st.active_timing.require_disp_ultra;
    int rhot = mt6895_disp_hz_apply(&st, MT6895_HZ_144, 85000, true);
    bool hot_ok = (rhot == 0 && st.active_hz == MT6895_HZ_144 && !st.thermal_clamped);
    int rrb = mt6895_disp_hz_apply(&st, MT6895_HZ_120, 35000, false);
    bool rb_ok = (rrb == -3 && st.active_hz == MT6895_HZ_60 && st.rollback_count == 1u);
    int rinv = mt6895_disp_hz_apply(&st, 75u, 35000, true);
    bool model_ok = (r0 == 0 && r90 == 0 && r120 == 0 && r144 == 0 &&
                     opp144 == 6u && ult144 && hot_ok && rb_ok && rinv == -1);

    bool hw = hz_hw_ensure_init();
    uint32_t vact = 0, vsa = 0, vbp = 0, vfp = 0, hsa = 0, hbp = 0, hfp = 0, mode = 0, vm = 0, intsta = 0;
    uint32_t meas = 0, hw_opp = 0;
    if (hw) {
        mode   = hz_rd32(gHzDsi0Va, MT6895_DSI_MODE_CTRL);
        intsta = hz_rd32(gHzDsi0Va, MT6895_DSI_INTSTA);
        vsa    = hz_rd32(gHzDsi0Va, MT6895_DSI_VSA_NL);
        vbp    = hz_rd32(gHzDsi0Va, MT6895_DSI_VBP_NL);
        vfp    = hz_rd32(gHzDsi0Va, MT6895_DSI_VFP_NL);
        vact   = hz_rd32(gHzDsi0Va, MT6895_DSI_VACT_NL);
        hsa    = hz_rd32(gHzDsi0Va, MT6895_DSI_HSA_WC);
        hbp    = hz_rd32(gHzDsi0Va, MT6895_DSI_HBP_WC);
        hfp    = hz_rd32(gHzDsi0Va, MT6895_DSI_HFP_WC);
        vm     = hz_rd32(gHzDsi0Va, MT6895_DSI_VM_CMD_CON);
        hw_opp = hz_read_dvfsrc_hw_opp();
        meas   = hz_measure_rdma0_x10(200u);
        gHzLastMeasX10 = meas;
    }

    char buf[640];
    snprintf(buf, sizeof(buf),
        "disp_hz: model_ok=%d(opp144=%u hot=%d rb=%d inv=%d) hw=%d hw_mode=%u panel=csot_l16_42_02_0a "
        "active=%u target=%u fb_hz=%u meas=%u.%uHz therm_mc=%d clamp=%d sw=%u rb=%u "
        "path=%u(vfp=%u cmdq=%u vm=%u busy_to=%u vm_to=%u) "
        "dsi0=(mode=%u int=0x%x vact=%u vsa=%u vbp=%u vfp=0x%x(%u) hsa=0x%x hbp=0x%x hfp=0x%x(%u) vm=0x%x ddic18=0x%02x) dvfsrc_opp=%u",
        (int)model_ok, opp144, (int)hot_ok, (int)rb_ok, rinv, (int)hw, gHzHwEnable,
        gHzState.active_hz, gHzState.user_target_hz, hakios_fb_get_refresh_hz(),
        meas / 10u, meas % 10u, gHzTestTempMc, (int)gHzState.thermal_clamped,
        gHzState.switch_count, gHzState.rollback_count,
        gHzHwCtx.last_path, gHzHwCtx.vfp_fast_commits, gHzHwCtx.cmdq_commits, gHzHwCtx.vm_commits,
        gHzHwCtx.busy_timeouts, gHzHwCtx.vm_done_timeouts,
        mode, intsta, vact, vsa, vbp, vfp, vfp, hsa, hbp, hfp, hfp, vm, (unsigned)gHzHwCtx.cur_ddic18, hw_opp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, display_hz,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
    NULL, 0, display_hz_sysctl, "I", "MT6895 CSOT dynamic display refresh rate (60/90/120/144 Hz)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_hz,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_hz_sysctl, "I", "Active MiniIOMobileFramebuffer refresh rate (Hz)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_hz,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_hz_diag_sysctl, "A", "MT6895 Wave32 dynamic refresh rate self-test and live DSI0 readout");
SYSCTL_INT(_kern_hakios, OID_AUTO, disp_hz_hw, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gHzHwEnable, 0, "DSI0 hardware commit mode (0=off, 1=stock stop-VDO CMDQ, 2=VM_CMD+DONE)");
SYSCTL_INT(_kern_hakios, OID_AUTO, disp_hz_temp_mc, CTLFLAG_RW | CTLFLAG_LOCKED,
    &gHzTestTempMc, 0, "SoC temperature (mC, telemetry only; thermal refresh clamp disabled)");
#endif
