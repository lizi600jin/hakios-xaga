/*
 * MT6895 MDP IOMMU (0x1e810000) + VCP P1a shared core logic.
 * Pure C99 with zero XNU-only headers so the exact same implementation compiles into:
 *   1) XNU kernel driver (mtk/mt6895/drivers/vdec/hakios.mt6895_vcp.c)
 *   2) Host ASan + UBSan fault-injection regression suite (tools/tests/test_r17_vcp_p1a.c)
 *
 * Strictly follows Sol R17-2 / R17-3 / R17-4 hardware specifications:
 *   - Domain 7 aperture: [0x150000000, 0x160000000) (port 0x70422)
 *   - ARMv7s + MTK 34-bit IOVA / 35-bit data PA / low-4GiB PGD (64 KiB) & L2 (1 KiB)
 *   - 8 vcp_mem_tbl regions: 0x78000, 0x8000, 0x180000, 0x400 x 4, 0x100000 (mapped span 0x304000)
 *   - Never touches DISP IOMMU (0x1e802000), bank1..4, LARB NON_SEC_CON, SLP9/F08, or bee00000 FW backup.
 */

#ifndef HAKIOS_MT6895_VCP_CORE_H
#define HAKIOS_MT6895_VCP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical MMIO bases (MT6895 / xaga live Android DT verified) */
#define VCP_TOPCKGEN_BASE         0x10000000ull
#define VCP_INFRACFG_BASE         0x10001000ull
#define VCP_LAT_MISC_BASE         0x16010000ull
#define VCP_LAT_VLD_RESET         0x16011108ull
#define VCP_VDEC_BASE_REG         0x16000000ull
#define VCP_CORE_UFO_CTRL         0x1600088cull
#define VCP_CORE_BREAK_REQ        0x16025100ull
#define VCP_CORE_BREAK_STA        0x16025104ull
#define VCP_CORE_VLD_RESET        0x16020108ull
#define VCP_LAT_BREAK_REQ         (VCP_LAT_MISC_BASE + 0x100u)
#define VCP_LAT_BREAK_STA         (VCP_LAT_MISC_BASE + 0x104u)
#define VCP_VDE0_CG_BASE          0x1600f000ull
#define VCP_VDE1_CG_BASE          0x1602f000ull
#define VCP_SPM_BASE              0x1c001000ull
#define VCP_MMINFRA_CFG_BASE      0x1e800000ull
#define VCP_MDP_IOMMU_BASE        0x1e810000ull
#define VCP_DISP_IOMMU_BASE       0x1e802000ull
#define VCP_SEC_IOMMU_DISP_INIT   0x00400ull
#define VCP_SEC_IOMMU_DISP_IRQ_EN 0x00401ull
#define VCP_CFGREG_BASE           0x1ec24000ull
#define VCP_CORE0_BASE            0x1ec30000ull
#define VCP_MBOX0_BASE            0x1ecfb000ull
#define VCP_MBOX1_BASE            0x1ecfc000ull
#define VCP_MBOX3_BASE            0x1ecfe000ull

/* SPM / MMINFRA / TOPCKGEN / INFRACFG / VDE CG offsets (Sol R17-11/12 §2 verified) */
#define VCP_SPM_PWR_CFG_EN_OFF    0x000u   /* 0x1c001000: 0x0b160001 unlock (mask 0xffff0001) */
#define VCP_SPM_VDE0_OFF          0xe34u   /* PD21 VDE0/LAT (clean OFF = 0x1112) */
#define VCP_SPM_VDE1_OFF          0xe38u   /* PD22 VDE1/CORE (clean OFF = 0x1112) */
#define VCP_SPM_MM_INFRA_OFF      0xe6cu   /* 0x1c001e6c: bit31:30=11 dual ACK ON */
#define VCP_SPM_MM_PROC_OFF       0xe70u   /* 0x1c001e70: 0xc000224d = ON + SRAM ON (active-high SLP9/ACK13) */
#define VCP_SPM_F34_OFF           0xf34u   /* 0x1c001f34: bit28 checked by BL31 RESET_RELEASE 28e70 */
#define VCP_SPM_F38_OFF           0xf38u   /* 0x1c001f38: bit28 checked by BL31 RESET_RELEASE 28e70 */
#define VCP_SPM_F34_BIT28         (1u << 28)
#define VCP_SPM_PWR_RST_B         (1u << 0)
#define VCP_SPM_PWR_ISO           (1u << 1)
#define VCP_SPM_PWR_ON            (1u << 2)
#define VCP_SPM_PWR_ON_2ND        (1u << 3)
#define VCP_SPM_PWR_CLK_DIS       (1u << 4)
#define VCP_SPM_SRAM_PDN          (1u << 8)
#define VCP_SPM_SRAM_PDN_ACK      (1u << 12)
#define VCP_SPM_PWR_ACK_BOTH      0xc0000000u
#define VCP_SPM_VDE_CLEAN_OFF     (VCP_SPM_SRAM_PDN_ACK | VCP_SPM_SRAM_PDN | VCP_SPM_PWR_CLK_DIS | VCP_SPM_PWR_ISO)
#define VCP_TOPCKGEN_UPD2_OFF     0x00cu   /* 0x1000000c: bit2 (0x4) updates vdec_sel (clk-mt6895.ko) */
#define VCP_TOPCKGEN_CFG16_OFF    0x110u   /* 0x10000110: VDEC_SEL parent[3:0], PDN bit7 (0=ON) */
#define VCP_TOPCKGEN_CFG16_SET_OFF 0x114u
#define VCP_TOPCKGEN_CFG16_CLR_OFF 0x118u
#define VCP_VDEC_UPD_BIT          (1u << 2)
#define VCP_VDEC_MUX_MASK         0x0000000fu
#define VCP_VDEC_PARENT_MAINPLL_D5_D2 4u   /* 218.4 MHz OPP0 @ 0.575V (stock Android 64x64 freq) */
#define VCP_VDEC_SEL_PDN_BIT      (1u << 7)
#define VCP_IFR_MMSYS0_SET_OFF    0xc14u
#define VCP_IFR_MMSYS0_CLR_OFF    0xc18u
#define VCP_IFR_MMSYS0_STA_OFF    0xc1cu
#define VCP_IFR_MMSYS1_SET_OFF    0xc24u
#define VCP_IFR_MMSYS1_CLR_OFF    0xc28u
#define VCP_IFR_MMSYS1_STA_OFF    0xc2cu
/* VDE0/VDE1 CG (setclr_inv: SET=ON, CLR=OFF; Sol R17-12 §2 subsys = LARB bit0 ONLY) */
#define VCP_VDE_CG_CORE_STA_OFF   0x000u
#define VCP_VDE_CG_CORE_SET_OFF   0x000u
#define VCP_VDE_CG_CORE_CLR_OFF   0x004u
#define VCP_VDE_CG_LARB_SET_OFF   0x008u
#define VCP_VDE_CG_LARB_CLR_OFF   0x00cu
#define VCP_VDE_CG_LAT_STA_OFF    0x200u
#define VCP_VDE_CG_LAT_SET_OFF    0x200u
#define VCP_VDE_CG_LAT_CLR_OFF    0x204u
#define VCP_VDE_CG_ENG_MASK       0x111u
#define VCP_MMINFRA_CG1_STA_OFF   0x110u
#define VCP_MMINFRA_CG0_STA_OFF   0x100u   /* 0x1e800100: bit2=0 means mminfra_smi bclk ON */
#define VCP_TOPCKGEN_UPD0_OFF     0x004u   /* 0x10000004: bit9 (0x200) updates mmup_sel */
#define VCP_TOPCKGEN_CFG2_OFF     0x030u   /* 0x10000030: mmup_sel mux[10:8], gate[15] (1=disable) */
#define VCP_TOPCKGEN_CFG2_SET_OFF 0x034u
#define VCP_TOPCKGEN_CFG2_CLR_OFF 0x038u
#define VCP_MMUP_UPD_BIT          (1u << 9)
#define VCP_MMUP_GATE_BIT         (1u << 15)
#define VCP_MMUP_MUX_MASK         0x00000700u
#define VCP_MMUP_MUX_SHIFT        8u
#define VCP_MMUP_PARENT_26M       0u
#define VCP_MMUP_PARENT_MAINPLL_D3 5u

/* MDP IOMMU normal bank0 (0x1e810000) offsets (Sol R17-4 §4.1) */
#define MDP_MMU_PT_BASE           0x000u
#define MDP_MMU_INVALIDATE        0x020u   /* 1=range, 2=all */
#define MDP_MMU_INVLD_START_A     0x024u
#define MDP_MMU_INVLD_END_A       0x028u
#define MDP_MMU_INV_SEL           0x02cu   /* 3=inv both */
#define MDP_MMU_MISC_CTRL         0x048u   /* clear bits 1,3,17,19 -> old & 0xfff5fff5 */
#define MDP_MMU_DCM_DIS           0x050u   /* 0 */
#define MDP_MMU_WR_LEN_CTRL       0x054u   /* do NOT modify on MT6895 */
#define MDP_MMU_CTRL              0x110u   /* old | 0xa (bits 1,3) */
#define MDP_MMU_IVRP_PADDR        0x114u   /* (u32)(pa | (pa >> 32)) */
#define MDP_MMU_INT_CONTROL0      0x120u
#define MDP_MMU_INT_MAIN_CONTROL  0x124u
#define MDP_MMU_CPE_DONE          0x12cu   /* poll != 0, write 0 to clear */
/* Bank0 strictly read-only fault status registers (Sol R17-9 §4; NEVER clear or call TF_DUMP op5!) */
#define MDP_MMU_FAULT_ST0         0x130u
#define MDP_MMU_FAULT_ST1         0x134u
#define MDP_MMU_FAULT_VA0         0x13cu
#define MDP_MMU_FAULT_VA1         0x140u
#define MDP_MMU_INVLD_PA0         0x144u
#define MDP_MMU_INVLD_PA1         0x148u
#define MDP_MMU_INT_ID0           0x150u
#define MDP_MMU_INT_ID1           0x154u

/* VCP core/cfg/mailbox offsets (Sol R17-3 §5/§6, R17-10 §1/§2) */
#define VCP_CFG_CLR_SPM_OFF       0x094u   /* 0x1ec24094: write 1 clears VCP->SPM */
#define VCP_CFG_GIPC4_SETCLR_OFF  0x098u   /* 0x1ec24098: write 0x20000 halts VCP */
#define VCP_CFG_GIPC4_CLR_OFF     0x09cu   /* 0x1ec2409c: RO GIPC pending/CLR */
#define VCP_GIPC4_HALT_BIT        0x00020000u
#define VCP_CORE0_RSTN_CLR_OFF    0x000u   /* 0x1ec30000 RO diag */
#define VCP_CORE0_RSTN_SET_OFF    0x004u   /* 0x1ec30004 RO diag */
#define VCP_CORE0_DBG_CTRL_OFF    0x010u   /* 0x1ec30010 RO diag ONLY (never write selector!) */
#define VCP_CORE0_R1C_OFF         0x01cu   /* 0x1ec3001c RO diag */
#define VCP_CORE0_RES20_OFF       0x020u   /* 0x1ec30020 RO diag */
#define VCP_CORE0_RES24_OFF       0x024u   /* 0x1ec30024 RO diag */
#define VCP_CORE0_RES28_OFF       0x028u   /* 0x1ec30028 RO diag */
#define VCP_CORE0_RES2C_OFF       0x02cu   /* 0x1ec3002c RO diag */
#define VCP_CORE0_WDT_IRQ_OFF     0x030u   /* 0x1ec30030 RO diag */
#define VCP_CORE0_WDT_CFG_OFF     0x034u   /* 0x1ec30034 RO diag */
#define VCP_CORE0_WDT_R38_OFF     0x038u   /* 0x1ec30038 RO diag */
#define VCP_CORE0_SHARE_IOVA_OFF  0x044u   /* 0x1ec30044: PACK(minIOVA) */
#define VCP_CORE0_SHARE_SPAN_OFF  0x048u   /* 0x1ec30048: mapped span */
#define VCP_CORE0_REBOOT_GPR_OFF  0x054u   /* 0x1ec30054: hart0 expects 0x34 after halt */
#define VCP_CORE0_REBOOT_GPR1_OFF 0x058u   /* 0x1ec30058: hart1 reboot GPR (RO diag) */
#define VCP_CORE0_BOOT_SYNC_OFF   0x05cu   /* 0x1ec3005c: dual-hart boot sync flag (RO diag) */
#define VCP_CORE0_STATUS_OFF      0x070u   /* 0x1ec30070: full value == 0x7 (gated+hart0+hart1) */
#define VCP_CORE0_MON_PC_OFF      0x080u   /* 0x1ec30080 RO live hart0 PC */
#define VCP_CORE0_MON_LR_OFF      0x084u   /* 0x1ec30084 RO live hart0 LR */
#define VCP_CORE0_MON_SP_OFF      0x088u   /* 0x1ec30088 RO live hart0 SP */
#define VCP_CORE0_TBUF_WPTR_OFF   0x08cu   /* 0x1ec3008c RO 32-entry TBUF write ptr */
#define VCP_CORE0_PC_LATCH_OFF    0x0d0u   /* 0x1ec300d0 RO latched hart0 PC */
#define VCP_CORE0_LR_LATCH_OFF    0x0d4u   /* 0x1ec300d4 RO latched hart0 LR */
#define VCP_CORE0_SP_LATCH_OFF    0x0d8u   /* 0x1ec300d8 RO latched hart0 SP */
#define VCP_CORE0_TBUF_DATA_OFF   0x0e0u   /* 0x1ec300e0..0xfc RO 8-word TBUF window */
#define VCP_CORE0_MON_H1PC_OFF    0x160u   /* 0x1ec30160 RO live hart1 PC */
#define VCP_CORE0_MON_H1LR_OFF    0x164u   /* 0x1ec30164 RO live hart1 LR */
#define VCP_CORE0_MON_H1SP_OFF    0x168u   /* 0x1ec30168 RO live hart1 SP */
#define VCP_CORE0_H1PC_LATCH_OFF  0x170u   /* 0x1ec30170 RO latched hart1 PC */
#define VCP_CORE0_H1LR_LATCH_OFF  0x174u   /* 0x1ec30174 RO latched hart1 LR */
#define VCP_CORE0_H1SP_LATCH_OFF  0x178u   /* 0x1ec30178 RO latched hart1 SP */
#define VCP_FW_SYNC_LOOP_LO       0xb78cu  /* FW 0xb78c..0xb798 dual-hart sync loop (Sol R17-10) */
#define VCP_FW_SYNC_LOOP_HI       0xb798u
#define VCP_BOOT_SYNC_BOTH_HARTS  0x3u     /* bit0|bit1 OR'd by hart0/hart1 */
#define VCP_STARTUP_SETTLE_MAX_US 200000u  /* 200 ms bounded settle cap (Sol R17-10 §2 #2) */
#define VCP_STARTUP_SETTLE_CONSEC 3u       /* consecutive converged samples */
#define VCP_REBOOT_GPR_OK         0x34u
#define VCP_CORE0_STATUS_HALTED   0x7u
#define VCP_EXPECTED_SRAM_SIZE    0x40000u

/* VDEC_1 mailbox0 (Sol R17-10 §3; vcp_a.img 0x931c..0x9342 -> IRQ 52 group 12 = hart1) */
#define VCP_MBOX0_TX_DATA_OFF     0x000u   /* OUT chan0 slot0 pin0, max 18 words (72B) */
#define VCP_MBOX0_RX_DATA_OFF     0x048u   /* IN  chan1 slot18 pin9, max 18 words (72B) */
#define VCP_MBOX0_SET_OFF         0x100u   /* bit0 busy/trigger (write 1 non-RMW) */
#define VCP_MBOX0_CLR_OFF         0x10cu   /* bit9 pending/W1C (0x200) */
#define VCP_MBOX0_TX_VDEC_MASK    (1u << 0)
#define VCP_MBOX0_RX_VDEC_MASK    (1u << 9)
#define VCP_MBOX0_MAX_WORDS       18u      /* 72 bytes = 8B wire hdr + <=64B payload */
#define VCP_VDEC_WIRE_HDR_BYTES   8u
#define VCP_VDEC_LOGICAL_ID       1u
#define VCP_VDEC_MSG_INIT         0xa000u
#define VCP_VDEC_MSG_START        0xa001u
#define VCP_VDEC_MSG_DEINIT       0xa003u
#define VCP_VDEC_MSG_DRAIN        0xa004u
#define VCP_VDEC_MSG_DRAIN_ACK    0xb004u
#define VCP_VDEC_MSG_SET_PARAM    0xa005u
#define VCP_VDEC_MSG_INIT_ACK     0xb000u
#define VCP_VDEC_FB_LOGICAL_ID    2u
#define VCP_VDEC_MSG_SET_FB       0xa007u
#define VCP_VDEC_MSG_SET_FB_ACK   0xb002u
#define VCP_VDEC_MSG_START_ACK    0xb001u
#define VCP_VDEC_MSG_DEINIT_ACK   0xb003u
#define VCP_VDEC_MSG_SET_PARAM_ACK 0xb005u
#define VCP_VDEC_VSI_BYTES        0x35b4u  /* Sol R17-11 §4 full VSI bounds */
#define VCP_DOM0_BS_IOVA          0x04000000ull /* MDP d0 outside reserved d1..d8 (Sol R17-12 §4) */
#define VCP_P2A_BS_COOKIE         0x484b564253000001ull /* sentinel BS-cookie; never leak kva */
#define VCP_VDEC_MSG_QUERY_CAP    0xa006u
#define VCP_VDEC_MSG_QUERY_ACK    0xb006u
#define VCP_VDEC_MSG_CORE_PREPARE 0xc001u
#define VCP_VDEC_MSG_CORE_RELEASE 0xc002u
#define VCP_VDEC_MSG_LAT_RELEASE  0xc004u

#define VCP_ENGINE_CORE 1u
#define VCP_ENGINE_LAT  2u
struct vcp_engine_plan {
	uint32_t engine_bit;
	uint32_t next_held;
	uint32_t reply_id;
	bool prepare;
};

/* Apply next_held only after both hardware operation and reply succeed.
 * Neither release nor START_ACK proves a frame has been produced. */
int vcp_engine_plan_rx(const uint32_t *rx, uint32_t words, uint64_t cookie,
    uint32_t held, struct vcp_engine_plan *plan);

#define VCP_VDEC_MSG_LAT_PREPARE  0xc003u
#define VCP_VDEC_MSG_MEM_ALLOC    0xc005u
#define VCP_VDEC_MSG_MEM_ACK      0xd005u
#define VCP_VDEC_MSG_MEM_FREE     0xc006u
#define VCP_VDEC_MSG_MEM_FREE_ACK 0xd006u
#define VCP_VDEC_MSG_CHECK_CODEC  0xc009u
#define VCP_VDEC_MSG_CHECK_ACK    0xd008u
#define VCP_VDEC_CODEC_H264       1u
#define VCP_VDEC_CODEC_H265       2u
#define VCP_P2A_MAX_C009_REPLIES  16u
#define VCP_VDEC_MEM_TYPE_WORK    0u       /* MDP domain8 [0x160000000, 0x170000000) */
#define VCP_VDEC_MEM_TYPE_HW      1u       /* VDEC HW working buf (mapped in d8 for VCP+VDEC access) */
/* H264_InitUBEWorkBuf: one 14 MiB ring + 1 KiB alignment allowance. */
#define VCP_VDEC_MEM_TYPE_UBE     2u
#define VCP_D1_UBE_IOVA           0x20000000ull
#define VCP_D1_UBE_BYTES          0xe00400u
#define VCP_D1_UBE_PAGES          ((VCP_D1_UBE_BYTES + VCP_PAGE_4K - 1u) / VCP_PAGE_4K)
#define VCP_D1_UBE_SPAN           (VCP_D1_UBE_PAGES * VCP_PAGE_4K)
#define VCP_D1_UBE_COOKIE         0x484b554245000001ull
#define VCP_VDEC_MEM_TYPE_SHM0    6u
#define VCP_DOM8_IOVA_BASE        0x160000000ull
#define VCP_DOM8_IOVA_END         0x170000000ull
/* Reserve the final 4 KiB IOVA for the separately backed SPS/PPS page. */
#define VCP_D8_WORK_PAGES         8192u
#define VCP_DOM8_BS_IOVA          (VCP_DOM8_IOVA_BASE + (VCP_D8_WORK_PAGES - 1ull) * VCP_PAGE_4K)
#define VCP_P2A_MAX_D8_SLOTS      64u
#define VCP_P2A_D8_VA_COOKIE_BASE 0x484b565700000100ull /* sentinel; never leak kva */
#define VCP_VDEC_QUERY_ID_8       8u
#define VCP_VDEC_QUERY_ID_9       9u
#define VCP_QCAP_QUERY8_BYTES     0x600u   /* 1536 B = 128 x 12B format entries */
#define VCP_QCAP_QUERY9_BYTES     0x1200u  /* 4608 B = 128 x 36B capability entries */
#define VCP_QCAP_QUERY8_STRIDE    12u
#define VCP_QCAP_QUERY9_STRIDE    36u
#define VCP_QCAP_ENTRY_COUNT      128u
#define VCP_P1B_MAX_C005_REPLIES  2u
#define VCP_P1B_SHM0_VA_COOKIE    0x484b56445f4d3000ull /* non-zero sentinel; never leak kva */

/* READY0 = mbox1 data 0x1ecfc040 / W1C 0x1ecfc10c bit 8; READY1 = mbox3 data 0x1ecfe078 / W1C 0x1ecfe10c bit 15 */
/* LOGGER_CTRL = mbox3 chan18 slot24 data 0x1ecfe060..0x1ecfe074 (6x u32) / pin12 (0x1000) RO diag only */
#define VCP_MBOX1_READY0_DATA_OFF 0x040u
#define VCP_MBOX1_CLR_OFF         0x10cu
#define VCP_MBOX1_READY0_MASK     (1u << 8)
#define VCP_MBOX3_SET_OFF         0x100u
#define VCP_MBOX3_LOGGER_TX_OFF   0x010u   /* IN to VCP: chan 0xf, slot 4, 6 words */
#define VCP_MBOX3_LOGGER_TX_MASK  (1u << 2)
#define VCP_MBOX3_LOGGER_DATA_OFF 0x060u
#define VCP_MBOX3_LOGGER_WORDS    6u
#define VCP_MBOX3_LOGGER_MASK     (1u << 12)
#define VCP_MBOX3_READY1_DATA_OFF 0x078u
#define VCP_MBOX3_CLR_OFF         0x10cu
#define VCP_MBOX3_READY1_MASK     (1u << 15)

/* EL3 / TEE SMC function IDs (Sol R17-2 / R17-3 / R17-4) */
#define VCP_SMC_RESET_CTRL        0xc200052cull /* x1=2 RESET_SET, x1=3 RESET_RELEASE; x2=1 */
#define VCP_SMC_DAPC_CTRL         0xc200052eull /* x1=1 ON, x1=0 OFF; x2=0 */
#define VCP_SMC_IOMMU_SEC_MAP     0xbb00ffa2ull /* x1=iova_lo, x2=iova_hi, x3=size_lo (normal only) */
#define VCP_SMC_IOMMU_SEC_UNMAP   0xbb00ffa3ull /* x1=iova_lo, x2=iova_hi, x3=size_lo (normal only) */
#define VCP_SMC_IOMMU_HYP_QUERY   0xbb00ffa4ull /* x1..x7=0 -> r0==1 hyp, r0==0 normal */
#define VCP_SMC_IOMMU_HYP_RULE    0xbb00ffa5ull /* x1=base>>12, x2=size>>12, x3=plat_id(0) */
#define VCP_SMC_IOMMU_HYP_TRANSLATE 0xbb00ffa6ull
#define VCP_SMC_IOMMU_HYP_SYNC    0xbb00ffa7ull /* x1=PACK(start), x2=PACK(end_inc), x3=table_id(0) */
#define VCP_SMC_IOMMU_SEC_CTRL    0xc2000514ull /* explicit variant B only; op 0..5 in BL31 */
#define VCP_SEC_IOMMU_MDP_INIT    0x10400ull    /* BL31 loops bank1..4 protect/secure root + IRQ ON */
#define VCP_SEC_IOMMU_MDP_IRQ_EN  0x10401ull    /* x2=0 disables bank1..4 internal IRQ (Sol R17-9 §2.1) */

#define VCP_HYP_RULE_COUNT        6u            /* type=1 domains d3..d8 (Sol R17-6 §3.1) */
#define VCP_HYP_PLAT_ID           0ull          /* plat_data+0x20 on MT6895 MDP IOMMU */
#define VCP_HYP_TABLE_ID          0ull          /* fwspec bits[23:20] for 0x70422 / 0x50420 */
/* Live Android DT mblock-14-platform_mtksmmu_protpgd (boot-1160 verified EL2 shadow PT_BASE=0x7d100000) */
#define VCP_HYP_PROTPGD_BASE      0x7ce00000u /* HyperOS 2 mblock-14-platform_mtksmmu_protpgd [0x7ce00000,0x7f000000); MIUI [0x7d000000,0x7f200000) */
#define VCP_HYP_PROTPGD_END       0x7f200000u

struct vcp_hyp_rule_desc {
	uint32_t domain_id;
	uint64_t base;
	uint64_t size;
};

struct vcp_smc_res {
	uint64_t r0;
	uint64_t r1;
	uint64_t r2;
	uint64_t r3;
};

enum vcp_hyp_step {
	VCP_HYP_STEP_NONE = 0,
	VCP_HYP_STEP_RO_OK = 1,
	VCP_HYP_STEP_QUERY_OK = 2,
	VCP_HYP_STEP_FFA5_PENDING = 3,
	VCP_HYP_STEP_FFA5_OK = 4,
	VCP_HYP_STEP_BANK0_OK = 5,
	VCP_HYP_STEP_PT_MAPPED = 6,
	VCP_HYP_STEP_FFA7_MAP_PENDING = 7,
	VCP_HYP_STEP_FFA7_MAP_OK = 8,
	VCP_HYP_STEP_TLBI_MAP_OK = 9,
	VCP_HYP_STEP_PT_CLEARED = 10,
	VCP_HYP_STEP_FFA7_UNMAP_PENDING = 11,
	VCP_HYP_STEP_FFA7_UNMAP_OK = 12,
	VCP_HYP_STEP_TLBI_UNMAP_OK = 13,
	VCP_HYP_STEP_BANK0_RESTORED = 14,
	VCP_HYP_STEP_IDEMP_PENDING = 15,
	VCP_HYP_STEP_IDEMP_OK = 16,
	VCP_HYP_STEP_BANK_INIT_PENDING = 17,
	VCP_HYP_STEP_BANK_INIT_OK = 18,
	VCP_HYP_STEP_BANK_IRQ_OFF_OK = 19,
	VCP_HYP_STEP_DAPC_ON_OK = 20,
	VCP_HYP_STEP_CORE_ARGS_OK = 21,
	VCP_HYP_STEP_CLK_SYNC_OK = 22,
	VCP_HYP_STEP_RELEASE_PENDING = 23,
	VCP_HYP_STEP_READY_OK = 24,
	VCP_HYP_STEP_HALT_OK = 25,
	VCP_HYP_STEP_RESET_SET_OK = 26,
	VCP_HYP_STEP_DAPC_OFF_OK = 27,
	VCP_HYP_STEP_READY_STOPPED_COLD = 28,
};

struct vcp_hart_snap {
	bool valid;
	uint32_t t_us;
	uint32_t gipc_pend;
	uint32_t gpr0;
	uint32_t gpr1;
	uint32_t sync;
	uint32_t status;
	uint32_t pc0;
	uint32_t h1pc;
	uint32_t mbox1_st;
	uint32_t mbox3_st;
};

#define VCP_HALT_TRACE_SLOTS      4u /* t=0, 1ms, 10ms, 50ms (Sol R17-10 §2 #9) */

struct vcp_p1a2c_ro_ext {
	bool pre_valid;
	uint32_t pre_sync, pre_gpr0, pre_gpr1, pre_st;
	uint32_t pre_pc0, pre_pc0_latch, pre_tbuf;
	/* During settle: frozen vs spinning discriminator */
	uint32_t pc0_min, pc0_max, pc0_changes;
	uint32_t pc0_uniq[4];
	uint32_t pc0_uniq_cnt;
	uint32_t tbuf_first, tbuf_last, tbuf_changes;
	uint32_t b2b_pc0[16];
	uint32_t b2b_pc0_uniq_cnt;
	uint32_t b2b_tbuf_first, b2b_tbuf_last;
	/* Post-settle extended core0 RO regs */
	bool post_valid;
	uint32_t r1c, r20, r24, r28, r2c, r30, r34, r38;
	uint32_t tbuf_post, pc0_latch, lr0_latch, sp0_latch;
	uint32_t h1_lr, h1_sp, h1_pc_latch;
	/* Sol R17-11 §6 purely RO extended snapshot (zero DBG_CTRL write) */
	uint32_t dbg_ctrl, h1_lr_latch, h1_sp_latch;
	uint32_t tbuf_win[8];
};

struct vcp_ro_diag {
	bool valid;
	uint32_t spm_e6c, spm_e70, spm_f34, spm_f38;
	uint32_t mminfra_cg0, topckgen_cfg2;
	uint32_t cfg_gipc_pend;
	uint32_t core_r00, core_r04, core_r44, core_r48;
	uint32_t core_r54, core_r58, core_r5c, core_r70;
	uint32_t pc0, lr0, sp0, h1pc0;
	uint32_t pc1, lr1, sp1, h1pc1;
	uint32_t mbox1_st, mbox1_data, mbox3_st, mbox3_data;
	bool logger_valid;
	uint32_t logger_words[VCP_MBOX3_LOGGER_WORDS];
	uint32_t mmu_pt, mmu_ctrl, mmu_int0, mmu_intm;
	uint32_t mmu_fst0, mmu_fst1, mmu_fva0, mmu_fva1;
	uint32_t mmu_ipa0, mmu_ipa1, mmu_fid0, mmu_fid1;
	bool pmsg_valid;
	uint32_t pmsg_words[24];
	uint32_t mbox0_st, mbox0_tx;
	uint32_t log_hdr[8];
};

/* Domain 7 VCP share aperture & page-table constants */
#define VCP_DOM7_IOVA_BASE        0x150000000ull
#define VCP_DOM7_IOVA_END         0x160000000ull
#define VCP_IOVA_MAX_34BIT        0x400000000ull
#define VCP_DATA_PA_MAX_35BIT     0x800000000ull
#define VCP_TABLE_PA_MAX_32BIT    0x100000000ull

#define VCP_PGD_ENTRIES           16384u
#define VCP_PGD_BYTES             65536u   /* 64 KiB, 64 KiB aligned */
#define VCP_L2_ENTRIES            256u
#define VCP_L2_BYTES              1024u    /* 1 KiB, 1 KiB aligned */
#define VCP_MAX_L2_TABLES         128u     /* d7 + d8 + d1 UBE + hw(8192p) + 1080p/HDR10 FB need <= 128 */
#define VCP_SHARE_REGION_COUNT    8u
#define VCP_PAGE_4K               4096u

/* ARMv7s + MTK ext descriptor bits (Sol R17-4 §5.1) */
#define VCP_L1_TABLE_FLAGS        0x00000009u /* type=1 (coarse) | NS(bit 3) */
#define VCP_L2_SMALL_NC_FLAGS     0x00000c42u /* type=2 (small) | TEX(6) | S(10) | nG(11) */
#define VCP_L2_SMALL_CACHE_FLAGS  0x00000c4eu /* + B/C(bits 2..3) */

enum vcp_p1a_state {
	VCP_ST_OFF = 0,
	VCP_ST_SNAPSHOT_RO,
	VCP_ST_OWNED_CLOCK_PD,
	VCP_ST_MAPPED_IOVA,
	VCP_ST_OWNED_MAILBOX,
	VCP_ST_DAPC_ON,
	VCP_ST_RELEASED,
	VCP_ST_READY,
	VCP_ST_STOP_REQUESTED,
	VCP_ST_QUIESCED,
	VCP_ST_RESTORED,
	VCP_ST_HYP_RESTORED_COLD,    /* bank0 restored, EL2 dirty -> cold reset required (no RETURN) */
	VCP_ST_READY_SEEN_AND_STOPPED_COLD, /* P1a-2 READY verified + halted + restored -> cold reset only */
	VCP_ST_PERSISTENT_READY, /* A3-P2: live session kept READY after fixture, deferred halt */
	VCP_ST_QUARANTINED,
};

enum vcp_err {
	VCP_OK = 0,
	VCP_ERR_BAD_ARG = -1,
	VCP_ERR_ALIGN = -2,
	VCP_ERR_RANGE = -3,
	VCP_ERR_OVERLAP = -4,
	VCP_ERR_NOMEM = -5,
	VCP_ERR_NOT_READY = -6,
	VCP_ERR_HYP_UNSUPPORTED = -7,
	VCP_ERR_SMC = -8,
	VCP_ERR_TLBI_TIMEOUT = -9,
	VCP_ERR_READY_TIMEOUT = -10,
	VCP_ERR_BAD_PAYLOAD = -11,
	VCP_ERR_STALE_MBOX = -12,
	VCP_ERR_HALT_TIMEOUT = -13,
	VCP_ERR_QUARANTINED = -14,
	VCP_ERR_UNEXPECTED_CB = -15,
	VCP_ERR_IPI_TIMEOUT = -16,
	VCP_ERR_IPI_STATUS = -17,
	VCP_ERR_PWR_TIMEOUT = -18,
};

struct vcp_vde_pwr_res {
	bool attempted;
	bool ok;
	bool vde0_on;
	bool vde1_on;
	bool unlocked_spm;
	int rc;
	uint32_t step;
	uint32_t elapsed_us;
	uint32_t spm_cfg_pre, cfg16_pre, cfg16_on, e6c_pre, cg0_pre, cg1_pre, cg1_on;
	uint32_t pre_e34, pre_e38, pre_ifr0, pre_ifr1;
	uint32_t on_e34, on_e38, on_ifr0, on_ifr1;
	uint32_t on_vde0_cg_core, on_vde0_cg_larb, on_vde0_cg_lat;
	uint32_t engine_req, engine_sta;
	bool engine_sampled, engine_requested, engine_reset_sent;
	uint32_t core_ufo;
	uint32_t engine_late_req, engine_late_sta;
	uint32_t engine_ack, engine_us, engine_after_req, engine_after_sta;
	uint32_t cken[5], shared[5], shared_seen;
	bool cken_probe, cken_ok;
	uint32_t on_vde1_cg_core, on_vde1_cg_larb, on_vde1_cg_lat;
	uint32_t post_e34, post_e38, post_ifr0, post_ifr1;
	uint32_t post_e6c, post_f34, post_f38;
};

struct vcp_p1b_qcap_res {
	bool attempted;
	bool ok;
	bool allow_c005_type6;
	int rc;
	uint32_t query_id;
	uint32_t ctx_id;
	uint32_t elapsed_us;
	uint32_t rx_count;
	uint32_t c005_count;
	uint32_t c005_last_ctx;
	uint64_t c005_last_cookie;
	uint32_t unexpected_msg_id;
	uint32_t last_logical_id;
	uint32_t last_payload_len;
	int32_t ack_status;
	uint32_t ack_query_id;
	uint32_t shared_addr;
	uint32_t shm_offset;
	uint32_t copied_bytes;
	uint32_t nonzero_entries;
	uint32_t last_rx_words[VCP_MBOX0_MAX_WORDS];
	uint32_t preview[16]; /* first 16 u32 words of copied capability output */
};

/* A separate VCP-only range after the SPS page: one input, ten 8 KiB slots. */
/* Allocation window for type 1 only, never a DMA grant. */
#define VCP_HW_IOVA               0x08000000ull
#define VCP_HW_PAGES              8192u
#define VCP_HW_END                (VCP_HW_IOVA + VCP_HW_PAGES * VCP_PAGE_4K)
/* Android table 0 d5 input windows seen with c2.mtk.avc.decoder.
 * Map one 4K page per input here, not the stock allocation size. */
#define VCP_D5_SPS_IOVA           0x12fc00000ull
#define VCP_D5_AU_IOVA            0x12f800000ull
#define VCP_IDR_IOVA              (VCP_DOM8_BS_IOVA + VCP_PAGE_4K)
#define VCP_IDR_BYTES             76u
#define VCP_AU_BYTES              (36u + VCP_IDR_BYTES)
#define VCP_DISP_AU_BYTES (VCP_AU_BYTES + 16u)
#define VCP_IDR_FB_COUNT          12u
#define VCP_IDR_PAGES             (1u + 2u * VCP_IDR_FB_COUNT)
#define VCP_IDR_MAX_BS_PAGES      16u
#define VCP_IDR_MAX_FB_PAGES      800u
#define VCP_IDR_MAX_PAGES         (VCP_IDR_MAX_BS_PAGES + VCP_IDR_MAX_FB_PAGES * VCP_IDR_FB_COUNT)
#define VCP_IDR_SPAN              (VCP_IDR_PAGES * VCP_PAGE_4K)
struct vcp_idr_rings {
	uint32_t rd, wr, bs, tags, free_fb, display, err, blocked;
};
struct vcp_ring_snapshot {
    uint32_t rd, wr, count, owners, faults;
};
void vcp_snapshot_rings(const uint8_t *vsi, struct vcp_ring_snapshot out[3]);
struct vcp_idr_result {
    struct vcp_ring_snapshot pending[3], final_rings[3];
    uint64_t display_entry[6];
    uint32_t stage_text[8 + VCP_IDR_FB_COUNT][20];
    uint32_t put_seen, put_sent;
	uint64_t iova, fb_iova, lat_bad_iova;
	uint32_t lat_walked[3];
	uint32_t retired_work, post_seen, post_empty, post_present, post_unknown;
	uint64_t ns_bad;
	bool ns_timeout, ns_complete, ns_verified;
	uint32_t ube_pre_pages, ube_pre_us, ns_early;
	uint32_t ns_walk, ns_equal, ns_different, ns_us;
	uint32_t translated, ns_match, ns_empty, ns_unknown, ns_meta[12];
	uint32_t ap_tables, ap_leaves, ap_expected;
	bool lat_seen, lat_valid;
	int lat_rc;
	struct vcp_idr_rings before, at_ack, last, pre_drain;
	uint32_t input_bytes, drain_us;
	uint32_t async_start_us, drain_ack_us, put_us, deinit_us, core_stop_us;
	bool drain_checked, drain_sent, drain_acked;
	int32_t drain_status;
	uint32_t blocked_before, wait_us, samples, pc[4], h1[4];
	int32_t count_status;
	bool count_sent, count_acked;
	uint32_t fb_sent, fb_acked;
	int32_t fb_status;
	uint32_t pages, result, error_map, bs_free, fb_free, fb_display;
	int sync_rc, status;
	struct vcp_smc_res fb_map, fb_unmap;
	bool sent, acked, retired;
	struct vcp_smc_res map, unmap;
};

struct vcp_p2a_init_res {
	struct vcp_idr_result idr;
	bool attempted;
	bool init_ok;
	bool deinit_sent;
	bool deinit_ok;
	int rc;
	uint32_t stage; /* 0=none, 1=init_sent, 2=b000_ok, 3=deinit_sent, 4=b003_ok */
	uint32_t ctx_id;
	uint32_t elapsed_us;
	uint32_t rx_count;
	uint32_t c005_count;
	uint32_t c005_t0_count;
	uint32_t c006_count;
	uint32_t d8_pages_used; /* backing pages, including relocated type 1 */
	uint32_t d8_iova_cursor; /* compact type 0 IOVA pages (disp mode) */
	uint32_t hw_pages, hw_iova_cursor, hw_slots, hw_walked;
	int hw_rc;
	bool hw_retired;
	struct vcp_smc_res hw_unmap;
	uint32_t ube_pages, ube_l2_used;
	int ube_sync_rc;
	bool ube_active, ube_sync_attempted, ube_retired;
	struct vcp_smc_res ube_map, ube_unmap;
	uint32_t c009_count;
	uint32_t c009_seen_mask;
	uint32_t c009_last_id;
	uint32_t unexpected_msg_id;
	uint8_t d8_slot_type[VCP_P2A_MAX_D8_SLOTS];
	uint32_t d8_slot_bytes[VCP_P2A_MAX_D8_SLOTS];
	uint64_t d8_slot_iova[VCP_P2A_MAX_D8_SLOTS];
	uint64_t d8_slot_cookie[VCP_P2A_MAX_D8_SLOTS];
	bool d8_slot_active[VCP_P2A_MAX_D8_SLOTS];
	int32_t init_status;
	int32_t deinit_status;
	uint32_t vsi_addr;
	uint32_t vsi_offset;
	uint32_t vsi_dpb;
	uint32_t vsi_err_map;
	uint32_t vsi_fourcc;
	uint32_t vsi_input_driven, vsi_post_input_driven;
	/* P2a-header-parse (A005/type1 + MDP d8 BS + A001 FB=NULL -> B001) telemetry (Sol R17-12 §3) */
	bool do_sps_parse;
	bool a005_ok;
	bool d0_mapped; /* legacy name for first BS mapping */
	uint64_t sps_iova, sps_pa;
	int sps_sync;
	bool sps_retired, sps_checked;
	bool a001_ok;
	int32_t a005_status;
	int32_t a001_status;
	uint32_t bs_bytes;
	struct vcp_smc_res d0_ffa7_res;
	uint32_t vsi_result;
	uint32_t vsi_pic_w, vsi_pic_h;
	uint32_t vsi_buf_w, vsi_buf_h;
	uint32_t vsi_y_sz, vsi_c_sz;
	uint32_t vsi_bitdepth;
	uint32_t init_rx_words[VCP_MBOX0_MAX_WORDS];
	uint32_t last_rx_words[VCP_MBOX0_MAX_WORDS];
	uint32_t wa_fail_kind, wa_fail_msg, wa_fail_want, wa_fail_rx0, wa_fail_rx1, wa_fail_rx6, wa_fail_rx7;
};

struct vcp_share_region {
	uint32_t mem_id;
	uint32_t payload_bytes;
	uint32_t mapped_bytes;
	uint64_t iova;
	uint64_t data_pa;    /* contiguous or base PA (or per-4K array in page_pas) */
	const uint64_t *page_pas; /* optional array of (mapped_bytes / 4096) 4 KiB PAs */
	bool mapped;
};

struct vcp_pt_pool {
	uint64_t pgd_pa;
	uint32_t *pgd_va;
	uint64_t l2_base_pa;
	uint8_t *l2_base_va;
	uint32_t l2_capacity;    /* <= VCP_MAX_L2_TABLES */
	uint32_t l2_used;
	uint16_t l2_l1_index[VCP_MAX_L2_TABLES];
	uint64_t scratch_pa;
	void *scratch_va;
	uint32_t scratch_bytes;
};

struct vcp_mdp_saved_regs {
	bool valid;
	uint32_t pt_base;
	uint32_t misc;
	uint32_t dcm_dis;
	uint32_t ctrl;
	uint32_t ivrp;
	uint32_t int_ctrl0;
	uint32_t int_main;
};

#define VCP_KEEPALIVE_MAX_MS       2000u

struct vcp_hw_ops {
	void *ctx;
	uint32_t (*mmio_rd)(void *ctx, uint64_t phys);
	void (*mmio_wr)(void *ctx, uint64_t phys, uint32_t val);
	int64_t (*smc)(void *ctx, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
	    uint64_t *out_r0, uint64_t *out_r1);
	/* Optional full 4-register SMC callback (records raw x0..x3 per Sol R17-6 §3.2) */
	int64_t (*smc4)(void *ctx, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
	    struct vcp_smc_res *out);
	void (*dcache_clean)(void *ctx, void *va, size_t len);
	/* Optional PoC clean+invalidate before reading device-written shared DRAM */
	void (*dcache_inval)(void *ctx, void *va, size_t len);
	void (*udelay)(void *ctx, uint32_t us);
	uint64_t (*now_us)(void *ctx);
	/* Optional millisecond sleep; fallback is udelay(1000) loops. */
	void (*sleep_ms)(void *ctx, uint32_t ms);
};

struct vcp_hw_ro_snap {
	bool lat_valid, core_valid, larb_valid, smi_sys_saved, live_valid;
	uint32_t lat_wdma[5];  /* 0x16010824, 0x34, 0x40, 0x60, 0x78 */
	uint32_t core_mc[4];   /* 0x16021028 MbX, 0x2c MbY, 0x224 Y_FB, 0x560 C_FB */
	uint32_t core_vld[6];  /* 0x160200b4 Vstart, 0xb8 VEnd, 0xf8 Wp, 0xfc Rp, 0x818 bitlim, 0x880 cyc */
	uint32_t core_avc[12]; /* 0x16022018 BitCnt, 0x270 err_msg, 0x278 dec_done, 0x284 err_acc, 0x2e4 first_err, 0x248/54/58/5c/60 FSMs, 0x29c/a0 CRCs */
	uint32_t core_bsta;    /* 0x16025104 pre-break */
	uint32_t l4_pre[4];    /* 0x1602e024, 0x40, 0x70, 0x200 */
	uint32_t l5_pre[4];    /* 0x1600d024, 0x40, 0x70, 0x200 */
	uint32_t sys_pre[4];   /* 0x1e80b100, 220, 300, 444 */
	uint32_t s2_pre[4];    /* 0x1e80c100, 244, 300, 444 */
	uint32_t live_wait_us;
	uint32_t live_mc[9];   /* 0x16021208,20c,220,224,228,22c,260,264,560 */
	uint32_t live_pp[5];   /* 0x1602400c,024,084,088,08c */
	uint32_t live_vld[5];  /* 0x160200b0,b4,b8,f8,fc */
	uint32_t live_avc[4];  /* 0x16022084,09c,278,2e4 */
	uint32_t l4_524_pre;   /* 0x1602e524 pre-write */
	uint32_t l5_524_pre;   /* 0x1600d524 pre-write */
	int vcp_log_init_rc;
	int vcp_log_en_rc;
	uint32_t vcp_log_sram[8]; /* 0x1ea23000..0x1ea2301c */
	uint32_t ffa4_checked, ffa4_fail_cnt, ffa4_fail_ns;
	uint64_t ffa4_fail_iova, d8_max_iova;
};

struct vcp_p1a_ctx {
	enum vcp_p1a_state state;
	struct vcp_hw_ops ops;
	struct vcp_pt_pool pool;
	/* Non-NULL only during the opt-in, VDE-off, SPS-only UBE trial. */
	const uint64_t *ube_pas;
	uint8_t *fb_probe;
	uint8_t *ube_probe;
	uint8_t lat_prefix[192];
	bool lat_sampled;
	uint32_t fb_verified;
	uint32_t fb_changed[10], fb_tail[10];
	bool fb_sampled;
	const uint64_t *idr_pas; /* VCP_IDR_PAGES, IDR and AU probes only */
	uint32_t multi_au_count;
	const uint8_t *multi_au[4];
	uint32_t multi_au_len[4];
	void *multi_bs_kva;
	uint32_t fb_pages_per_buf;
	uint32_t fb_probe_bytes;
	uint32_t bs_pages;
	uint32_t codec_id;
	const uint64_t *sps_bs_pas;
	uint32_t expect_pic_w, expect_pic_h, expect_pic_h_max;
	uint32_t expect_buf_w, expect_buf_w_max, expect_buf_h, expect_buf_h_max;
	uint32_t expect_y_sz_min, expect_y_sz_max;
	uint32_t expect_bitdepth;
	uint32_t diag_vsi[16];
	uint32_t diag_vsi_mask;
	bool allow_any_fourcc;
	bool full_au;
	bool split_hw, lat_cycle, d5_input;
	bool split_fb; /* AU in d8, frames only in d0 */
	bool lat_map; /* d0 AU+FB only, never grant engine prepare */
	/* A3-P1 diagnostic: bounded idle wait before halt/restore. 0 disables. */
	uint32_t keepalive_ms;
	uint32_t keepalive_actual_ms;
	uint32_t keepalive_pc_before, keepalive_pc_after;
	uint32_t keepalive_st_before, keepalive_st_after;
	bool keepalive_ran;
	/* A3-P2 persistent live session (deferred halt/restore). */
	bool defer_halt;
	bool persistent_open;
	uint64_t persist_map_start, persist_map_span;
	uint32_t persist_start_pack, persist_end_pack;
	int persist_ready_rc, persist_query_rc;
	bool keep_session;
	bool codec_session_open;
	void *persist_shm0_va;
	uint32_t persist_shm0_bytes;
	uint32_t stream_bs_seq;
	struct vcp_share_region regions[VCP_SHARE_REGION_COUNT];
	struct vcp_mdp_saved_regs saved_mdp;
	uint64_t min_iova;
	uint64_t mapped_span;
	uint32_t packed_iova;
	bool sec_mapped;
	bool bank0_owned;
	bool dapc_enabled;
	bool reset_released;
	uint32_t ready_source_mask;  /* bit0=READY0(mbox1), bit1=READY1(mbox3) */
	uint32_t ready_payload;
	uint32_t last_spm_mminfra;
	uint32_t last_spm_mmproc;
	uint32_t last_mminfra_cg0;
	uint32_t last_topckgen_cfg2;
	uint32_t last_mdp_pt_base;
	uint64_t last_hyp_r0;
	uint64_t last_smc_fid;
	uint64_t last_smc_r0;
	uint64_t last_smc_r1;
	uint64_t last_smc_r2;
	uint64_t last_smc_r3;
	uint32_t mmup_clk_switches;
	int last_error;
	/* GenieZone EL2 hyp-mode P1a-1 cold-reset ledger (Sol R17-6 / R17-7) */
	bool hyp_mode;
	bool el2_pending;
	bool el2_dirty;
	bool hyp_rules_registered;
	uint32_t dma_pending; /* engine bits, retained across faults */
	bool allow_engine_cb;
	uint32_t engine_held, engine_cb_mask, engine_cb_count, engine_last_msg;
	uint16_t engine_seq[8];
	uint32_t engine_us[8], lat_irq_sta, core_irq_sta, lat_vdec_base, core_vdec_base, l4_ostdl[4], l5_ostdl[4];
	uint32_t disp_mmu_fst0, disp_mmu_fst1, disp_mmu_fva0, disp_mmu_fva1;
	struct vcp_hw_ro_snap hw_ro;
	bool enable_disp_iommu, disp_bank0_owned;
	uint32_t disp_pt_rb;
	bool cold_reset_only;
	uint32_t hyp_step;
	uint32_t hyp_rules_ok_mask;
	uint32_t hyp_idemp_ok_mask;
	uint32_t pt_base_readback;
	uint32_t pt_rest_readback;
	uint32_t hyp_last_start_pack;
	uint32_t hyp_last_end_pack;
	struct vcp_smc_res ffa5_res[VCP_HYP_RULE_COUNT];
	struct vcp_smc_res ffa5_idemp_res[VCP_HYP_RULE_COUNT];
	struct vcp_smc_res ffa7_map_res;
	struct vcp_smc_res ffa7_unmap_res;
	/* P1a-2 hyp cold-reset READY-only ledger (Sol R17-9) */
	bool p1a2_attempted;
	bool p1a2_used_bank_init;
	bool p1a2_used_irq_off;
	bool p1a2_used_wsff;
	bool release_pending;
	uint32_t last_spm_f34;
	uint32_t last_spm_f38;
	uint32_t orig_core_iova;
	uint32_t orig_core_span;
	uint32_t ready0_payload;
	uint32_t ready1_payload;
	uint32_t ready_elapsed_us;
	uint32_t halt_gpr_final;
	uint32_t halt_gpr1_final;
	uint32_t halt_status_final;
	/* P1a-2b startup-settle & halt handshake RO trace (Sol R17-10 §2) */
	bool settle_converged;
	uint32_t settle_elapsed_us;
	uint32_t settle_samples;
	struct vcp_hart_snap settle_first;
	struct vcp_hart_snap settle_last;
	bool settle_logger_valid;
	uint32_t settle_logger_words[VCP_MBOX3_LOGGER_WORDS];
	struct vcp_hart_snap halt_trace[VCP_HALT_TRACE_SLOTS];
	struct vcp_p1a2c_ro_ext ro_ext;
	struct vcp_p1b_qcap_res qcap;
	struct vcp_p2a_init_res p2a;
	struct vcp_vde_pwr_res vde_pwr, lat_first;
	struct vcp_smc_res bank_init_res;
	struct vcp_smc_res bank_irq_off_res;
	struct vcp_smc_res dapc_on_res;
	struct vcp_smc_res release_res;
	struct vcp_smc_res reset_set_res;
	struct vcp_smc_res dapc_off_res;
	struct vcp_ro_diag ro_diag;
};

/* Pure encoding & validation helpers */
uint32_t vcp_mtk_pa_ext_bits(uint64_t pa);
int vcp_encode_pt_base(uint64_t pgd_pa, uint32_t *out_reg);
int vcp_encode_ivrp_paddr(uint64_t scratch_pa, uint32_t *out_reg);
int vcp_encode_l1_table(uint64_t l2_pa, uint32_t *out_pte);
int vcp_encode_l2_small(uint64_t data_pa, bool cacheable, uint32_t *out_pte);
int vcp_encode_tlbi_va(uint64_t iova, uint32_t *out_reg);
int vcp_pack_iova(uint64_t iova, uint32_t *out_word);
uint64_t vcp_unpack_iova(uint32_t word);
bool vcp_spm_mmproc_is_awake_sram_on(uint32_t pwr_con);
bool vcp_spm_mminfra_is_on(uint32_t pwr_con);
bool vcp_bclk_is_on(uint32_t mminfra_cg0);

/* Software page-table & 8-region layout helpers */
int vcp_layout_dom7_regions(struct vcp_share_region out[VCP_SHARE_REGION_COUNT],
    uint64_t *out_min_iova, uint64_t *out_span, uint32_t *out_packed);
int vcp_pt_init(struct vcp_pt_pool *pool, uint64_t pgd_pa, uint32_t *pgd_va,
    uint64_t l2_base_pa, uint8_t *l2_base_va, uint32_t l2_capacity,
    uint64_t scratch_pa, void *scratch_va, uint32_t scratch_bytes);
int vcp_pt_map_4k(struct vcp_pt_pool *pool, uint64_t iova, uint64_t data_pa, bool cacheable,
    const struct vcp_hw_ops *ops);
int vcp_pt_unmap_4k(struct vcp_pt_pool *pool, uint64_t iova, const struct vcp_hw_ops *ops);
int vcp_pt_walk_4k(const struct vcp_pt_pool *pool, uint64_t iova, uint64_t *out_pa,
    uint32_t *out_l1, uint32_t *out_l2);

/* Hardware transaction helpers */
int vcp_mdp_tlbi_range(const struct vcp_hw_ops *ops, uint64_t start_iova, uint64_t bytes,
    uint32_t timeout_us);
int vcp_mdp_tlbi_all(const struct vcp_hw_ops *ops, uint32_t timeout_us);

/* Read-only snapshot & standalone 0xbb00ffa4 hyp query (zero MMIO/RAM writes) */
int vcp_p1a_snapshot_ro(struct vcp_p1a_ctx *ctx);
int vcp_p1a_query_hyp_only(struct vcp_p1a_ctx *ctx);

/* P1a-1 (normal mode: MDP IOMMU map + SMC ffa4==0/ffa2/ffa3 + TLBI + restore, NO VCP release) */
int vcp_p1a_run_iommu_selftest(struct vcp_p1a_ctx *ctx);

/*
 * P1a-1 (GenieZone hyp mode, COLD-RESET ONLY per Sol R17-6 & R17-7):
 *   - Requires SMC(0xbb00ffa4) == 1 and PT_BASE == 0; NEVER calls VCP DAPC/RELEASE or bank1..4 INIT.
 *   - Latches ctx->cold_reset_only = true BEFORE the first 0xbb00ffa5 SMC so
 *     vcp_p1a_quiesce_for_return() unconditionally blocks RETURN and 600s auto-RETURN.
 *   - single_page=true maps 1x 4 KiB page at 0x150000000 (PACK 0x50000001..0x50000001);
 *     single_page=false maps all 8 regions (span 0x304000, PACK 0x50000001..0x50303001).
 */
int vcp_encode_hyp_rule(uint64_t base, uint64_t size, uint32_t *out_pfn, uint32_t *out_pages);
int vcp_p1a_run_hyp_iommu_cold(struct vcp_p1a_ctx *ctx, bool single_page);
int vcp_p1a_probe_hyp_ffa5_idemp_cold(struct vcp_p1a_ctx *ctx);
const struct vcp_hyp_rule_desc *vcp_hyp_rules_table(uint32_t *out_count);

/*
 * P1a-2 (GenieZone hyp mode, COLD-RESET ONLY, one-shot per cold boot per Sol R17-9):
 *   - Variant B (do_bank_init=true, do_irq_off=true): stock 0xc2000514(0x10400) + 0x10401(0).
 *   - Variant A (do_bank_init=false, do_irq_off=false): inherited bank1 exploration.
 *   - Keeps 8-region hyp mapping LIVE across DAPC_ON -> RELEASE -> READY -> HALT -> RESET_SET -> DAPC_OFF,
 *     then runs hyp unmap + TLBI + bank0 restore. Strictly NO TF_DUMP op5, NO RETURN.
 */
int vcp_p1a_run_hyp_ready_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    bool do_bank_init, bool do_irq_off);
/* Sol R17-11 §6 Hypothesis A: single extra 0x1ec24094=0xff right after READY1 (vcp_A_notify_ws) */
int vcp_p1a_run_hyp_ready_wsff_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms);
/* Sol R17-11 §5 P2a protocol lifecycle: A000 INIT -> B000 (VSI 0x35b4 bounds) -> A003 DEINIT -> B003 */
int vcp_p2a_submit_one_au_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms, uint32_t au_len,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
int vcp_p2a_requeue_fb_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const void *shm0_va, uint32_t fb_index,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
int vcp_p2a_eos_drain_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
int vcp_p2a_deinit_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
int vcp_p2a_init_deinit_on_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
int vcp_p2a_run_hyp_init_deinit_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t ipi_timeout_ms, const void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);
/* Sol R17-12 §3/4 P2a header-parse probe: A000->B000->A005/t1->d8 BS(ffa7)->A001(FB=NULL)->B001->A003 */
int vcp_p2a_run_hyp_sps_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t ipi_timeout_ms, void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    uint64_t bs_pa, uint32_t bs_bytes);
/* Sol R17-12 §2+§3/4 combined P2a-sps-pwr: VDE0->VDE1 ON -> A000..A001 -> reverse VDE1->VDE0 OFF (cold-only) */
int vcp_p2a_run_hyp_sps_pwr_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t ipi_timeout_ms, void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    uint64_t bs_pa, uint32_t bs_bytes);
/* Sol R17-12 §2 isolated P2a-power: VDE0->VDE1 ON -> RO ACK/CG -> reverse VDE1->VDE0 OFF (cold-only) */
int vcp_p2a_vde_power_cycle_cold(struct vcp_p1a_ctx *ctx, uint32_t timeout_us);

/*
 * P1b (no-instance, no-decode controlled VDEC QUERY_CAP 8/9 via mbox0 -> hart1 vdec_service):
 *   - Follows Sol R17-10 §3 & mtk-vcodec-dec-v2.ko 0x6d08/0x7194/0x91d4.
 *   - Keeps VDE0/VDE1 OFF and uses ONLY existing domain7 8-region share table (NO domain5).
 *   - allow_c005_type6=false refuses all callbacks (records raw 18-word packet, never forges ACK).
 *   - allow_c005_type6=true answers ONLY C005/type6 (reserve_mem0 + packed mem3/mem5) via D005.
 *   - Always enforces low-28-bit underflow + full output length bounds before reading shm0_va.
 *   - Full hyp cold-reset wrapper retains all mappings & blocks RETURN unconditionally.
 */
int vcp_p1b_resolve_shm0_offset(uint64_t mem0_iova, uint32_t mem0_bytes,
    uint32_t shared_addr, uint32_t want_bytes, uint32_t *out_offset);
int vcp_p1b_query_cap_on_live(struct vcp_p1a_ctx *ctx, uint32_t query_id,
    uint32_t timeout_ms, bool allow_c005_type6,
    const void *shm0_va, uint32_t shm0_bytes,
    void *out_buf, uint32_t out_cap);
int vcp_p1b_run_hyp_query_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t query_id, uint32_t query_timeout_ms, bool allow_c005_type6,
    const void *shm0_va, uint32_t shm0_bytes,
    void *out_buf, uint32_t out_cap);

/* P1a-2 (full READY-only + immediate clean halt/stop + unmap + restore) */
int vcp_p1a_start_ready_only(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms);
int vcp_p1a_stop_and_restore(struct vcp_p1a_ctx *ctx);
int vcp_p1a_stop_persistent_cold(struct vcp_p1a_ctx *ctx);
bool vcp_p1a_quiesce_for_return(struct vcp_p1a_ctx *ctx);
bool vcp_p1a_can_return_for_return(struct vcp_p1a_ctx *ctx);


int vcp_engine_quiesce_and_clear(struct vcp_p1a_ctx *ctx,
    struct vcp_vde_pwr_res *vr, uint32_t engine_bit);
int vcp_engine_dispatch_cb(struct vcp_p1a_ctx *ctx, struct vcp_vde_pwr_res *vr,
    const uint32_t *rx, uint32_t words, uint64_t cookie, uint32_t *held);
int vcp_live_quiesce_callbacks(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const uint64_t *d8_page_pas, uint32_t d8_page_count);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_MT6895_VCP_CORE_H */
