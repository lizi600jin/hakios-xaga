#ifndef HAKIOS_MT6895_DISP_TEARGUARD_H
#define HAKIOS_MT6895_DISP_TEARGUARD_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Wave 45: MT6895 xaga Dual-Pipe (OVL4 + OVL6) Tear-Free Double-Buffer
 *          & VSYNC/GCE-D Atomic Flip Engine
 *   - Grounded in XAGA-SCANOUT-PLAN.md verified hardware map:
 *       Buffer A: 0xfe14e000 (right +0x870 = 0xfe14e870), pitch 0x1100
 *       Buffer B: 0xff5c4000 (right +0x870 = 0xff5c4870), slot 2 16KiB aligned
 *       OVL4 L0 : 0x14004f40 (MSB 0x14004f4c), OVL6 L0: 0x14404f40 (MSB 0x14404f4c)
 *       LARB0/20 port9 NONSEC_CON: 0x140213a4 / 0x144213a4 (bit0 = MMU_EN)
 *       DSI0 VFP_PERIOD: 0x14017164[12], OVL FLOW_CTRL_DBG: +0x240 & 0x3ff == 2 (WAIT_SOF)
 *       GCE-D @ 0x1e980000: DSI0_EOF event = 313 (0x139), SOF event = 278 (0x116)
 *   - Hard invariant: disp_hz_clamp == 0 (never throttle 60/90/120/144 Hz)
 */

#define HK_TG_BUF_A_PA            0xFE14E000u
#define HK_TG_BUF_B_PA            0xFF5C4000u
#define HK_TG_RIGHT_OFF           0x00000870u
#define HK_TG_BUF_LEN             0x00A38000u
#define HK_TG_PITCH               0x00001100u

#define HK_TG_OVL4_L0_ADDR        0x14004F40u
#define HK_TG_OVL6_L0_ADDR        0x14404F40u
#define HK_TG_OVL_WAIT_SOF_MASK   0x000003FFu
#define HK_TG_OVL_WAIT_SOF_VAL    0x00000002u
#define HK_TG_DSI0_VFP_BIT        (1u << 12)
#define HK_TG_LARB_MMU_EN_BIT     (1u << 0)

#define HK_TG_GCE_EVT_DSI0_EOF    313u  /* 0x139 */
#define HK_TG_GCE_EVT_DSI0_SOF    278u  /* 0x116 */

typedef enum {
    HK_TG_STATE_DISABLED        = 0,
    HK_TG_STATE_IDLE            = 1,
    HK_TG_STATE_PENDING_WINDOW  = 2,
    HK_TG_STATE_WAIT_SOF_ACK    = 3,
    HK_TG_STATE_FROZEN_FAULT    = 4,
} hk_tg_state_t;

typedef struct {
    uint32_t addr;
    uint32_t val;
} hk_tg_reg_write_t;

typedef struct {
    uint32_t gce_wait_event;
    uint32_t op_count;
    hk_tg_reg_write_t ops[2];
    bool     use_abs_fallback_right; /* 0x1440 not in gce-subsys table */
    bool     commit_allowed;
} hk_tg_flip_pkt_t;

typedef struct {
    hk_tg_state_t state;
    uint32_t      buf_pa[2];
    uint8_t       front_idx;        /* 0 = A, 1 = B */
    uint8_t       pending_idx;
    bool          mmu_identity_ok;
    bool          write_unlocked;   /* default false: RO/dry-run until verified */
    uint32_t      disp_hz_clamp;    /* invariant: ALWAYS 0 */
    uint32_t      flips_committed;
    uint32_t      flips_retired;
    uint32_t      missed_windows;
    uint32_t      timeouts;
    uint32_t      underruns;
} hk_disp_tearguard_t;

void hakios_tearguard_init(hk_disp_tearguard_t *tg);
bool hakios_tearguard_verify_ro_prereq(hk_disp_tearguard_t *tg,
                                       uint32_t larb0_nonsec, uint32_t larb20_nonsec,
                                       uint32_t ovl4_addr, uint32_t ovl6_addr,
                                       uint32_t ovl4_msb, uint32_t ovl6_msb);
uint8_t hakios_tearguard_back_idx(const hk_disp_tearguard_t *tg);
bool hakios_tearguard_in_common_window(uint32_t dsi0_vfp_reg, uint32_t ovl4_dbg, uint32_t ovl6_dbg);
bool hakios_tearguard_queue_flip(hk_disp_tearguard_t *tg, uint8_t target_idx);
bool hakios_tearguard_try_commit(hk_disp_tearguard_t *tg, uint32_t dsi0_vfp_reg,
                                 uint32_t ovl4_dbg, uint32_t ovl6_dbg,
                                 bool use_gce_cmdq, hk_tg_flip_pkt_t *pkt);
bool hakios_tearguard_on_sof_ack(hk_disp_tearguard_t *tg, bool ovl4_acked, bool ovl6_acked, bool underrun);
void hakios_tearguard_on_timeout(hk_disp_tearguard_t *tg);
bool hakios_tearguard_recover_to_a(hk_disp_tearguard_t *tg, uint32_t dsi0_vfp_reg,
                                   uint32_t ovl4_dbg, uint32_t ovl6_dbg, hk_tg_flip_pkt_t *pkt);

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
bool    hakios_tearguard_p3_attach(uint32_t buf_a_pa, uint32_t pitch,
                                   uint32_t *buf_a_out, uint32_t *buf_b_out);
bool    hakios_tearguard_p3_flip(uint8_t target_idx, uint32_t timeout_us);
uint8_t hakios_tearguard_p3_front(void);
bool    hakios_tearguard_p3_is_active(void);
void    hakios_tearguard_p3_snapshot_ovl(uint32_t *o4_addr, uint32_t *o6_addr,
                                         uint32_t *o4_ista, uint32_t *o6_ista,
                                         uint32_t *dsi_ista);
void    hakios_tearguard_p3_get_counts(uint32_t *flips, uint32_t *in_win,
                                       uint32_t *out_win, uint32_t *timeouts,
                                       uint32_t *wr_max_us);
void    hakios_tearguard_p3_pipe_stats(uint32_t *o4_ista, uint32_t *o6_ista,
                                       uint32_t *r0_ff, uint32_t *r2_ff,
                                       uint32_t *o4_fifo_min, uint32_t *o6_fifo_min,
                                       uint32_t *o4_urg_hits, uint32_t *o6_urg_hits);
void    hakios_tearguard_p3_soflatch_stats(uint32_t *latched, uint32_t *fall_min_us,
                                           uint32_t *fall_avg_us, uint32_t *fall_max_us,
                                           uint32_t *fall_timeouts, uint32_t *fall_last_us);
#endif

#ifdef __cplusplus
}
#endif
#endif
