/*
 * MT6895 VCP / MDP-IOMMU (0x1e810000) P1a XNU kernel driver.
 *
 * Strictly zero hardware writes at boot: hakios_mt6895_vcp_init() ONLY creates
 * /dev/hakios-vcp (mode 0600, root:wheel) and exports kern.hakios.vcp_status.
 *
 * Commands via /dev/hakios-vcp:
 *   status   - print current state, RO snapshot, last SMC return, and errors
 *   ro       - strictly read-only snapshot (SPM e6c/e70, MMINFRA_CG0, TOPCKGEN cfg2, bank0 PT_BASE)
 *   hyp      - RO guards + SMC(0xbb00ffa4, 0..0) query ONLY (zero MMIO/RAM writes)
 *   p1a1     - Step P1a-1 (NO VCP RELEASE): borrow/save 144 KiB @ 0x90200000, map 8 regions
 *              (0x150000000, span 0x304000), init bank0, SMC(0xbb00ffa2), range TLBI,
 *              clear PTEs, SMC(0xbb00ffa3), range TLBI, restore bank0, restore 0x90200000!
 *   p1a2     - Step P1a-2 (READY-only + immediate halt/stop/restore; run ONLY after p1a1 PASS)
 *   stop     - idempotent stop & restore
 *
 * Borrow/save/restore contract (Sol R17-5 #1 & #6):
 *   Uses ml_io_map_unmappable(0x90200000, 0x24000, VM_WIMG_DEFAULT) paired with ml_io_unmap().
 *   Saves original bytes into a kernel backup buffer BEFORE zeroing a single byte, and restores
 *   + PoC-cleans them byte-for-byte on clean teardown. On QUARANTINED, retains all mappings &
 *   allocations and blocks unsafe loader_return().
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <vm/vm_kern.h>

#include "hakios.mt6895_vcp_core.h"

SYSCTL_DECL(_kern_hakios);

extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
extern void ml_io_unmap(vm_offset_t address, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t address, unsigned count);
extern void delay(int usec);

/* Verified from osfmk/arm/memory_types.h:40,43 (bsd/ C files do not expose VM_MEM_* directly) */
#define VCP_WIMG_DEFAULT        0x2u    /* VM_WIMG_DEFAULT / VM_WIMG_COPYBACK = VM_MEM_COHERENT */
#define VCP_WIMG_IO             0x7u    /* VM_WIMG_IO = COHERENT | NOT_CACHEABLE | GUARDED */

#define VCP_DEV_NAME            "hakios-vcp"
/* 0x90200000..0x90223fff (144 KiB = 64 KiB PGD + 16 KiB L2 + 48 KiB pad/16K align + 16 KiB scratch) */
#define VCP_LOW_POOL_PA         0x90200000ull
#define VCP_LOW_POOL_PGD_OFF    0x00000u   /* 64 KiB, 64 KiB aligned */
#define VCP_LOW_POOL_L2_OFF     0x10000u   /* 16 KiB (16 x 1 KiB L2 tables) */
#define VCP_LOW_POOL_SCR_OFF    0x20000u   /* 16 KiB (4 KiB scratch, 16 KiB aligned) */
#define VCP_LOW_POOL_BYTES      0x24000u   /* multiple of 16 KiB PAGE_SIZE */
#define VCP_TOTAL_4K_PAGES      0x304u     /* 772 x 4 KiB pages across 8 regions */

struct vcp_mmio_win {
	uint64_t phys;
	vm_offset_t kva;
	vm_size_t size;
};

static LCK_GRP_DECLARE(gVcpLockGrp, "hakios.vcp");
static LCK_MTX_DECLARE(gVcpLock, &gVcpLockGrp);

static struct vcp_p1a_ctx gVcpCtx;
static bool gVcpInited;
static int gVcpMajor = -1;
static char gVcpStatusBuf[1024] = "state=OFF unprobed";
static char gVcpReplyBuf[1024] = "state=OFF unprobed";
static bool gVcpReplyCustom;
static uint32_t gVcpGicdIsen13, gVcpGicdIgrp13, gVcpGicdIgrpmod13;
static bool gVcpGicdValid;

/* Persistent single-page/block IO mappings created lazily on demand */
static struct vcp_mmio_win gWinTopck = { VCP_TOPCKGEN_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinInfracfg = { VCP_INFRACFG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVde0Cg = { VCP_VDE0_CG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVde1Cg = { VCP_VDE1_CG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinSpm = { VCP_SPM_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMminfra = { VCP_MMINFRA_CFG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMdpMmu = { VCP_MDP_IOMMU_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpCfg = { VCP_CFGREG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpCore0 = { VCP_CORE0_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox0 = { VCP_MBOX0_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox1 = { VCP_MBOX1_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox3 = { VCP_MBOX3_BASE, 0, 0x4000u };
static uint8_t gVcpQcapBuf[VCP_QCAP_QUERY9_BYTES];
#define VCP_D8_WORK_PAGES 256u /* 1 MiB MDP domain8 arena (1 L2 table) */
static vm_offset_t gD8WorkKva;
static uint64_t gD8WorkPagePas[VCP_D8_WORK_PAGES];
static vm_offset_t gD0BsKva; /* 16 KiB kernel page holding 36B H.264 64x64 Baseline SPS+PPS */
static uint64_t gD0BsPa;
/* Verified ffmpeg libx264 64x64 yuv420p Baseline L3.0 Annex-B SPS (27B) + PPS (9B) = 36B */
static const uint8_t kVcpH264SpsPps64[36] = {
	0x00u, 0x00u, 0x00u, 0x01u, 0x67u, 0x42u, 0xc0u, 0x1eu,
	0xd9u, 0x04u, 0x26u, 0xc0u, 0x44u, 0x00u, 0x00u, 0x03u,
	0x00u, 0x04u, 0x00u, 0x00u, 0x03u, 0x00u, 0xc8u, 0x3cu,
	0x58u, 0xb9u, 0x20u, 0x00u, 0x00u, 0x00u, 0x01u, 0x68u,
	0xcbu, 0x83u, 0xcbu, 0x20u,
};

/* Borrowed low-4GiB pool + backup + 8-region pinned high-RAM backing */
static vm_offset_t gPoolKva;
static vm_offset_t gPoolBackupKva;
static bool gPoolBackupValid;
static vm_offset_t gDataKva[VCP_SHARE_REGION_COUNT];
static vm_size_t gDataAllocBytes[VCP_SHARE_REGION_COUNT];
static uint64_t gDataPagePas[VCP_TOTAL_4K_PAGES];

SYSCTL_STRING(_kern_hakios, OID_AUTO, vcp_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    gVcpStatusBuf, sizeof(gVcpStatusBuf),
    "MT6895 VCP / MDP-IOMMU P1a status");

static const char *
vcp_state_name(enum vcp_p1a_state st)
{
	switch (st) {
	case VCP_ST_OFF: return "OFF";
	case VCP_ST_SNAPSHOT_RO: return "SNAPSHOT_RO";
	case VCP_ST_OWNED_CLOCK_PD: return "OWNED_CLOCK_PD";
	case VCP_ST_MAPPED_IOVA: return "MAPPED_IOVA";
	case VCP_ST_OWNED_MAILBOX: return "OWNED_MAILBOX";
	case VCP_ST_DAPC_ON: return "DAPC_ON";
	case VCP_ST_RELEASED: return "RELEASED";
	case VCP_ST_READY: return "READY";
	case VCP_ST_STOP_REQUESTED: return "STOP_REQUESTED";
	case VCP_ST_QUIESCED: return "QUIESCED";
	case VCP_ST_RESTORED: return "RESTORED";
	case VCP_ST_HYP_RESTORED_COLD: return "HYP_RESTORED_COLD";
	case VCP_ST_READY_SEEN_AND_STOPPED_COLD: return "READY_SEEN_AND_STOPPED_COLD";
	case VCP_ST_QUARANTINED: return "QUARANTINED";
	default: return "UNKNOWN";
	}
}

static vm_offset_t
vcp_map_win(struct vcp_mmio_win *w)
{
	if (w->kva == 0) {
		uint64_t base = w->phys & ~(uint64_t)(PAGE_SIZE - 1u);
		w->kva = ml_io_map_unmappable((vm_offset_t)base, w->size, VCP_WIMG_IO);
	}
	return w->kva;
}

static volatile uint32_t *
vcp_resolve_mmio(uint64_t phys)
{
	struct vcp_mmio_win *wins[] = {
		&gWinTopck, &gWinInfracfg, &gWinVde0Cg, &gWinVde1Cg,
		&gWinSpm, &gWinMminfra, &gWinMdpMmu,
		&gWinVcpCfg, &gWinVcpCore0, &gWinMbox0, &gWinMbox1, &gWinMbox3,
	};
	for (unsigned i = 0; i < sizeof(wins) / sizeof(wins[0]); i++) {
		struct vcp_mmio_win *w = wins[i];
		uint64_t aligned = w->phys & ~(uint64_t)(PAGE_SIZE - 1u);
		if (phys >= w->phys && phys + 4ull <= w->phys + 0x1000ull &&
		    phys + 4ull <= aligned + w->size) {
			vm_offset_t kva = vcp_map_win(w);
			if (kva == 0) return NULL;
			return (volatile uint32_t *)(kva + (vm_offset_t)(phys - aligned));
		}
	}
	return NULL;
}

static uint32_t
xnu_vcp_mmio_rd(__unused void *ctx, uint64_t phys)
{
	volatile uint32_t *p = vcp_resolve_mmio(phys);
	if (p == NULL) {
		printf("vcp: BUG/refused mmio_rd %#llx\n", (unsigned long long)phys);
		return 0xffffffffu;
	}
	uint32_t v = *p;
	__asm__ volatile ("dsb sy" ::: "memory");
	return v;
}

static void
xnu_vcp_mmio_wr(__unused void *ctx, uint64_t phys, uint32_t val)
{
	/* Hard driver-level guard: NEVER touch DISP IOMMU, SPM e6c/e70/f08, LARB NON_SEC_CON! */
	if ((phys >= 0x1e802000ull && phys < 0x1e807000ull) ||
	    phys == 0x1c001e6cull || phys == 0x1c001e70ull || phys == 0x1c001f08ull ||
	    (phys >= 0x1600d380ull && phys < 0x1600e000ull) ||
	    (phys >= 0x1602e380ull && phys < 0x1602f000ull) ||
	    phys == VCP_MDP_IOMMU_BASE + MDP_MMU_WR_LEN_CTRL) {
		printf("vcp: BLOCKED forbidden mmio_wr %#llx = %#x\n",
		    (unsigned long long)phys, val);
		return;
	}
	volatile uint32_t *p = vcp_resolve_mmio(phys);
	if (p == NULL) {
		printf("vcp: BUG/refused mmio_wr %#llx\n", (unsigned long long)phys);
		return;
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	*p = val;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static int64_t
xnu_vcp_smc4(__unused void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3,
    struct vcp_smc_res *out)
{
	register uint64_t x0 __asm__("x0") = fid;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = a3;
	register uint64_t x4 __asm__("x4") = 0;
	register uint64_t x5 __asm__("x5") = 0;
	register uint64_t x6 __asm__("x6") = 0;
	register uint64_t x7 __asm__("x7") = 0;

	__asm__ volatile ("smc #0"
	    : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3),
	      "+r" (x4), "+r" (x5), "+r" (x6), "+r" (x7)
	    :
	    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	if (out != NULL) {
		out->r0 = x0;
		out->r1 = x1;
		out->r2 = x2;
		out->r3 = x3;
	}
	return (x0 == 0ull) ? 0 : (int64_t)x0;
}

static int64_t
xnu_vcp_smc(void *ctx, uint64_t fid, uint64_t a1, uint64_t a2, uint64_t a3,
    uint64_t *out_r0, uint64_t *out_r1)
{
	struct vcp_smc_res res = { 0, 0, 0, 0 };
	int64_t rc = xnu_vcp_smc4(ctx, fid, a1, a2, a3, &res);
	if (out_r0 != NULL) *out_r0 = res.r0;
	if (out_r1 != NULL) *out_r1 = res.r1;
	return rc;
}

static void
xnu_vcp_dcache_clean(__unused void *ctx, void *va, size_t len)
{
	if (va != NULL && len > 0) {
		FlushPoC_DcacheRegion((vm_offset_t)va, (unsigned)len);
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
xnu_vcp_udelay(__unused void *ctx, uint32_t us)
{
	delay((int)us);
}

static uint64_t
xnu_vcp_now_us(__unused void *ctx)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000ull;
}

static void
vcp_format_status_locked(void)
{
	snprintf(gVcpStatusBuf, sizeof(gVcpStatusBuf),
	    "state=%s err=%d cold=%u dirty=%u step=%u "
	    "e6c=%#x e70=%#x cg0=%#x cfg2=%#x pt=%#x pt_rb=%#x pt_rest=%#x "
	    "hyp_r0=%#llx smc_fid=%#llx smc=(%#llx,%#llx,%#llx,%#llx) "
	    "ffa5_ok=%#x idemp_ok=%#x pack=(%#x,%#x) "
	    "ffa7m=(%#llx,%#llx,%#llx,%#llx) ffa7u=(%#llx,%#llx,%#llx,%#llx) "
	    "binit=%u/%#llx birq0=%u/%#llx "
	    "clk_sw=%u rdy_mask=%#x rdy_pay=(%#x,%#x) rdy_us=%u "
	    "settle=%u/%uus/%u qcap=%u/%u/%d/%u halt=(%#x,%#x,%#x)\n",
	    vcp_state_name(gVcpCtx.state),
	    gVcpCtx.last_error,
	    gVcpCtx.cold_reset_only ? 1u : 0u,
	    gVcpCtx.el2_dirty ? 1u : 0u,
	    gVcpCtx.hyp_step,
	    gVcpCtx.last_spm_mminfra,
	    gVcpCtx.last_spm_mmproc,
	    gVcpCtx.last_mminfra_cg0,
	    gVcpCtx.last_topckgen_cfg2,
	    gVcpCtx.last_mdp_pt_base,
	    gVcpCtx.pt_base_readback,
	    gVcpCtx.pt_rest_readback,
	    (unsigned long long)gVcpCtx.last_hyp_r0,
	    (unsigned long long)gVcpCtx.last_smc_fid,
	    (unsigned long long)gVcpCtx.last_smc_r0,
	    (unsigned long long)gVcpCtx.last_smc_r1,
	    (unsigned long long)gVcpCtx.last_smc_r2,
	    (unsigned long long)gVcpCtx.last_smc_r3,
	    gVcpCtx.hyp_rules_ok_mask,
	    gVcpCtx.hyp_idemp_ok_mask,
	    gVcpCtx.hyp_last_start_pack,
	    gVcpCtx.hyp_last_end_pack,
	    (unsigned long long)gVcpCtx.ffa7_map_res.r0,
	    (unsigned long long)gVcpCtx.ffa7_map_res.r1,
	    (unsigned long long)gVcpCtx.ffa7_map_res.r2,
	    (unsigned long long)gVcpCtx.ffa7_map_res.r3,
	    (unsigned long long)gVcpCtx.ffa7_unmap_res.r0,
	    (unsigned long long)gVcpCtx.ffa7_unmap_res.r1,
	    (unsigned long long)gVcpCtx.ffa7_unmap_res.r2,
	    (unsigned long long)gVcpCtx.ffa7_unmap_res.r3,
	    gVcpCtx.p1a2_used_bank_init ? 1u : 0u,
	    (unsigned long long)gVcpCtx.bank_init_res.r0,
	    gVcpCtx.p1a2_used_irq_off ? 1u : 0u,
	    (unsigned long long)gVcpCtx.bank_irq_off_res.r0,
	    gVcpCtx.mmup_clk_switches,
	    gVcpCtx.ready_source_mask,
	    gVcpCtx.ready0_payload,
	    gVcpCtx.ready1_payload,
	    gVcpCtx.ready_elapsed_us,
	    gVcpCtx.settle_converged ? 1u : 0u,
	    gVcpCtx.settle_elapsed_us,
	    gVcpCtx.settle_samples,
	    gVcpCtx.qcap.attempted ? 1u : 0u,
	    gVcpCtx.qcap.ok ? 1u : 0u,
	    gVcpCtx.qcap.rc,
	    gVcpCtx.qcap.nonzero_entries,
	    gVcpCtx.halt_gpr_final,
	    gVcpCtx.halt_gpr1_final,
	    gVcpCtx.halt_status_final);
}

static void
vcp_log_p1a2_traces(void)
{
	if (gVcpCtx.settle_samples > 0u) {
		const struct vcp_hart_snap *f = &gVcpCtx.settle_first;
		const struct vcp_hart_snap *l = &gVcpCtx.settle_last;
		printf("vcp: settle conv=%u us=%u n=%u "
		    "first=(t=%u gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x)\n",
		    gVcpCtx.settle_converged ? 1u : 0u,
		    gVcpCtx.settle_elapsed_us, gVcpCtx.settle_samples,
		    f->t_us, f->gipc_pend, f->gpr0, f->gpr1, f->sync, f->status,
		    f->pc0, f->h1pc, f->mbox1_st, f->mbox3_st);
		printf("vcp: settle last=(t=%u gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x)\n",
		    l->t_us, l->gipc_pend, l->gpr0, l->gpr1, l->sync, l->status,
		    l->pc0, l->h1pc, l->mbox1_st, l->mbox3_st);
	}
	if (gVcpCtx.settle_logger_valid) {
		const uint32_t *w = gVcpCtx.settle_logger_words;
		printf("vcp: logger-ro settle=(%#x,%#x,%#x,%#x,%#x,%#x)\n",
		    w[0], w[1], w[2], w[3], w[4], w[5]);
	}
	for (uint32_t i = 0u; i < VCP_HALT_TRACE_SLOTS; i++) {
		const struct vcp_hart_snap *h = &gVcpCtx.halt_trace[i];
		if (!h->valid) {
			continue;
		}
		printf("vcp: halt-tr[%u] t=%uus gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x\n",
		    i, h->t_us, h->gipc_pend, h->gpr0, h->gpr1, h->sync, h->status,
		    h->pc0, h->h1pc, h->mbox1_st, h->mbox3_st);
	}
}

static void
vcp_log_ro_diag(void)
{
	const struct vcp_ro_diag *d = &gVcpCtx.ro_diag;
	if (!d->valid) {
		return;
	}
	printf("vcp: ro-diag spm=(%#x,%#x,f34=%#x,f38=%#x) cg0=%#x cfg2=%#x gipc=%#x\n",
	    d->spm_e6c, d->spm_e70, d->spm_f34, d->spm_f38, d->mminfra_cg0, d->topckgen_cfg2,
	    d->cfg_gipc_pend);
	printf("vcp: ro-diag core r00=%#x r04=%#x r44=%#x r48=%#x gpr=(%#x,%#x) sync=%#x st=%#x\n",
	    d->core_r00, d->core_r04, d->core_r44, d->core_r48,
	    d->core_r54, d->core_r58, d->core_r5c, d->core_r70);
	printf("vcp: ro-diag pc0=(%#x,%#x,%#x,h1=%#x) pc1=(%#x,%#x,%#x,h1=%#x)\n",
	    d->pc0, d->lr0, d->sp0, d->h1pc0, d->pc1, d->lr1, d->sp1, d->h1pc1);
	printf("vcp: ro-diag mbox1=(%#x,%#x) mbox3=(%#x,%#x)\n",
	    d->mbox1_st, d->mbox1_data, d->mbox3_st, d->mbox3_data);
	if (d->logger_valid) {
		const uint32_t *w = d->logger_words;
		printf("vcp: ro-diag logger=(%#x,%#x,%#x,%#x,%#x,%#x)\n",
		    w[0], w[1], w[2], w[3], w[4], w[5]);
	}
	printf("vcp: ro-diag mmu0 pt=%#x ctrl=%#x int=(%#x,%#x) fst=(%#x,%#x) fva=(%#x,%#x) ipa=(%#x,%#x) fid=(%#x,%#x)\n",
	    d->mmu_pt, d->mmu_ctrl, d->mmu_int0, d->mmu_intm,
	    d->mmu_fst0, d->mmu_fst1, d->mmu_fva0, d->mmu_fva1,
	    d->mmu_ipa0, d->mmu_ipa1, d->mmu_fid0, d->mmu_fid1);
}

static void
vcp_log_gicd_ro_snapshot(void)
{
	/* Sol R17-9 §2.1: strictly RO single reads of GICD @ 0x0c000000 INTID 426..429 (mask 0x3c00) */
	vm_offset_t gicd = ml_io_map_unmappable((vm_offset_t)0x0c000000ull, 0x4000u, VCP_WIMG_IO);
	if (gicd == 0) {
		printf("vcp: gicd-ro map failed\n");
		return;
	}
	uint32_t igrp13 = *(volatile uint32_t *)(gicd + 0x0b4u);
	uint32_t isen13 = *(volatile uint32_t *)(gicd + 0x134u);
	uint32_t igrpmod13 = *(volatile uint32_t *)(gicd + 0xd34u);
	__asm__ volatile ("dsb sy" ::: "memory");
	ml_io_unmap(gicd, 0x4000u);
	gVcpGicdIsen13 = isen13;
	gVcpGicdIgrp13 = igrp13;
	gVcpGicdIgrpmod13 = igrpmod13;
	gVcpGicdValid = true;
	printf("vcp: gicd-ro isen13=%#x igrp13=%#x igrpmod13=%#x (bank1..4 mask=0x3c00)\n",
	    isen13, igrp13, igrpmod13);
}

static void
vcp_format_diag_settle_locked(void)
{
	const struct vcp_hart_snap *f = &gVcpCtx.settle_first;
	const struct vcp_hart_snap *l = &gVcpCtx.settle_last;
	const uint32_t *w = gVcpCtx.settle_logger_words;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "gicd=(%u,%#x,%#x,%#x) "
	    "smcs=(binit=%#llx,birq0=%#llx,dapc_on=%#llx,rel=%#llx,rst_set=%#llx,dapc_off=%#llx,f34=%#x,f38=%#x)\n"
	    "settle conv=%u us=%u n=%u\n"
	    "first=(t=%u gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x)\n"
	    "last=(t=%u gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x)\n"
	    "logger_valid=%u raw=(%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    gVcpGicdValid ? 1u : 0u, gVcpGicdIsen13, gVcpGicdIgrp13, gVcpGicdIgrpmod13,
	    (unsigned long long)gVcpCtx.bank_init_res.r0,
	    (unsigned long long)gVcpCtx.bank_irq_off_res.r0,
	    (unsigned long long)gVcpCtx.dapc_on_res.r0,
	    (unsigned long long)gVcpCtx.release_res.r0,
	    (unsigned long long)gVcpCtx.reset_set_res.r0,
	    (unsigned long long)gVcpCtx.dapc_off_res.r0,
	    gVcpCtx.last_spm_f34, gVcpCtx.last_spm_f38,
	    gVcpCtx.settle_converged ? 1u : 0u, gVcpCtx.settle_elapsed_us, gVcpCtx.settle_samples,
	    f->t_us, f->gipc_pend, f->gpr0, f->gpr1, f->sync, f->status, f->pc0, f->h1pc, f->mbox1_st, f->mbox3_st,
	    l->t_us, l->gipc_pend, l->gpr0, l->gpr1, l->sync, l->status, l->pc0, l->h1pc, l->mbox1_st, l->mbox3_st,
	    gVcpCtx.settle_logger_valid ? 1u : 0u, w[0], w[1], w[2], w[3], w[4], w[5]);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_halt_locked(void)
{
	size_t off = 0;
	gVcpReplyBuf[0] = '\0';
	for (uint32_t i = 0u; i < VCP_HALT_TRACE_SLOTS; i++) {
		const struct vcp_hart_snap *h = &gVcpCtx.halt_trace[i];
		int n = snprintf(gVcpReplyBuf + off, sizeof(gVcpReplyBuf) - off,
		    "tr[%u] v=%u t=%u gipc=%#x gpr=(%#x,%#x) sync=%#x st=%#x pc=%#x h1=%#x m1=%#x m3=%#x\n",
		    i, h->valid ? 1u : 0u, h->t_us, h->gipc_pend, h->gpr0, h->gpr1,
		    h->sync, h->status, h->pc0, h->h1pc, h->mbox1_st, h->mbox3_st);
		if (n <= 0 || (size_t)n >= sizeof(gVcpReplyBuf) - off) {
			break;
		}
		off += (size_t)n;
	}
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_ro_locked(void)
{
	const struct vcp_ro_diag *d = &gVcpCtx.ro_diag;
	const uint32_t *w = d->logger_words;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "ro_valid=%u spm=(%#x,%#x,f34=%#x,f38=%#x) cg0=%#x cfg2=%#x gipc=%#x\n"
	    "core r00=%#x r04=%#x r44=%#x r48=%#x gpr=(%#x,%#x) sync=%#x st=%#x\n"
	    "pc0=(%#x,%#x,%#x,h1=%#x) pc1=(%#x,%#x,%#x,h1=%#x)\n"
	    "mbox1=(%#x,%#x) mbox3=(%#x,%#x) logv=%u log=(%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "mmu0 pt=%#x ctrl=%#x int=(%#x,%#x) fst=(%#x,%#x) fva=(%#x,%#x) ipa=(%#x,%#x) fid=(%#x,%#x)\n",
	    d->valid ? 1u : 0u, d->spm_e6c, d->spm_e70, d->spm_f34, d->spm_f38,
	    d->mminfra_cg0, d->topckgen_cfg2, d->cfg_gipc_pend,
	    d->core_r00, d->core_r04, d->core_r44, d->core_r48,
	    d->core_r54, d->core_r58, d->core_r5c, d->core_r70,
	    d->pc0, d->lr0, d->sp0, d->h1pc0, d->pc1, d->lr1, d->sp1, d->h1pc1,
	    d->mbox1_st, d->mbox1_data, d->mbox3_st, d->mbox3_data,
	    d->logger_valid ? 1u : 0u, w[0], w[1], w[2], w[3], w[4], w[5],
	    d->mmu_pt, d->mmu_ctrl, d->mmu_int0, d->mmu_intm,
	    d->mmu_fst0, d->mmu_fst1, d->mmu_fva0, d->mmu_fva1,
	    d->mmu_ipa0, d->mmu_ipa1, d->mmu_fid0, d->mmu_fid1);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_ext_locked(void)
{
	const struct vcp_p1a2c_ro_ext *e = &gVcpCtx.ro_ext;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "pre v=%u sync=%#x gpr=(%#x,%#x) st=%#x pc0=%#x latch=%#x tbuf=%#x\n"
	    "settle pc=[%#x..%#x] chg=%u uniq=%u:(%#x,%#x,%#x,%#x) tbuf=(%#x->%#x,chg=%u)\n"
	    "b2b uniq=%u tbuf=(%#x->%#x) pc=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "post v=%u r1c=%#x res=(%#x,%#x,%#x,%#x) wdt=(%#x,%#x,%#x) tbuf=%#x\n"
	    "latch c0=(%#x,%#x,%#x) h1=(lr=%#x,sp=%#x,pcl=%#x)\n",
	    e->pre_valid ? 1u : 0u, e->pre_sync, e->pre_gpr0, e->pre_gpr1, e->pre_st,
	    e->pre_pc0, e->pre_pc0_latch, e->pre_tbuf,
	    e->pc0_min, e->pc0_max, e->pc0_changes, e->pc0_uniq_cnt,
	    e->pc0_uniq[0], e->pc0_uniq[1], e->pc0_uniq[2], e->pc0_uniq[3],
	    e->tbuf_first, e->tbuf_last, e->tbuf_changes,
	    e->b2b_pc0_uniq_cnt, e->b2b_tbuf_first, e->b2b_tbuf_last,
	    e->b2b_pc0[0], e->b2b_pc0[1], e->b2b_pc0[2], e->b2b_pc0[3],
	    e->b2b_pc0[4], e->b2b_pc0[5], e->b2b_pc0[6], e->b2b_pc0[7],
	    e->post_valid ? 1u : 0u, e->r1c, e->r20, e->r24, e->r28, e->r2c,
	    e->r30, e->r34, e->r38, e->tbuf_post,
	    e->pc0_latch, e->lr0_latch, e->sp0_latch,
	    e->h1_lr, e->h1_sp, e->h1_pc_latch);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_sram_locked(void)
{
	/*
	 * Strictly RO 32-bit device reads of VCP SRAM 0x1ea1c000..0x1ea23fff (32 KiB)
	 * ONLY while DAPC, MM_INFRA, MM_PROC, and mminfra_smi bclk are verified ON.
	 */
	uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	uint32_t e70 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF);
	uint32_t cg0 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
	if (!gVcpCtx.dapc_enabled || !vcp_spm_mminfra_is_on(e6c) ||
	    !vcp_spm_mmproc_is_awake_sram_on(e70) || !vcp_bclk_is_on(cg0)) {
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "sram refused dapc=%u e6c=%#x e70=%#x cg0=%#x\n",
		    gVcpCtx.dapc_enabled ? 1u : 0u, e6c, e70, cg0);
		gVcpReplyCustom = true;
		return;
	}
	vm_offset_t kva = ml_io_map_unmappable((vm_offset_t)0x1ea1c000ull, 0x8000u, VCP_WIMG_IO);
	if (kva == 0) {
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "sram map failed\n");
		gVcpReplyCustom = true;
		return;
	}
	const volatile uint32_t *base = (const volatile uint32_t *)kva;
	uint32_t cs_lim[4], stk[8], logctl[8];
	for (uint32_t i = 0u; i < 4u; i++) cs_lim[i] = base[(0x2870u >> 2) + i];
	uint32_t plock = base[0x3e50u >> 2];
	char pmsg[97];
	for (uint32_t i = 0u; i < 24u; i++) {
		uint32_t w = base[(0x3e54u >> 2) + i];
		for (uint32_t b = 0u; b < 4u; b++) {
			unsigned char ch = (unsigned char)((w >> (b * 8u)) & 0xffu);
			if (ch == 0u) {
				pmsg[i * 4u + b] = '\0';
				goto done_str;
			}
			pmsg[i * 4u + b] = (ch >= 0x20u && ch < 0x7fu) ? (char)ch : '.';
		}
	}
	pmsg[96] = '\0';
done_str:
	for (uint32_t i = 0u; i < 8u; i++) stk[i] = base[(0x64f0u >> 2) + i];
	for (uint32_t i = 0u; i < 8u; i++) logctl[i] = base[(0x7000u >> 2) + i];
	uint32_t cd0 = base[0x7020u >> 2];
	uint32_t cd1 = base[0x7204u >> 2];
	__asm__ volatile ("dsb sy" ::: "memory");
	ml_io_unmap(kva, 0x8000u);

	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "cs=(%#x,%#x,%#x,%#x) cd=(%#x,%#x) plock=%#x\n"
	    "pmsg=\"%s\"\n"
	    "stk=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "log=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    cs_lim[0], cs_lim[1], cs_lim[2], cs_lim[3], cd0, cd1, plock,
	    pmsg,
	    stk[0], stk[1], stk[2], stk[3], stk[4], stk[5], stk[6], stk[7],
	    logctl[0], logctl[1], logctl[2], logctl[3],
	    logctl[4], logctl[5], logctl[6], logctl[7]);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_qcap_locked(void)
{
	const struct vcp_p1b_qcap_res *q = &gVcpCtx.qcap;
	const uint32_t *rx = q->last_rx_words;
	const uint32_t *pv = q->preview;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "qcap att=%u ok=%u rc=%d qid=%u ctx=%#x c005en=%u us=%u rxn=%u c005=%u unexp=%#x\n"
	    "ack lid=%u plen=%u st=%d qid=%u saddr=%#x off=%#x bytes=%u nz=%u\n"
	    "rx0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "rx9=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "pv0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "pv8=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    q->attempted ? 1u : 0u, q->ok ? 1u : 0u, q->rc, q->query_id, q->ctx_id,
	    q->allow_c005_type6 ? 1u : 0u, q->elapsed_us, q->rx_count, q->c005_count,
	    q->unexpected_msg_id,
	    q->last_logical_id, q->last_payload_len, q->ack_status, q->ack_query_id,
	    q->shared_addr, q->shm_offset, q->copied_bytes, q->nonzero_entries,
	    rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], rx[8],
	    rx[9], rx[10], rx[11], rx[12], rx[13], rx[14], rx[15], rx[16], rx[17],
	    pv[0], pv[1], pv[2], pv[3], pv[4], pv[5], pv[6], pv[7],
	    pv[8], pv[9], pv[10], pv[11], pv[12], pv[13], pv[14], pv[15]);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_qcap_hex_locked(uint32_t page)
{
	const struct vcp_p1b_qcap_res *q = &gVcpCtx.qcap;
	uint32_t total = q->copied_bytes;
	if (total > sizeof(gVcpQcapBuf)) {
		total = sizeof(gVcpQcapBuf);
	}
	uint32_t start = page * 256u;
	if (!q->ok || start >= total) {
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "qhex ok=%u qid=%u total=%u page=%u len=0\n",
		    q->ok ? 1u : 0u, q->query_id, total, page);
		gVcpReplyCustom = true;
		return;
	}
	uint32_t len = total - start;
	if (len > 256u) {
		len = 256u;
	}
	size_t pos = 0;
	int n = snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "qhex qid=%u total=%u off=%u len=%u\n",
	    q->query_id, total, start, len);
	if (n > 0 && (size_t)n < sizeof(gVcpReplyBuf)) {
		pos = (size_t)n;
	}
	for (uint32_t i = 0; i < len && pos + 3 < sizeof(gVcpReplyBuf); i++) {
		static const char kHex[] = "0123456789abcdef";
		uint8_t b = gVcpQcapBuf[start + i];
		gVcpReplyBuf[pos++] = kHex[b >> 4];
		gVcpReplyBuf[pos++] = kHex[b & 0xfu];
		if (((i + 1u) & 31u) == 0u || i + 1u == len) {
			gVcpReplyBuf[pos++] = '\n';
		}
	}
	gVcpReplyBuf[pos] = '\0';
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_ext2_locked(void)
{
	const struct vcp_p1a2c_ro_ext *e = &gVcpCtx.ro_ext;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "ext2 wsff=%u post=%u dbg_ctrl=%#x h1_latch=(pc=%#x,lr=%#x,sp=%#x)\n"
	    "tbuf_win=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    gVcpCtx.p1a2_used_wsff ? 1u : 0u, e->post_valid ? 1u : 0u,
	    e->dbg_ctrl, e->h1_pc_latch, e->h1_lr_latch, e->h1_sp_latch,
	    e->tbuf_win[0], e->tbuf_win[1], e->tbuf_win[2], e->tbuf_win[3],
	    e->tbuf_win[4], e->tbuf_win[5], e->tbuf_win[6], e->tbuf_win[7]);
	gVcpReplyCustom = true;
}

static void
vcp_format_diag_p2a_locked(void)
{
	const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
	const uint32_t *irx = p->init_rx_words;
	const uint32_t *rx = p->last_rx_words;
	snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
	    "p2a att=%u stg=%u iok=%u dsent=%u dok=%u rc=%d us=%u rxn=%u c5t6=%u c5t0=%u/%up c6=%u c9=%u(m=%#x,l=%u) un=%#x\n"
	    "ist=%d dst=%d vsi=%#x off=%#x dpb=%u err=%#x fcc=%#x indrv=%u\n"
	    "irx0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "lrx0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "lrx9=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    p->attempted ? 1u : 0u, p->stage, p->init_ok ? 1u : 0u,
	    p->deinit_sent ? 1u : 0u, p->deinit_ok ? 1u : 0u,
	    p->rc, p->elapsed_us, p->rx_count, p->c005_count,
	    p->c005_t0_count, p->d8_pages_used, p->c006_count,
	    p->c009_count, p->c009_seen_mask, p->c009_last_id, p->unexpected_msg_id,
	    p->init_status, p->deinit_status, p->vsi_addr, p->vsi_offset,
	    p->vsi_dpb, p->vsi_err_map, p->vsi_fourcc, p->vsi_input_driven,
	    irx[0], irx[1], irx[2], irx[3], irx[4], irx[5], irx[6], irx[7], irx[8],
	    rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], rx[8],
	    rx[9], rx[10], rx[11], rx[12], rx[13], rx[14], rx[15], rx[16], rx[17]);
	gVcpReplyCustom = true;
}

static void
vcp_log_ffa5_table(const char *tag, const struct vcp_smc_res res[VCP_HYP_RULE_COUNT], uint32_t ok_mask)
{
	uint32_t cnt = 0u;
	const struct vcp_hyp_rule_desc *tbl = vcp_hyp_rules_table(&cnt);
	for (uint32_t i = 0u; i < cnt; i++) {
		printf("vcp: %s[%u] d%u base=%#llx size=%#llx ok=%u r=(%#llx,%#llx,%#llx,%#llx)\n",
		    tag, i, tbl[i].domain_id,
		    (unsigned long long)tbl[i].base,
		    (unsigned long long)tbl[i].size,
		    (ok_mask >> i) & 1u,
		    (unsigned long long)res[i].r0,
		    (unsigned long long)res[i].r1,
		    (unsigned long long)res[i].r2,
		    (unsigned long long)res[i].r3);
	}
}

static void
vcp_release_buffers_locked(void)
{
	/* Hard rule (Sol R17-7 §7 #2): NEVER release or overwrite pool while QUARANTINED or EL2 dirty! */
	if (gVcpCtx.state == VCP_ST_QUARANTINED || gVcpCtx.cold_reset_only ||
	    gVcpCtx.el2_dirty || gVcpCtx.el2_pending || gVcpCtx.release_pending) {
		printf("vcp: retaining low pool & 8 data regions (state=%s cold=%u dirty=%u)\n",
		    vcp_state_name(gVcpCtx.state),
		    gVcpCtx.cold_reset_only ? 1u : 0u,
		    gVcpCtx.el2_dirty ? 1u : 0u);
		return;
	}
	if (gPoolKva != 0) {
		if (gPoolBackupValid && gPoolBackupKva != 0) {
			/* Sol R17-5 #1: restore exact original low-4GiB bytes + clean to PoC */
			memcpy((void *)gPoolKva, (const void *)gPoolBackupKva, VCP_LOW_POOL_BYTES);
			FlushPoC_DcacheRegion(gPoolKva, VCP_LOW_POOL_BYTES);
			__asm__ volatile ("dsb sy" ::: "memory");
			gPoolBackupValid = false;
		}
		ml_io_unmap(gPoolKva, VCP_LOW_POOL_BYTES);
		gPoolKva = 0;
	}
	if (gPoolBackupKva != 0) {
		kmem_free(kernel_map, gPoolBackupKva, VCP_LOW_POOL_BYTES);
		gPoolBackupKva = 0;
	}
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		if (gDataKva[i] != 0) {
			kmem_free(kernel_map, gDataKva[i], gDataAllocBytes[i]);
			gDataKva[i] = 0;
			gDataAllocBytes[i] = 0;
		}
		gVcpCtx.regions[i].page_pas = NULL;
	}
	memset(&gVcpCtx.pool, 0, sizeof(gVcpCtx.pool));
}

static int
vcp_acquire_buffers_locked(void)
{
	if (gPoolKva != 0) {
		return VCP_OK;
	}
	int rc = vcp_layout_dom7_regions(gVcpCtx.regions, &gVcpCtx.min_iova,
	    &gVcpCtx.mapped_span, &gVcpCtx.packed_iova);
	if (rc != VCP_OK) {
		return rc;
	}

	/* 1. Allocate kernel backup buffer for borrowed low-4GiB 144 KiB window */
	if (kmem_alloc(kernel_map, &gPoolBackupKva, VCP_LOW_POOL_BYTES,
	    KMA_KOBJECT | KMA_DATA | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		gPoolBackupKva = 0;
		return VCP_ERR_NOMEM;
	}

	/* 2. Map 0x90200000 cacheable via ml_io_map_unmappable(VM_WIMG_DEFAULT) (Sol R17-5 #6) */
	gPoolKva = ml_io_map_unmappable((vm_offset_t)VCP_LOW_POOL_PA,
	    VCP_LOW_POOL_BYTES, VCP_WIMG_DEFAULT);
	if (gPoolKva == 0) {
		vcp_release_buffers_locked();
		return VCP_ERR_NOMEM;
	}
	/* Invalidate before reading original DRAM contents, then save exact byte copy */
	FlushPoC_DcacheRegion(gPoolKva, VCP_LOW_POOL_BYTES);
	__asm__ volatile ("dsb sy" ::: "memory");
	memcpy((void *)gPoolBackupKva, (const void *)gPoolKva, VCP_LOW_POOL_BYTES);
	gPoolBackupValid = true;

	rc = vcp_pt_init(&gVcpCtx.pool,
	    VCP_LOW_POOL_PA + VCP_LOW_POOL_PGD_OFF,
	    (uint32_t *)(gPoolKva + VCP_LOW_POOL_PGD_OFF),
	    VCP_LOW_POOL_PA + VCP_LOW_POOL_L2_OFF,
	    (uint8_t *)(gPoolKva + VCP_LOW_POOL_L2_OFF),
	    VCP_MAX_L2_TABLES,
	    VCP_LOW_POOL_PA + VCP_LOW_POOL_SCR_OFF,
	    (void *)(gPoolKva + VCP_LOW_POOL_SCR_OFF),
	    VCP_PAGE_4K);
	if (rc != VCP_OK) {
		vcp_release_buffers_locked();
		return rc;
	}

	/* 3. Allocate pinned zeroed data pages for all 8 vcp_mem_tbl regions (verify 35-bit PA) */
	uint32_t pa_cursor = 0u;
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		struct vcp_share_region *r = &gVcpCtx.regions[i];
		vm_size_t alloc_sz = (r->mapped_bytes + PAGE_MASK) & ~(vm_size_t)PAGE_MASK;
		vm_offset_t kva = 0;
		if (kmem_alloc(kernel_map, &kva, alloc_sz,
		    KMA_KOBJECT | KMA_DATA | KMA_ZERO, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			vcp_release_buffers_locked();
			return VCP_ERR_NOMEM;
		}
		gDataKva[i] = kva;
		gDataAllocBytes[i] = alloc_sz;
		uint32_t pages_4k = r->mapped_bytes / VCP_PAGE_4K;
		if (pa_cursor + pages_4k > VCP_TOTAL_4K_PAGES) {
			vcp_release_buffers_locked();
			return VCP_ERR_RANGE;
		}
		r->page_pas = &gDataPagePas[pa_cursor];
		for (uint32_t p = 0; p < pages_4k; p++) {
			uint64_t pa = kvtophys(kva + (vm_offset_t)(p * VCP_PAGE_4K));
			if (pa == 0ull || pa >= VCP_DATA_PA_MAX_35BIT || (pa & 0xfffull) != 0ull) {
				printf("vcp: region %u page %u invalid PA %#llx\n",
				    i, p, (unsigned long long)pa);
				vcp_release_buffers_locked();
				return VCP_ERR_RANGE;
			}
			gDataPagePas[pa_cursor + p] = pa;
		}
		FlushPoC_DcacheRegion(kva, (unsigned)r->mapped_bytes);
		pa_cursor += pages_4k;
	}
	__asm__ volatile ("dsb sy" ::: "memory");
	return VCP_OK;
}

static void
vcp_init_ops_locked(void)
{
	if (!gVcpInited) {
		memset(&gVcpCtx, 0, sizeof(gVcpCtx));
		gVcpCtx.ops.ctx = &gVcpCtx;
		gVcpCtx.ops.mmio_rd = xnu_vcp_mmio_rd;
		gVcpCtx.ops.mmio_wr = xnu_vcp_mmio_wr;
		gVcpCtx.ops.smc = xnu_vcp_smc;
		gVcpCtx.ops.smc4 = xnu_vcp_smc4;
		gVcpCtx.ops.dcache_clean = xnu_vcp_dcache_clean;
		gVcpCtx.ops.dcache_inval = xnu_vcp_dcache_clean; /* FlushPoC = dc civac */
		gVcpCtx.ops.udelay = xnu_vcp_udelay;
		gVcpCtx.ops.now_us = xnu_vcp_now_us;
		gVcpCtx.state = VCP_ST_OFF;
		gVcpInited = true;
	}
}

static int
vcp_cdev_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static int
vcp_cdev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused proc_t p)
{
	return 0;
}

static int
vcp_cdev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char snap[1024];
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	const char *src;
	if (gVcpReplyCustom) {
		src = gVcpReplyBuf;
	} else {
		vcp_format_status_locked();
		src = gVcpStatusBuf;
	}
	size_t len = strlen(src);
	memcpy(snap, src, len + 1);
	lck_mtx_unlock(&gVcpLock);

	user_ssize_t off = uio_offset(uio);
	if (off < 0 || (size_t)off >= len) {
		return 0;
	}
	size_t avail = len - (size_t)off;
	user_ssize_t resid = uio_resid(uio);
	size_t n = (resid > 0 && (size_t)resid < avail) ? (size_t)resid : avail;
	return uiomove(snap + off, (int)n, uio);
}

static int
vcp_cdev_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char cmd[64];
	user_ssize_t resid = uio_resid(uio);
	if (resid <= 0 || resid >= (user_ssize_t)sizeof(cmd)) {
		return EINVAL;
	}
	size_t want = (size_t)resid;
	int err = uiomove(cmd, (int)want, uio);
	if (err != 0) return err;
	cmd[want] = '\0';
	while (want > 0 && (cmd[want - 1] == '\n' || cmd[want - 1] == '\r' || cmd[want - 1] == ' ')) {
		cmd[--want] = '\0';
	}

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	gVcpReplyCustom = false;

	if (strcmp(cmd, "diag-settle") == 0) {
		vcp_format_diag_settle_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-halt") == 0) {
		vcp_format_diag_halt_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-ro") == 0) {
		vcp_format_diag_ro_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-ext") == 0) {
		vcp_format_diag_ext_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-ext2") == 0) {
		vcp_format_diag_ext2_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-p2a") == 0) {
		vcp_format_diag_p2a_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-sps") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		const uint32_t *lr = p->last_rx_words;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "sps on=%u stg=%u rc=%d us=%u a5=%u/%d d0=%u ffa7=(%#llx,%#llx,%#llx,%#llx) a1=%u/%d dok=%u un=%#x\n"
		    "pic=(%ux%u) buf=(%ux%u) y/c=(%u,%u) bd=%u dpb=%u res=%#x err=%#x fcc=%#x indrv=%u\n"
		    "lrx0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
		    "lrx9=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
		    p->do_sps_parse ? 1u : 0u, p->stage, p->rc, p->elapsed_us,
		    p->a005_ok ? 1u : 0u, p->a005_status, p->d0_mapped ? 1u : 0u,
		    (unsigned long long)p->d0_ffa7_res.r0, (unsigned long long)p->d0_ffa7_res.r1,
		    (unsigned long long)p->d0_ffa7_res.r2, (unsigned long long)p->d0_ffa7_res.r3,
		    p->a001_ok ? 1u : 0u, p->a001_status, p->deinit_ok ? 1u : 0u, p->unexpected_msg_id,
		    p->vsi_pic_w, p->vsi_pic_h, p->vsi_buf_w, p->vsi_buf_h,
		    p->vsi_y_sz, p->vsi_c_sz, p->vsi_bitdepth, p->vsi_dpb,
		    p->vsi_result, p->vsi_err_map, p->vsi_fourcc, p->vsi_input_driven,
		    lr[0], lr[1], lr[2], lr[3], lr[4], lr[5], lr[6], lr[7], lr[8],
		    lr[9], lr[10], lr[11], lr[12], lr[13], lr[14], lr[15], lr[16], lr[17]);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-vde-ro") == 0) {
		uint32_t cfg0 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_PWR_CFG_EN_OFF);
		uint32_t e34 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
		uint32_t e38 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
		uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		uint32_t f34 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_F34_OFF);
		uint32_t f38 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_F38_OFF);
		uint32_t cfg16 = xnu_vcp_mmio_rd(NULL, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG16_OFF);
		uint32_t ifr0 = xnu_vcp_mmio_rd(NULL, VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF);
		uint32_t ifr1 = xnu_vcp_mmio_rd(NULL, VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF);
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "vde-ro spm=(cfg0=%#x,e34=%#x,e38=%#x,e6c=%#x,f34=%#x,f38=%#x) cfg16=%#x ifr=(%#x,%#x)\n",
		    cfg0, e34, e38, e6c, f34, f38, cfg16, ifr0, ifr1);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-vde-pwr") == 0) {
		const struct vcp_vde_pwr_res *vr = &gVcpCtx.vde_pwr;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "vde-pwr att=%u ok=%u rc=%d stp=%u us=%u unlk=%u on=(%u,%u)\n"
		    "pre=(cfg0=%#x,cfg16=%#x,e6c=%#x,cg0=%#x,e34=%#x,e38=%#x,ifr=%#x/%#x)\n"
		    "on=(e34=%#x,e38=%#x,ifr=%#x/%#x) cg0=(%#x,%#x,%#x) cg1=(%#x,%#x,%#x)\n"
		    "post=(e34=%#x,e38=%#x,ifr=%#x/%#x,e6c=%#x,f34=%#x,f38=%#x)\n",
		    vr->attempted ? 1u : 0u, vr->ok ? 1u : 0u, vr->rc, vr->step,
		    vr->elapsed_us, vr->unlocked_spm ? 1u : 0u,
		    vr->vde0_on ? 1u : 0u, vr->vde1_on ? 1u : 0u,
		    vr->spm_cfg_pre, vr->cfg16_pre, vr->e6c_pre, vr->cg0_pre,
		    vr->pre_e34, vr->pre_e38, vr->pre_ifr0, vr->pre_ifr1,
		    vr->on_e34, vr->on_e38, vr->on_ifr0, vr->on_ifr1,
		    vr->on_vde0_cg_core, vr->on_vde0_cg_larb, vr->on_vde0_cg_lat,
		    vr->on_vde1_cg_core, vr->on_vde1_cg_larb, vr->on_vde1_cg_lat,
		    vr->post_e34, vr->post_e38, vr->post_ifr0, vr->post_ifr1,
		    vr->post_e6c, vr->post_f34, vr->post_f38);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-btrk-ro") == 0) {
		uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		uint32_t e70 = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF);
		uint32_t cg0 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
		if (!gVcpCtx.dapc_enabled || !vcp_spm_mminfra_is_on(e6c) ||
		    !vcp_spm_mmproc_is_awake_sram_on(e70) || !vcp_bclk_is_on(cg0)) {
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
			    "btrk refused dapc=%u e6c=%#x e70=%#x cg0=%#x\n",
			    gVcpCtx.dapc_enabled ? 1u : 0u, e6c, e70, cg0);
		} else {
			vm_offset_t kva = ml_io_map_unmappable((vm_offset_t)0x1ec50000ull,
			    0x4000u, VCP_WIMG_IO);
			if (kva == 0) {
				snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "btrk map failed\n");
			} else {
				const volatile uint32_t *bt =
				    (const volatile uint32_t *)(kva + 0x2000u);
				uint32_t con = bt[0];
				uint32_t ar[8], aw[8];
				for (uint32_t i = 0u; i < 8u; i++) {
					ar[i] = bt[(0x100u + i * 8u) >> 2];
					aw[i] = bt[(0x300u + i * 8u) >> 2];
				}
				__asm__ volatile ("dsb sy" ::: "memory");
				ml_io_unmap(kva, 0x4000u);
				snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
				    "btrk con=%#x\n"
				    "ar=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
				    "aw=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
				    con, ar[0], ar[1], ar[2], ar[3], ar[4], ar[5], ar[6], ar[7],
				    aw[0], aw[1], aw[2], aw[3], aw[4], aw[5], aw[6], aw[7]);
			}
		}
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p2a-vde-pwr-cold") == 0) {
		int rc = vcp_p2a_vde_power_cycle_cold(&gVcpCtx, 50000u);
		const struct vcp_vde_pwr_res *vr = &gVcpCtx.vde_pwr;
		vcp_format_status_locked();
		printf("vcp: p2a-vde-pwr-cold rc=%d ok=%u stp=%u us=%u pre=(%#x,%#x) on=(%#x,%#x) post=(%#x,%#x) %s",
		    rc, vr->ok ? 1u : 0u, vr->step, vr->elapsed_us,
		    vr->pre_e34, vr->pre_e38, vr->on_e34, vr->on_e38,
		    vr->post_e34, vr->post_e38, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-sram") == 0) {
		vcp_format_diag_sram_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-qcap") == 0) {
		vcp_format_diag_qcap_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strncmp(cmd, "diag-qcap-h", 11) == 0 && cmd[11] >= '0' && cmd[11] <= '9') {
		uint32_t page = (uint32_t)(cmd[11] - '0');
		if (cmd[12] >= '0' && cmd[12] <= '9' && cmd[13] == '\0') {
			page = page * 10u + (uint32_t)(cmd[12] - '0');
		} else if (cmd[12] != '\0') {
			page = 99u;
		}
		vcp_format_diag_qcap_hex_locked(page);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "status") == 0) {
		vcp_format_status_locked();
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "ro") == 0) {
		int rc = vcp_p1a_snapshot_ro(&gVcpCtx);
		vcp_format_status_locked();
		printf("vcp: ro rc=%d %s", rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "hyp") == 0) {
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		vcp_format_status_locked();
		printf("vcp: hyp rc=%d %s", rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1a1") == 0) {
		/* Sol R17-5 #2: query 0xbb00ffa4 BEFORE borrowing or touching 0x90200000! */
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_OK) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK) {
				rc = vcp_p1a_run_iommu_selftest(&gVcpCtx);
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		}
		vcp_format_status_locked();
		printf("vcp: p1a1 rc=%d %s", rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1a1-hyp-1p-cold") == 0 || strcmp(cmd, "p1a1-hyp-8r-cold") == 0) {
		bool single_page = (strcmp(cmd, "p1a1-hyp-1p-cold") == 0);
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		/* Require exact hyp_r0 == 1 BEFORE borrowing or touching 0x90200000 (Sol R17-5/6) */
		if (rc == VCP_ERR_HYP_UNSUPPORTED && gVcpCtx.last_hyp_r0 == 1ull) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK) {
				bool had_rules = gVcpCtx.hyp_rules_registered;
				rc = vcp_p1a_run_hyp_iommu_cold(&gVcpCtx, single_page);
				if (!had_rules && gVcpCtx.el2_dirty) {
					vcp_log_ffa5_table("ffa5", gVcpCtx.ffa5_res, gVcpCtx.hyp_rules_ok_mask);
				}
				/* Release ONLY if we aborted before latching cold_reset_only/el2_dirty */
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		} else if (rc == VCP_OK) {
			rc = VCP_ERR_HYP_UNSUPPORTED;
			gVcpCtx.last_error = rc;
		}
		vcp_format_status_locked();
		printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1a1-hyp-idemp-cold") == 0) {
		int rc = vcp_p1a_probe_hyp_ffa5_idemp_cold(&gVcpCtx);
		vcp_log_ffa5_table("ffa5-idemp", gVcpCtx.ffa5_idemp_res, gVcpCtx.hyp_idemp_ok_mask);
		vcp_format_status_locked();
		printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1a2-hyp-init-cold") == 0 || strcmp(cmd, "p1a2-hyp-noinit-cold") == 0 ||
	    strcmp(cmd, "p1a2-wsff-cold") == 0) {
		bool do_wsff = (strcmp(cmd, "p1a2-wsff-cold") == 0);
		bool do_init = do_wsff || (strcmp(cmd, "p1a2-hyp-init-cold") == 0);
		vcp_log_gicd_ro_snapshot();
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_ERR_HYP_UNSUPPORTED && gVcpCtx.last_hyp_r0 == 1ull) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK) {
				bool had_rules = gVcpCtx.hyp_rules_registered;
				/* Variant B always pairs 0x10400 bank1..4 INIT with 0x10401(0) IRQ_OFF */
				rc = do_wsff
				    ? vcp_p1a_run_hyp_ready_wsff_cold(&gVcpCtx, 4000u)
				    : vcp_p1a_run_hyp_ready_cold(&gVcpCtx, 4000u, do_init, do_init);
				if (!had_rules && gVcpCtx.el2_dirty) {
					vcp_log_ffa5_table("ffa5", gVcpCtx.ffa5_res,
					    gVcpCtx.hyp_rules_ok_mask);
				}
				printf("vcp: p1a2-smcs binit=(%#llx,%#llx,%#llx,%#llx) "
				    "birq0=(%#llx,%#llx,%#llx,%#llx) dapc_on=%#llx rel=%#llx "
				    "rst_set=%#llx dapc_off=%#llx f34=%#x f38=%#x\n",
				    (unsigned long long)gVcpCtx.bank_init_res.r0,
				    (unsigned long long)gVcpCtx.bank_init_res.r1,
				    (unsigned long long)gVcpCtx.bank_init_res.r2,
				    (unsigned long long)gVcpCtx.bank_init_res.r3,
				    (unsigned long long)gVcpCtx.bank_irq_off_res.r0,
				    (unsigned long long)gVcpCtx.bank_irq_off_res.r1,
				    (unsigned long long)gVcpCtx.bank_irq_off_res.r2,
				    (unsigned long long)gVcpCtx.bank_irq_off_res.r3,
				    (unsigned long long)gVcpCtx.dapc_on_res.r0,
				    (unsigned long long)gVcpCtx.release_res.r0,
				    (unsigned long long)gVcpCtx.reset_set_res.r0,
				    (unsigned long long)gVcpCtx.dapc_off_res.r0,
				    gVcpCtx.last_spm_f34, gVcpCtx.last_spm_f38);
				vcp_log_p1a2_traces();
				vcp_log_ro_diag();
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		} else if (rc == VCP_OK) {
			rc = VCP_ERR_HYP_UNSUPPORTED;
			gVcpCtx.last_error = rc;
		}
		vcp_format_status_locked();
		printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1b-query8-cold") == 0 || strcmp(cmd, "p1b-query8-c005-cold") == 0 ||
	    strcmp(cmd, "p1b-query9-cold") == 0 || strcmp(cmd, "p1b-query9-c005-cold") == 0) {
		uint32_t qid = (strncmp(cmd, "p1b-query8", 10) == 0)
		    ? VCP_VDEC_QUERY_ID_8 : VCP_VDEC_QUERY_ID_9;
		bool allow_c005 = (strcmp(cmd, "p1b-query8-c005-cold") == 0 ||
		    strcmp(cmd, "p1b-query9-c005-cold") == 0);
		vcp_log_gicd_ro_snapshot();
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_ERR_HYP_UNSUPPORTED && gVcpCtx.last_hyp_r0 == 1ull) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK) {
				bool had_rules = gVcpCtx.hyp_rules_registered;
				memset(gVcpQcapBuf, 0, sizeof(gVcpQcapBuf));
				rc = vcp_p1b_run_hyp_query_cold(&gVcpCtx, 4000u, qid, 2000u,
				    allow_c005, (const void *)gDataKva[0],
				    gVcpCtx.regions[0].payload_bytes,
				    gVcpQcapBuf, sizeof(gVcpQcapBuf));
				if (!had_rules && gVcpCtx.el2_dirty) {
					vcp_log_ffa5_table("ffa5", gVcpCtx.ffa5_res,
					    gVcpCtx.hyp_rules_ok_mask);
				}
				vcp_log_p1a2_traces();
				vcp_log_ro_diag();
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		} else if (rc == VCP_OK) {
			rc = VCP_ERR_HYP_UNSUPPORTED;
			gVcpCtx.last_error = rc;
		}
		vcp_format_status_locked();
		printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p2a-init-cold") == 0 || strcmp(cmd, "p2a-sps-cold") == 0) {
		bool do_sps = (strcmp(cmd, "p2a-sps-cold") == 0);
		vcp_log_gicd_ro_snapshot();
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_ERR_HYP_UNSUPPORTED && gVcpCtx.last_hyp_r0 == 1ull) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK && gD8WorkKva == 0) {
				vm_size_t d8_sz = (vm_size_t)VCP_D8_WORK_PAGES * VCP_PAGE_4K;
				if (kmem_alloc(kernel_map, &gD8WorkKva, d8_sz,
				    KMA_KOBJECT | KMA_DATA | KMA_ZERO,
				    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
					rc = VCP_ERR_NOMEM;
				} else {
					for (uint32_t p = 0u; p < VCP_D8_WORK_PAGES; p++) {
						uint64_t pa = kvtophys(gD8WorkKva +
						    (vm_offset_t)(p * VCP_PAGE_4K));
						if (pa == 0ull || pa >= VCP_DATA_PA_MAX_35BIT ||
						    (pa & 0xfffull) != 0ull) {
							rc = VCP_ERR_RANGE;
							break;
						}
						gD8WorkPagePas[p] = pa;
					}
					FlushPoC_DcacheRegion(gD8WorkKva, (unsigned)d8_sz);
					__asm__ volatile ("dsb sy" ::: "memory");
				}
			}
			if (rc == VCP_OK && do_sps && gD0BsKva == 0) {
				if (kmem_alloc(kernel_map, &gD0BsKva, PAGE_SIZE,
				    KMA_KOBJECT | KMA_DATA | KMA_ZERO,
				    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
					rc = VCP_ERR_NOMEM;
				} else {
					memcpy((void *)gD0BsKva, kVcpH264SpsPps64,
					    sizeof(kVcpH264SpsPps64));
					gD0BsPa = kvtophys(gD0BsKva);
					if (gD0BsPa == 0ull || gD0BsPa >= VCP_DATA_PA_MAX_35BIT ||
					    (gD0BsPa & 0xfffull) != 0ull) {
						rc = VCP_ERR_RANGE;
					}
					FlushPoC_DcacheRegion(gD0BsKva, PAGE_SIZE);
					__asm__ volatile ("dsb sy" ::: "memory");
				}
			}
			if (rc == VCP_OK) {
				bool had_rules = gVcpCtx.hyp_rules_registered;
				if (do_sps) {
					rc = vcp_p2a_run_hyp_sps_cold(&gVcpCtx, 4000u, 2000u,
					    (void *)gDataKva[0], gVcpCtx.regions[0].payload_bytes,
					    gD8WorkPagePas, VCP_D8_WORK_PAGES,
					    gD0BsPa, (uint32_t)sizeof(kVcpH264SpsPps64));
				} else {
					rc = vcp_p2a_run_hyp_init_deinit_cold(&gVcpCtx, 4000u, 2000u,
					    (const void *)gDataKva[0], gVcpCtx.regions[0].payload_bytes,
					    gD8WorkPagePas, VCP_D8_WORK_PAGES);
				}
				if (!had_rules && gVcpCtx.el2_dirty) {
					vcp_log_ffa5_table("ffa5", gVcpCtx.ffa5_res,
					    gVcpCtx.hyp_rules_ok_mask);
				}
				vcp_log_p1a2_traces();
				vcp_log_ro_diag();
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		} else if (rc == VCP_OK) {
			rc = VCP_ERR_HYP_UNSUPPORTED;
			gVcpCtx.last_error = rc;
		}
		vcp_format_status_locked();
		printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "p1a2") == 0) {
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_OK) {
			rc = vcp_acquire_buffers_locked();
			if (rc == VCP_OK) {
				int start_rc = vcp_p1a_start_ready_only(&gVcpCtx, 4000u);
				int stop_rc = vcp_p1a_stop_and_restore(&gVcpCtx);
				rc = (stop_rc != VCP_OK) ? stop_rc : start_rc;
				gVcpCtx.last_error = rc;
				vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		}
		vcp_format_status_locked();
		printf("vcp: p1a2 rc=%d %s", rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "stop") == 0) {
		int rc = vcp_p1a_stop_and_restore(&gVcpCtx);
		vcp_release_buffers_locked();
		vcp_format_status_locked();
		printf("vcp: stop rc=%d %s", rc, gVcpStatusBuf);
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}

	lck_mtx_unlock(&gVcpLock);
	return EINVAL;
}

static const struct cdevsw gVcpCdevsw = {
	.d_open = vcp_cdev_open,
	.d_close = vcp_cdev_close,
	.d_read = vcp_cdev_read,
	.d_write = vcp_cdev_write,
	.d_ioctl = eno_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = eno_strat,
	.d_type = 0,
};

bool
hakios_vcp_quiesce(void)
{
	if (!gVcpInited) {
		return true;
	}
	bool ok = vcp_p1a_quiesce_for_return(&gVcpCtx);
	if (ok) {
		/*
		 * Called from loader_return() after other CPUs are stopped: restore borrowed
		 * low-4GiB bytes in place without calling kmem_free() / ml_io_unmap().
		 */
		if (gPoolKva != 0 && gPoolBackupValid && gPoolBackupKva != 0) {
			memcpy((void *)gPoolKva, (const void *)gPoolBackupKva, VCP_LOW_POOL_BYTES);
			FlushPoC_DcacheRegion(gPoolKva, VCP_LOW_POOL_BYTES);
			__asm__ volatile ("dsb sy" ::: "memory");
			gPoolBackupValid = false;
		}
	} else {
		printf("vcp: QUARANTINED during loader_return (state=%s err=%d)!\n",
		    vcp_state_name(gVcpCtx.state), gVcpCtx.last_error);
	}
	return ok;
}

void
hakios_mt6895_vcp_init(void)
{
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	vcp_format_status_locked();
	lck_mtx_unlock(&gVcpLock);

	gVcpMajor = cdevsw_add(-1, &gVcpCdevsw);
	if (gVcpMajor < 0) {
		printf("vcp: cdevsw_add failed\n");
		return;
	}
	if (devfs_make_node(makedev(gVcpMajor, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0600, VCP_DEV_NAME) == NULL) {
		printf("vcp: devfs_make_node /dev/%s failed\n", VCP_DEV_NAME);
		return;
	}
	printf("vcp: /dev/%s registered (major %d, idle/zero boot MMIO writes)\n",
	    VCP_DEV_NAME, gVcpMajor);
}
