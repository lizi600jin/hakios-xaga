#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../mtk/mt6895/drivers/vdec/hakios.mt6895_vcp_core.h"

struct fake_hw {
	uint64_t now_us;
	uint32_t spm_mminfra;
	uint32_t spm_mmproc;
	uint32_t mminfra_cg0;
	uint32_t topckgen_cfg2;
	uint32_t topckgen_upd_count;
	uint32_t mmup_mux_hist[8];
	uint32_t mmup_mux_hist_len;

	/* MDP IOMMU bank0 */
	uint32_t pt_base;
	uint32_t misc;
	uint32_t dcm_dis;
	uint32_t wr_len;
	uint32_t ctrl;
	uint32_t ivrp;
	uint32_t int_ctrl0;
	uint32_t int_main;
	uint32_t inv_sel;
	uint32_t inv_start;
	uint32_t inv_end;
	uint32_t cpe_done;
	uint32_t last_inv_cmd;
	uint32_t tlbi_count;
	bool fail_tlbi;
	bool fail_tlbi_on_unmap;
	uint32_t tlbi_seen;
	bool disp_iommu_touched;

	/* VCP cfg/core0/mbox */
	uint32_t core0_iova;
	uint32_t core0_span;
	uint32_t core0_gpr;
	uint32_t core0_status;
	uint32_t cfg_clr_spm;
	uint32_t cfg_gipc4;
	uint32_t mbox1_status;
	uint32_t mbox1_data;
	uint32_t mbox3_status;
	uint32_t mbox3_data;
	uint32_t mbox1_w1c_written;
	uint32_t mbox3_w1c_written;
	uint32_t dcache_cleans;

	/* SMC controls */
	uint64_t hyp_query_r0;
	int64_t ffa2_ret;
	int64_t ffa3_ret;
	int64_t dapc_on_ret;
	int64_t dapc_off_ret;
	int64_t reset_rel_ret;
	int64_t reset_set_ret;
	uint32_t smc_reset_rel_calls;
	uint32_t smc_reset_set_calls;
	uint32_t smc_ffa2_calls;
	uint32_t smc_ffa3_calls;
	uint32_t last_ffa2_lo, last_ffa2_hi, last_ffa2_sz;
	/* Hyp-mode SMC controls & trace (Sol R17-6 / R17-7) */
	uint32_t smc_ffa5_calls;
	uint64_t ffa5_x1[16], ffa5_x2[16], ffa5_x3[16];
	int32_t fail_ffa5_at; /* -1 = none, 0..N = fail call index */
	uint64_t ffa5_fail_r0;
	uint32_t smc_ffa7_calls;
	uint64_t ffa7_x1[16], ffa7_x2[16], ffa7_x3[16];
	bool ffa7_pt_base_nonzero[16];
	uint64_t ffa7_map_r0;
	uint64_t ffa7_unmap_r0;
	uint32_t pt_base_corrupt_read; /* non-zero -> return mismatch */
	bool forbid_sec_ctrl_c2000514;
	/* P1a-2 controls & trace (Sol R17-9) */
	uint32_t spm_f34;
	uint32_t spm_f38;
	uint32_t ready1_payload_override;
	uint32_t smc_binit_calls;
	uint32_t smc_birq_off_calls;
	uint64_t binit_ret;
	uint64_t birq_off_ret;
	bool release_saw_live_pt;
	uint32_t release_saw_ffa7_calls;
	uint32_t ro_diag_reads;

	/* P1a-2b startup-settle & logger/halt trace simulation (Sol R17-10) */
	uint32_t cfg_gipc_pend;
	uint32_t core0_gpr1;
	uint32_t core0_sync;
	uint32_t core0_pc0;
	uint32_t core0_h1pc;
	uint32_t settle_reads;
	uint32_t settle_converge_at_read; /* 0 = already converged */
	uint32_t logger_words[VCP_MBOX3_LOGGER_WORDS];
	bool logger_pending_on_ready;
	uint32_t halt_status_override; /* non-zero overrides VCP_CORE0_STATUS_HALTED */
	bool simulate_bit17_to_bit5_stuck;

	/* P1b mbox0 VDEC_1 IPI simulation (Sol R17-10 §3) */
	uint32_t mbox0_tx[VCP_MBOX0_MAX_WORDS];
	uint32_t mbox0_rx[VCP_MBOX0_MAX_WORDS];
	uint32_t mbox0_set;
	uint32_t mbox0_status;
	uint32_t mbox0_w1c_written;
	uint32_t mbox0_tx_count;
	uint32_t mbox0_last_a006[10];
	uint32_t mbox0_last_d005[VCP_MBOX0_MAX_WORDS];
	uint32_t mbox0_d005_count;
	uint32_t dcache_invals;
	bool mbox0_tx_stuck_busy;
	bool mbox0_no_reply;
	uint32_t mbox0_c005_before_ack; /* emit this many C005 frames before B006 */
	uint32_t mbox0_c005_emitted;
	uint32_t mbox0_c005_type;       /* default 6 */
	uint32_t mbox0_unexp_msg_id;    /* if non-zero, reply this msg_id (e.g. 0xc001) */
	int32_t mbox0_ack_status;
	uint32_t mbox0_ack_shared_addr;
	uint32_t mbox0_ack_plen_override;
	bool mbox0_corrupt_ctrl_cookie;
	bool mbox0_corrupt_out_cookie;
	bool mbox0_corrupt_query_id;
	uint32_t mbox0_saved_a006_ctx;
	uint32_t mbox0_saved_a006_qid;
	uint32_t mbox0_saved_a006_ctrl_lo, mbox0_saved_a006_ctrl_hi;
	uint32_t mbox0_saved_a006_out_lo, mbox0_saved_a006_out_hi;

	/* P2a scripted mbox0 responder */
	bool p2a_mode;
	uint32_t p2a_rx_queue[16][VCP_MBOX0_MAX_WORDS];
	uint32_t p2a_rx_len;
	uint32_t p2a_rx_idx;
	uint32_t p2a_tx_log[16][VCP_MBOX0_MAX_WORDS];
	uint32_t p2a_tx_cnt;
	uint32_t cfg_clr_spm_hist[16];
	uint32_t cfg_clr_spm_cnt;

	/* P2a-power VDE0/VDE1 SPM / INFRACFG / CG simulation (Sol R17-12 §2) */
	uint32_t spm_pwr_cfg;
	uint32_t spm_vde0;
	uint32_t spm_vde1;
	uint32_t topckgen_cfg16;
	uint32_t ifr_mmsys0_sta;
	uint32_t ifr_mmsys1_sta;
	uint32_t vde0_cg_core, vde0_cg_larb, vde0_cg_lat;
	uint32_t vde1_cg_core, vde1_cg_larb, vde1_cg_lat;
	bool vde_ignore_clr_sta; /* keeps STA bits stuck 1 on CLR (BUS_PROT_IGN) */
	bool vde_fail_vde0_on_ack;
	bool vde_fail_vde1_sram_on;
	bool vde_fail_vde1_off_bp;
	uint64_t vde_wr_phys[96];
	uint32_t vde_wr_val[96];
	uint32_t vde_wr_cnt;

	/* Simulation behavior */
	bool deliver_ready0;
	bool deliver_ready1;
	uint32_t ready_payload;
	bool deliver_halt_gpr;
	bool deliver_halt_status;
};

static void
fake_hw_init(struct fake_hw *hw)
{
	memset(hw, 0, sizeof(*hw));
	/* Exact live boot-1155 hardware readbacks! */
	hw->spm_mminfra = 0xc000000du;
	hw->spm_mmproc = 0xc000224du;
	hw->mminfra_cg0 = 0xfffffff8u;
	hw->topckgen_cfg2 = 0x0101050au;
	hw->pt_base = 0u;
	hw->misc = 0x000a000au;
	hw->dcm_dis = 0x007fffffu;
	hw->wr_len = 0x002a002au;
	hw->ctrl = 0x00001000u;
	hw->ivrp = 0u;
	hw->ready_payload = VCP_EXPECTED_SRAM_SIZE;
	hw->deliver_ready0 = true;
	hw->deliver_halt_gpr = true;
	hw->deliver_halt_status = true;
	hw->fail_ffa5_at = -1;
	hw->forbid_sec_ctrl_c2000514 = true;
	/* Live boot-1155 readbacks (both have bit28 = 1) */
	hw->spm_f34 = 0xde0001ffu;
	hw->spm_f38 = 0xde0001feu;
	/* Default already settled after boot sync loop */
	hw->core0_sync = VCP_BOOT_SYNC_BOTH_HARTS;
	hw->core0_pc0 = 0x5a00u;
	hw->core0_h1pc = 0x5a3au;
	hw->mbox0_c005_type = VCP_VDEC_MEM_TYPE_SHM0;
	hw->mbox0_ack_shared_addr = 0x50001000u; /* low-28 off 0x1000 inside reserve_mem0 */
	/* Exact live boot-1173 readbacks for VDE0/VDE1 power domain & TOPCKGEN CFG16 */
	hw->spm_pwr_cfg = 0x0b160001u;
	hw->spm_vde0 = VCP_SPM_VDE_CLEAN_OFF; /* 0x1112 */
	hw->spm_vde1 = VCP_SPM_VDE_CLEAN_OFF; /* 0x1112 */
	hw->topckgen_cfg16 = 0x0103000du;     /* parent=0xd, PDN bit7=0 */
	hw->ifr_mmsys0_sta = 0x00300c00u;
	hw->ifr_mmsys1_sta = 0xcf000000u;
}

static uint32_t
fake_rd(void *c, uint64_t phys)
{
	struct fake_hw *hw = (struct fake_hw *)c;
	if (phys >= 0x1e802000ull && phys < 0x1e807000ull) {
		hw->disp_iommu_touched = true;
	}
	switch (phys) {
	case VCP_SPM_BASE + VCP_SPM_PWR_CFG_EN_OFF: return hw->spm_pwr_cfg;
	case VCP_SPM_BASE + VCP_SPM_VDE0_OFF: return hw->spm_vde0;
	case VCP_SPM_BASE + VCP_SPM_VDE1_OFF: return hw->spm_vde1;
	case VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF: return hw->spm_mminfra;
	case VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF: return hw->spm_mmproc;
	case VCP_SPM_BASE + VCP_SPM_F34_OFF: return hw->spm_f34;
	case VCP_SPM_BASE + VCP_SPM_F38_OFF: return hw->spm_f38;
	case VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF: return hw->mminfra_cg0;
	case VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF: return hw->topckgen_cfg2;
	case VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG16_OFF: return hw->topckgen_cfg16;
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF: return hw->ifr_mmsys0_sta;
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF: return hw->ifr_mmsys1_sta;
	case VCP_VDE0_CG_BASE + VCP_VDE_CG_CORE_STA_OFF: return hw->vde0_cg_core;
	case VCP_VDE0_CG_BASE + VCP_VDE_CG_LARB_SET_OFF: return hw->vde0_cg_larb;
	case VCP_VDE0_CG_BASE + VCP_VDE_CG_LAT_STA_OFF: return hw->vde0_cg_lat;
	case VCP_VDE1_CG_BASE + VCP_VDE_CG_CORE_STA_OFF: return hw->vde1_cg_core;
	case VCP_VDE1_CG_BASE + VCP_VDE_CG_LARB_SET_OFF: return hw->vde1_cg_larb;
	case VCP_VDE1_CG_BASE + VCP_VDE_CG_LAT_STA_OFF: return hw->vde1_cg_lat;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE: return hw->pt_base;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL: return hw->misc;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS: return hw->dcm_dis;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_WR_LEN_CTRL: return hw->wr_len;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL: return hw->ctrl;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR: return hw->ivrp;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0: return hw->int_ctrl0;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL: return hw->int_main;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE: return hw->cpe_done;
	case VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF: return hw->core0_iova;
	case VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF: return hw->core0_span;
	case VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF: return hw->core0_gpr;
	case VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF: return hw->core0_gpr1;
	case VCP_CORE0_BASE + VCP_CORE0_BOOT_SYNC_OFF:
		if (hw->smc_reset_rel_calls > 0u) {
			hw->settle_reads++;
			if (hw->settle_converge_at_read != 0u &&
			    hw->settle_reads >= hw->settle_converge_at_read) {
				hw->core0_sync = VCP_BOOT_SYNC_BOTH_HARTS;
				hw->core0_pc0 = 0x5a00u;
			}
		}
		return hw->core0_sync;
	case VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF: return hw->core0_status;
	case VCP_CFGREG_BASE + VCP_CFG_GIPC4_CLR_OFF: return hw->cfg_gipc_pend;
	case VCP_MBOX0_BASE + VCP_MBOX0_SET_OFF: return hw->mbox0_set;
	case VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF: return hw->mbox0_status;
	case VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF: return hw->mbox1_status;
	case VCP_MBOX1_BASE + VCP_MBOX1_READY0_DATA_OFF: return hw->mbox1_data;
	case VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF:
		if (hw->logger_pending_on_ready && hw->smc_reset_rel_calls > 0u) {
			return hw->mbox3_status | VCP_MBOX3_LOGGER_MASK;
		}
		return hw->mbox3_status;
	case VCP_MBOX3_BASE + VCP_MBOX3_READY1_DATA_OFF: return hw->mbox3_data;
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x00u: return hw->logger_words[0];
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x04u: return hw->logger_words[1];
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x08u: return hw->logger_words[2];
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x0cu: return hw->logger_words[3];
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x10u: return hw->logger_words[4];
	case VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + 0x14u: return hw->logger_words[5];
	case VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF:
		hw->ro_diag_reads++;
		return hw->core0_pc0;
	case VCP_CORE0_BASE + VCP_CORE0_MON_H1PC_OFF:
		hw->ro_diag_reads++;
		return hw->core0_h1pc;
	case VCP_CORE0_BASE + VCP_CORE0_RSTN_CLR_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_RSTN_SET_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_R1C_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_RES20_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_RES24_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_RES28_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_RES2C_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_WDT_IRQ_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_WDT_CFG_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_WDT_R38_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_MON_LR_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_MON_SP_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_DBG_CTRL_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_PC_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_LR_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_SP_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_MON_H1LR_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_MON_H1SP_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_H1PC_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_H1LR_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_H1SP_LATCH_OFF:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x00u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x04u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x08u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x0cu:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x10u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x14u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x18u:
	case VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + 0x1cu:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST0:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST1:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_VA0:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_VA1:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_PA0:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_PA1:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_ID0:
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_ID1:
		hw->ro_diag_reads++;
		return 0u;
	default:
		if (phys >= VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF &&
		    phys < VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF + VCP_MBOX0_MAX_WORDS * 4ull &&
		    ((phys - (VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF)) & 3ull) == 0ull) {
			uint32_t idx = (uint32_t)((phys - (VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF)) >> 2);
			return hw->mbox0_rx[idx];
		}
		fprintf(stderr, "UNEXPECTED MMIO READ 0x%llx\n", (unsigned long long)phys);
		abort();
	}
}

static void
fake_wr(void *c, uint64_t phys, uint32_t val)
{
	struct fake_hw *hw = (struct fake_hw *)c;
	if (phys >= 0x1e802000ull && phys < 0x1e807000ull) {
		hw->disp_iommu_touched = true;
	}
	/* Forbidden writes: WR_LEN_CTRL, SPM e6c/e70/f08, LARB4/5 NON_SEC_CON */
	assert(phys != VCP_MDP_IOMMU_BASE + MDP_MMU_WR_LEN_CTRL);
	assert(phys != VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	assert(phys != VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF);
	assert(phys != 0x1c001f08ull);
	assert(!(phys >= 0x1600d380ull && phys < 0x1600e000ull));
	assert(!(phys >= 0x1602e380ull && phys < 0x1602f000ull));

	switch (phys) {
	case VCP_SPM_BASE + VCP_SPM_PWR_CFG_EN_OFF:
		hw->spm_pwr_cfg = val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_SPM_BASE + VCP_SPM_VDE0_OFF:
	case VCP_SPM_BASE + VCP_SPM_VDE1_OFF: {
		bool is_v0 = (phys == VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
		uint32_t *reg = is_v0 ? &hw->spm_vde0 : &hw->spm_vde1;
		uint32_t ack = *reg & (VCP_SPM_PWR_ACK_BOTH | VCP_SPM_SRAM_PDN_ACK);
		uint32_t nv = (val & ~(VCP_SPM_PWR_ACK_BOTH | VCP_SPM_SRAM_PDN_ACK)) | ack;
		if ((val & (VCP_SPM_PWR_ON | VCP_SPM_PWR_ON_2ND)) ==
		    (VCP_SPM_PWR_ON | VCP_SPM_PWR_ON_2ND)) {
			if (!(is_v0 && hw->vde_fail_vde0_on_ack)) {
				nv |= VCP_SPM_PWR_ACK_BOTH;
			}
		} else if ((val & (VCP_SPM_PWR_ON | VCP_SPM_PWR_ON_2ND)) == 0u) {
			nv &= ~VCP_SPM_PWR_ACK_BOTH;
		}
		if ((val & VCP_SPM_SRAM_PDN) == 0u) {
			if (!(!is_v0 && hw->vde_fail_vde1_sram_on)) {
				nv &= ~VCP_SPM_SRAM_PDN_ACK;
			}
		} else {
			nv |= VCP_SPM_SRAM_PDN_ACK;
		}
		*reg = nv;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	}
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_SET_OFF:
		if (!(hw->vde_fail_vde1_off_bp && val == 0x00200000u)) {
			hw->ifr_mmsys0_sta |= val;
		}
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_CLR_OFF:
		if (!hw->vde_ignore_clr_sta) {
			hw->ifr_mmsys0_sta &= ~val;
		}
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_SET_OFF:
		hw->ifr_mmsys1_sta |= val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_CLR_OFF:
		if (!hw->vde_ignore_clr_sta) {
			hw->ifr_mmsys1_sta &= ~val;
		}
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_VDE0_CG_BASE + VCP_VDE_CG_LARB_SET_OFF:
		hw->vde0_cg_larb |= val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_VDE0_CG_BASE + VCP_VDE_CG_LARB_CLR_OFF:
		hw->vde0_cg_larb &= ~val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_VDE1_CG_BASE + VCP_VDE_CG_LARB_SET_OFF:
		hw->vde1_cg_larb |= val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_VDE1_CG_BASE + VCP_VDE_CG_LARB_CLR_OFF:
		hw->vde1_cg_larb &= ~val;
		if (hw->vde_wr_cnt < 96u) {
			hw->vde_wr_phys[hw->vde_wr_cnt] = phys;
			hw->vde_wr_val[hw->vde_wr_cnt++] = val;
		}
		break;
	case VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_SET_OFF:
		hw->topckgen_cfg2 |= val;
		break;
	case VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_CLR_OFF:
		hw->topckgen_cfg2 &= ~val;
		break;
	case VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_UPD0_OFF:
		assert(val == VCP_MMUP_UPD_BIT);
		hw->topckgen_upd_count++;
		if (hw->mmup_mux_hist_len < 8u) {
			hw->mmup_mux_hist[hw->mmup_mux_hist_len++] =
			    (hw->topckgen_cfg2 & VCP_MMUP_MUX_MASK) >> VCP_MMUP_MUX_SHIFT;
		}
		break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE:
		if (hw->pt_base_corrupt_read != 0u) {
			hw->pt_base = hw->pt_base_corrupt_read;
		} else {
			hw->pt_base = val;
		}
		break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL: hw->misc = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS: hw->dcm_dis = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL: hw->ctrl = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR: hw->ivrp = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0: hw->int_ctrl0 = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL: hw->int_main = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INV_SEL: hw->inv_sel = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_START_A: hw->inv_start = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_END_A: hw->inv_end = val; break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_INVALIDATE:
		hw->last_inv_cmd = val;
		hw->tlbi_seen++;
		hw->tlbi_count++;
		if (!hw->fail_tlbi && !(hw->fail_tlbi_on_unmap && hw->tlbi_seen >= 2u)) {
			hw->cpe_done = 1u;
		}
		break;
	case VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE:
		hw->cpe_done = val;
		break;
	case VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF: hw->core0_iova = val; break;
	case VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF: hw->core0_span = val; break;
	case VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF:
		hw->cfg_clr_spm = val;
		if (hw->cfg_clr_spm_cnt < 16u) {
			hw->cfg_clr_spm_hist[hw->cfg_clr_spm_cnt++] = val;
		}
		break;
	case VCP_CFGREG_BASE + VCP_CFG_GIPC4_SETCLR_OFF:
		hw->cfg_gipc4 = val;
		if (val == VCP_GIPC4_HALT_BIT) {
			if (hw->simulate_bit17_to_bit5_stuck) {
				hw->cfg_gipc_pend = 0x20u; /* bit17 cleared, bit5 forwarded */
				hw->core0_gpr1 = VCP_REBOOT_GPR_OK;
				hw->core0_gpr = 0u;
				hw->core0_status = 0xcu;
			} else {
				if (hw->deliver_halt_gpr) {
					hw->core0_gpr = VCP_REBOOT_GPR_OK;
					hw->core0_gpr1 = VCP_REBOOT_GPR_OK;
				}
				if (hw->deliver_halt_status) {
					hw->core0_status = hw->halt_status_override
					    ? hw->halt_status_override : VCP_CORE0_STATUS_HALTED;
				}
			}
		}
		break;
	case VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF:
		hw->mbox0_w1c_written |= val;
		hw->mbox0_status &= ~val;
		break;
	case VCP_MBOX0_BASE + VCP_MBOX0_SET_OFF:
		assert(val == VCP_MBOX0_TX_VDEC_MASK);
		hw->mbox0_tx_count++;
		if (!hw->mbox0_tx_stuck_busy) {
			hw->mbox0_set &= ~VCP_MBOX0_TX_VDEC_MASK;
		}
		if (hw->p2a_mode) {
			if (hw->p2a_tx_cnt < 16u) {
				memcpy(hw->p2a_tx_log[hw->p2a_tx_cnt], hw->mbox0_tx,
				    sizeof(hw->mbox0_tx));
				hw->p2a_tx_cnt++;
			}
			if (!hw->mbox0_no_reply && hw->p2a_rx_idx < hw->p2a_rx_len) {
				memcpy(hw->mbox0_rx, hw->p2a_rx_queue[hw->p2a_rx_idx++],
				    sizeof(hw->mbox0_rx));
				hw->mbox0_status |= VCP_MBOX0_RX_VDEC_MASK;
			}
			break;
		}
		if (hw->mbox0_tx[2] == VCP_VDEC_MSG_QUERY_CAP) {
			memcpy(hw->mbox0_last_a006, hw->mbox0_tx, sizeof(hw->mbox0_last_a006));
			hw->mbox0_saved_a006_ctx = hw->mbox0_tx[3];
			hw->mbox0_saved_a006_qid = hw->mbox0_tx[4];
			hw->mbox0_saved_a006_ctrl_lo = hw->mbox0_tx[6];
			hw->mbox0_saved_a006_ctrl_hi = hw->mbox0_tx[7];
			hw->mbox0_saved_a006_out_lo = hw->mbox0_tx[8];
			hw->mbox0_saved_a006_out_hi = hw->mbox0_tx[9];
		} else if (hw->mbox0_tx[2] == VCP_VDEC_MSG_MEM_ACK) {
			memcpy(hw->mbox0_last_d005, hw->mbox0_tx, sizeof(hw->mbox0_last_d005));
			hw->mbox0_d005_count++;
		}
		if (!hw->mbox0_no_reply) {
			memset(hw->mbox0_rx, 0, sizeof(hw->mbox0_rx));
			hw->mbox0_rx[0] = VCP_VDEC_LOGICAL_ID;
			if (hw->mbox0_unexp_msg_id != 0u) {
				hw->mbox0_rx[1] = 0x20u;
				hw->mbox0_rx[2] = hw->mbox0_unexp_msg_id;
				hw->mbox0_rx[3] = 0x55u;
			} else if (hw->mbox0_c005_emitted < hw->mbox0_c005_before_ack) {
				hw->mbox0_c005_emitted++;
				hw->mbox0_rx[1] = 0x20u;
				hw->mbox0_rx[2] = VCP_VDEC_MSG_MEM_ALLOC;
				hw->mbox0_rx[3] = 0x77u;
				hw->mbox0_rx[6] = 0x11223344u;
				hw->mbox0_rx[7] = 0x55667788u;
				hw->mbox0_rx[8] = hw->mbox0_c005_type;
			} else {
				hw->mbox0_rx[1] = hw->mbox0_ack_plen_override
				    ? hw->mbox0_ack_plen_override : 0x30u;
				hw->mbox0_rx[2] = VCP_VDEC_MSG_QUERY_ACK;
				/* Mirror live MT6895 boot-1169/1170 FW: rx[3]=vcu_inst_addr (not echoed ctx_id) */
				hw->mbox0_rx[3] = 0xc006da00u;
				hw->mbox0_rx[4] = (uint32_t)hw->mbox0_ack_status;
				hw->mbox0_rx[5] = 0xc0000000u;
				hw->mbox0_rx[6] = hw->mbox0_saved_a006_ctrl_lo ^
				    (hw->mbox0_corrupt_ctrl_cookie ? 1u : 0u);
				hw->mbox0_rx[7] = hw->mbox0_saved_a006_ctrl_hi;
				hw->mbox0_rx[8] = hw->mbox0_saved_a006_qid ^
				    (hw->mbox0_corrupt_query_id ? 1u : 0u);
				hw->mbox0_rx[10] = hw->mbox0_saved_a006_out_lo ^
				    (hw->mbox0_corrupt_out_cookie ? 1u : 0u);
				hw->mbox0_rx[11] = hw->mbox0_saved_a006_out_hi;
				hw->mbox0_rx[12] = hw->mbox0_ack_shared_addr;
				hw->mbox0_rx[13] = 0x78000u;
			}
			hw->mbox0_status |= VCP_MBOX0_RX_VDEC_MASK;
		}
		break;
	case VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF:
		hw->mbox1_w1c_written = val;
		hw->mbox1_status &= ~val;
		break;
	case VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF:
		hw->mbox3_w1c_written = val;
		hw->mbox3_status &= ~val;
		break;
	default:
		if (phys >= VCP_MBOX0_BASE + VCP_MBOX0_TX_DATA_OFF &&
		    phys < VCP_MBOX0_BASE + VCP_MBOX0_TX_DATA_OFF + VCP_MBOX0_MAX_WORDS * 4ull &&
		    ((phys - (VCP_MBOX0_BASE + VCP_MBOX0_TX_DATA_OFF)) & 3ull) == 0ull) {
			uint32_t idx = (uint32_t)((phys - (VCP_MBOX0_BASE + VCP_MBOX0_TX_DATA_OFF)) >> 2);
			hw->mbox0_tx[idx] = val;
			break;
		}
		fprintf(stderr, "UNEXPECTED MMIO WRITE 0x%llx = 0x%x\n", (unsigned long long)phys, val);
		abort();
	}
}

static int64_t
fake_smc(void *c, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
    uint64_t *out_r0, uint64_t *out_r1)
{
	struct fake_hw *hw = (struct fake_hw *)c;
	if (out_r0) *out_r0 = 0;
	if (out_r1) *out_r1 = 0;

	switch (fid) {
	case VCP_SMC_IOMMU_HYP_QUERY:
		if (out_r0) *out_r0 = hw->hyp_query_r0;
		return 0;
	case VCP_SMC_IOMMU_SEC_MAP:
		hw->smc_ffa2_calls++;
		hw->last_ffa2_lo = (uint32_t)x1;
		hw->last_ffa2_hi = (uint32_t)x2;
		hw->last_ffa2_sz = (uint32_t)x3;
		if (out_r0) *out_r0 = (uint64_t)hw->ffa2_ret;
		return hw->ffa2_ret;
	case VCP_SMC_IOMMU_SEC_UNMAP:
		hw->smc_ffa3_calls++;
		if (out_r0) *out_r0 = (uint64_t)hw->ffa3_ret;
		return hw->ffa3_ret;
	case VCP_SMC_DAPC_CTRL:
		if (x1 == 1ull) {
			if (out_r0) *out_r0 = (uint64_t)hw->dapc_on_ret;
			return hw->dapc_on_ret;
		}
		if (out_r0) *out_r0 = (uint64_t)hw->dapc_off_ret;
		return hw->dapc_off_ret;
	case VCP_SMC_RESET_CTRL:
		if (x1 == 3ull) {
			hw->smc_reset_rel_calls++;
			hw->release_saw_live_pt = (hw->pt_base != 0u);
			hw->release_saw_ffa7_calls = hw->smc_ffa7_calls;
			if (hw->reset_rel_ret == 0) {
				if (hw->deliver_ready0) {
					hw->mbox1_data = hw->ready_payload;
					hw->mbox1_status |= VCP_MBOX1_READY0_MASK | 0x4u; /* unrelated bit2 must stay untouched! */
				}
				if (hw->deliver_ready1) {
					hw->mbox3_data = hw->ready1_payload_override ? hw->ready1_payload_override : hw->ready_payload;
					hw->mbox3_status |= VCP_MBOX3_READY1_MASK;
				}
			}
			if (out_r0) *out_r0 = (uint64_t)hw->reset_rel_ret;
			return hw->reset_rel_ret;
		}
		if (x1 == 2ull) {
			hw->smc_reset_set_calls++;
			if (out_r0) *out_r0 = (uint64_t)hw->reset_set_ret;
			return hw->reset_set_ret;
		}
		abort();
	default:
		abort();
	}
}

static int64_t
fake_smc4(void *c, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
    struct vcp_smc_res *out)
{
	struct fake_hw *hw = (struct fake_hw *)c;
	if (out) {
		memset(out, 0, sizeof(*out));
	}
	if (fid == VCP_SMC_IOMMU_SEC_CTRL) {
		if (hw->forbid_sec_ctrl_c2000514) {
			fprintf(stderr, "FORBIDDEN auto c2000514 SMC!\n");
			abort();
		}
		if (x1 == VCP_SEC_IOMMU_MDP_INIT) {
			assert(x2 == 0ull && x3 == 0ull);
			hw->smc_binit_calls++;
			if (out) out->r0 = hw->binit_ret;
			return (int64_t)hw->binit_ret;
		}
		if (x1 == VCP_SEC_IOMMU_MDP_IRQ_EN) {
			assert(x2 == 0ull && x3 == 0ull); /* IRQ_OFF only! */
			hw->smc_birq_off_calls++;
			if (out) out->r0 = hw->birq_off_ret;
			return (int64_t)hw->birq_off_ret;
		}
		fprintf(stderr, "FORBIDDEN c2000514 op 0x%llx (e.g. TF_DUMP op5)!\n", (unsigned long long)x1);
		abort();
	}
	if (fid == VCP_SMC_IOMMU_HYP_RULE) {
		uint32_t idx = hw->smc_ffa5_calls++;
		if (idx < 16u) {
			hw->ffa5_x1[idx] = x1;
			hw->ffa5_x2[idx] = x2;
			hw->ffa5_x3[idx] = x3;
		}
		uint64_t r0 = (hw->fail_ffa5_at >= 0 && (uint32_t)hw->fail_ffa5_at == idx)
		    ? hw->ffa5_fail_r0 : 0ull;
		if (out) {
			out->r0 = r0;
			out->r1 = 0x11110000ull + idx;
			out->r2 = 0x22220000ull + idx;
			out->r3 = 0x33330000ull + idx;
		}
		return (int64_t)r0;
	}
	if (fid == VCP_SMC_IOMMU_HYP_SYNC) {
		uint32_t idx = hw->smc_ffa7_calls++;
		if (idx < 16u) {
			hw->ffa7_x1[idx] = x1;
			hw->ffa7_x2[idx] = x2;
			hw->ffa7_x3[idx] = x3;
			hw->ffa7_pt_base_nonzero[idx] = (hw->pt_base != 0u);
		}
		uint64_t r0 = ((idx & 1u) == 0u) ? hw->ffa7_map_r0 : hw->ffa7_unmap_r0;
		if (out) {
			out->r0 = r0;
			out->r1 = 0xaa00ull + idx;
			out->r2 = 0xbb00ull + idx;
			out->r3 = 0xcc00ull + idx;
		}
		return (int64_t)r0;
	}
	uint64_t r0 = 0, r1 = 0;
	int64_t rc = fake_smc(c, fid, x1, x2, x3, &r0, &r1);
	if (out) {
		out->r0 = r0;
		out->r1 = r1;
	}
	return rc;
}

static void fake_clean(void *c, void *va, size_t len) {
	struct fake_hw *hw = (struct fake_hw *)c;
	(void)va; (void)len;
	hw->dcache_cleans++;
}
static void fake_udelay(void *c, uint32_t us) {
	struct fake_hw *hw = (struct fake_hw *)c;
	hw->now_us += us;
}
static uint64_t fake_now_us(void *c) {
	return ((struct fake_hw *)c)->now_us;
}

static void
setup_ctx(struct vcp_p1a_ctx *ctx, struct fake_hw *hw, uint32_t *pgd_buf,
    uint8_t *l2_buf, uint8_t *scr_buf)
{
	memset(ctx, 0, sizeof(*ctx));
	ctx->ops.ctx = hw;
	ctx->ops.mmio_rd = fake_rd;
	ctx->ops.mmio_wr = fake_wr;
	ctx->ops.smc = fake_smc;
	ctx->ops.dcache_clean = fake_clean;
	ctx->ops.udelay = fake_udelay;
	ctx->ops.now_us = fake_now_us;

	assert(vcp_pt_init(&ctx->pool,
	    0x90200000ull, pgd_buf,
	    0x90210000ull, l2_buf, VCP_MAX_L2_TABLES,
	    0x90220000ull, scr_buf, 4096u) == VCP_OK);

	assert(vcp_layout_dom7_regions(ctx->regions, &ctx->min_iova,
	    &ctx->mapped_span, &ctx->packed_iova) == VCP_OK);
	assert(ctx->min_iova == 0x150000000ull);
	assert(ctx->mapped_span == 0x304000ull);
	assert(ctx->packed_iova == 0x50000001u);

	/* Backing data PAs in high 35-bit XNU DRAM (>= 4 GiB and >= 8 GiB) */
	uint64_t data_cursor = 0x120000000ull;
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		ctx->regions[i].data_pa = data_cursor;
		data_cursor += ctx->regions[i].mapped_bytes;
	}
}

static void
test_encodings_and_guards(void)
{
	/* Sol R17-3 §B1 SLP9/ACK13 polarity */
	assert(vcp_spm_mmproc_is_awake_sram_on(0xc000224du));
	assert(!vcp_spm_mmproc_is_awake_sram_on(0xc000204du)); /* SLP9 cleared -> MUST reject */
	assert(!vcp_spm_mmproc_is_awake_sram_on(0xc000024du)); /* ACK13 cleared -> MUST reject */
	assert(!vcp_spm_mmproc_is_awake_sram_on(0x00001112u)); /* OFF */
	assert(vcp_spm_mminfra_is_on(0xc000000du));
	assert(!vcp_spm_mminfra_is_on(0x00001112u));
	assert(vcp_bclk_is_on(0xfffffff8u));
	assert(!vcp_bclk_is_on(0xffffffffu));

	/* Sol R17-4 §5.1 exact golden PTE vectors */
	uint32_t pte = 0;
	assert(vcp_encode_l2_small(0x112345000ull, false, &pte) == VCP_OK && pte == 0x12345e42u);
	assert(vcp_encode_l2_small(0x233445000ull, false, &pte) == VCP_OK && pte == 0x33445c52u);
	assert(vcp_encode_l2_small(0x7fffff000ull, false, &pte) == VCP_OK);
	assert(vcp_encode_l2_small(0x800000000ull, false, &pte) == VCP_ERR_RANGE); /* PA35 rejected! */
	assert(vcp_encode_l2_small(0x112345100ull, false, &pte) == VCP_ERR_ALIGN);

	/* Sol R17-4 §5.2 PT_BASE strictly low-4GiB & 64 KiB aligned */
	uint32_t ptb = 0;
	assert(vcp_encode_pt_base(0x90200000ull, &ptb) == VCP_OK && ptb == 0x90200000u);
	assert(vcp_encode_pt_base(0x150000000ull, &ptb) == VCP_ERR_RANGE);
	assert(vcp_encode_pt_base(0x90201000ull, &ptb) == VCP_ERR_ALIGN);

	/* PACK / UNPACK + TLBI VA encoding */
	uint32_t pk = 0, va = 0;
	assert(vcp_pack_iova(0x150000000ull, &pk) == VCP_OK && pk == 0x50000001u);
	assert(vcp_unpack_iova(pk) == 0x150000000ull);
	assert(vcp_pack_iova(0x150000008ull, &pk) == VCP_ERR_ALIGN);
	assert(vcp_encode_tlbi_va(0x150000000ull, &va) == VCP_OK && va == 0x50000001u);
	assert(vcp_encode_tlbi_va(0x150303fffull, &va) == VCP_OK && va == 0x50303001u);
	assert(vcp_encode_tlbi_va(0x400000000ull, &va) == VCP_ERR_RANGE);
	printf("[PASS] test_encodings_and_guards\n");
}

static void
test_8region_pagetable_walk(void)
{
	uint32_t *pgd = (uint32_t *)calloc(VCP_PGD_ENTRIES, sizeof(uint32_t));
	uint8_t *l2s = (uint8_t *)calloc(VCP_MAX_L2_TABLES, VCP_L2_BYTES);
	uint8_t *scr = (uint8_t *)calloc(1, 4096);
	struct fake_hw hw;
	fake_hw_init(&hw);
	struct vcp_p1a_ctx ctx;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);

	/* Map all 772 4 KiB pages across 8 regions, verify every single page walks back identically */
	uint32_t total_pages = 0;
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		uint32_t pages = ctx.regions[i].mapped_bytes / VCP_PAGE_4K;
		for (uint32_t p = 0; p < pages; p++) {
			uint64_t iova = ctx.regions[i].iova + (uint64_t)p * VCP_PAGE_4K;
			uint64_t pa = ctx.regions[i].data_pa + (uint64_t)p * VCP_PAGE_4K;
			assert(vcp_pt_map_4k(&ctx.pool, iova, pa, false, &ctx.ops) == VCP_OK);
			uint64_t walked = 0;
			assert(vcp_pt_walk_4k(&ctx.pool, iova + 0x345u, &walked, NULL, NULL) == VCP_OK);
			assert(walked == pa + 0x345u);
			total_pages++;
		}
	}
	assert(total_pages == 0x304u); /* 772 pages */
	assert(ctx.pool.l2_used == 4u); /* 0x1500, 0x1501, 0x1502, 0x1503 */
	assert(pgd[0x1500] == (0x90210000u | 0x9u));
	assert(pgd[0x1503] == (0x90210c00u | 0x9u));

	/* Reject duplicate mapping & out-of-domain-7 mapping */
	assert(vcp_pt_map_4k(&ctx.pool, 0x150000000ull, 0x130000000ull, false, &ctx.ops) == VCP_ERR_OVERLAP);
	assert(vcp_pt_map_4k(&ctx.pool, 0x100000000ull, 0x130000000ull, false, &ctx.ops) == VCP_ERR_RANGE);

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_8region_pagetable_walk\n");
}

static void
test_p1a1_iommu_selftest_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)calloc(VCP_PGD_ENTRIES, sizeof(uint32_t));
	uint8_t *l2s = (uint8_t *)calloc(VCP_MAX_L2_TABLES, VCP_L2_BYTES);
	uint8_t *scr = (uint8_t *)calloc(1, 4096);
	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Happy path P1a-1: NO VCP release, bank0 restored to exact reset defaults */
	fake_hw_init(&hw);
	hw.cpe_done = 1u; /* Inject stale CPE_DONE=1 before test: must normalize cleanly */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_run_iommu_selftest(&ctx) == VCP_OK);
	assert(ctx.state == VCP_ST_RESTORED);
	assert(!hw.disp_iommu_touched);
	assert(hw.smc_reset_rel_calls == 0u);
	assert(hw.smc_ffa2_calls == 1u && hw.smc_ffa3_calls == 1u);
	assert(hw.last_ffa2_lo == 0x50000000u && hw.last_ffa2_hi == 1u && hw.last_ffa2_sz == 0x304000u);
	assert(hw.inv_start == 0x50000001u && hw.inv_end == 0x50303001u);
	assert(hw.pt_base == 0u && hw.misc == 0x000a000au && hw.dcm_dis == 0x007fffffu &&
	    hw.ctrl == 0x00001000u && hw.ivrp == 0u && hw.cpe_done == 0u);
	assert(vcp_p1a_quiesce_for_return(&ctx));

	/* 2. Hyp mode (ffa4 returns 1) & unknown (-1) -> cleanly rejected BEFORE touching pool/bank0 */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_query_hyp_only(&ctx) == VCP_ERR_HYP_UNSUPPORTED);
	assert(ctx.last_hyp_r0 == 1ull && hw.dcache_cleans == 0u && hw.pt_base == 0u);
	assert(vcp_p1a_run_iommu_selftest(&ctx) == VCP_ERR_HYP_UNSUPPORTED);
	assert(ctx.state == VCP_ST_OFF);
	assert(hw.pt_base == 0u && hw.smc_ffa2_calls == 0u && hw.dcache_cleans == 0u); /* zero bytes touched! */

	fake_hw_init(&hw);
	hw.hyp_query_r0 = UINT64_MAX; /* -1 must NOT be treated as normal mode! */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_query_hyp_only(&ctx) == VCP_ERR_SMC);
	assert(ctx.last_hyp_r0 == UINT64_MAX);

	/* 2b. ffa2 failure -> rollback bank0 cleanly, ZERO bank4 SMCs */
	fake_hw_init(&hw);
	hw.ffa2_ret = -22;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_run_iommu_selftest(&ctx) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_OFF && hw.pt_base == 0u && hw.ctrl == 0x1000u && hw.smc_ffa3_calls == 0u);

	/* 3. ffa3 unmap failure -> QUARANTINED, blocks RETURN! */
	fake_hw_init(&hw);
	hw.ffa3_ret = -1;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_run_iommu_selftest(&ctx) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 4. Unmap TLBI timeout -> QUARANTINED, blocks RETURN! */
	fake_hw_init(&hw);
	hw.fail_tlbi_on_unmap = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_run_iommu_selftest(&ctx) == VCP_ERR_TLBI_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p1a1_iommu_selftest_and_faults\n");
}

static void
test_p1a2_ready_stop_return_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)calloc(VCP_PGD_ENTRIES, sizeof(uint32_t));
	uint8_t *l2s = (uint8_t *)calloc(VCP_MAX_L2_TABLES, VCP_L2_BYTES);
	uint8_t *scr = (uint8_t *)calloc(1, 4096);
	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Happy path READY0 -> immediate halt/stop -> restore -> idempotent RETURN */
	fake_hw_init(&hw);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_start_ready_only(&ctx, 4000u) == VCP_OK);
	assert(ctx.state == VCP_ST_READY);
	assert(ctx.ready_source_mask == 1u && ctx.ready_payload == 0x40000u);
	assert(ctx.mmup_clk_switches == 1u);
	assert(hw.mmup_mux_hist_len == 2u && hw.mmup_mux_hist[0] == 0u && hw.mmup_mux_hist[1] == 5u);
	assert(hw.topckgen_cfg2 == 0x0101050au); /* other mux fields completely untouched! */
	assert(hw.cfg_clr_spm == 1u);
	assert(hw.mbox1_w1c_written == VCP_MBOX1_READY0_MASK); /* ONLY own bit8 cleared! */
	assert((hw.mbox1_status & 0x4u) == 0x4u);              /* unrelated bit2 preserved! */

	assert(vcp_p1a_stop_and_restore(&ctx) == VCP_OK);
	assert(ctx.state == VCP_ST_RESTORED);
	assert(hw.smc_reset_set_calls == 1u && hw.smc_ffa3_calls == 1u);
	assert(hw.core0_iova == 0u && hw.core0_span == 0u && hw.pt_base == 0u);
	assert(!hw.disp_iommu_touched);
	assert(vcp_p1a_quiesce_for_return(&ctx));
	assert(vcp_p1a_quiesce_for_return(&ctx)); /* idempotent! */

	/* 2. Stale READY before release -> rejected WITHOUT releasing reset */
	fake_hw_init(&hw);
	hw.mbox1_status = VCP_MBOX1_READY0_MASK;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_start_ready_only(&ctx, 100u) == VCP_ERR_STALE_MBOX);
	assert(hw.smc_reset_rel_calls == 0u);
	assert(ctx.state == VCP_ST_OFF && hw.pt_base == 0u);

	/* 3. Bad READY payload -> error, then clean stop still works */
	fake_hw_init(&hw);
	hw.ready_payload = 0x12345u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_start_ready_only(&ctx, 100u) == VCP_ERR_BAD_PAYLOAD);
	assert(vcp_p1a_stop_and_restore(&ctx) == VCP_OK);
	assert(vcp_p1a_quiesce_for_return(&ctx));

	/* 4. Halt GPR timeout -> QUARANTINED, NEVER unmaps IOVA, blocks RETURN! */
	fake_hw_init(&hw);
	hw.deliver_halt_gpr = false;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_start_ready_only(&ctx, 100u) == VCP_OK);
	assert(vcp_p1a_stop_and_restore(&ctx) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED);
	assert(hw.smc_ffa3_calls == 0u && hw.pt_base != 0u); /* IOVA NOT torn down while DMA unknown! */
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 5. Halt STATUS timeout -> QUARANTINED, NEVER unmaps IOVA, blocks RETURN! */
	fake_hw_init(&hw);
	hw.deliver_halt_status = false;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p1a_start_ready_only(&ctx, 100u) == VCP_OK);
	assert(vcp_p1a_stop_and_restore(&ctx) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED);
	assert(hw.smc_ffa3_calls == 0u && hw.pt_base != 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p1a2_ready_stop_return_and_faults\n");
}

static void
test_p1a1_hyp_cold_reset_and_faults(void)
{
	/* 1. Rule encoding boundary checks (Sol R17-6 §3.1) */
	uint32_t pfn = 0, pages = 0;
	assert(vcp_encode_hyp_rule(0x108000000ull, 0x04000000ull, &pfn, &pages) == VCP_OK);
	assert(pfn == 0x108000u && pages == 0x4000u);
	assert(vcp_encode_hyp_rule(0x150000000ull, 0x10000000ull, &pfn, &pages) == VCP_OK);
	assert(pfn == 0x150000u && pages == 0x10000u);
	assert(vcp_encode_hyp_rule(0x150000000ull, 0ull, &pfn, &pages) == VCP_ERR_ALIGN);
	assert(vcp_encode_hyp_rule(0x150000100ull, 0x1000ull, &pfn, &pages) == VCP_ERR_ALIGN);
	assert(vcp_encode_hyp_rule(0x150000000ull, 0x1234ull, &pfn, &pages) == VCP_ERR_ALIGN);
	assert(vcp_encode_hyp_rule(0x400000000ull, 0x1000ull, &pfn, &pages) == VCP_ERR_RANGE);
	assert(vcp_encode_hyp_rule(UINT64_MAX - 0xfffu, 0x2000ull, &pfn, &pages) == VCP_ERR_RANGE);

	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	assert(pgd && l2s && scr);

	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 2. Happy path: 1p -> 8r (reuses 6 ffa5 rules!) -> idemp (second 6x ffa5) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_OK);
	assert(ctx.state == VCP_ST_HYP_RESTORED_COLD);
	assert(ctx.hyp_step == VCP_HYP_STEP_BANK0_RESTORED);
	assert(ctx.cold_reset_only && ctx.el2_dirty && !ctx.el2_pending);
	assert(ctx.hyp_rules_registered && ctx.hyp_rules_ok_mask == 0x3fu);
	assert(!vcp_p1a_quiesce_for_return(&ctx)); /* MUST block manual & 600s auto-RETURN! */
	assert(hw.smc_ffa2_calls == 0u && hw.smc_ffa3_calls == 0u);
	assert(hw.smc_reset_rel_calls == 0u && !hw.disp_iommu_touched);
	assert(hw.smc_ffa5_calls == 6u);
	const uint64_t exp_pfn[6] = { 0x108000, 0x10c000, 0x110000, 0x130000, 0x150000, 0x160000 };
	const uint64_t exp_pgs[6] = { 0x4000,   0x4000,   0x20000,  0x20000,  0x10000,  0x10000  };
	for (uint32_t i = 0; i < 6u; i++) {
		assert(hw.ffa5_x1[i] == exp_pfn[i] && hw.ffa5_x2[i] == exp_pgs[i] && hw.ffa5_x3[i] == 0ull);
		assert(ctx.ffa5_res[i].r1 == 0x11110000ull + i);
		assert(ctx.ffa5_res[i].r3 == 0x33330000ull + i);
	}
	assert(hw.smc_ffa7_calls == 2u);
	assert(hw.ffa7_x1[0] == 0x50000001ull && hw.ffa7_x2[0] == 0x50000001ull && hw.ffa7_x3[0] == 0ull);
	assert(hw.ffa7_x1[1] == 0x50000001ull && hw.ffa7_x2[1] == 0x50000001ull && hw.ffa7_x3[1] == 0ull);
	assert(hw.ffa7_pt_base_nonzero[0] && hw.ffa7_pt_base_nonzero[1]);
	assert(hw.pt_base == 0u && hw.ctrl == 0x00001000u && hw.misc == 0x000a000au &&
	       hw.dcm_dis == 0x007fffffu && hw.ivrp == 0u && hw.wr_len == 0x002a002au);
	assert(hw.tlbi_count == 3u); /* range(map) + range(unmap) + all(restore) */
	assert(ctx.pool.l2_used == 0u);

	/* Calling stop stays HYP_RESTORED_COLD and still blocks RETURN */
	assert(vcp_p1a_stop_and_restore(&ctx) == VCP_OK);
	assert(ctx.state == VCP_ST_HYP_RESTORED_COLD);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* Now run full 8-region (span 0x304000): PACK 0x50000001..0x50303001, reuses rules */
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, false) == VCP_OK);
	assert(hw.smc_ffa5_calls == 6u); /* not re-registered yet */
	assert(hw.smc_ffa7_calls == 4u);
	assert(hw.ffa7_x1[2] == 0x50000001ull && hw.ffa7_x2[2] == 0x50303001ull && hw.ffa7_x3[2] == 0ull);
	assert(hw.ffa7_x1[3] == 0x50000001ull && hw.ffa7_x2[3] == 0x50303001ull && hw.ffa7_x3[3] == 0ull);
	assert(hw.pt_base == 0u && hw.ctrl == 0x00001000u && ctx.pool.l2_used == 0u);

	/* Repeat ffa5 idempotency probe: passes when EL2 returns 0 */
	assert(vcp_p1a_probe_hyp_ffa5_idemp_cold(&ctx) == VCP_OK);
	assert(hw.smc_ffa5_calls == 12u && ctx.hyp_idemp_ok_mask == 0x3fu);
	assert(ctx.hyp_step == VCP_HYP_STEP_IDEMP_OK);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* Repeat ffa5 idempotency probe: stops cleanly on first non-zero (d5 = idx 2) */
	hw.fail_ffa5_at = 14; /* 12 + 2 */
	hw.ffa5_fail_r0 = 0xfffffffffffffffeull;
	assert(vcp_p1a_probe_hyp_ffa5_idemp_cold(&ctx) == VCP_ERR_SMC);
	assert(ctx.hyp_idemp_ok_mask == 0x03u);
	assert(ctx.ffa5_idemp_res[2].r0 == 0xfffffffffffffffeull);
	assert(hw.smc_ffa5_calls == 15u);

	/* 3. Fault: hyp query != 1 -> zero writes, cold_reset_only stays FALSE, RETURN allowed */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 0ull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_HYP_UNSUPPORTED);
	assert(!ctx.cold_reset_only && !ctx.el2_dirty && hw.smc_ffa5_calls == 0u);
	assert(vcp_p1a_quiesce_for_return(&ctx));

	/* 4. Fault: ffa5 fails at domain #2 (d5) -> QUARANTINED, cold_reset_only, stops early */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.fail_ffa5_at = 2;
	hw.ffa5_fail_r0 = 0xffffffffffffffffull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.cold_reset_only && ctx.el2_dirty);
	assert(ctx.hyp_rules_ok_mask == 0x03u && hw.smc_ffa5_calls == 3u && hw.smc_ffa7_calls == 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 5. Fault: ffa7 map returns non-zero -> QUARANTINED immediately (no TLBI, no stock ignore) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.ffa7_map_r0 = 0xdeadbeefull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.hyp_step == VCP_HYP_STEP_FFA7_MAP_PENDING);
	assert(hw.tlbi_count == 0u && ctx.ffa7_map_res.r0 == 0xdeadbeefull);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 6. Fault: ffa7 unmap returns non-zero -> QUARANTINED */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.ffa7_unmap_r0 = 1ull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.hyp_step == VCP_HYP_STEP_FFA7_UNMAP_PENDING);
	assert(hw.tlbi_count == 1u && !vcp_p1a_quiesce_for_return(&ctx));

	/* 7. Fault: TLBI timeout on map -> QUARANTINED */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.fail_tlbi = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_TLBI_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.hyp_step == VCP_HYP_STEP_FFA7_MAP_OK);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 8. Real boot-1160 silicon behavior: EL2 shadow PT_BASE = 0x7d100000 (sticky on 1p -> 8r) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.pt_base_corrupt_read = 0x7d100000u; /* inside mblock-14-platform_mtksmmu_protpgd */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_OK);
	assert(ctx.pt_base_readback == 0x7d100000u && ctx.pt_rest_readback == 0x7d100000u);
	assert(ctx.state == VCP_ST_HYP_RESTORED_COLD);
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, false) == VCP_OK); /* sticky shadow allowed on 2nd run */
	assert(hw.smc_ffa7_calls == 4u && !vcp_p1a_quiesce_for_return(&ctx));

	/* 9. Reject out-of-window PT_BASE substitution (0xdead0000 -> QUARANTINED) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.pt_base_corrupt_read = 0xdead0000u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_iommu_cold(&ctx, true) == VCP_ERR_NOT_READY);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.pt_base_readback == 0xdead0000u);
	assert(hw.smc_ffa7_calls == 0u && !vcp_p1a_quiesce_for_return(&ctx));

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p1a1_hyp_cold_reset_and_faults\n");
}

static void
test_p1a2_hyp_ready_cold_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	assert(pgd && l2s && scr);

	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Variant B happy path: 0x10400 + 0x10401(0) + shadow PT_BASE 0x7d100000 + live map during RELEASE */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.pt_base_corrupt_read = 0x7d100000u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, true, true) == VCP_OK);
	assert(ctx.state == VCP_ST_READY_SEEN_AND_STOPPED_COLD);
	assert(ctx.hyp_step == VCP_HYP_STEP_READY_STOPPED_COLD);
	assert(ctx.cold_reset_only && ctx.el2_dirty && !ctx.release_pending);
	assert(!vcp_p1a_quiesce_for_return(&ctx));
	assert(hw.smc_ffa5_calls == 6u && hw.smc_binit_calls == 1u && hw.smc_birq_off_calls == 1u);
	assert(hw.release_saw_live_pt && hw.release_saw_ffa7_calls == 1u); /* live map held during RELEASE! */
	assert(hw.smc_ffa7_calls == 2u);
	assert(hw.ffa7_x1[0] == 0x50000001ull && hw.ffa7_x2[0] == 0x50303001ull);
	assert(hw.ffa7_x1[1] == 0x50000001ull && hw.ffa7_x2[1] == 0x50303001ull);
	assert(ctx.ready_source_mask == 1u && ctx.ready0_payload == VCP_EXPECTED_SRAM_SIZE);
	assert(ctx.mmup_clk_switches == 1u);
	assert(hw.core0_iova == 0u && hw.core0_span == 0u);
	assert(hw.mbox1_status == 0x4u); /* unrelated bit2 preserved! */
	assert(hw.smc_reset_rel_calls == 1u && hw.smc_reset_set_calls == 1u);
	assert(!hw.disp_iommu_touched && hw.smc_ffa2_calls == 0u && hw.smc_ffa3_calls == 0u);
	/* Strict one-shot per cold boot */
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_ERR_NOT_READY);
	assert(hw.smc_reset_rel_calls == 1u);

	/* 2. Variant A happy path (no 0xc2000514 calls allowed!) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_OK);
	assert(ctx.state == VCP_ST_READY_SEEN_AND_STOPPED_COLD);
	assert(hw.smc_binit_calls == 0u && hw.pt_base == 0u);

	/* 3. Dual-READY partial bad payload (Sol R17-9 §5): READY0=0x40000, READY1=0xbad00 -> ack ONLY READY0! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.deliver_ready0 = true;
	hw.deliver_ready1 = true;
	hw.ready1_payload_override = 0xbad00u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_ERR_BAD_PAYLOAD);
	assert(ctx.state == VCP_ST_QUARANTINED);
	assert(hw.mbox1_w1c_written == VCP_MBOX1_READY0_MASK);
	assert(hw.mbox3_w1c_written == 0u); /* bad READY1 NOT acked! */
	assert(ctx.ro_diag.valid && hw.ro_diag_reads > 0u);
	assert(hw.smc_reset_set_calls == 1u); /* halted cleanly */
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 4. READY timeout -> strictly RO diag (NO TF_DUMP op5!), halt runs, QUARANTINED */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = false;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 50u, false, false) == VCP_ERR_READY_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.ro_diag.valid);
	assert(hw.smc_reset_set_calls == 1u && hw.smc_ffa7_calls == 2u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 5. RESET_RELEASE non-zero -> release_pending stays true, MUST NOT unmap! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.reset_rel_ret = -1;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 100u, false, false) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.release_pending);
	assert(hw.smc_ffa7_calls == 1u && hw.pt_base != 0u); /* live map NOT torn down! */
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 6. Halt GPR timeout -> QUARANTINED, MUST NOT unmap or RESET_SET! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.deliver_halt_gpr = false;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 100u, false, false) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && hw.smc_ffa7_calls == 1u && hw.smc_reset_set_calls == 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 7. SPM f34 bit28 missing -> refused BEFORE any EL2 write, RETURN stays allowed */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.spm_f34 = 0x0e0001ffu;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 100u, false, false) == VCP_ERR_NOT_READY);
	assert(!ctx.cold_reset_only && hw.smc_ffa5_calls == 0u && vcp_p1a_quiesce_for_return(&ctx));

	/* 8. Variant B bank1..4 INIT failure -> QUARANTINED before RELEASE */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.binit_ret = 1ull;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 100u, true, true) == VCP_ERR_SMC);
	assert(ctx.state == VCP_ST_QUARANTINED && hw.smc_birq_off_calls == 0u && hw.smc_reset_rel_calls == 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 9. P1a-2b delayed startup-settle convergence (sync 0x2@0xb790 -> 0x3@0x5a00 x3 -> step=28) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.core0_sync = 0x2u;
	hw.core0_pc0 = 0xb790u;
	hw.settle_converge_at_read = 5u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_OK);
	assert(ctx.state == VCP_ST_READY_SEEN_AND_STOPPED_COLD);
	assert(ctx.hyp_step == VCP_HYP_STEP_READY_STOPPED_COLD);
	assert(ctx.settle_converged && ctx.settle_samples == 7u);
	assert(ctx.ro_ext.pre_valid && ctx.ro_ext.post_valid);
	assert(ctx.ro_ext.pc0_changes == 1u && ctx.ro_ext.pc0_uniq_cnt == 2u);
	assert(ctx.ro_ext.pc0_min == 0x5a00u && ctx.ro_ext.pc0_max == 0xb790u);
	assert(ctx.ro_ext.b2b_pc0_uniq_cnt == 1u && ctx.ro_ext.b2b_pc0[0] == 0x5a00u);
	assert(ctx.settle_first.sync == 0x2u && ctx.settle_first.pc0 == 0xb790u);
	assert(ctx.settle_last.sync == 0x3u && ctx.settle_last.pc0 == 0x5a00u);
	assert(ctx.halt_gpr_final == 0x34u && ctx.halt_gpr1_final == 0x34u && ctx.halt_status_final == 0x7u);
	assert(ctx.halt_trace[0].valid);

	/* 10. P1a-2b non-converged + logger bit12 RO capture (NEVER W1C bit12!) + bit17->bit5 trace */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.core0_sync = 0x1u;
	hw.core0_pc0 = 0xb790u;
	hw.logger_pending_on_ready = true;
	hw.logger_words[0] = 0x4c4f4701u; /* INIT */
	hw.logger_words[1] = 0x00012000u;
	hw.logger_words[5] = 0xdead0005u;
	hw.simulate_bit17_to_bit5_stuck = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && !ctx.settle_converged);
	assert(ctx.settle_elapsed_us >= VCP_STARTUP_SETTLE_MAX_US);
	assert(ctx.settle_logger_valid && ctx.settle_logger_words[0] == 0x4c4f4701u &&
	    ctx.settle_logger_words[5] == 0xdead0005u);
	assert((hw.mbox3_w1c_written & VCP_MBOX3_LOGGER_MASK) == 0u); /* bit12 NOT acked! */
	assert(hw.mbox3_w1c_written == VCP_MBOX3_READY1_MASK);
	assert(hw.cfg_gipc4 == VCP_GIPC4_HALT_BIT); /* ONLY bit17 written, NOT bit16/bit5! */
	assert(ctx.halt_trace[0].valid && ctx.halt_trace[1].valid &&
	    ctx.halt_trace[2].valid && ctx.halt_trace[3].valid);
	assert(ctx.halt_trace[3].gipc_pend == 0x20u && ctx.halt_trace[3].gpr1 == 0x34u &&
	    ctx.halt_trace[3].gpr0 == 0u && ctx.halt_trace[3].status == 0xcu);
	assert(ctx.ro_diag.valid && ctx.ro_diag.logger_valid && ctx.ro_diag.core_r58 == 0x34u);
	assert(hw.smc_ffa7_calls == 1u && hw.smc_reset_set_calls == 0u);

	/* 11. P1a-2b full STATUS == 0x7 check (Sol R17-10 §2 #10): reject 0xf even though (0xf&7)==7! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.halt_status_override = 0xfu;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_cold(&ctx, 1000u, false, false) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.halt_status_final == 0xfu);
	assert(hw.smc_ffa7_calls == 1u && hw.smc_reset_set_calls == 0u);

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p1a2_hyp_ready_cold_and_faults\n");
}

static void
fake_dcache_inval(void *c, void *va, size_t len)
{
	struct fake_hw *hw = (struct fake_hw *)c;
	(void)va; (void)len;
	hw->dcache_invals++;
}

static void
test_p1b_query_cap_and_faults(void)
{
	/* 1. Low-28-bit offset bounds helper (underflow, exact boundary, overflow, zero) */
	uint32_t off = 0u;
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0x50000000u, 0x600u, &off) == VCP_OK && off == 0u);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0x50077a00u, 0x600u, &off) == VCP_OK && off == 0x77a00u);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0x50077a01u, 0x600u, &off) == VCP_ERR_RANGE);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0x50076e00u, 0x1200u, &off) == VCP_OK && off == 0x76e00u);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0x50076e01u, 0x1200u, &off) == VCP_ERR_RANGE);
	assert(vcp_p1b_resolve_shm0_offset(0x150001000ull, 0x78000u, 0x50000ffcu, 0x600u, &off) == VCP_ERR_RANGE);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x78000u, 0u, 0x600u, &off) == VCP_ERR_RANGE);
	assert(vcp_p1b_resolve_shm0_offset(0x150000000ull, 0x400u, 0x50000000u, 0x600u, &off) == VCP_ERR_RANGE);

	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	uint8_t *shm0 = (uint8_t *)calloc(1, 0x78000u);
	uint8_t *out = (uint8_t *)calloc(1, VCP_QCAP_QUERY9_BYTES);
	assert(pgd && l2s && scr && shm0 && out);

	/* Seed synthetic H264 + HEVC capability entries at shm0 + 0x1000 */
	uint32_t q8_seed[6] = { 0x34363248u, 1920u, 1088u, 0x43564548u, 3840u, 2160u };
	memcpy(shm0 + 0x1000u, q8_seed, sizeof(q8_seed));

	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 2. QUERY 8 happy path (direct B006, unrelated mbox0 bit3 preserved, step=28) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.pt_base_corrupt_read = 0x7d100000u;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.mbox0_status = (1u << 3); /* unrelated pin preserved */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	ctx.ops.dcache_inval = fake_dcache_inval;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_OK);
	assert(ctx.state == VCP_ST_READY_SEEN_AND_STOPPED_COLD && ctx.hyp_step == 28u);
	assert(ctx.qcap.ok && ctx.qcap.rc == VCP_OK && ctx.qcap.copied_bytes == 0x600u);
	assert(ctx.qcap.shm_offset == 0x1000u && ctx.qcap.nonzero_entries == 2u);
	assert(ctx.qcap.preview[0] == 0x34363248u && ctx.qcap.preview[3] == 0x43564548u);
	assert(hw.mbox0_last_a006[0] == 1u && hw.mbox0_last_a006[1] == 0x20u &&
	    hw.mbox0_last_a006[2] == 0xa006u && hw.mbox0_last_a006[4] == 8u);
	assert(hw.mbox0_w1c_written == VCP_MBOX0_RX_VDEC_MASK && hw.mbox0_status == (1u << 3));
	assert(hw.dcache_invals == 1u && hw.mbox0_d005_count == 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	/* 3. QUERY 9 happy path with opt-in C005/type6 -> exact 18-word D005 reply */
	memset(shm0, 0, 0x78000u);
	uint32_t q9_magic = 0x31305641u; /* 'AV01' */
	memcpy(shm0 + 0x2000u, &q9_magic, 4u);
	memcpy(shm0 + 0x2000u + 36u * 5u, &q9_magic, 4u);
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.mbox0_c005_before_ack = 1u;
	hw.mbox0_ack_shared_addr = 0x50002000u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	ctx.ops.dcache_inval = fake_dcache_inval;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 9u, 1000u, true,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_OK);
	assert(ctx.qcap.ok && ctx.qcap.copied_bytes == 0x1200u && ctx.qcap.nonzero_entries == 2u);
	assert(ctx.qcap.c005_count == 1u && hw.mbox0_d005_count == 1u);
	uint32_t exp_m3 = 0u, exp_m5 = 0u;
	assert(vcp_pack_iova(ctx.regions[3].iova, &exp_m3) == VCP_OK);
	assert(vcp_pack_iova(ctx.regions[5].iova, &exp_m5) == VCP_OK);
	assert(hw.mbox0_last_d005[0] == 1u && hw.mbox0_last_d005[1] == 0x40u &&
	    hw.mbox0_last_d005[2] == 0xd005u && hw.mbox0_last_d005[3] == 0x77u &&
	    hw.mbox0_last_d005[4] == 0u && hw.mbox0_last_d005[6] == 0x11223344u &&
	    hw.mbox0_last_d005[7] == 0x55667788u && hw.mbox0_last_d005[8] == 6u &&
	    hw.mbox0_last_d005[9] == 0x78000u && hw.mbox0_last_d005[10] == 0x50000000u &&
	    hw.mbox0_last_d005[11] == 1u && hw.mbox0_last_d005[12] == 0x50000000u &&
	    hw.mbox0_last_d005[13] == 1u &&
	    hw.mbox0_last_d005[14] == (uint32_t)(VCP_P1B_SHM0_VA_COOKIE & 0xffffffffull) &&
	    hw.mbox0_last_d005[15] == (uint32_t)(VCP_P1B_SHM0_VA_COOKIE >> 32) &&
	    hw.mbox0_last_d005[16] == exp_m3 && hw.mbox0_last_d005[17] == exp_m5);

	/* 4. C005/type6 REFUSED when allow_c005_type6=false (raw preserved, RX1 NOT acked!) */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_c005_before_ack = 1u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_UNEXPECTED_CB);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.qcap.unexpected_msg_id == 0xc005u);
	assert(ctx.qcap.last_rx_words[8] == 6u && hw.mbox0_d005_count == 0u);
	assert(hw.mbox0_w1c_written == 0u); /* unhandled callback NOT acked! */

	/* 5. C001 engine clock callback & C005/type0 (domain5) REFUSED even with allow_c005=true */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_unexp_msg_id = 0xc001u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, true,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_UNEXPECTED_CB);
	assert(ctx.qcap.unexpected_msg_id == 0xc001u && hw.mbox0_w1c_written == 0u);

	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_c005_before_ack = 1u;
	hw.mbox0_c005_type = 0u; /* requires domain5 DMA-heap */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, true,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_UNEXPECTED_CB);
	assert(hw.mbox0_d005_count == 0u && hw.mbox0_w1c_written == 0u);

	/* 6. C005 loop attack (>2 callbacks) refused */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_c005_before_ack = 3u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, true,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_UNEXPECTED_CB);
	assert(ctx.qcap.c005_count == VCP_P1B_MAX_C005_REPLIES);

	/* 7. Tampered B006 cookies/query_id/short plen rejected without W1C */
	for (int mode = 0; mode < 4; mode++) {
		fake_hw_init(&hw);
		hw.hyp_query_r0 = 1ull;
		hw.forbid_sec_ctrl_c2000514 = false;
		if (mode == 0) hw.mbox0_corrupt_ctrl_cookie = true;
		if (mode == 1) hw.mbox0_corrupt_out_cookie = true;
		if (mode == 2) hw.mbox0_corrupt_query_id = true;
		if (mode == 3) hw.mbox0_ack_plen_override = 0x28u;
		setup_ctx(&ctx, &hw, pgd, l2s, scr);
		ctx.ops.smc4 = fake_smc4;
		assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
		    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_BAD_PAYLOAD);
		assert(hw.mbox0_w1c_written == 0u && !ctx.qcap.ok);
	}

	/* 8. B006 non-zero status & out-of-bounds shared_addr rejected */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_ack_status = -22;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_IPI_STATUS);
	assert(hw.mbox0_w1c_written == VCP_MBOX0_RX_VDEC_MASK && ctx.qcap.ack_status == -22);

	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_ack_shared_addr = 0x50077c00u; /* only 0x400 left, need 0x600 */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_RANGE);
	assert(!ctx.qcap.ok && ctx.qcap.copied_bytes == 0u);

	/* 9. Stale mbox0 RX1, TX busy timeout, and RX reply timeout */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_status = VCP_MBOX0_RX_VDEC_MASK;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 100u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_STALE_MBOX);
	assert(hw.mbox0_tx_count == 0u && hw.mbox0_w1c_written == 0u);

	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_set = VCP_MBOX0_TX_VDEC_MASK;
	hw.mbox0_tx_stuck_busy = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 100u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_IPI_TIMEOUT);
	assert(hw.mbox0_tx_count == 0u);

	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.mbox0_no_reply = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 50u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_IPI_TIMEOUT);
	assert(hw.mbox0_tx_count == 1u);

	/* 10. Real boot-1167 scenario: hart1 QUERY8 succeeds, hart0 halt times out -> preserve qcap, QUARANTINED! */
	memcpy(shm0 + 0x1000u, q8_seed, sizeof(q8_seed));
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.deliver_halt_gpr = false;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1b_run_hyp_query_cold(&ctx, 1000u, 8u, 1000u, false,
	    shm0, 0x78000u, out, VCP_QCAP_QUERY9_BYTES) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.qcap.ok && ctx.qcap.preview[0] == 0x34363248u);
	assert(hw.smc_ffa7_calls == 1u && hw.smc_reset_set_calls == 0u);
	assert(!vcp_p1a_quiesce_for_return(&ctx));

	free(out); free(shm0); free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p1b_query_cap_and_faults\n");
}

static void
p2a_push_rx(struct fake_hw *hw, uint32_t plen, uint32_t msg_id,
    uint32_t w3, uint32_t w4, uint64_t cookie, uint32_t w8, uint32_t w9,
    uint64_t iova, uint64_t va_cookie)
{
	assert(hw->p2a_rx_len < 16u);
	uint32_t *r = hw->p2a_rx_queue[hw->p2a_rx_len++];
	memset(r, 0, VCP_MBOX0_MAX_WORDS * sizeof(uint32_t));
	r[0] = VCP_VDEC_LOGICAL_ID;
	r[1] = plen;
	r[2] = msg_id;
	r[3] = w3;
	r[4] = w4;
	r[6] = (uint32_t)(cookie & 0xffffffffull);
	r[7] = (uint32_t)(cookie >> 32);
	r[8] = w8;
	r[9] = w9;
	r[10] = (uint32_t)(iova & 0xffffffffull);
	r[11] = (uint32_t)(iova >> 32);
	r[14] = (uint32_t)(va_cookie & 0xffffffffull);
	r[15] = (uint32_t)(va_cookie >> 32);
}

static void
test_p2a_init_deinit_and_wsff(void)
{
	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	uint8_t *shm0 = (uint8_t *)calloc(1, 0x78000u);
	uint64_t d8_pas[256];
	for (uint32_t i = 0u; i < 256u; i++) {
		d8_pas[i] = 0x240000000ull + (uint64_t)i * VCP_PAGE_4K;
	}
	assert(pgd && l2s && scr && shm0);

	const uint64_t ck = 0x484b56494e490200ull; /* matches vcp_p2a_init_deinit_on_live */
	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Public vcp_pt_map_4k MUST still reject MDP domain 8 (strictly domain 7) */
	fake_hw_init(&hw);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_pt_map_4k(&ctx.pool, VCP_DOM8_IOVA_BASE, d8_pas[0], false, &ctx.ops) ==
	    VCP_ERR_RANGE);

	/* 2. Full live MT6895 P2a lifecycle:
	 *    A000 -> C005/t6 -> D005 -> C009(8,7,6,1) -> D008(-1,-1,-1,0) ->
	 *    C005/t0(0x8880 = 9 pages in d8) -> ffa7+TLBI+D005 -> B000(VSI) ->
	 *    A003(vsi_addr) -> C006 -> D006 (logical free ONLY) -> B003 */
	uint32_t vsi_off = 0x10000u;
	uint32_t v_dpb = 16u, v_err = 0x12u, v_fcc = 0x34363248u, v_idrv = 1u;
	memcpy(shm0 + vsi_off + 0x1a30u, &v_dpb, 4u);
	memcpy(shm0 + vsi_off + 0x1ae4u, &v_err, 4u);
	memcpy(shm0 + vsi_off + 0x1b30u, &v_fcc, 4u);
	memcpy(shm0 + vsi_off + 0x359cu, &v_idrv, 4u);

	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.pt_base_corrupt_read = 0x7d100000u;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x77u, 0u, 0xffffffffffffffffull,
	    VCP_VDEC_MEM_TYPE_SHM0, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_CHECK_CODEC, 0x200u, 0u, ck, 8u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_CHECK_CODEC, 0x200u, 0u, ck, 7u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_CHECK_CODEC, 0x200u, 0u, ck, 6u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_CHECK_CODEC, 0x200u, 0u, ck, 1u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
	    0xc0000000u + vsi_off, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_FREE, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, VCP_DOM8_IOVA_BASE, VCP_P2A_D8_VA_COOKIE_BASE);
	p2a_push_rx(&hw, 0x18u, VCP_VDEC_MSG_DEINIT_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);

	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	ctx.ops.dcache_inval = fake_dcache_inval;
	assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 256u) == VCP_OK);
	assert(ctx.state == VCP_ST_READY_SEEN_AND_STOPPED_COLD && ctx.hyp_step == 28u);
	assert(ctx.p2a.init_ok && ctx.p2a.deinit_ok && ctx.p2a.stage == 4u && ctx.p2a.rc == VCP_OK);
	assert(ctx.p2a.c005_count == 1u && ctx.p2a.c009_count == 4u &&
	    ctx.p2a.c009_seen_mask == 0x1c2u && ctx.p2a.c009_last_id == 1u);
	assert(ctx.p2a.c005_t0_count == 1u && ctx.p2a.d8_pages_used == 9u &&
	    ctx.p2a.c006_count == 1u && !ctx.p2a.d8_slot_active[0]);
	assert(ctx.p2a.vsi_offset == vsi_off && ctx.p2a.vsi_dpb == 16u &&
	    ctx.p2a.vsi_err_map == 0x12u && ctx.p2a.vsi_fourcc == v_fcc &&
	    ctx.p2a.vsi_input_driven == 1u);
	/* Verify TX sequence: A000, D005(t6), D008(-1,-1,-1,0), D005(t0), A003(vsi), D006 */
	assert(hw.p2a_tx_cnt == 9u);
	assert(hw.p2a_tx_log[0][2] == VCP_VDEC_MSG_INIT && hw.p2a_tx_log[0][1] == 0x18u);
	assert(hw.p2a_tx_log[1][2] == VCP_VDEC_MSG_MEM_ACK && hw.p2a_tx_log[1][8] == 6u);
	assert(hw.p2a_tx_log[2][2] == VCP_VDEC_MSG_CHECK_ACK && hw.p2a_tx_log[2][4] == 0xffffffffu);
	assert(hw.p2a_tx_log[3][2] == VCP_VDEC_MSG_CHECK_ACK && hw.p2a_tx_log[3][4] == 0xffffffffu);
	assert(hw.p2a_tx_log[4][2] == VCP_VDEC_MSG_CHECK_ACK && hw.p2a_tx_log[4][4] == 0xffffffffu);
	assert(hw.p2a_tx_log[5][2] == VCP_VDEC_MSG_CHECK_ACK && hw.p2a_tx_log[5][4] == 0u);
	assert(hw.p2a_tx_log[6][2] == VCP_VDEC_MSG_MEM_ACK && hw.p2a_tx_log[6][8] == 0u &&
	    hw.p2a_tx_log[6][9] == 0x8880u && hw.p2a_tx_log[6][10] == 0x60000000u &&
	    hw.p2a_tx_log[6][11] == 1u);
	assert(hw.p2a_tx_log[7][2] == VCP_VDEC_MSG_DEINIT &&
	    hw.p2a_tx_log[7][4] == 0xc0000000u + vsi_off);
	assert(hw.p2a_tx_log[8][2] == VCP_VDEC_MSG_MEM_FREE_ACK && hw.p2a_tx_log[8][4] == 0u);
	/* Verify EL2 hyp sync 0xbb00ffa7: [0]=d7 map, [1]=d8 map, [2]=d7 unmap after RESET_SET (NO d8 unmap on C006!) */
	assert(hw.smc_ffa7_calls == 3u && hw.ffa7_x1[1] == 0x60000001ull &&
	    hw.ffa7_x2[1] == 0x60008001ull && hw.ffa7_x1[2] == 0x50000001ull);
	assert(!hw.disp_iommu_touched && !vcp_p1a_quiesce_for_return(&ctx));

	/* 2b. Real silicon scenario (hart0 halt timeout): init+deinit+C006 OK, d8 PTEs STILL mapped! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.pt_base_corrupt_read = 0x7d100000u;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.deliver_halt_gpr = false;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
	    0xc0000000u + vsi_off, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_FREE, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, VCP_DOM8_IOVA_BASE, VCP_P2A_D8_VA_COOKIE_BASE);
	p2a_push_rx(&hw, 0x18u, VCP_VDEC_MSG_DEINIT_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 256u) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.p2a.init_ok && ctx.p2a.deinit_ok &&
	    ctx.p2a.c006_count == 1u && !ctx.p2a.d8_slot_active[0] && hw.smc_ffa7_calls == 2u);
	for (uint32_t p = 0u; p < 9u; p++) {
		uint64_t walked = 0ull;
		assert(vcp_pt_walk_4k(&ctx.pool, VCP_DOM8_IOVA_BASE + (uint64_t)p * VCP_PAGE_4K,
		    &walked, NULL, NULL) == VCP_OK && walked == d8_pas[p]);
	}
	assert(!hw.disp_iommu_touched && !vcp_p1a_quiesce_for_return(&ctx));

	/* 3. Negative: C005/type=2 (DISP UBE_LAT) & type=1 refused fail-closed without W1C */
	uint32_t bad_types[2] = { 2u, 1u };
	for (int bi = 0; bi < 2; bi++) {
		fake_hw_init(&hw);
		hw.hyp_query_r0 = 1ull;
		hw.forbid_sec_ctrl_c2000514 = false;
		hw.p2a_mode = true;
		p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
		    bad_types[bi], 0x4000u, 0ull, 0ull);
		setup_ctx(&ctx, &hw, pgd, l2s, scr);
		ctx.ops.smc4 = fake_smc4;
		assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
		    shm0, 0x78000u, d8_pas, 256u) == VCP_ERR_UNEXPECTED_CB);
		assert(ctx.state == VCP_ST_QUARANTINED && ctx.p2a.unexpected_msg_id == 0xc005u);
		assert(hw.mbox0_w1c_written == 0u && !hw.disp_iommu_touched);
	}

	/* 4. Negative: C005/type=0 exact 256 MiB boundary cross refused before d8 deref */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x10000000u, 0ull, 0ull);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 65536u) == VCP_ERR_RANGE);
	assert(ctx.p2a.d8_pages_used == 0u && hw.mbox0_w1c_written == 0u);

	/* 5. Negative: B000 VSI 0x35b4 overflow rejected */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
	    0xc0075000u, 0u, 0ull, 0ull); /* only 0x3000 left < 0x35b4 */
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 256u) == VCP_ERR_RANGE);
	assert(!ctx.p2a.init_ok && !ctx.p2a.deinit_sent);

	/* 6. Negative: C006 unknown cookie/IOVA rejected without W1C */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x2000u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
	    0xc0000000u + vsi_off, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_FREE, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x2000u, 0x16ff00000ull, 0xdeadbeefull);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_init_deinit_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 256u) == VCP_ERR_BAD_PAYLOAD);
	assert(ctx.p2a.init_ok && !ctx.p2a.deinit_ok && ctx.p2a.c006_count == 0u);

	/* 7. vcp_p1a_run_hyp_ready_wsff_cold writes 0x1ec24094 = 0xff right after READY1 */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p1a_run_hyp_ready_wsff_cold(&ctx, 1000u) == VCP_OK);
	assert(ctx.p1a2_used_wsff && hw.cfg_clr_spm_cnt >= 1u &&
	    hw.cfg_clr_spm_hist[hw.cfg_clr_spm_cnt - 1u] == 0xffu);

	free(shm0); free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p2a_init_deinit_and_wsff\n");
}

static void
test_p2a_vde_power_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	assert(pgd && l2s && scr);

	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Happy path: VDE0->VDE1 ON (w/ unlock + BUS_PROT_IGN stuck STA) -> RO -> VDE1->VDE0 OFF */
	fake_hw_init(&hw);
	hw.spm_pwr_cfg = 0u; /* force 0x0b160001 unlock */
	hw.vde_ignore_clr_sta = true; /* BUS_PROT_IGN: STA stays set after CLR */
	hw.ifr_mmsys0_sta = 0xffffffffu;
	hw.ifr_mmsys1_sta = 0xffffffffu;
	hw.vde0_cg_core = 0x111u;
	hw.vde1_cg_lat = 0x222u;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p2a_vde_power_cycle_cold(&ctx, 1000u) == VCP_OK);
	assert(ctx.vde_pwr.ok && ctx.vde_pwr.unlocked_spm && ctx.vde_pwr.step == 60u);
	assert(!ctx.vde_pwr.vde0_on && !ctx.vde_pwr.vde1_on);
	assert(ctx.vde_pwr.on_e34 == 0xc000000du && ctx.vde_pwr.on_e38 == 0xc000000du);
	assert(ctx.vde_pwr.on_vde0_cg_larb == 1u && ctx.vde_pwr.on_vde1_cg_larb == 1u);
	assert(ctx.vde_pwr.on_vde0_cg_core == 0x111u && ctx.vde_pwr.on_vde1_cg_lat == 0x222u);
	assert(ctx.vde_pwr.post_e34 == VCP_SPM_VDE_CLEAN_OFF &&
	    ctx.vde_pwr.post_e38 == VCP_SPM_VDE_CLEAN_OFF);
	assert(hw.vde0_cg_larb == 0u && hw.vde1_cg_larb == 0u);
	assert(hw.spm_pwr_cfg == 0x0b160001u && hw.vde_wr_cnt == 45u);
	/* Verify reverse bus-protect CLR order on VDE0 ON (indices 8..11) */
	assert(hw.vde_wr_phys[8] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_CLR_OFF &&
	    hw.vde_wr_val[8] == 0x88000000u);
	assert(hw.vde_wr_phys[9] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_CLR_OFF &&
	    hw.vde_wr_val[9] == 0x00000800u);
	assert(hw.vde_wr_phys[10] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_CLR_OFF &&
	    hw.vde_wr_val[10] == 0x44000000u);
	assert(hw.vde_wr_phys[11] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_CLR_OFF &&
	    hw.vde_wr_val[11] == 0x00000400u);
	/* Verify forward bus-protect SET order on VDE1 OFF (first OFF write at index 23..26) */
	assert(hw.vde_wr_phys[23] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_SET_OFF &&
	    hw.vde_wr_val[23] == 0x00100000u);
	assert(hw.vde_wr_phys[24] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_SET_OFF &&
	    hw.vde_wr_val[24] == 0x01000000u);
	assert(hw.vde_wr_phys[25] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_SET_OFF &&
	    hw.vde_wr_val[25] == 0x00200000u);
	assert(hw.vde_wr_phys[26] == VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_SET_OFF &&
	    hw.vde_wr_val[26] == 0x02000000u);
	/* Cold-reset-only & strict one-shot */
	assert(!vcp_p1a_quiesce_for_return(&ctx) && !hw.disp_iommu_touched);
	assert(vcp_p2a_vde_power_cycle_cold(&ctx, 1000u) == VCP_ERR_NOT_READY);
	assert(hw.vde_wr_cnt == 45u);

	/* 2. Pre-write RO guard refusals: zero writes, RETURN stays allowed */
	for (int m = 0; m < 3; m++) {
		fake_hw_init(&hw);
		if (m == 0) hw.topckgen_cfg16 |= VCP_VDEC_SEL_PDN_BIT;
		if (m == 1) hw.topckgen_cfg16 |= VCP_VDEC_SEL_PDN_BIT;
		if (m == 2) hw.spm_vde0 = 0xc000000du;
		setup_ctx(&ctx, &hw, pgd, l2s, scr);
		assert(vcp_p2a_vde_power_cycle_cold(&ctx, 1000u) == VCP_ERR_NOT_READY);
		assert(hw.vde_wr_cnt == 0u && !ctx.cold_reset_only &&
		    vcp_p1a_quiesce_for_return(&ctx));
	}

	/* 3. VDE0 ON dual-ACK timeout -> QUARANTINED at step 12, VDE1 untouched */
	fake_hw_init(&hw);
	hw.vde_fail_vde0_on_ack = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p2a_vde_power_cycle_cold(&ctx, 200u) == VCP_ERR_PWR_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.vde_pwr.step == 12u &&
	    !ctx.vde_pwr.vde0_on && hw.spm_vde1 == VCP_SPM_VDE_CLEAN_OFF &&
	    !vcp_p1a_quiesce_for_return(&ctx));

	/* 4. VDE1 SRAM ACK12 timeout -> QUARANTINED at step 25, VDE0 ledger stays ON, MM_INFRA untouched */
	fake_hw_init(&hw);
	hw.vde_fail_vde1_sram_on = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p2a_vde_power_cycle_cold(&ctx, 200u) == VCP_ERR_PWR_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.vde_pwr.step == 25u &&
	    ctx.vde_pwr.vde0_on && !ctx.vde_pwr.vde1_on &&
	    !vcp_p1a_quiesce_for_return(&ctx));

	/* 5. VDE1 OFF bus-protect stage 2 timeout -> QUARANTINED at step 43, does NOT drop VDE1 SRAM or VDE0 */
	fake_hw_init(&hw);
	hw.vde_fail_vde1_off_bp = true;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	assert(vcp_p2a_vde_power_cycle_cold(&ctx, 200u) == VCP_ERR_PWR_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.vde_pwr.step == 43u &&
	    ctx.vde_pwr.vde0_on && ctx.vde_pwr.vde1_on &&
	    hw.vde1_cg_larb == 1u && (hw.spm_vde1 & VCP_SPM_SRAM_PDN) == 0u &&
	    !vcp_p1a_quiesce_for_return(&ctx));

	free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p2a_vde_power_and_faults\n");
}

static void
test_p2a_sps_header_parse_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	uint8_t *shm0 = (uint8_t *)calloc(1, 0x78000u);
	uint64_t d8_pas[256];
	for (uint32_t i = 0u; i < 256u; i++) {
		d8_pas[i] = 0x240000000ull + (uint64_t)i * VCP_PAGE_4K;
	}
	uint64_t bs_pa = 0x250000000ull;
	assert(pgd && l2s && scr && shm0);

	const uint64_t ck = 0x484b56494e490200ull;
	const uint32_t vsi_off = 0x0u;
	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* Seed VSI header-parse output fields (pic 64x64, buf 64x64, 8-bit, dpb 4) */
	uint32_t v_dpb = 4u, v_res = 0x1u, v_pw = 64u, v_ph = 64u, v_bw = 64u, v_bh = 64u;
	uint32_t v_ysz = 4096u, v_csz = 2048u, v_bd = 8u, v_fcc = 0x31324d4du;
	shm0[0x359du] = 0x5au; /* verify cleared to 0 before A005 */
	memcpy(shm0 + 0x1a30u, &v_dpb, 4u);
	memcpy(shm0 + 0x1a34u, &v_res, 4u);
	memcpy(shm0 + 0x1af8u, &v_pw, 4u);
	memcpy(shm0 + 0x1afcu, &v_ph, 4u);
	memcpy(shm0 + 0x1b00u, &v_bw, 4u);
	memcpy(shm0 + 0x1b04u, &v_bh, 4u);
	memcpy(shm0 + 0x1b08u, &v_ysz, 4u);
	memcpy(shm0 + 0x1b0cu, &v_csz, 4u);
	memcpy(shm0 + 0x1b28u, &v_bd, 4u);
	memcpy(shm0 + 0x1b30u, &v_fcc, 4u);

	/* 1. Happy path (real-silicon halt timeout scenario):
	 *    A000 -> C005/t0 -> B000 -> A005/t1 -> B005 -> d0 map+ffa7 (NO extra ffa5!) ->
	 *    A001(36B) -> B001 -> A003 -> C006 -> B003; both d8 & d0 PTEs retained! */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.pt_base_corrupt_read = 0x7d100000u;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.deliver_halt_gpr = false;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_ALLOC, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
	    0xc0000000u + vsi_off, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_SET_PARAM_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_START_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, VCP_VDEC_MSG_MEM_FREE, 0x200u, 0u, ck,
	    VCP_VDEC_MEM_TYPE_WORK, 0x8880u, VCP_DOM8_IOVA_BASE, VCP_P2A_D8_VA_COOKIE_BASE);
	p2a_push_rx(&hw, 0x18u, VCP_VDEC_MSG_DEINIT_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);

	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	ctx.ops.dcache_inval = fake_dcache_inval;
	assert(vcp_p2a_run_hyp_sps_cold(&ctx, 1000u, 1000u,
	    shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_ERR_HALT_TIMEOUT);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.p2a.do_sps_parse);
	assert(ctx.p2a.init_ok && ctx.p2a.a005_ok && ctx.p2a.d0_mapped &&
	    ctx.p2a.a001_ok && ctx.p2a.deinit_ok && ctx.p2a.rc == VCP_OK);
	assert(ctx.p2a.vsi_pic_w == 64u && ctx.p2a.vsi_pic_h == 64u &&
	    ctx.p2a.vsi_buf_w == 64u && ctx.p2a.vsi_buf_h == 64u &&
	    ctx.p2a.vsi_bitdepth == 8u && ctx.p2a.vsi_dpb == 4u && ctx.p2a.vsi_fourcc == v_fcc);
	/* Verify VSI BS fields & +0x359d cleared */
	uint64_t got_bs_iova = 0ull, got_bs_ck = 0ull;
	uint32_t got_fb_idx = 0u;
	memcpy(&got_bs_iova, shm0 + 0x1a38u, 8u);
	memcpy(&got_bs_ck, shm0 + 0x1ac8u, 8u);
	memcpy(&got_fb_idx, shm0 + 0x1adcu, 4u);
	assert(shm0[0x359du] == 0u && got_bs_iova == VCP_DOM0_BS_IOVA &&
	    got_bs_ck == VCP_P2A_BS_COOKIE && got_fb_idx == 0xffu);
	/* Verify exact A005 (64B, type=1) & A001 (28B, alloc=4096, used=36) TX frames */
	assert(hw.p2a_tx_cnt == 6u);
	assert(hw.p2a_tx_log[2][1] == 0x40u && hw.p2a_tx_log[2][2] == VCP_VDEC_MSG_SET_PARAM &&
	    hw.p2a_tx_log[2][4] == 0xc0000000u && hw.p2a_tx_log[2][5] == 1u);
	assert(hw.p2a_tx_log[3][1] == 0x1cu && hw.p2a_tx_log[3][2] == VCP_VDEC_MSG_START &&
	    hw.p2a_tx_log[3][4] == 0xc0000000u && hw.p2a_tx_log[3][5] == 0x1000u &&
	    hw.p2a_tx_log[3][6] == 36u && hw.p2a_tx_log[3][7] == 0u);
	/* Verify NO extra ffa5 (still 6), ffa7[2] synced d0 (0x04000000..0x04000000), PTE mapped! */
	assert(hw.smc_ffa5_calls == 6u && hw.smc_ffa7_calls == 3u &&
	    hw.ffa7_x1[2] == 0x04000000ull && hw.ffa7_x2[2] == 0x04000000ull &&
	    hw.ffa7_x3[2] == 0ull);
	uint64_t walked = 0ull;
	assert(vcp_pt_walk_4k(&ctx.pool, VCP_DOM0_BS_IOVA, &walked, NULL, NULL) == VCP_OK &&
	    walked == bs_pa);
	assert(!hw.disp_iommu_touched && !vcp_p1a_quiesce_for_return(&ctx));

	/* 2. Negative: C001 (prepare CORE), C003 (prepare LAT), C005/t2 (DISP UBE_LAT) during A001
	 *    MUST all be refused fail-closed without W1C! */
	uint32_t bad_msgs[3] = { 0xc001u, 0xc003u, VCP_VDEC_MSG_MEM_ALLOC };
	for (int bi = 0; bi < 3; bi++) {
		fake_hw_init(&hw);
		hw.hyp_query_r0 = 1ull;
		hw.forbid_sec_ctrl_c2000514 = false;
		hw.deliver_ready0 = false;
		hw.deliver_ready1 = true;
		hw.p2a_mode = true;
		p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck,
		    0xc0000000u, 0u, 0ull, 0ull);
		p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_SET_PARAM_ACK, 0x200u, 0u, ck,
		    0u, 0u, 0ull, 0ull);
		p2a_push_rx(&hw, 0x40u, bad_msgs[bi], 0x200u, 0u, ck,
		    (bi == 2) ? 2u : 0u, 0x4000u, 0ull, 0ull);
		setup_ctx(&ctx, &hw, pgd, l2s, scr);
		ctx.ops.smc4 = fake_smc4;
		assert(vcp_p2a_run_hyp_sps_cold(&ctx, 1000u, 1000u,
		    shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_ERR_UNEXPECTED_CB);
		assert(ctx.state == VCP_ST_QUARANTINED && ctx.p2a.a005_ok && ctx.p2a.d0_mapped &&
		    !ctx.p2a.a001_ok && ctx.p2a.unexpected_msg_id == bad_msgs[bi]);
		assert(!hw.disp_iommu_touched);
	}

	free(shm0); free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p2a_sps_header_parse_and_faults\n");
}

static void
test_p2a_sps_pwr_header_parse_and_faults(void)
{
	uint32_t *pgd = (uint32_t *)aligned_alloc(65536, VCP_PGD_BYTES);
	uint8_t *l2s = (uint8_t *)aligned_alloc(4096, VCP_MAX_L2_TABLES * VCP_L2_BYTES);
	void *scr = aligned_alloc(4096, VCP_PAGE_4K);
	uint8_t *shm0 = (uint8_t *)calloc(1, 0x78000u);
	uint64_t d8_pas[256];
	for (uint32_t i = 0u; i < 256u; i++) d8_pas[i] = 0x240000000ull + (uint64_t)i * VCP_PAGE_4K;
	uint64_t bs_pa = 0x250000000ull;
	assert(pgd && l2s && scr && shm0);
	const uint64_t ck = 0x484b56494e490200ull;
	struct fake_hw hw;
	struct vcp_p1a_ctx ctx;

	/* 1. Happy path: VDE0->VDE1 ON before A000..A003, VDE1->VDE0 OFF after A003 */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck, 0xc0000000u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_SET_PARAM_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_START_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x18u, VCP_VDEC_MSG_DEINIT_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_sps_pwr_cold(&ctx, 1000u, 1000u, shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_OK);
	assert(ctx.vde_pwr.ok && ctx.vde_pwr.step == 60u && !ctx.vde_pwr.vde0_on && !ctx.vde_pwr.vde1_on);
	assert(ctx.vde_pwr.on_e34 == 0xc000000du && ctx.vde_pwr.on_e38 == 0xc000000du);
	assert(ctx.vde_pwr.post_e34 == VCP_SPM_VDE_CLEAN_OFF && ctx.vde_pwr.post_e38 == VCP_SPM_VDE_CLEAN_OFF);
	assert(ctx.p2a.a001_ok && ctx.p2a.a005_ok && ctx.p2a.deinit_ok && ctx.p2a.d0_mapped && ctx.cold_reset_only);
	assert(vcp_p2a_run_hyp_sps_pwr_cold(&ctx, 1000u, 1000u, shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_ERR_NOT_READY);

	/* 2. A001 unexpected callback still powers VDE1->VDE0 OFF before quarantine */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.p2a_mode = true;
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_INIT_ACK, 0x200u, 0u, ck, 0xc0000000u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x20u, VCP_VDEC_MSG_SET_PARAM_ACK, 0x200u, 0u, ck, 0u, 0u, 0ull, 0ull);
	p2a_push_rx(&hw, 0x40u, 0xc001u, 0x200u, 0u, ck, 0u, 0x4000u, 0ull, 0ull);
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_sps_pwr_cold(&ctx, 1000u, 1000u, shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_ERR_UNEXPECTED_CB);
	assert(ctx.state == VCP_ST_QUARANTINED && ctx.vde_pwr.ok && !ctx.vde_pwr.vde0_on && !ctx.vde_pwr.vde1_on);
	assert(ctx.vde_pwr.post_e34 == VCP_SPM_VDE_CLEAN_OFF && ctx.vde_pwr.post_e38 == VCP_SPM_VDE_CLEAN_OFF);

	/* 3. Pre-write VDE guard refusal halts VCP cleanly without touching VDE0/VDE1 */
	fake_hw_init(&hw);
	hw.hyp_query_r0 = 1ull;
	hw.forbid_sec_ctrl_c2000514 = false;
	hw.deliver_ready0 = false;
	hw.deliver_ready1 = true;
	hw.topckgen_cfg16 |= VCP_VDEC_SEL_PDN_BIT;
	setup_ctx(&ctx, &hw, pgd, l2s, scr);
	ctx.ops.smc4 = fake_smc4;
	assert(vcp_p2a_run_hyp_sps_pwr_cold(&ctx, 1000u, 1000u, shm0, 0x78000u, d8_pas, 256u, bs_pa, 36u) == VCP_ERR_NOT_READY);
	assert(ctx.state == VCP_ST_QUARANTINED && hw.vde_wr_cnt == 0u && !ctx.vde_pwr.attempted);

	free(shm0); free(pgd); free(l2s); free(scr);
	printf("[PASS] test_p2a_sps_pwr_header_parse_and_faults\n");
}

int
main(void)
{
	test_encodings_and_guards();
	test_8region_pagetable_walk();
	test_p1a1_iommu_selftest_and_faults();
	test_p1a2_ready_stop_return_and_faults();
	test_p1a1_hyp_cold_reset_and_faults();
	test_p1a2_hyp_ready_cold_and_faults();
	test_p1b_query_cap_and_faults();
	test_p2a_init_deinit_and_wsff();
	test_p2a_vde_power_and_faults();
	test_p2a_sps_header_parse_and_faults();
	test_p2a_sps_pwr_header_parse_and_faults();
	printf("ALL 11 VCP P1a/P1b/P2a MDP-IOMMU HOST ASAN/UBSAN SUITES PASSED!\n");
	return 0;
}
