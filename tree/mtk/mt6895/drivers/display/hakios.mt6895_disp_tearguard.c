#include "hakios.mt6895_disp_tearguard.h"
#include "hakios.mt6895_disp_vpll.h"

void hakios_tearguard_init(hk_disp_tearguard_t *tg) {
    if (!tg) return;
    for (uint32_t i = 0; i < sizeof(*tg); i++) ((uint8_t *)tg)[i] = 0u;
    tg->buf_pa[0] = HK_TG_BUF_A_PA;
    tg->buf_pa[1] = HK_TG_BUF_B_PA;
    tg->state = HK_TG_STATE_DISABLED;
}

bool hakios_tearguard_verify_ro_prereq(hk_disp_tearguard_t *tg,
                                       uint32_t larb0_nonsec, uint32_t larb20_nonsec,
                                       uint32_t ovl4_addr, uint32_t ovl6_addr,
                                       uint32_t ovl4_msb, uint32_t ovl6_msb) {
    if (!tg) return false;
    tg->disp_hz_clamp = 0u;
    bool mmu_off = ((larb0_nonsec & HK_TG_LARB_MMU_EN_BIT) == 0u) &&
                   ((larb20_nonsec & HK_TG_LARB_MMU_EN_BIT) == 0u);
    bool addrs_match = (ovl4_addr == HK_TG_BUF_A_PA) && (ovl6_addr == (HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF));
    bool msb_zero = ((ovl4_msb & 0xFu) == 0u) && ((ovl6_msb & 0xFu) == 0u);
    if (mmu_off && addrs_match && msb_zero) { tg->mmu_identity_ok = true; tg->state = HK_TG_STATE_IDLE; return true; }
    tg->mmu_identity_ok = false; tg->state = HK_TG_STATE_DISABLED;
    return false;
}

uint8_t hakios_tearguard_back_idx(const hk_disp_tearguard_t *tg) {
    return tg ? (uint8_t)(tg->front_idx ^ 1u) : 0u;
}

bool hakios_tearguard_in_common_window(uint32_t dsi0_vfp_reg, uint32_t ovl4_dbg, uint32_t ovl6_dbg) {
    return ((dsi0_vfp_reg & HK_TG_DSI0_VFP_BIT) != 0u) &&
           ((ovl4_dbg & HK_TG_OVL_WAIT_SOF_MASK) == HK_TG_OVL_WAIT_SOF_VAL) &&
           ((ovl6_dbg & HK_TG_OVL_WAIT_SOF_MASK) == HK_TG_OVL_WAIT_SOF_VAL);
}

bool hakios_tearguard_queue_flip(hk_disp_tearguard_t *tg, uint8_t target_idx) {
    if (!tg || tg->state != HK_TG_STATE_IDLE || target_idx > 1u || target_idx == tg->front_idx) return false;
    tg->pending_idx = target_idx;
    tg->state = HK_TG_STATE_PENDING_WINDOW;
    return true;
}

bool hakios_tearguard_try_commit(hk_disp_tearguard_t *tg, uint32_t dsi0_vfp_reg,
                                 uint32_t ovl4_dbg, uint32_t ovl6_dbg,
                                 bool use_gce_cmdq, hk_tg_flip_pkt_t *pkt) {
    if (!tg || !pkt || tg->state != HK_TG_STATE_PENDING_WINDOW) return false;
    for (uint32_t i = 0; i < sizeof(*pkt); i++) ((uint8_t *)pkt)[i] = 0u;
    if (!use_gce_cmdq && !hakios_tearguard_in_common_window(dsi0_vfp_reg, ovl4_dbg, ovl6_dbg)) {
        tg->missed_windows++; return false;
    }
    uint32_t base = tg->buf_pa[tg->pending_idx];
    pkt->gce_wait_event = use_gce_cmdq ? HK_TG_GCE_EVT_DSI0_EOF : 0u;
    pkt->op_count = 2u;
    pkt->ops[0].addr = HK_TG_OVL4_L0_ADDR; pkt->ops[0].val = base;
    pkt->ops[1].addr = HK_TG_OVL6_L0_ADDR; pkt->ops[1].val = base + HK_TG_RIGHT_OFF;
    pkt->use_abs_fallback_right = use_gce_cmdq;
    pkt->commit_allowed = tg->write_unlocked;
    tg->state = HK_TG_STATE_WAIT_SOF_ACK; tg->flips_committed++; tg->disp_hz_clamp = 0u;
    return true;
}

bool hakios_tearguard_on_sof_ack(hk_disp_tearguard_t *tg, bool ovl4_acked, bool ovl6_acked, bool underrun) {
    if (!tg || tg->state != HK_TG_STATE_WAIT_SOF_ACK) return false;
    if (underrun) { tg->underruns++; tg->state = HK_TG_STATE_FROZEN_FAULT; return false; }
    if (!(ovl4_acked && ovl6_acked)) return false;
    tg->front_idx = tg->pending_idx; tg->state = HK_TG_STATE_IDLE; tg->flips_retired++;
    return true;
}

void hakios_tearguard_on_timeout(hk_disp_tearguard_t *tg) {
    if (!tg) return;
    tg->timeouts++; tg->state = HK_TG_STATE_FROZEN_FAULT;
}

bool hakios_tearguard_recover_to_a(hk_disp_tearguard_t *tg, uint32_t dsi0_vfp_reg,
                                   uint32_t ovl4_dbg, uint32_t ovl6_dbg, hk_tg_flip_pkt_t *pkt) {
    if (!tg || !pkt || tg->state != HK_TG_STATE_FROZEN_FAULT) return false;
    if (!hakios_tearguard_in_common_window(dsi0_vfp_reg, ovl4_dbg, ovl6_dbg)) return false;
    pkt->gce_wait_event = 0u; pkt->op_count = 2u;
    pkt->ops[0].addr = HK_TG_OVL4_L0_ADDR; pkt->ops[0].val = HK_TG_BUF_A_PA;
    pkt->ops[1].addr = HK_TG_OVL6_L0_ADDR; pkt->ops[1].val = HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF;
    pkt->use_abs_fallback_right = false; pkt->commit_allowed = tg->write_unlocked;
    tg->front_idx = 0u; tg->pending_idx = 0u; tg->state = HK_TG_STATE_IDLE;
    return true;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_types.h>
#include <sys/sysctl.h>

extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);

#define HK_TG_WIMG_WCOMB 0x6u /* VM_MEM_NOT_CACHEABLE | VM_MEM_COHERENT */

static inline uint32_t tg_rd32(vm_offset_t va, uint32_t off) {
    return *(const volatile uint32_t *)(va + off);
}

static inline void tg_wr32(vm_offset_t va, uint32_t off, uint32_t val) {
    *(volatile uint32_t *)(va + off) = val;
}

static inline uint64_t tg_ticks_to_us(uint64_t ticks) {
    uint64_t ns = 0ull;
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns / 1000ull;
}

static inline uint64_t tg_now_us(void) {
    return tg_ticks_to_us(mach_absolute_time());
}

static vm_offset_t gTgOvl0Va, gTgOvl1Va, gTgOvl4Va, gTgOvl6Va, gTgDsi0Va, gTgRdma0Va, gTgRdma2Va;
static vm_offset_t gTgMmsys0Va, gTgMmsys1Va, gTgMipiTxVa, gTgPostmask0Va, gTgPostmask1Va;
static uint32_t    gTgStockFixLevel;
static bool        gTgStockSaved;
static uint32_t    gTgOrigRdma0[12], gTgOrigRdma2[12];
static uint32_t    gTgOrigOvl0Src, gTgOrigOvl1Src;
static uint32_t    gTgOrigMm0F4, gTgOrigMm0400, gTgOrigMm1F4, gTgOrigMm1400;

static const uint32_t gTgRdmaOffs[12] = {
    0x030u, 0x034u, 0x03cu, 0x040u, 0x0a8u, 0x0acu,
    0x0d0u, 0x0d4u, 0x0d8u, 0x0dcu, 0x0e8u, 0x01cu
};
/* Exact 144 Hz RDMA0/2 golden values dumped live from Stock HyperOS 2 on this xaga */
static const uint32_t gTgStockRdma144[12] = {
    0x848e0461u, 0x04610408u, 0x00000100u, 0x0f300000u,
    0x0f2f04e8u, 0x04620461u, 0x05410515u, 0x051504bbu,
    0x04bb04bbu, 0x05150515u, 0x021a01eeu, 0x000008a6u
};

static bool tg_ensure_mmio(void);

uint32_t
hakios_tearguard_get_stock_fix_level(void)
{
    return __atomic_load_n(&gTgStockFixLevel, __ATOMIC_RELAXED);
}

void
hakios_tearguard_apply_stock_rdma_golden(void)
{
    if (!tg_ensure_mmio() || !gTgRdma0Va || !gTgRdma2Va) {
        return;
    }
    if (!gTgStockSaved) {
        for (unsigned i = 0; i < 12u; i++) {
            gTgOrigRdma0[i] = tg_rd32(gTgRdma0Va, gTgRdmaOffs[i]);
            gTgOrigRdma2[i] = tg_rd32(gTgRdma2Va, gTgRdmaOffs[i]);
        }
        gTgOrigOvl0Src = tg_rd32(gTgOvl0Va, 0x02cu);
        gTgOrigOvl1Src = tg_rd32(gTgOvl1Va, 0x02cu);
        if (!gTgMmsys0Va) gTgMmsys0Va = ml_io_map(0x14000000ULL, 0x1000u);
        if (!gTgMmsys1Va) gTgMmsys1Va = ml_io_map(0x14400000ULL, 0x1000u);
        if (gTgMmsys0Va) {
            gTgOrigMm0F4  = tg_rd32(gTgMmsys0Va, 0x0f4u);
            gTgOrigMm0400 = tg_rd32(gTgMmsys0Va, 0x400u);
        }
        if (gTgMmsys1Va) {
            gTgOrigMm1F4  = tg_rd32(gTgMmsys1Va, 0x0f4u);
            gTgOrigMm1400 = tg_rd32(gTgMmsys1Va, 0x400u);
        }
        gTgStockSaved = true;
    }
    /* Synchronize to fresh VFP+WAIT_SOF window before committing 144Hz Stock RDMA0/2 golden table */
    uint64_t dl = tg_now_us() + 40000ull;
    while (tg_now_us() < dl && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }
    while (tg_now_us() < dl) {
        uint32_t s = tg_rd32(gTgDsi0Va, 0x164u);
        uint32_t d4 = tg_rd32(gTgOvl4Va, 0x240u);
        uint32_t d6 = tg_rd32(gTgOvl6Va, 0x240u);
        if (hakios_tearguard_in_common_window(s, d4, d6)) {
            break;
        }
        __asm__ volatile ("yield" ::: "memory");
    }
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    for (unsigned i = 0; i < 12u; i++) {
        tg_wr32(gTgRdma0Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
        tg_wr32(gTgRdma2Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    (void)ml_set_interrupts_enabled(irq);
    __atomic_store_n(&gTgStockFixLevel, 1u, __ATOMIC_RELAXED);
    printf("disp_rdma_golden: stock 144Hz RDMA0/2 golden applied (fc=0x%x g0=0x%x g1=0x%x g2=0x%x tar=0x%x)\n",
        tg_rd32(gTgRdma0Va, 0x040u), tg_rd32(gTgRdma0Va, 0x030u),
        tg_rd32(gTgRdma0Va, 0x034u), tg_rd32(gTgRdma0Va, 0x03cu),
        tg_rd32(gTgRdma0Va, 0x01cu));
}

void
hakios_tearguard_quiesce_stock_rdma_golden(void)
{
    if (!gTgStockSaved || !gTgRdma0Va || !gTgRdma2Va) {
        return;
    }
    uint32_t lvl = __atomic_load_n(&gTgStockFixLevel, __ATOMIC_RELAXED);
    if (lvl == 0u) {
        return;
    }
    if (lvl >= 2u) {
        if (gTgMmsys1Va) {
            tg_wr32(gTgMmsys1Va, 0x400u, gTgOrigMm1400);
            tg_wr32(gTgMmsys1Va, 0x0f4u, gTgOrigMm1F4);
        }
        if (gTgMmsys0Va) {
            tg_wr32(gTgMmsys0Va, 0x400u, gTgOrigMm0400);
            tg_wr32(gTgMmsys0Va, 0x0f4u, gTgOrigMm0F4);
        }
        if (gTgOvl0Va) tg_wr32(gTgOvl0Va, 0x02cu, gTgOrigOvl0Src);
        if (gTgOvl1Va) tg_wr32(gTgOvl1Va, 0x02cu, gTgOrigOvl1Src);
    }
    for (unsigned i = 0; i < 12u; i++) {
        tg_wr32(gTgRdma0Va, gTgRdmaOffs[i], gTgOrigRdma0[i]);
        tg_wr32(gTgRdma2Va, gTgRdmaOffs[i], gTgOrigRdma2[i]);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    __atomic_store_n(&gTgStockFixLevel, 0u, __ATOMIC_RELAXED);
}
static uint32_t    gTgLastP1Green, gTgLastCommonHits, gTgLastCommonMinUs;

/* Phase 3 live IOMobileFramebuffer TearGuard state (writable __DATA,__bss) */
static uint32_t    gTgP3Active;
static uint32_t    gTgP3Front;
static uint32_t    gTgP3Flips;
static uint32_t    gTgP3InWin;
static uint32_t    gTgP3OutWin;
static uint32_t    gTgP3Timeouts;
static uint32_t    gTgP3ModeSkip;
static uint32_t    gTgP3WrMinUs;
static uint32_t    gTgP3WrMaxUs;
static uint64_t    gTgP3WrSumUs;
static uint32_t    gTgP3WaitMinUs;
static uint32_t    gTgP3WaitMaxUs;
static uint64_t    gTgP3WaitSumUs;
static uint64_t    gTgP3LastFlipUs;
static uint32_t    gTgP3BaseO4Ista;
static uint32_t    gTgP3BaseO6Ista;
static uint32_t    gTgP3BaseDsiIsta;
static uint32_t    gTgP3O4FifoMin;
static uint32_t    gTgP3O6FifoMin;
static uint32_t    gTgP3O4UrgHits;
static uint32_t    gTgP3O6UrgHits;
static uint32_t    gTgP3R0FfMin;
static uint32_t    gTgP3R2FfMin;
static uint32_t    gTgP3FallLatched;
static uint32_t    gTgP3FallMinUs;
static uint32_t    gTgP3FallMaxUs;
static uint64_t    gTgP3FallSumUs;
static uint32_t    gTgP3FallLastUs;
static uint32_t    gTgP3FallTimeouts;
static uint32_t    gTgFlipMode = 2u; /* 0=single-buf A only, 1=A/B SOF-latch, 2=A/B SOF-latch + RDMA0 y>=260 guard */

uint32_t
hakios_tearguard_get_flip_mode(void)
{
    return __atomic_load_n(&gTgFlipMode, __ATOMIC_RELAXED);
}

extern bool hakios_fb_tearguard_bench(uint32_t frames, uint32_t *done_out,
                                      uint32_t *in_win_out, uint32_t *wr_max_out,
                                      uint32_t *elapsed_us_out, uint32_t *ur_mask_out);
extern size_t hakios_fb_ab_check_format(char *buf, size_t sz);
extern size_t hakios_fb_top_audit_format(char *buf, size_t sz);
extern size_t hakios_fb_tl_trace_format(char *buf, size_t sz);
extern size_t hakios_fb_shift_catch_format(char *buf, size_t sz);
extern size_t hakios_fb_test_pattern_run(uint32_t mode, uint32_t frames, char *buf, size_t sz);
extern void hakios_fb_async_stats(uint32_t *enabled, uint32_t *submitted,
                                  uint32_t *coalesced, uint32_t *done,
                                  uint32_t *idle_syncs, uint32_t *copy_avg_us,
                                  uint32_t *copy_max_us);

static bool
tg_ensure_mmio(void)
{
    if (!gTgOvl0Va)  gTgOvl0Va  = ml_io_map(0x14002000ULL, 0x1000u);
    if (!gTgOvl1Va)  gTgOvl1Va  = ml_io_map(0x14402000ULL, 0x1000u);
    if (!gTgOvl4Va)  gTgOvl4Va  = ml_io_map(0x14004000ULL, 0x1000u);
    if (!gTgOvl6Va)  gTgOvl6Va  = ml_io_map(0x14404000ULL, 0x1000u);
    if (!gTgDsi0Va)  gTgDsi0Va  = ml_io_map(0x14017000ULL, 0x1000u);
    if (!gTgRdma0Va) gTgRdma0Va = ml_io_map(0x14006000ULL, 0x1000u);
    if (!gTgRdma2Va) gTgRdma2Va = ml_io_map(0x14406000ULL, 0x1000u);
    return gTgOvl0Va && gTgOvl1Va && gTgOvl4Va && gTgOvl6Va && gTgDsi0Va;
}

bool
hakios_tearguard_p3_attach(uint32_t buf_a_pa, uint32_t pitch,
                           uint32_t *buf_a_out, uint32_t *buf_b_out)
{
    if (!tg_ensure_mmio()) return false;
    if (buf_a_pa != HK_TG_BUF_A_PA || pitch != HK_TG_PITCH) return false;

    uint32_t ovl0_src  = tg_rd32(gTgOvl0Va, 0x02cu);
    uint32_t ovl1_src  = tg_rd32(gTgOvl1Va, 0x02cu);
    uint32_t ovl4_addr = tg_rd32(gTgOvl4Va, 0xf40u);
    uint32_t ovl6_addr = tg_rd32(gTgOvl6Va, 0xf40u);
    uint32_t ovl4_msb  = tg_rd32(gTgOvl4Va, 0xf4cu);
    uint32_t ovl6_msb  = tg_rd32(gTgOvl6Va, 0xf4cu);
    uint32_t ovl4_pit  = tg_rd32(gTgOvl4Va, 0x044u);
    uint32_t ovl6_pit  = tg_rd32(gTgOvl6Va, 0x044u);
    uint32_t dsi_mode  = tg_rd32(gTgDsi0Va, 0x014u);

    hk_disp_tearguard_t chk;
    hakios_tearguard_init(&chk);
    bool ok = hakios_tearguard_verify_ro_prereq(&chk, 0u, 0u,
                  ovl4_addr, ovl6_addr, ovl4_msb, ovl6_msb) &&
              (ovl0_src == 0u) && (ovl1_src == 0u) &&
              (ovl4_pit == HK_TG_PITCH) && (ovl6_pit == HK_TG_PITCH) &&
              ((dsi_mode & 3u) != 0u);
    if (!ok) return false;

    gTgP3BaseO4Ista  = tg_rd32(gTgOvl4Va, 0x008u);
    gTgP3BaseO6Ista  = tg_rd32(gTgOvl6Va, 0x008u);
    gTgP3BaseDsiIsta = tg_rd32(gTgDsi0Va, 0x00cu);
    gTgP3Front       = 0u;
    gTgP3Flips       = 0u;
    gTgP3InWin       = 0u;
    gTgP3OutWin      = 0u;
    gTgP3Timeouts    = 0u;
    gTgP3ModeSkip    = 0u;
    gTgP3WrMinUs     = 0xffffffffu;
    gTgP3WrMaxUs     = 0u;
    gTgP3WrSumUs     = 0ull;
    gTgP3WaitMinUs   = 0xffffffffu;
    gTgP3WaitMaxUs   = 0u;
    gTgP3WaitSumUs   = 0ull;
    gTgP3LastFlipUs  = 0ull;
    gTgP3O4FifoMin   = 0xffffffffu;
    gTgP3O6FifoMin   = 0xffffffffu;
    gTgP3O4UrgHits   = 0u;
    gTgP3O6UrgHits   = 0u;
    gTgP3R0FfMin     = 0xffffffffu;
    gTgP3R2FfMin     = 0xffffffffu;
    gTgP3FallLatched = 0u;
    gTgP3FallMinUs   = 0xffffffffu;
    gTgP3FallMaxUs   = 0u;
    gTgP3FallSumUs   = 0ull;
    gTgP3FallLastUs  = 0u;
    gTgP3FallTimeouts = 0u;
    gTgP3Active      = 1u;

    if (buf_a_out) *buf_a_out = HK_TG_BUF_A_PA;
    if (buf_b_out) *buf_b_out = HK_TG_BUF_B_PA;
    return true;
}

bool
hakios_tearguard_p3_flip(uint8_t target_idx, uint32_t timeout_us)
{
    if (!gTgP3Active || target_idx > 1u || !gTgOvl4Va || !gTgOvl6Va || !gTgDsi0Va) {
        return false;
    }

    const uint32_t target_l = (target_idx == 0u) ? HK_TG_BUF_A_PA : HK_TG_BUF_B_PA;
    const uint32_t target_r = target_l + HK_TG_RIGHT_OFF;
    const uint64_t t_enter  = tg_now_us();
    const uint64_t deadline = t_enter + (uint64_t)(timeout_us ? timeout_us : 35000u);

    /*
     * Always synchronize to a fresh VFP_PERIOD rising edge (0 -> 1) so we land within
     * the first few microseconds of the 160 us (144 Hz) / 5760 us (60 Hz) common window
     * and never straddle the trailing SOF edge (guarantees out_win == 0).
     * While waiting out an already-active VFP, spin for the first 250 us (covers all of
     * 144 Hz VFP without scheduler wakeup overshoot) before yielding on 60 Hz's 5.76 ms VFP.
     */
    if ((tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        const uint64_t vfp_spin_until = tg_now_us() + 250ull;
        while (tg_now_us() < deadline && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
            if (tg_now_us() < vfp_spin_until) {
                __asm__ volatile ("yield" ::: "memory");
            } else {
                delay_for_interval(150u, NSEC_PER_USEC);
            }
        }
    }

    bool saw_active = false;
    bool sampled_active = false;
    while (tg_now_us() < deadline) {
        uint32_t dsi_mode = tg_rd32(gTgDsi0Va, 0x014u);
        if ((dsi_mode & 3u) == 0u) {
            /* DSI0 temporarily stopped for CMDQ Hz switch; yield cleanly */
            gTgP3ModeSkip++;
            saw_active = false;
            delay_for_interval(1u, NSEC_PER_MSEC);
            continue;
        }

        uint32_t s164 = tg_rd32(gTgDsi0Va, 0x164u);
        if ((s164 & HK_TG_DSI0_VFP_BIT) == 0u) {
            if (!sampled_active) {
                /* Sample OVL4/OVL6 active-scanout FIFO fill & urgent symmetry once per flip (RO) */
                uint32_t o4_c0 = (tg_rd32(gTgOvl4Va, 0x0c0u) >> 16) & 0xfffu;
                uint32_t o6_c0 = (tg_rd32(gTgOvl6Va, 0x0c0u) >> 16) & 0xfffu;
                uint32_t o4_fl = tg_rd32(gTgOvl4Va, 0x240u);
                uint32_t o6_fl = tg_rd32(gTgOvl6Va, 0x240u);
                if (o4_c0 > 0u && o4_c0 < gTgP3O4FifoMin) gTgP3O4FifoMin = o4_c0;
                if (o6_c0 > 0u && o6_c0 < gTgP3O6FifoMin) gTgP3O6FifoMin = o6_c0;
                if ((o4_fl & 0x2000u) != 0u) gTgP3O4UrgHits++;
                if ((o6_fl & 0x2000u) != 0u) gTgP3O6UrgHits++;
                if (gTgRdma0Va != 0) {
                    uint32_t r0 = tg_rd32(gTgRdma0Va, 0x044u) & 0x3fffu;
                    if (r0 > 0u && r0 < gTgP3R0FfMin) gTgP3R0FfMin = r0;
                }
                if (gTgRdma2Va != 0) {
                    uint32_t r2 = tg_rd32(gTgRdma2Va, 0x044u) & 0x3fffu;
                    if (r2 > 0u && r2 < gTgP3R2FfMin) gTgP3R2FfMin = r2;
                }
                sampled_active = true;
            }
            saw_active = true;
            /*
             * Only yield while scanout is >1260 lines (>3.45 ms @ 144 Hz) away from VFP
             * and we haven't already waited past 6 ms, so XNU timer wakeup jitter (~1-2 ms)
             * can NEVER overshoot a 160 us 144 Hz VFP window.
             */
            if (gTgRdma0Va != 0 && (tg_now_us() - t_enter) < 6000ull) {
                uint32_t y = tg_rd32(gTgRdma0Va, 0x12cu) & 0x1fffu;
                if (y > 0u && y < 1200u) {
                    saw_active = false;
                    delay_for_interval(200u, NSEC_PER_USEC);
                    continue;
                }
            }
            __asm__ volatile ("yield" ::: "memory");
            continue;
        }

        if (!saw_active) {
            /* Woke up mid-VFP with unknown remaining margin: spin out to next clean active->VFP edge */
            __asm__ volatile ("yield" ::: "memory");
            continue;
        }

        uint32_t d4 = tg_rd32(gTgOvl4Va, 0x240u);
        uint32_t d6 = tg_rd32(gTgOvl6Va, 0x240u);
        if (hakios_tearguard_in_common_window(s164, d4, d6)) {
            boolean_t irq = ml_set_interrupts_enabled(FALSE);
            /* Re-verify after disabling IRQs so we never straddle the falling edge */
            uint32_t s164_c = tg_rd32(gTgDsi0Va, 0x164u);
            uint32_t d4_c   = tg_rd32(gTgOvl4Va, 0x240u);
            uint32_t d6_c   = tg_rd32(gTgOvl6Va, 0x240u);
            if (!hakios_tearguard_in_common_window(s164_c, d4_c, d6_c)) {
                (void)ml_set_interrupts_enabled(irq);
                saw_active = false;
                continue;
            }
            uint64_t t0 = tg_now_us();
            /* Wave 59: feed the exact VFP catch into the VSync PLL and allow at most one flip per beat. */
            (void)hakios_disp_vpll_live_feed(t0, false);
            if (!hakios_disp_vpll_live_try_flip(t0)) {
                (void)ml_set_interrupts_enabled(irq);
                saw_active = false;
                continue;
            }
            tg_wr32(gTgOvl4Va, 0xf40u, target_l);
            tg_wr32(gTgOvl6Va, 0xf40u, target_r);
            __asm__ volatile ("dsb sy" ::: "memory");
            uint64_t t1 = tg_now_us();
            uint32_t s164_a = tg_rd32(gTgDsi0Va, 0x164u);
            uint32_t d4_a   = tg_rd32(gTgOvl4Va, 0x240u);
            uint32_t d6_a   = tg_rd32(gTgOvl6Va, 0x240u);
            (void)ml_set_interrupts_enabled(irq);

            /*
             * Wave 56 SOF-Latch Guard: wait for DSI0 VFP_PERIOD falling edge (1 -> 0)
             * and OVL4/OVL6 exit from WAIT_SOF (2) so hardware has latched target_l/target_r
             * into active scanout and 100% released the previous front buffer BEFORE returning
             * to flipWorker(). Budget adapts to live DSI0 VFP_NL (+0x28) & HFP_WC (+0x58):
             *   144/120 Hz (vfp<=200, hfp<=600, VFP ~162..195 us) -> 600 us
             *   90 Hz      (vfp<=200, hfp>600,  VFP ~260 us)      -> 1500 us
             *   60 Hz      (vfp>200,  VFP ~5765 us)               -> 7500 us (yields 150 us)
             */
            uint32_t vfp_nl = tg_rd32(gTgDsi0Va, 0x028u);
            uint32_t hfp_wc = tg_rd32(gTgDsi0Va, 0x058u);
            bool slow_vfp = (vfp_nl > 200u);
            uint32_t fall_budget_us = slow_vfp ? 7500u : ((hfp_wc > 600u) ? 1500u : 600u);
            uint64_t t_fall0 = tg_now_us();
            uint64_t fall_deadline = t_fall0 + (uint64_t)fall_budget_us;
            bool fall_ok = false;
            bool fall_mode_skip = false;
            while (tg_now_us() < fall_deadline) {
                if ((tg_rd32(gTgDsi0Va, 0x014u) & 3u) == 0u) {
                    gTgP3ModeSkip++;
                    fall_mode_skip = true;
                    break;
                }
                uint32_t s_f  = tg_rd32(gTgDsi0Va, 0x164u);
                uint32_t d4_f = tg_rd32(gTgOvl4Va, 0x240u) & HK_TG_OVL_WAIT_SOF_MASK;
                uint32_t d6_f = tg_rd32(gTgOvl6Va, 0x240u) & HK_TG_OVL_WAIT_SOF_MASK;
                if ((s_f & HK_TG_DSI0_VFP_BIT) == 0u &&
                    d4_f != HK_TG_OVL_WAIT_SOF_VAL && d6_f != HK_TG_OVL_WAIT_SOF_VAL) {
                    fall_ok = true;
                    break;
                }
                uint64_t now_f = tg_now_us();
                if (slow_vfp && fall_deadline > now_f + 2200ull) {
                    delay_for_interval(150u, NSEC_PER_USEC);
                } else {
                    __asm__ volatile ("yield" ::: "memory");
                }
            }
            uint32_t fall_us = (uint32_t)(tg_now_us() - t_fall0);
            gTgP3FallLastUs = fall_us;
            if (fall_ok) {
                /*
                 * Mode 2 top-band scanout guard: wait until RDMA0 scanline y passes row 260
                 * on the newly latched buffer (<= 2.2 ms @ 60 Hz, ~0.7 ms @ 144 Hz) so OVL4/RDMA0
                 * is guaranteed clear of the top-left status bar before old front can be reused.
                 */
                if (__atomic_load_n(&gTgFlipMode, __ATOMIC_RELAXED) >= 2u && gTgRdma0Va != 0) {
                    uint64_t y_deadline = tg_now_us() + 2200ull;
                    while (tg_now_us() < y_deadline) {
                        uint32_t y_now = tg_rd32(gTgRdma0Va, 0x12cu) & 0x1fffu;
                        if (y_now >= 260u && y_now < 2400u) {
                            break;
                        }
                        __asm__ volatile ("yield" ::: "memory");
                    }
                }
                gTgP3FallLatched++;
                if (fall_us < gTgP3FallMinUs) gTgP3FallMinUs = fall_us;
                if (fall_us > gTgP3FallMaxUs) gTgP3FallMaxUs = fall_us;
                gTgP3FallSumUs += fall_us;
            } else if (!fall_mode_skip) {
                gTgP3FallTimeouts++;
            }

            bool still_in = hakios_tearguard_in_common_window(s164_a, d4_a, d6_a);
            uint32_t wr_us   = (uint32_t)(t1 - t0);
            uint32_t wait_us = (uint32_t)(t0 - t_enter);

            gTgP3Front      = target_idx;
            gTgP3LastFlipUs = t1;
            gTgP3Flips++;
            if (still_in) gTgP3InWin++; else gTgP3OutWin++;
            if (wr_us < gTgP3WrMinUs) gTgP3WrMinUs = wr_us;
            if (wr_us > gTgP3WrMaxUs) gTgP3WrMaxUs = wr_us;
            gTgP3WrSumUs += wr_us;
            if (wait_us < gTgP3WaitMinUs) gTgP3WaitMinUs = wait_us;
            if (wait_us > gTgP3WaitMaxUs) gTgP3WaitMaxUs = wait_us;
            gTgP3WaitSumUs += wait_us;
            return true;
        }
        __asm__ volatile ("yield" ::: "memory");
    }

    gTgP3Timeouts++;
    return false;
}

uint8_t
hakios_tearguard_p3_front(void)
{
    return (uint8_t)(gTgP3Front & 1u);
}

bool
hakios_tearguard_p3_is_active(void)
{
    return gTgP3Active != 0u;
}

void
hakios_tearguard_p3_snapshot_ovl(uint32_t *o4_addr, uint32_t *o6_addr,
                                 uint32_t *o4_ista, uint32_t *o6_ista,
                                 uint32_t *dsi_ista)
{
    if (!tg_ensure_mmio()) return;
    if (o4_addr)  *o4_addr  = tg_rd32(gTgOvl4Va, 0xf40u);
    if (o6_addr)  *o6_addr  = tg_rd32(gTgOvl6Va, 0xf40u);
    if (o4_ista)  *o4_ista  = tg_rd32(gTgOvl4Va, 0x008u);
    if (o6_ista)  *o6_ista  = tg_rd32(gTgOvl6Va, 0x008u);
    if (dsi_ista) *dsi_ista = tg_rd32(gTgDsi0Va, 0x00cu);
}

void
hakios_tearguard_p3_get_counts(uint32_t *flips, uint32_t *in_win,
                               uint32_t *out_win, uint32_t *timeouts,
                               uint32_t *wr_max_us)
{
    if (flips)     *flips     = gTgP3Flips;
    if (in_win)    *in_win    = gTgP3InWin;
    if (out_win)   *out_win   = gTgP3OutWin;
    if (timeouts)  *timeouts  = gTgP3Timeouts;
    if (wr_max_us) *wr_max_us = gTgP3WrMaxUs;
}

void
hakios_tearguard_p3_pipe_stats(uint32_t *o4_ista, uint32_t *o6_ista,
                               uint32_t *r0_ff, uint32_t *r2_ff,
                               uint32_t *o4_fifo_min, uint32_t *o6_fifo_min,
                               uint32_t *o4_urg_hits, uint32_t *o6_urg_hits)
{
    if (!tg_ensure_mmio()) return;
    if (o4_ista)     *o4_ista     = tg_rd32(gTgOvl4Va, 0x008u);
    if (o6_ista)     *o6_ista     = tg_rd32(gTgOvl6Va, 0x008u);
    if (r0_ff)       *r0_ff       = gTgRdma0Va ? (tg_rd32(gTgRdma0Va, 0x044u) & 0x3fffu) : 0u;
    if (r2_ff)       *r2_ff       = gTgRdma2Va ? (tg_rd32(gTgRdma2Va, 0x044u) & 0x3fffu) : 0u;
    if (o4_fifo_min) *o4_fifo_min = (gTgP3O4FifoMin == 0xffffffffu) ? 0u : gTgP3O4FifoMin;
    if (o6_fifo_min) *o6_fifo_min = (gTgP3O6FifoMin == 0xffffffffu) ? 0u : gTgP3O6FifoMin;
    if (o4_urg_hits) *o4_urg_hits = gTgP3O4UrgHits;
    if (o6_urg_hits) *o6_urg_hits = gTgP3O6UrgHits;
}

void
hakios_tearguard_p3_tl_hw_sample(uint32_t *r0_ff, uint32_t *r0_y, uint32_t *r0_ista,
                                 uint32_t *o4_c0, uint32_t *o6_c0)
{
    if (!tg_ensure_mmio()) return;
    if (r0_ff)   *r0_ff   = gTgRdma0Va ? (tg_rd32(gTgRdma0Va, 0x044u) & 0x3fffu) : 0u;
    if (r0_y)    *r0_y    = gTgRdma0Va ? (tg_rd32(gTgRdma0Va, 0x12cu) & 0x1fffu) : 0u;
    if (r0_ista) *r0_ista = gTgRdma0Va ? tg_rd32(gTgRdma0Va, 0x004u) : 0u;
    if (o4_c0)   *o4_c0   = gTgOvl4Va  ? ((tg_rd32(gTgOvl4Va, 0x0c0u) >> 16) & 0xfffu) : 0u;
    if (o6_c0)   *o6_c0   = gTgOvl6Va  ? ((tg_rd32(gTgOvl6Va, 0x0c0u) >> 16) & 0xfffu) : 0u;
}

void
hakios_tearguard_p3_soflatch_stats(uint32_t *latched, uint32_t *fall_min_us,
                                   uint32_t *fall_avg_us, uint32_t *fall_max_us,
                                   uint32_t *fall_timeouts, uint32_t *fall_last_us)
{
    uint32_t n = gTgP3FallLatched;
    if (latched)       *latched       = n;
    if (fall_min_us)   *fall_min_us   = (n > 0u) ? gTgP3FallMinUs : 0u;
    if (fall_avg_us)   *fall_avg_us   = (n > 0u) ? (uint32_t)(gTgP3FallSumUs / n) : 0u;
    if (fall_max_us)   *fall_max_us   = gTgP3FallMaxUs;
    if (fall_timeouts) *fall_timeouts = gTgP3FallTimeouts;
    if (fall_last_us)  *fall_last_us  = gTgP3FallLastUs;
}

static bool
tg_run_model_selftest(void)
{
    hk_disp_tearguard_t tg;
    hk_tg_flip_pkt_t pkt;
    hakios_tearguard_init(&tg);

    if (hakios_tearguard_verify_ro_prereq(&tg, 1u, 0u, HK_TG_BUF_A_PA,
            HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF, 0u, 0u)) return false;
    if (!hakios_tearguard_verify_ro_prereq(&tg, 0u, 0u, HK_TG_BUF_A_PA,
            HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF, 0u, 0u)) return false;
    if (tg.state != HK_TG_STATE_IDLE || hakios_tearguard_back_idx(&tg) != 1u) return false;
    if (!hakios_tearguard_queue_flip(&tg, 1u)) return false;
    if (hakios_tearguard_try_commit(&tg, 0u, 0x20u, 0x20u, false, &pkt) || tg.missed_windows != 1u) return false;
    if (!hakios_tearguard_try_commit(&tg, HK_TG_DSI0_VFP_BIT, 2u, 2u, false, &pkt)) return false;
    if (pkt.op_count != 2u || pkt.ops[0].val != HK_TG_BUF_B_PA ||
        pkt.ops[1].val != HK_TG_BUF_B_PA + HK_TG_RIGHT_OFF ||
        pkt.commit_allowed || tg.disp_hz_clamp != 0u) return false;
    if (hakios_tearguard_on_sof_ack(&tg, true, false, false)) return false;
    if (!hakios_tearguard_on_sof_ack(&tg, true, true, false)) return false;
    if (tg.front_idx != 1u || tg.flips_retired != 1u) return false;
    if (!hakios_tearguard_queue_flip(&tg, 0u)) return false;
    if (!hakios_tearguard_try_commit(&tg, 0u, 0x20u, 0x20u, true, &pkt)) return false;
    if (pkt.gce_wait_event != HK_TG_GCE_EVT_DSI0_EOF || !pkt.use_abs_fallback_right) return false;
    hakios_tearguard_on_timeout(&tg);
    if (tg.state != HK_TG_STATE_FROZEN_FAULT) return false;
    if (!hakios_tearguard_recover_to_a(&tg, HK_TG_DSI0_VFP_BIT, 2u, 2u, &pkt)) return false;
    return (tg.state == HK_TG_STATE_IDLE && tg.front_idx == 0u && tg.disp_hz_clamp == 0u);
}

/*
 * Phase 1: Strictly read-only hardware prereq audit + 32-edge VFP_PERIOD & dual-OVL WAIT_SOF window probe.
 * NOTE (Sol R16-2/R16-3 & Round 12 redline): NEVER read LARB0/20 +0x380+ NON_SEC_CON (0x140213a4/0x144213a4)
 * from EL1 because DevAPC/bus-gate causes a 90s bus hang on MT6895. Identity DMA is verified via live
 * OVL4/OVL6 direct PA scanout (0xfe14e000/0xfe14e870, MSB[3:0]==0, OVL0/1 src_con==0).
 */
static int
disp_tearguard_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    bool model_ok = tg_run_model_selftest();
    if (!tg_ensure_mmio()) {
        char ebuf[128];
        snprintf(ebuf, sizeof(ebuf), "disp_tearguard: model_ok=%d mmio_ok=0 ro=1", (int)model_ok);
        return SYSCTL_OUT(req, ebuf, strlen(ebuf) + 1);
    }

    uint32_t ovl0_src  = tg_rd32(gTgOvl0Va, 0x02cu);
    uint32_t ovl1_src  = tg_rd32(gTgOvl1Va, 0x02cu);
    uint32_t ovl4_addr = tg_rd32(gTgOvl4Va, 0xf40u);
    uint32_t ovl6_addr = tg_rd32(gTgOvl6Va, 0xf40u);
    uint32_t ovl4_msb  = tg_rd32(gTgOvl4Va, 0xf4cu);
    uint32_t ovl6_msb  = tg_rd32(gTgOvl6Va, 0xf4cu);
    uint32_t ovl4_pit  = tg_rd32(gTgOvl4Va, 0x044u);
    uint32_t ovl6_pit  = tg_rd32(gTgOvl6Va, 0x044u);
    uint32_t dsi_mode  = tg_rd32(gTgDsi0Va, 0x014u);
    uint32_t ovl4_ista = tg_rd32(gTgOvl4Va, 0x008u);
    uint32_t ovl6_ista = tg_rd32(gTgOvl6Va, 0x008u);
    uint32_t dsi_ista  = tg_rd32(gTgDsi0Va, 0x00cu);

    hk_disp_tearguard_t live_tg;
    hakios_tearguard_init(&live_tg);
    /* Accept either Buffer A or Buffer B direct PA scanout when Phase 3 double-buffering is active */
    bool on_buf_b = (ovl4_addr == HK_TG_BUF_B_PA) && (ovl6_addr == (HK_TG_BUF_B_PA + HK_TG_RIGHT_OFF));
    uint32_t norm_o4 = on_buf_b ? HK_TG_BUF_A_PA : ovl4_addr;
    uint32_t norm_o6 = on_buf_b ? (HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF) : ovl6_addr;
    /* LARB NON_SEC_CON skipped per DevAPC redline; pass 0 after confirming live direct PA scanout */
    bool prereq_ok = hakios_tearguard_verify_ro_prereq(&live_tg, 0u, 0u,
                         norm_o4, norm_o6, ovl4_msb, ovl6_msb) &&
                     (ovl4_pit == HK_TG_PITCH) && (ovl6_pit == HK_TG_PITCH) &&
                     ((dsi_mode & 3u) != 0u);
    bool ovl01_off = (ovl0_src == 0u && ovl1_src == 0u);

    /* Sample up to 32 rising edges of DSI0 +0x164[12] (VFP_PERIOD), bounded at 800 ms */
    uint64_t t_limit = tg_now_us() + 800000ull;
    uint32_t edges = 0u, common_hits = 0u;
    uint32_t o4_wait_edges = 0u, o6_wait_edges = 0u;
    uint64_t prev_rise_us = 0ull;
    uint32_t per_min = 0xffffffffu, per_max = 0u;
    uint64_t per_sum = 0ull;
    uint32_t per_n = 0u;
    uint32_t vfp_min = 0xffffffffu, vfp_max = 0u;
    uint64_t vfp_sum = 0ull;
    uint32_t com_min = 0xffffffffu, com_max = 0u;
    uint64_t com_sum = 0ull;
    uint32_t o4_dbg_vfp_sample = 0u, o6_dbg_vfp_sample = 0u;

    /* Wait for VFP==0 first so we catch clean 0->1 rising edges */
    while (tg_now_us() < t_limit && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }

    while (edges < 32u && tg_now_us() < t_limit) {
        /* Wait for rising edge 0 -> 1 */
        while (tg_now_us() < t_limit && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) == 0u) {
            __asm__ volatile ("yield" ::: "memory");
        }
        uint64_t rise_us = tg_now_us();
        if (rise_us >= t_limit) break;

        if (prev_rise_us != 0ull) {
            uint32_t dt = (uint32_t)(rise_us - prev_rise_us);
            if (dt < per_min) per_min = dt;
            if (dt > per_max) per_max = dt;
            per_sum += dt;
            per_n++;
        }
        prev_rise_us = rise_us;

        bool saw_o4 = false, saw_o6 = false, saw_com = false, in_com = false;
        uint64_t com_start_t = 0ull, com_end_t = 0ull;
        uint64_t com_best_ticks = 0ull;

        while (tg_now_us() < t_limit) {
            uint32_t s164 = tg_rd32(gTgDsi0Va, 0x164u);
            if ((s164 & HK_TG_DSI0_VFP_BIT) == 0u) break;
            uint32_t d4 = tg_rd32(gTgOvl4Va, 0x240u) & HK_TG_OVL_WAIT_SOF_MASK;
            uint32_t d6 = tg_rd32(gTgOvl6Va, 0x240u) & HK_TG_OVL_WAIT_SOF_MASK;
            uint64_t now_t = mach_absolute_time();
            if (edges == 0u && o4_dbg_vfp_sample == 0u) {
                o4_dbg_vfp_sample = d4;
                o6_dbg_vfp_sample = d6;
            }
            if (d4 == HK_TG_OVL_WAIT_SOF_VAL) saw_o4 = true;
            if (d6 == HK_TG_OVL_WAIT_SOF_VAL) saw_o6 = true;
            if (d4 == HK_TG_OVL_WAIT_SOF_VAL && d6 == HK_TG_OVL_WAIT_SOF_VAL) {
                saw_com = true;
                if (!in_com) { in_com = true; com_start_t = now_t; }
                com_end_t = now_t;
            } else if (in_com) {
                uint64_t dt_t = com_end_t - com_start_t;
                if (dt_t > com_best_ticks) com_best_ticks = dt_t;
                in_com = false;
            }
        }
        uint64_t fall_us = tg_now_us();
        if (in_com) {
            uint64_t dt_t = com_end_t - com_start_t;
            if (dt_t > com_best_ticks) com_best_ticks = dt_t;
        }
        uint32_t vfp_dur = (uint32_t)(fall_us - rise_us);
        if (vfp_dur < vfp_min) vfp_min = vfp_dur;
        if (vfp_dur > vfp_max) vfp_max = vfp_dur;
        vfp_sum += vfp_dur;

        if (saw_o4) o4_wait_edges++;
        if (saw_o6) o6_wait_edges++;
        if (saw_com) {
            uint32_t cd = (uint32_t)tg_ticks_to_us(com_best_ticks);
            if (cd < com_min) com_min = cd;
            if (cd > com_max) com_max = cd;
            com_sum += cd;
            common_hits++;
        }
        edges++;
    }

    uint32_t per_avg = per_n ? (uint32_t)(per_sum / per_n) : 0u;
    uint32_t vfp_avg = edges ? (uint32_t)(vfp_sum / edges) : 0u;
    uint32_t com_avg = common_hits ? (uint32_t)(com_sum / common_hits) : 0u;
    if (per_min == 0xffffffffu) per_min = 0u;
    if (vfp_min == 0xffffffffu) vfp_min = 0u;
    if (com_min == 0xffffffffu) com_min = 0u;

    bool p1_green = model_ok && prereq_ok && ovl01_off && (edges >= 16u) && (common_hits >= 16u);
    gTgLastP1Green     = p1_green ? 1u : 0u;
    gTgLastCommonHits  = common_hits;
    gTgLastCommonMinUs = com_min;

    char buf[512];
    snprintf(buf, sizeof(buf),
        "disp_tearguard: model_ok=%d p1_green=%d larb_nonsec=skipped_devapc_safe "
        "ovl46(0x%x/0x%x msb=0x%x/0x%x pit=0x%x/0x%x ovl01_off=%d dsi_mode=%u) "
        "ista(o4=0x%x o6=0x%x dsi=0x%x) "
        "win(edges=%u per=%u/%u/%uus vfp=%u/%u/%uus o4_ws=%u o6_ws=%u com=%u/%u com_us=%u/%u/%u dbg0=0x%x/0x%x) "
        "hz_clamp=%u ro=1",
        (int)model_ok, (int)p1_green,
        ovl4_addr, ovl6_addr, ovl4_msb & 0xfu, ovl6_msb & 0xfu, ovl4_pit, ovl6_pit, (int)ovl01_off, dsi_mode & 3u,
        ovl4_ista, ovl6_ista, dsi_ista,
        edges, per_min, per_avg, per_max, vfp_min, vfp_avg, vfp_max,
        o4_wait_edges, o6_wait_edges, common_hits, edges, com_min, com_avg, com_max,
        o4_dbg_vfp_sample, o6_dbg_vfp_sample, live_tg.disp_hz_clamp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static bool
tg_wait_common_edge_and_flip(uint32_t target_l, uint32_t target_r,
                             uint32_t *wr_us_out, bool *still_in_win_out)
{
    uint64_t deadline = tg_now_us() + 60000ull; /* 60 ms max */
    /* Wait until VFP==0 first so we commit right at start of a fresh common window */
    while (tg_now_us() < deadline && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }
    while (tg_now_us() < deadline) {
        uint32_t s164 = tg_rd32(gTgDsi0Va, 0x164u);
        uint32_t d4   = tg_rd32(gTgOvl4Va, 0x240u);
        uint32_t d6   = tg_rd32(gTgOvl6Va, 0x240u);
        if (hakios_tearguard_in_common_window(s164, d4, d6)) {
            boolean_t irq = ml_set_interrupts_enabled(FALSE);
            uint64_t t0 = tg_now_us();
            tg_wr32(gTgOvl4Va, 0xf40u, target_l);
            tg_wr32(gTgOvl6Va, 0xf40u, target_r);
            __asm__ volatile ("dsb sy" ::: "memory");
            uint64_t t1 = tg_now_us();
            uint32_t s164_a = tg_rd32(gTgDsi0Va, 0x164u);
            uint32_t d4_a   = tg_rd32(gTgOvl4Va, 0x240u);
            uint32_t d6_a   = tg_rd32(gTgOvl6Va, 0x240u);
            (void)ml_set_interrupts_enabled(irq);
            *wr_us_out = (uint32_t)(t1 - t0);
            *still_in_win_out = hakios_tearguard_in_common_window(s164_a, d4_a, d6_a);
            return true;
        }
    }
    *wr_us_out = 0u;
    *still_in_win_out = false;
    return false;
}

static bool
tg_wait_next_frame_cycle(void)
{
    uint64_t deadline = tg_now_us() + 60000ull;
    /* Wait for VFP to fall (active scan begins with new buffer) */
    while (tg_now_us() < deadline && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }
    /* Wait for next VFP rise (full frame scanned out cleanly) */
    while (tg_now_us() < deadline && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) == 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }
    return tg_now_us() < deadline;
}

/*
 * Phase 2: Static A -> B -> A atomic dual-OVL flip verification using LK slot 2 [0xff5c4000, 0xffffc000).
 * Refuses to execute unless Phase 1 passed (p1_green==1, OVL0/1 off, common_hits>=16).
 */
static int
disp_tearguard_p2_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[448];
    if (!tg_ensure_mmio()) {
        snprintf(buf, sizeof(buf), "disp_tearguard_p2: ok=0 err=no_mmio");
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }

    /* When Phase 3 live double-buffering owns OVL4/6, delegate a 2-frame flip under IOMFB fLock to avoid races */
    if (gTgP3Active != 0u) {
        uint32_t done = 0u, in_win = 0u, wr_max = 0u, elapsed_us = 0u, ur_mask = 0u;
        bool bok = hakios_fb_tearguard_bench(2u, &done, &in_win, &wr_max, &elapsed_us, &ur_mask);
        uint32_t o4_cur = tg_rd32(gTgOvl4Va, 0xf40u);
        uint32_t o6_cur = tg_rd32(gTgOvl6Va, 0xf40u);
        snprintf(buf, sizeof(buf),
            "disp_tearguard_p2: ok=%d p3_delegated=1 done=%u/2 in_win=%u/2 wr_max=%uus "
            "elapsed=%uus rb=0x%x/0x%x new_ur(o4=%u o6=%u dsi=%u) hz_clamp=0",
            (int)(bok && done == 2u && in_win == 2u && ur_mask == 0u),
            done, in_win, wr_max, elapsed_us, o4_cur, o6_cur,
            (ur_mask >> 0) & 1u, (ur_mask >> 1) & 1u, (ur_mask >> 2) & 1u);
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }

    uint32_t ovl0_src  = tg_rd32(gTgOvl0Va, 0x02cu);
    uint32_t ovl1_src  = tg_rd32(gTgOvl1Va, 0x02cu);
    uint32_t ovl4_addr = tg_rd32(gTgOvl4Va, 0xf40u);
    uint32_t ovl6_addr = tg_rd32(gTgOvl6Va, 0xf40u);
    uint32_t ovl4_msb  = tg_rd32(gTgOvl4Va, 0xf4cu);
    uint32_t ovl6_msb  = tg_rd32(gTgOvl6Va, 0xf4cu);
    uint32_t ovl4_pit  = tg_rd32(gTgOvl4Va, 0x044u);
    uint32_t ovl6_pit  = tg_rd32(gTgOvl6Va, 0x044u);

    hk_disp_tearguard_t tg;
    hk_tg_flip_pkt_t pkt;
    hakios_tearguard_init(&tg);
    bool prereq = hakios_tearguard_verify_ro_prereq(&tg, 0u, 0u, ovl4_addr, ovl6_addr, ovl4_msb, ovl6_msb) &&
                  (ovl4_pit == HK_TG_PITCH) && (ovl6_pit == HK_TG_PITCH) &&
                  (ovl0_src == 0u) && (ovl1_src == 0u);
    if (!prereq || gTgLastP1Green == 0u || gTgLastCommonHits < 16u) {
        snprintf(buf, sizeof(buf),
            "disp_tearguard_p2: ok=0 refused(prereq=%d p1_green=%u com_hits=%u ovl01=%u/%u addr=0x%x/0x%x)",
            (int)prereq, gTgLastP1Green, gTgLastCommonHits, ovl0_src, ovl1_src, ovl4_addr, ovl6_addr);
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }

    /* Map A & B out of kernel_map (ml_io_map_unmappable) to avoid exhausting 32MiB io_submap,
     * clone live Buffer A -> Buffer B (0xff5c4000, slot 2), verify, then unmap immediately. */
    const vm_offset_t a_pa_pg = (vm_offset_t)(HK_TG_BUF_A_PA & ~0x3fffULL);
    const vm_size_t   a_off   = (vm_size_t)(HK_TG_BUF_A_PA - a_pa_pg);
    const vm_size_t   a_mapsz = (vm_size_t)((HK_TG_BUF_LEN + a_off + 0x3fffu) & ~0x3fffu);
    const vm_offset_t b_pa_pg = (vm_offset_t)(HK_TG_BUF_B_PA & ~0x3fffULL);
    const vm_size_t   b_off   = (vm_size_t)(HK_TG_BUF_B_PA - b_pa_pg);
    const vm_size_t   b_mapsz = (vm_size_t)((HK_TG_BUF_LEN + b_off + 0x3fffu) & ~0x3fffu);

    vm_offset_t map_a = ml_io_map_unmappable(a_pa_pg, a_mapsz, HK_TG_WIMG_WCOMB);
    vm_offset_t map_b = ml_io_map_unmappable(b_pa_pg, b_mapsz, HK_TG_WIMG_WCOMB);
    if (!map_a || !map_b) {
        if (map_b) ml_io_unmap(map_b, b_mapsz);
        if (map_a) ml_io_unmap(map_a, a_mapsz);
        snprintf(buf, sizeof(buf), "disp_tearguard_p2: ok=0 err=map_ab_failed");
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }

    const vm_offset_t va_a = map_a + a_off;
    const vm_offset_t va_b = map_b + b_off;
    memcpy((void *)va_b, (const void *)va_a, HK_TG_BUF_LEN);
    __asm__ volatile ("dsb sy" ::: "memory");
    bool copy_ok = (memcmp((const void *)va_a, (const void *)va_b, 64u) == 0) &&
                   (memcmp((const void *)(va_a + HK_TG_BUF_LEN / 2u),
                           (const void *)(va_b + HK_TG_BUF_LEN / 2u), 64u) == 0) &&
                   (memcmp((const void *)(va_a + HK_TG_BUF_LEN - 64u),
                           (const void *)(va_b + HK_TG_BUF_LEN - 64u), 64u) == 0);
    ml_io_unmap(map_b, b_mapsz);
    ml_io_unmap(map_a, a_mapsz);

    uint32_t o4_pre  = tg_rd32(gTgOvl4Va, 0x008u);
    uint32_t o6_pre  = tg_rd32(gTgOvl6Va, 0x008u);
    uint32_t dsi_pre = tg_rd32(gTgDsi0Va, 0x00cu);

    tg.write_unlocked = true;
    uint32_t ab_wr_us = 0u, ba_wr_us = 0u;
    bool ab_in_win = false, ba_in_win = false;
    bool ab_sent = false, ba_sent = false;
    bool ab_frame_ok = false, ba_frame_ok = false;
    uint32_t o4_ab = 0u, o6_ab = 0u, o4_ba = 0u, o6_ba = 0u;
    uint32_t o4_mid = 0u, o6_mid = 0u, dsi_mid = 0u;
    uint32_t o4_end = 0u, o6_end = 0u, dsi_end = 0u;

    /* Step 1: Flip A -> B inside measured common VFP + WAIT_SOF window */
    if (hakios_tearguard_queue_flip(&tg, 1u) &&
        hakios_tearguard_try_commit(&tg, HK_TG_DSI0_VFP_BIT, 2u, 2u, false, &pkt) &&
        pkt.commit_allowed) {
        ab_sent = tg_wait_common_edge_and_flip(pkt.ops[0].val, pkt.ops[1].val, &ab_wr_us, &ab_in_win);
        if (ab_sent) {
            ab_frame_ok = tg_wait_next_frame_cycle();
        }
    }
    o4_ab   = tg_rd32(gTgOvl4Va, 0xf40u);
    o6_ab   = tg_rd32(gTgOvl6Va, 0xf40u);
    o4_mid  = tg_rd32(gTgOvl4Va, 0x008u);
    o6_mid  = tg_rd32(gTgOvl6Va, 0x008u);
    dsi_mid = tg_rd32(gTgDsi0Va, 0x00cu);

    bool new_ur_o4_ab  = ((o4_mid  & ~o4_pre)  & 0x4u)    != 0u;
    bool new_ur_o6_ab  = ((o6_mid  & ~o6_pre)  & 0x4u)    != 0u;
    bool new_ur_dsi_ab = ((dsi_mid & ~dsi_pre) & 0x1000u) != 0u;
    bool ab_ok = ab_sent && ab_frame_ok &&
                 hakios_tearguard_on_sof_ack(&tg, o4_ab == HK_TG_BUF_B_PA,
                     o6_ab == (HK_TG_BUF_B_PA + HK_TG_RIGHT_OFF),
                     new_ur_o4_ab || new_ur_o6_ab || new_ur_dsi_ab);

    /* Step 2: Flip B -> A inside next common window (always restore A cleanly!) */
    if (tg.state == HK_TG_STATE_IDLE) {
        (void)hakios_tearguard_queue_flip(&tg, 0u);
        (void)hakios_tearguard_try_commit(&tg, HK_TG_DSI0_VFP_BIT, 2u, 2u, false, &pkt);
    } else {
        hakios_tearguard_on_timeout(&tg);
        (void)hakios_tearguard_recover_to_a(&tg, HK_TG_DSI0_VFP_BIT, 2u, 2u, &pkt);
    }
    ba_sent = tg_wait_common_edge_and_flip(HK_TG_BUF_A_PA, HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF, &ba_wr_us, &ba_in_win);
    if (!ba_sent) {
        /* Guaranteed restore to Buffer A even if window timed out */
        tg_wr32(gTgOvl4Va, 0xf40u, HK_TG_BUF_A_PA);
        tg_wr32(gTgOvl6Va, 0xf40u, HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF);
        __asm__ volatile ("dsb sy" ::: "memory");
    } else {
        ba_frame_ok = tg_wait_next_frame_cycle();
    }
    o4_ba   = tg_rd32(gTgOvl4Va, 0xf40u);
    o6_ba   = tg_rd32(gTgOvl6Va, 0xf40u);
    o4_end  = tg_rd32(gTgOvl4Va, 0x008u);
    o6_end  = tg_rd32(gTgOvl6Va, 0x008u);
    dsi_end = tg_rd32(gTgDsi0Va, 0x00cu);

    bool new_ur_o4  = ((o4_end  & ~o4_pre)  & 0x4u)    != 0u;
    bool new_ur_o6  = ((o6_end  & ~o6_pre)  & 0x4u)    != 0u;
    bool new_ur_dsi = ((dsi_end & ~dsi_pre) & 0x1000u) != 0u;
    bool ba_ok = ba_sent && ba_frame_ok &&
                 (o4_ba == HK_TG_BUF_A_PA) && (o6_ba == (HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF)) &&
                 !(new_ur_o4 || new_ur_o6 || new_ur_dsi);
    if (tg.state == HK_TG_STATE_WAIT_SOF_ACK) {
        (void)hakios_tearguard_on_sof_ack(&tg, o4_ba == HK_TG_BUF_A_PA,
            o6_ba == (HK_TG_BUF_A_PA + HK_TG_RIGHT_OFF),
            new_ur_o4 || new_ur_o6 || new_ur_dsi);
    }

    bool all_ok = copy_ok && ab_ok && ba_ok && !(new_ur_o4 || new_ur_o6 || new_ur_dsi);
    snprintf(buf, sizeof(buf),
        "disp_tearguard_p2: ok=%d copy=%d "
        "ab(ok=%d in_win=%d wr=%uus rb=0x%x/0x%x) "
        "ba(ok=%d in_win=%d wr=%uus rb=0x%x/0x%x) "
        "new_ur(o4=%d o6=%d dsi=%d) retired=%u hz_clamp=%u",
        (int)all_ok, (int)copy_ok,
        (int)ab_ok, (int)ab_in_win, ab_wr_us, o4_ab, o6_ab,
        (int)ba_ok, (int)ba_in_win, ba_wr_us, o4_ba, o6_ba,
        (int)new_ur_o4, (int)new_ur_o6, (int)new_ur_dsi, tg.flips_retired, tg.disp_hz_clamp);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
disp_tearguard_p3_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[512];
    if (!tg_ensure_mmio()) {
        snprintf(buf, sizeof(buf), "disp_tearguard_p3: active=0 err=no_mmio hz_clamp=0");
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }
    uint32_t o4_cur  = tg_rd32(gTgOvl4Va, 0xf40u);
    uint32_t o6_cur  = tg_rd32(gTgOvl6Va, 0xf40u);
    uint32_t o4_now  = tg_rd32(gTgOvl4Va, 0x008u);
    uint32_t o6_now  = tg_rd32(gTgOvl6Va, 0x008u);
    uint32_t dsi_now = tg_rd32(gTgDsi0Va, 0x00cu);
    bool new_ur_o4   = gTgP3Active && (((o4_now  & ~gTgP3BaseO4Ista)  & 0x4u)    != 0u);
    bool new_ur_o6   = gTgP3Active && (((o6_now  & ~gTgP3BaseO6Ista)  & 0x4u)    != 0u);
    bool new_ur_dsi  = gTgP3Active && (((dsi_now & ~gTgP3BaseDsiIsta) & 0x1000u) != 0u);
    uint32_t wr_min   = (gTgP3Flips > 0u) ? gTgP3WrMinUs : 0u;
    uint32_t wr_avg   = (gTgP3Flips > 0u) ? (uint32_t)(gTgP3WrSumUs / gTgP3Flips) : 0u;
    uint32_t wait_min = (gTgP3Flips > 0u) ? gTgP3WaitMinUs : 0u;
    uint32_t wait_avg = (gTgP3Flips > 0u) ? (uint32_t)(gTgP3WaitSumUs / gTgP3Flips) : 0u;
    uint32_t fall_min = (gTgP3FallLatched > 0u) ? gTgP3FallMinUs : 0u;
    uint32_t fall_avg = (gTgP3FallLatched > 0u) ? (uint32_t)(gTgP3FallSumUs / gTgP3FallLatched) : 0u;
    uint32_t a_en = 0u, a_sub = 0u, a_coal = 0u, a_done = 0u, a_idle = 0u, a_cavg = 0u, a_cmax = 0u;
    hakios_fb_async_stats(&a_en, &a_sub, &a_coal, &a_done, &a_idle, &a_cavg, &a_cmax);

    snprintf(buf, sizeof(buf),
        "disp_tearguard_p3: active=%u front=%c ovl46(0x%x/0x%x) "
        "flips=%u in_win=%u out_win=%u timeouts=%u mode_skip=%u "
        "wr_us=%u/%u/%u wait_us=%u/%u/%u fall_us=%u/%u/%u fall_to=%u latch=%u "
        "async(en=%u sub=%u coal=%u done=%u idle=%u copy=%u/%uus) "
        "ista(o4=0x%x o6=0x%x) new_ur(o4=%d o6=%d dsi=%d) hz_clamp=0",
        gTgP3Active, gTgP3Front ? 'B' : 'A', o4_cur, o6_cur,
        gTgP3Flips, gTgP3InWin, gTgP3OutWin, gTgP3Timeouts, gTgP3ModeSkip,
        wr_min, wr_avg, gTgP3WrMaxUs, wait_min, wait_avg, gTgP3WaitMaxUs,
        fall_min, fall_avg, gTgP3FallMaxUs, gTgP3FallTimeouts, gTgP3FallLatched,
        a_en, a_sub, a_coal, a_done, a_idle, a_cavg, a_cmax,
        o4_now, o6_now, (int)new_ur_o4, (int)new_ur_o6, (int)new_ur_dsi);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
disp_tearguard_bench_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[384];
    if (!gTgP3Active) {
        /* Try one lazy attach via 0-frame? No: hakios_fb_tearguard_bench(60) attaches under fLock */
        uint32_t done = 0u, in_win = 0u, wr_max = 0u, elapsed_us = 0u, ur_mask = 0u;
        bool bok = hakios_fb_tearguard_bench(60u, &done, &in_win, &wr_max, &elapsed_us, &ur_mask);
        if (!bok && !gTgP3Active) {
            snprintf(buf, sizeof(buf), "disp_tearguard_bench: ok=0 err=p3_not_active hz_clamp=0");
            return SYSCTL_OUT(req, buf, strlen(buf) + 1);
        }
        uint32_t fps_x10 = (elapsed_us > 0u && done > 0u)
            ? (uint32_t)(((uint64_t)done * 10000000ull + (elapsed_us / 2u)) / elapsed_us) : 0u;
        uint32_t o4_cur = tg_rd32(gTgOvl4Va, 0xf40u);
        uint32_t o6_cur = tg_rd32(gTgOvl6Va, 0xf40u);
        snprintf(buf, sizeof(buf),
            "disp_tearguard_bench: ok=%d frames=%u/60 in_win=%u/%u wr_max=%uus "
            "elapsed=%u.%01ums fps=%u.%u ovl46(0x%x/0x%x) new_ur(o4=%u o6=%u dsi=%u) hz_clamp=0",
            (int)(bok && done == 60u && in_win == 60u && ur_mask == 0u),
            done, in_win, done, wr_max,
            elapsed_us / 1000u, (elapsed_us % 1000u) / 100u,
            fps_x10 / 10u, fps_x10 % 10u,
            o4_cur, o6_cur,
            (ur_mask >> 0) & 1u, (ur_mask >> 1) & 1u, (ur_mask >> 2) & 1u);
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }
    uint32_t done = 0u, in_win = 0u, wr_max = 0u, elapsed_us = 0u, ur_mask = 0u;
    bool bok = hakios_fb_tearguard_bench(60u, &done, &in_win, &wr_max, &elapsed_us, &ur_mask);
    uint32_t fps_x10 = (elapsed_us > 0u && done > 0u)
        ? (uint32_t)(((uint64_t)done * 10000000ull + (elapsed_us / 2u)) / elapsed_us) : 0u;
    uint32_t o4_cur = tg_rd32(gTgOvl4Va, 0xf40u);
    uint32_t o6_cur = tg_rd32(gTgOvl6Va, 0xf40u);
    snprintf(buf, sizeof(buf),
        "disp_tearguard_bench: ok=%d frames=%u/60 in_win=%u/%u wr_max=%uus "
        "elapsed=%u.%01ums fps=%u.%u ovl46(0x%x/0x%x) new_ur(o4=%u o6=%u dsi=%u) hz_clamp=0",
        (int)(bok && done == 60u && in_win == 60u && ur_mask == 0u),
        done, in_win, done, wr_max,
        elapsed_us / 1000u, (elapsed_us % 1000u) / 100u,
        fps_x10 / 10u, fps_x10 % 10u,
        o4_cur, o6_cur,
        (ur_mask >> 0) & 1u, (ur_mask >> 1) & 1u, (ur_mask >> 2) & 1u);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
fb_ab_check_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[384];
    (void)hakios_fb_ab_check_format(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
fb_top_audit_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[3584];
    (void)hakios_fb_top_audit_format(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
fb_tl_trace_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static char buf[6144];
    (void)hakios_fb_tl_trace_format(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
disp_pipe_sym_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[640];
    if (!tg_ensure_mmio()) {
        snprintf(buf, sizeof(buf), "disp_pipe_sym: ok=0 err=no_mmio ro=1");
        return SYSCTL_OUT(req, buf, strlen(buf) + 1);
    }
    uint32_t o4_min = 0xffffffffu, o4_max = 0u, o6_min = 0xffffffffu, o6_max = 0u;
    uint32_t o4_urg = 0u, o6_urg = 0u, r0_min = 0xffffffffu, r0_max = 0u, r2_last = 0u;
    uint32_t samples = 0u;
    uint64_t deadline = tg_now_us() + 80000ull;

    while (samples < 16u && tg_now_us() < deadline) {
        if ((tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
            __asm__ volatile ("yield" ::: "memory");
            continue;
        }
        uint32_t o4_c0 = (tg_rd32(gTgOvl4Va, 0x0c0u) >> 16) & 0xfffu;
        uint32_t o6_c0 = (tg_rd32(gTgOvl6Va, 0x0c0u) >> 16) & 0xfffu;
        uint32_t o4_fl = tg_rd32(gTgOvl4Va, 0x240u);
        uint32_t o6_fl = tg_rd32(gTgOvl6Va, 0x240u);
        if (o4_c0 > 0u) {
            if (o4_c0 < o4_min) o4_min = o4_c0;
            if (o4_c0 > o4_max) o4_max = o4_c0;
        }
        if (o6_c0 > 0u) {
            if (o6_c0 < o6_min) o6_min = o6_c0;
            if (o6_c0 > o6_max) o6_max = o6_c0;
        }
        if ((o4_fl & 0x2000u) != 0u) o4_urg++;
        if ((o6_fl & 0x2000u) != 0u) o6_urg++;
        if (gTgRdma0Va != 0) {
            uint32_t r0 = tg_rd32(gTgRdma0Va, 0x044u) & 0x3fffu;
            if (r0 < r0_min) r0_min = r0;
            if (r0 > r0_max) r0_max = r0;
        }
        if (gTgRdma2Va != 0) {
            r2_last = tg_rd32(gTgRdma2Va, 0x044u) & 0x3fffu;
        }
        samples++;
        delay_for_interval(150u, NSEC_PER_USEC);
    }
    if (o4_min == 0xffffffffu) o4_min = 0u;
    if (o6_min == 0xffffffffu) o6_min = 0u;
    if (r0_min == 0xffffffffu) r0_min = 0u;
    uint32_t o4_ista = tg_rd32(gTgOvl4Va, 0x008u);
    uint32_t o6_ista = tg_rd32(gTgOvl6Va, 0x008u);
    uint32_t dsi_ista = tg_rd32(gTgDsi0Va, 0x00cu);
    uint32_t o4_slow = tg_rd32(gTgOvl4Va, 0x0c8u);
    uint32_t o6_slow = tg_rd32(gTgOvl6Va, 0x0c8u);
    uint32_t cum_o4_min = (gTgP3O4FifoMin == 0xffffffffu) ? 0u : gTgP3O4FifoMin;
    uint32_t cum_o6_min = (gTgP3O6FifoMin == 0xffffffffu) ? 0u : gTgP3O6FifoMin;
    uint32_t r0_con = gTgRdma0Va ? tg_rd32(gTgRdma0Va, 0x010u) : 0u;
    uint32_t r0_fc  = gTgRdma0Va ? tg_rd32(gTgRdma0Va, 0x040u) : 0u;
    uint32_t r0_g0  = gTgRdma0Va ? tg_rd32(gTgRdma0Va, 0x030u) : 0u;
    uint32_t r2_con = gTgRdma2Va ? tg_rd32(gTgRdma2Va, 0x010u) : 0u;
    uint32_t r2_fc  = gTgRdma2Va ? tg_rd32(gTgRdma2Va, 0x040u) : 0u;
    uint32_t r2_g0  = gTgRdma2Va ? tg_rd32(gTgRdma2Va, 0x030u) : 0u;
    snprintf(buf, sizeof(buf),
        "disp_pipe_sym: scan%u o4_c0=0x%x..0x%x(urg=%u) o6_c0=0x%x..0x%x(urg=%u) "
        "r0_ff=0x%x..0x%x r2_ff=0x%x slow=0x%x/0x%x "
        "rdma_cfg(r0:con=0x%x,fc=0x%x,g0=0x%x r2:con=0x%x,fc=0x%x,g0=0x%x) "
        "ista(o4=0x%x o6=0x%x dsi=0x%x base=0x%x/0x%x) "
        "cum(o4_min=0x%x o6_min=0x%x urg=%u/%u) ro=1 hz_clamp=0",
        samples, o4_min, o4_max, o4_urg, o6_min, o6_max, o6_urg,
        r0_min, r0_max, r2_last, o4_slow, o6_slow,
        r0_con, r0_fc, r0_g0, r2_con, r2_fc, r2_g0,
        o4_ista, o6_ista, dsi_ista, gTgP3BaseO4Ista, gTgP3BaseO6Ista,
        cum_o4_min, cum_o6_min, gTgP3O4UrgHits, gTgP3O6UrgHits);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
fb_flip_mode_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)__atomic_load_n(&gTgFlipMode, __ATOMIC_RELAXED);
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err == 0 && req->newptr != USER_ADDR_NULL) {
        if (val < 0) val = 0;
        if (val > 2) val = 2;
        __atomic_store_n(&gTgFlipMode, (uint32_t)val, __ATOMIC_RELAXED);
    }
    return err;
}

static int
fb_shift_catch_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static char buf[2048];
    (void)hakios_fb_shift_catch_format(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static uint32_t gTgTestPatternMode = 1u; /* 0=idle, 1=flip-only, 2=wc-bufA-no-flip, 3=wc-bufB-no-flip, 4=cached-ram-dc-cvac-no-flip */

static int
fb_test_pattern_mode_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)__atomic_load_n(&gTgTestPatternMode, __ATOMIC_RELAXED);
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err == 0 && req->newptr != USER_ADDR_NULL) {
        if (val < 0) val = 0;
        if (val > 5) val = 5;
        __atomic_store_n(&gTgTestPatternMode, (uint32_t)val, __ATOMIC_RELAXED);
    }
    return err;
}

static int
fb_test_pattern_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char buf[384];
    uint32_t mode = __atomic_load_n(&gTgTestPatternMode, __ATOMIC_RELAXED);
    uint32_t frames = (mode == 0u) ? 288u : 550u;
    (void)hakios_fb_test_pattern_run(mode, frames, buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
disp_stock_diff_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    static char buf[3072];
    if (!tg_ensure_mmio()) {
        return SYSCTL_OUT(req, "disp_stock_diff: no_mmio", 24);
    }
    if (!gTgMmsys0Va)    gTgMmsys0Va    = ml_io_map(0x14000000ULL, 0x1000u);
    if (!gTgMmsys1Va)    gTgMmsys1Va    = ml_io_map(0x14400000ULL, 0x1000u);
    if (!gTgMipiTxVa)    gTgMipiTxVa    = ml_io_map(0x11f70000ULL, 0x1000u);
    if (!gTgPostmask0Va) gTgPostmask0Va = ml_io_map(0x1400f000ULL, 0x1000u);
    if (!gTgPostmask1Va) gTgPostmask1Va = ml_io_map(0x1440f000ULL, 0x1000u);

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
        "disp_stock_diff: fix=%u ovl0/1_src=0x%x/0x%x ovl4/6_dp=0x%x/0x%x\n",
        gTgStockFixLevel,
        tg_rd32(gTgOvl0Va, 0x02cu), tg_rd32(gTgOvl1Va, 0x02cu),
        tg_rd32(gTgOvl4Va, 0x024u), tg_rd32(gTgOvl6Va, 0x024u));
    if (gTgMipiTxVa && pos + 200 < sizeof(buf)) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "  mipi_tx(11f70000): 00=%x 04=%x 08=%x 10=%x 14=%x 20=%x 28=%x 2c=%x 30=%x 34=%x 38=%x 3c=%x\n",
            tg_rd32(gTgMipiTxVa, 0x00u), tg_rd32(gTgMipiTxVa, 0x04u),
            tg_rd32(gTgMipiTxVa, 0x08u), tg_rd32(gTgMipiTxVa, 0x10u),
            tg_rd32(gTgMipiTxVa, 0x14u), tg_rd32(gTgMipiTxVa, 0x20u),
            tg_rd32(gTgMipiTxVa, 0x28u), tg_rd32(gTgMipiTxVa, 0x2cu),
            tg_rd32(gTgMipiTxVa, 0x30u), tg_rd32(gTgMipiTxVa, 0x34u),
            tg_rd32(gTgMipiTxVa, 0x38u), tg_rd32(gTgMipiTxVa, 0x3cu));
    }
    if (gTgDsi0Va && pos + 450 < sizeof(buf)) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "  dsi0(00..94): 0c=%x 10=%x 14=%x 18=%x 1c=%x 28=%x 58=%x 60=%x 64=%x 6c=%x 74=%x 88=%x 90=%x\n"
            "  dsi0(a0..130): a0=%x a4=%x a8=%x 100=%x 104=%x 108=%x 10c=%x 110=%x 114=%x 118=%x 11c=%x 120=%x 128=%x 12c=%x\n"
            "  dsi0(148..1d8): 148=%x 14c=%x 150=%x 154=%x 158=%x 15c=%x 160=%x 1c0=%x 1c4=%x 1cc=%x 1d4=%x 1d8=%x\n"
            "  dsi0(400..438): 400=%x 404=%x 40c=%x 410=%x 414=%x 418=%x 424=%x 428=%x 42c=%x 430=%x 434=%x 438=%x\n",
            tg_rd32(gTgDsi0Va, 0x0cu), tg_rd32(gTgDsi0Va, 0x10u), tg_rd32(gTgDsi0Va, 0x14u),
            tg_rd32(gTgDsi0Va, 0x18u), tg_rd32(gTgDsi0Va, 0x1cu), tg_rd32(gTgDsi0Va, 0x28u),
            tg_rd32(gTgDsi0Va, 0x58u), tg_rd32(gTgDsi0Va, 0x60u), tg_rd32(gTgDsi0Va, 0x64u),
            tg_rd32(gTgDsi0Va, 0x6cu), tg_rd32(gTgDsi0Va, 0x74u), tg_rd32(gTgDsi0Va, 0x88u),
            tg_rd32(gTgDsi0Va, 0x90u),
            tg_rd32(gTgDsi0Va, 0xa0u), tg_rd32(gTgDsi0Va, 0xa4u), tg_rd32(gTgDsi0Va, 0xa8u),
            tg_rd32(gTgDsi0Va, 0x100u), tg_rd32(gTgDsi0Va, 0x104u), tg_rd32(gTgDsi0Va, 0x108u),
            tg_rd32(gTgDsi0Va, 0x10cu), tg_rd32(gTgDsi0Va, 0x110u), tg_rd32(gTgDsi0Va, 0x114u),
            tg_rd32(gTgDsi0Va, 0x118u), tg_rd32(gTgDsi0Va, 0x11cu), tg_rd32(gTgDsi0Va, 0x120u),
            tg_rd32(gTgDsi0Va, 0x128u), tg_rd32(gTgDsi0Va, 0x12cu),
            tg_rd32(gTgDsi0Va, 0x148u), tg_rd32(gTgDsi0Va, 0x14cu), tg_rd32(gTgDsi0Va, 0x150u),
            tg_rd32(gTgDsi0Va, 0x154u), tg_rd32(gTgDsi0Va, 0x158u), tg_rd32(gTgDsi0Va, 0x15cu),
            tg_rd32(gTgDsi0Va, 0x160u), tg_rd32(gTgDsi0Va, 0x1c0u), tg_rd32(gTgDsi0Va, 0x1c4u),
            tg_rd32(gTgDsi0Va, 0x1ccu), tg_rd32(gTgDsi0Va, 0x1d4u), tg_rd32(gTgDsi0Va, 0x1d8u),
            tg_rd32(gTgDsi0Va, 0x400u), tg_rd32(gTgDsi0Va, 0x404u), tg_rd32(gTgDsi0Va, 0x40cu),
            tg_rd32(gTgDsi0Va, 0x410u), tg_rd32(gTgDsi0Va, 0x414u), tg_rd32(gTgDsi0Va, 0x418u),
            tg_rd32(gTgDsi0Va, 0x424u), tg_rd32(gTgDsi0Va, 0x428u), tg_rd32(gTgDsi0Va, 0x42cu),
            tg_rd32(gTgDsi0Va, 0x430u), tg_rd32(gTgDsi0Va, 0x434u), tg_rd32(gTgDsi0Va, 0x438u));
    }
    if (gTgRdma0Va && gTgRdma2Va && pos + 300 < sizeof(buf)) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "  rdma0: 1c=%x 30=%x 34=%x 3c=%x 40=%x a8=%x ac=%x c8=%x d0=%x d4=%x d8=%x dc=%x e8=%x\n"
            "  rdma2: 1c=%x 30=%x 34=%x 3c=%x 40=%x a8=%x ac=%x c8=%x d0=%x d4=%x d8=%x dc=%x e8=%x\n",
            tg_rd32(gTgRdma0Va, 0x1cu), tg_rd32(gTgRdma0Va, 0x30u), tg_rd32(gTgRdma0Va, 0x34u),
            tg_rd32(gTgRdma0Va, 0x3cu), tg_rd32(gTgRdma0Va, 0x40u), tg_rd32(gTgRdma0Va, 0xa8u),
            tg_rd32(gTgRdma0Va, 0xacu), tg_rd32(gTgRdma0Va, 0xc8u), tg_rd32(gTgRdma0Va, 0xd0u),
            tg_rd32(gTgRdma0Va, 0xd4u), tg_rd32(gTgRdma0Va, 0xd8u), tg_rd32(gTgRdma0Va, 0xdcu),
            tg_rd32(gTgRdma0Va, 0xe8u),
            tg_rd32(gTgRdma2Va, 0x1cu), tg_rd32(gTgRdma2Va, 0x30u), tg_rd32(gTgRdma2Va, 0x34u),
            tg_rd32(gTgRdma2Va, 0x3cu), tg_rd32(gTgRdma2Va, 0x40u), tg_rd32(gTgRdma2Va, 0xa8u),
            tg_rd32(gTgRdma2Va, 0xacu), tg_rd32(gTgRdma2Va, 0xc8u), tg_rd32(gTgRdma2Va, 0xd0u),
            tg_rd32(gTgRdma2Va, 0xd4u), tg_rd32(gTgRdma2Va, 0xd8u), tg_rd32(gTgRdma2Va, 0xdcu),
            tg_rd32(gTgRdma2Va, 0xe8u));
    }
    if (gTgPostmask0Va && gTgPostmask1Va && pos + 160 < sizeof(buf)) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "  pm0/1: 00=%x/%x 04=%x/%x 20=%x/%x 30=%x/%x b0=%x/%x\n",
            tg_rd32(gTgPostmask0Va, 0x00u), tg_rd32(gTgPostmask1Va, 0x00u),
            tg_rd32(gTgPostmask0Va, 0x04u), tg_rd32(gTgPostmask1Va, 0x04u),
            tg_rd32(gTgPostmask0Va, 0x20u), tg_rd32(gTgPostmask1Va, 0x20u),
            tg_rd32(gTgPostmask0Va, 0x30u), tg_rd32(gTgPostmask1Va, 0x30u),
            tg_rd32(gTgPostmask0Va, 0xb0u), tg_rd32(gTgPostmask1Va, 0xb0u));
    }
    if (gTgMmsys0Va && gTgMmsys1Va && pos + 120 < sizeof(buf)) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "  mmsys0/1: f4=%x/%x 400=%x/%x\n",
            tg_rd32(gTgMmsys0Va, 0x0f4u), tg_rd32(gTgMmsys1Va, 0x0f4u),
            tg_rd32(gTgMmsys0Va, 0x400u), tg_rd32(gTgMmsys1Va, 0x400u));
    }
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static bool
tg_wait_vfp_window_brief(void)
{
    uint64_t dl = tg_now_us() + 40000ull;
    while (tg_now_us() < dl && (tg_rd32(gTgDsi0Va, 0x164u) & HK_TG_DSI0_VFP_BIT) != 0u) {
        __asm__ volatile ("yield" ::: "memory");
    }
    while (tg_now_us() < dl) {
        uint32_t s = tg_rd32(gTgDsi0Va, 0x164u);
        uint32_t d4 = tg_rd32(gTgOvl4Va, 0x240u);
        uint32_t d6 = tg_rd32(gTgOvl6Va, 0x240u);
        if (hakios_tearguard_in_common_window(s, d4, d6)) {
            return true;
        }
        __asm__ volatile ("yield" ::: "memory");
    }
    return false;
}

static int
disp_stock_fix_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    int val = (int)__atomic_load_n(&gTgStockFixLevel, __ATOMIC_RELAXED);
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err != 0 || req->newptr == USER_ADDR_NULL) {
        return err;
    }
    if (val < 0) val = 0;
    if (val > 2) val = 2;
    if (!tg_ensure_mmio() || !gTgRdma0Va || !gTgRdma2Va) {
        return ENXIO;
    }
    if (!gTgMmsys0Va) gTgMmsys0Va = ml_io_map(0x14000000ULL, 0x1000u);
    if (!gTgMmsys1Va) gTgMmsys1Va = ml_io_map(0x14400000ULL, 0x1000u);
    if (!gTgMmsys0Va || !gTgMmsys1Va) {
        return ENXIO;
    }

    if (!gTgStockSaved) {
        for (unsigned i = 0; i < 12u; i++) {
            gTgOrigRdma0[i] = tg_rd32(gTgRdma0Va, gTgRdmaOffs[i]);
            gTgOrigRdma2[i] = tg_rd32(gTgRdma2Va, gTgRdmaOffs[i]);
        }
        gTgOrigOvl0Src = tg_rd32(gTgOvl0Va, 0x02cu);
        gTgOrigOvl1Src = tg_rd32(gTgOvl1Va, 0x02cu);
        gTgOrigMm0F4   = tg_rd32(gTgMmsys0Va, 0x0f4u);
        gTgOrigMm0400  = tg_rd32(gTgMmsys0Va, 0x400u);
        gTgOrigMm1F4   = tg_rd32(gTgMmsys1Va, 0x0f4u);
        gTgOrigMm1400  = tg_rd32(gTgMmsys1Va, 0x400u);
        gTgStockSaved  = true;
    }

    (void)tg_wait_vfp_window_brief();
    boolean_t irq = ml_set_interrupts_enabled(FALSE);
    if (val == 0) {
        /* Restore exact boot originals in reverse order */
        tg_wr32(gTgMmsys1Va, 0x400u, gTgOrigMm1400);
        tg_wr32(gTgMmsys1Va, 0x0f4u, gTgOrigMm1F4);
        tg_wr32(gTgMmsys0Va, 0x400u, gTgOrigMm0400);
        tg_wr32(gTgMmsys0Va, 0x0f4u, gTgOrigMm0F4);
        tg_wr32(gTgOvl0Va, 0x02cu, gTgOrigOvl0Src);
        tg_wr32(gTgOvl1Va, 0x02cu, gTgOrigOvl1Src);
        for (unsigned i = 0; i < 12u; i++) {
            tg_wr32(gTgRdma0Va, gTgRdmaOffs[i], gTgOrigRdma0[i]);
            tg_wr32(gTgRdma2Va, gTgRdmaOffs[i], gTgOrigRdma2[i]);
        }
        __asm__ volatile ("dsb sy" ::: "memory");
    } else if (val == 1) {
        /* Level 1: Stock HyperOS 2 144 Hz RDMA0/RDMA2 golden table only */
        for (unsigned i = 0; i < 12u; i++) {
            tg_wr32(gTgRdma0Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
            tg_wr32(gTgRdma2Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
        }
        tg_wr32(gTgOvl0Va, 0x02cu, gTgOrigOvl0Src);
        tg_wr32(gTgOvl1Va, 0x02cu, gTgOrigOvl1Src);
        tg_wr32(gTgMmsys1Va, 0x400u, gTgOrigMm1400);
        tg_wr32(gTgMmsys1Va, 0x0f4u, gTgOrigMm1F4);
        tg_wr32(gTgMmsys0Va, 0x400u, gTgOrigMm0400);
        tg_wr32(gTgMmsys0Va, 0x0f4u, gTgOrigMm0F4);
        __asm__ volatile ("dsb sy" ::: "memory");
    } else {
        /* Level 2: Level 1 + Stock OVL0/1 relay bit 0x100 + Stock MMSYS0/1 SODI (0xf500 / 0x7) */
        for (unsigned i = 0; i < 12u; i++) {
            tg_wr32(gTgRdma0Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
            tg_wr32(gTgRdma2Va, gTgRdmaOffs[i], gTgStockRdma144[i]);
        }
        tg_wr32(gTgOvl0Va, 0x02cu, 0x00000100u);
        tg_wr32(gTgOvl1Va, 0x02cu, 0x00000100u);
        tg_wr32(gTgMmsys0Va, 0x0f4u, 0x0000f500u);
        tg_wr32(gTgMmsys0Va, 0x400u, 0x00000007u);
        tg_wr32(gTgMmsys1Va, 0x0f4u, 0x0000f500u);
        tg_wr32(gTgMmsys1Va, 0x400u, 0x00000007u);
        __asm__ volatile ("dsb sy" ::: "memory");
    }
    (void)ml_set_interrupts_enabled(irq);
    __atomic_store_n(&gTgStockFixLevel, (uint32_t)val, __ATOMIC_RELAXED);
    return 0;
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_stock_diff, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_stock_diff_sysctl, "A",
    "RO diff dump of MIPI_TX, DSI0, RDMA0/2, OVL0/1/4/6, POSTMASK0/1, MMSYS0/1 vs Stock HyperOS 2");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_stock_fix, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, disp_stock_fix_sysctl, "I",
    "Stock HyperOS 2 144Hz display register alignment (0=restore, 1=RDMA144, 2=+OVL0/1_0x100+SODI)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_shift_catch, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_shift_catch_sysctl, "A",
    "MiniIOMobileFramebuffer exact F2051 shifted-clock catcher in upstream IOSurface (RO)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_test_pattern_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, fb_test_pattern_mode_sysctl, "I",
    "Test pattern mode: 0=idle, 1=flip-only, 2=wc-bufA, 3=wc-bufB, 4=cached-cvac, 5=wc+flip");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_test_pattern, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_test_pattern_sysctl, "A",
    "Pure-kernel static 22:00 top-band hardware bisect test pattern (mode via fb_test_pattern_mode)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_flip_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, fb_flip_mode_sysctl, "I",
    "TearGuard flip mode (0=single-buf A only, 1=A/B SOF-latch, 2=A/B + RDMA0 y>=260 guard)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_tearguard, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_tearguard_sysctl, "A",
    "Wave 45 MT6895 dual-OVL4/6 tear-guard Phase 1 RO prereq & 32-edge VFP+WAIT_SOF window probe");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_tearguard_p2, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_tearguard_p2_sysctl, "A",
    "Wave 45 MT6895 dual-OVL4/6 tear-guard Phase 2 gated static A->B->A atomic flip test");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_tearguard_p3, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_tearguard_p3_sysctl, "A",
    "Wave 45 Phase 3 live MiniIOMobileFramebuffer dual-OVL4/6 atomic A/B flip telemetry");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_tearguard_bench, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_tearguard_bench_sysctl, "A",
    "Wave 45 Phase 3 live 60-frame dynamic A<->B dual-OVL4/6 tear-free flip benchmark");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_ab_check, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_ab_check_sysctl, "A",
    "Wave 45 Phase 3 live Buffer A vs Buffer B byte-for-byte pixel coherency check (RO)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_top_audit, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_top_audit_sysctl, "A",
    "MiniIOMobileFramebuffer upstream IOSurface vs fShadow top-left status-bar forensic audit (RO)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, fb_tl_trace, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, fb_tl_trace_sysctl, "A",
    "MiniIOMobileFramebuffer top-left frame-by-frame pixel/ASCII & RDMA0 forensic trace (RO)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_pipe_sym, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_pipe_sym_sysctl, "A",
    "MT6895 OVL4/OVL6 & RDMA0/RDMA2 live FIFO/urgent/INTSTA symmetry probe (RO)");
#endif
