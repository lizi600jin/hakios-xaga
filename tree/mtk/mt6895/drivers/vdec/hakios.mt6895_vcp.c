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
#include <kern/kalloc.h>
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
#include <sys/uio_internal.h>
#include <vm/vm_kern.h>

#include "hakios.mt6895_vcp_core.h"
#include "hakios.mt6895_vcp_ioctl.h"
#include "vdec_vectors_720p.h"
#include "vdec_vectors_hevc_320.h"
#include "vdec_vectors_1080p.h"
#include "vdec_vectors_hevc_720p_hdr10.h"

SYSCTL_DECL(_kern_hakios);

extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
extern void ml_io_unmap(vm_offset_t address, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t address, unsigned count);
extern void delay(int usec);
extern void delay_for_interval(uint32_t interval, uint32_t scale_factor);

/* Verified from osfmk/arm/memory_types.h:40,43 (bsd/ C files do not expose VM_MEM_* directly) */
#define VCP_WIMG_DEFAULT        0x2u    /* VM_WIMG_DEFAULT / VM_WIMG_COPYBACK = VM_MEM_COHERENT */
#define VCP_WIMG_IO             0x7u    /* VM_WIMG_IO = COHERENT | NOT_CACHEABLE | GUARDED */

#define VCP_DEV_NAME            "hakios-vcp"
/* 0x90200000..0x90233fff (208 KiB = 64 KiB PGD + 128 KiB L2 + 16 KiB scratch) */
#define VCP_LOW_POOL_PA         0x90200000ull
#define VCP_LOW_POOL_PGD_OFF    0x00000u   /* 64 KiB, 64 KiB aligned */
#define VCP_LOW_POOL_L2_OFF     0x10000u   /* 128 KiB (up to 128 x 1 KiB L2 tables) */
#define VCP_LOW_POOL_SCR_OFF    0x30000u   /* 16 KiB (4 KiB scratch, 16 KiB aligned) */
#define VCP_LOW_POOL_BYTES      0x34000u   /* multiple of 16 KiB PAGE_SIZE */
#define VCP_TOTAL_4K_PAGES      0x304u     /* 772 x 4 KiB pages across 8 regions */

_Static_assert(VCP_LOW_POOL_L2_OFF + VCP_MAX_L2_TABLES * VCP_L2_BYTES <= VCP_LOW_POOL_SCR_OFF,
    "VCP L2 tables overlap scratch");
_Static_assert((VCP_TOTAL_4K_PAGES + VCP_L2_ENTRIES - 1u) / VCP_L2_ENTRIES +
    (VCP_D8_WORK_PAGES + VCP_L2_ENTRIES - 1u) / VCP_L2_ENTRIES +
    (VCP_D1_UBE_PAGES + VCP_L2_ENTRIES - 1u) / VCP_L2_ENTRIES + 1u <= VCP_MAX_L2_TABLES,
    "VCP L2 pool too small for d7, d8, UBE and IDR");
_Static_assert(VCP_D1_UBE_IOVA + VCP_D1_UBE_SPAN <= 0x32c00000ull, "UBE outside d1");
_Static_assert(VCP_DOM8_BS_IOVA + VCP_PAGE_4K <= VCP_DOM8_IOVA_END,
    "VCP bitstream page outside d8");

struct vcp_mmio_win {
	uint64_t phys;
	vm_offset_t kva;
	vm_size_t size;
};

#define VCP_STREAM_FB_COOKIE 0x484b464200000001ull

static LCK_GRP_DECLARE(gVcpLockGrp, "hakios.vcp");
static LCK_MTX_DECLARE(gVcpLock, &gVcpLockGrp);

static struct vcp_p1a_ctx gVcpCtx;
static uint32_t gVcpStreamRequeuedMask;
static uint32_t gVcpStreamServedThisAu;
static uint32_t gVcpStreamDrainMode; /* after a successful DRAIN: READ_FRAME may pop every FIFO frame */
/* Stock mtk_vdec_put_fb drains the whole display (q2) and free (q1) rings
 * per PUT_FB callback.  Keep display frames in a kernel FIFO so every
 * decoded/reordered frame is emitted exactly once while q2 is fully drained. */
#define VCP_FB_FIFO_CAP 128u
static uint32_t gVcpFbFifo[VCP_FB_FIFO_CAP];
static uint32_t gVcpFbFifoHead, gVcpFbFifoTail, gVcpFbFifoCount;
static uint32_t gVcpFbFifoMask;
static void vcp_fb_fifo_reset(void) {
	gVcpFbFifoHead = gVcpFbFifoTail = gVcpFbFifoCount = 0u;
	gVcpFbFifoMask = 0u;
}
static void vcp_fb_fifo_recompute_mask(void) {
	uint32_t m = 0u;
	for (uint32_t i = 0u; i < gVcpFbFifoCount; i++)
		m |= (1u << gVcpFbFifo[(gVcpFbFifoHead + i) & (VCP_FB_FIFO_CAP - 1u)]);
	gVcpFbFifoMask = m;
}
#define VCP_STREAM_EXT_MAX_BYTES (VCP_IDR_MAX_BS_PAGES * VCP_PAGE_4K)
static uint8_t gVcpOpenExtBuf[VCP_STREAM_EXT_MAX_BYTES] __attribute__((aligned(16)));
static uint32_t gVcpOpenExtLen;
static bool gVcpOpenExtActive;
/* Serializes the entry + command-write window of both STREAM_OPEN ioctls so a
 * second opener (legacy or EXT) cannot race the in-flight open, and so
 * STREAM_CLOSE cannot report success while an open is still being staged. */
static bool gVcpStreamOpenInProgress;
static bool gVcpInited;
static int gVcpMajor = -1;
static char gVcpStatusBuf[2048] = "state=OFF unprobed";
static char gVcpReplyBuf[2048] = "state=OFF unprobed";
static bool gVcpReplyCustom;
static const uint8_t *gVcpBinPtr;
static size_t gVcpBinLen;
static int gVcpLastSubmitRc, gVcpLastSubmitInband;
static uint32_t gVcpLastSubmitLen;
static int gVcpLastReadRc;
static uint32_t gVcpLastReadStage, gVcpLastReadErrno;
static uint32_t gVcpLastQ2Rd, gVcpLastQ2Wr, gVcpLastQ2Cnt;
static uint32_t gVcpLastQ1Rd, gVcpLastQ1Wr, gVcpLastQ1Cnt;
static uint32_t gVcpLastReadIdx, gVcpLastReadMask;
static int gVcpLastRequeueRc;
static int gVcpLastDrainRc;
static uint32_t gVcpGicdIsen13, gVcpGicdIgrp13, gVcpGicdIgrpmod13;
static bool gVcpGicdValid;

/* Persistent single-page/block IO mappings created lazily on demand */
static struct vcp_mmio_win gWinTopck = { VCP_TOPCKGEN_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinInfracfg = { VCP_INFRACFG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinCoreBase = { 0x16000000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinCoreMisc = { 0x16025000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinCoreVld = { 0x16020000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinCoreMc  = { 0x16021000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinCoreAvc = { 0x16022000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinCorePp  = { 0x16024000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinSmiSys  = { 0x1e80b000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinSmiSub2 = { 0x1e80c000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinLatMisc = { VCP_LAT_MISC_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVde0Cg = { VCP_VDE0_CG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVde1Cg = { VCP_VDE1_CG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinSpm = { VCP_SPM_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMminfra = { VCP_MMINFRA_CFG_BASE, 0, 0x4000u };
static uint32_t gDispPtWhenMdpActive = 0u, gMdpPtWhenActive = 0u;
static bool gDispPtSampledActive = false;
static uint32_t gLarb4Nsc[12], gLarb5Nsc[8];
static bool gLarbSampledActive = false;
static struct vcp_mmio_win gWinMdpMmu = { VCP_MDP_IOMMU_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinDispMmu = { VCP_DISP_IOMMU_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinLarb4 = { 0x1602e000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinLarb5 = { 0x1600d000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpCfg = { VCP_CFGREG_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpCore0 = { VCP_CORE0_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox0 = { VCP_MBOX0_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox1 = { VCP_MBOX1_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinMbox3 = { VCP_MBOX3_BASE, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpSramPmsg = { 0x1ea1f000ull, 0, 0x4000u };
static struct vcp_mmio_win gWinVcpSramLog = { 0x1ea23000ull, 0, 0x4000u };
static uint8_t gVcpQcapBuf[VCP_QCAP_QUERY9_BYTES];
_Static_assert(VCP_DOM0_BS_IOVA >= 0x1000ull && VCP_DOM0_BS_IOVA + VCP_IDR_SPAN + VCP_PAGE_4K <= VCP_D1_UBE_IOVA &&
    (VCP_DOM0_BS_IOVA & 0xfffffull) == 0 && VCP_IDR_SPAN + VCP_PAGE_4K <= 0x100000u,
    "d0 AU range must fit a single unreserved L2 below d1");
_Static_assert(VCP_IDR_IOVA + VCP_IDR_SPAN <= VCP_DOM8_IOVA_END, "IDR outside d8");
static vm_offset_t gIdrKva;
static uint64_t gIdrPas[VCP_IDR_MAX_PAGES];
/* One Annex B IDR, 64x64 quadrants, using kVcpH264SpsPps64; no SEI. */
static const uint8_t kVcpH264Idr64[] = {
	0x00u, 0x00u, 0x00u, 0x01u, 0x65u, 0x88u, 0x84u, 0x0au,
	0xf1u, 0x18u, 0xa0u, 0x00u, 0x24u, 0x03u, 0x1cu, 0x00u,
	0x04u, 0x3au, 0xe3u, 0x80u, 0x00u, 0x97u, 0xc4u, 0x9cu,
	0x46u, 0x28u, 0x00u, 0x09u, 0x63u, 0x47u, 0x00u, 0x01u,
	0x0du, 0xd8u, 0xe0u, 0x00u, 0x2bu, 0x2bu, 0x27u, 0x5du,
	0x74u, 0xf5u, 0xcdu, 0x8au, 0x00u, 0x02u, 0x36u, 0x31u,
	0xc0u, 0x00u, 0x50u, 0x1au, 0x38u, 0x00u, 0x09u, 0xbcu,
	0xdau, 0xccu, 0xe2u, 0x80u, 0x00u, 0x96u, 0x94u, 0x70u,
	0x00u, 0x10u, 0xebu, 0x8eu, 0x00u, 0x02u, 0x5fu, 0x16u,
	0xb5u, 0xd7u, 0x4fu, 0x5eu,
};
_Static_assert(sizeof(kVcpH264Idr64) == VCP_IDR_BYTES, "wrong IDR length");
static const uint8_t kVcpMulti320Au0[301] = {
	0x00u,0x00u,0x00u,0x01u,0x67u,0x42u,0xc0u,0x1eu,0xd9u,0x01u,0x41u,0x9fu,0x9eu,0x10u,0x00u,0x00u,
	0x03u,0x00u,0x10u,0x00u,0x00u,0x03u,0x03u,0x20u,0xf1u,0x62u,0xe4u,0x80u,0x00u,0x00u,0x00u,0x01u,
	0x68u,0xcbu,0x82u,0x4bu,0x20u,0x00u,0x00u,0x00u,0x01u,0x65u,0x88u,0x84u,0x3fu,0x11u,0x8au,0x00u,
	0x02u,0x1bu,0xf1u,0xc0u,0x00u,0x40u,0x5eu,0x38u,0x00u,0x08u,0x0bu,0x44u,0x7eu,0x93u,0x93u,0x93u,
	0x93u,0x93u,0x93u,0x93u,0x93u,0x93u,0x14u,0x00u,0x04u,0x0du,0xa4u,0xe4u,0xe4u,0xe4u,0xe4u,0xe4u,
	0xe4u,0xe4u,0xe4u,0xe6u,0xfdu,0x5fu,0xffu,0xfcu,0x60u,0x87u,0x81u,0xc0u,0x00u,0xa0u,0x00u,0x08u,
	0x01u,0x80u,0x53u,0x2du,0xf7u,0xffu,0xf8u,0xf0u,0xc8u,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,
	0xebu,0xaeu,0xbau,0xebu,0xaeu,0xb2u,0xf7u,0xdfu,0x59u,0xfau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,
	0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,
	0xaeu,0xbau,0xebu,0xaeu,0xbfu,0xc3u,0xfeu,0x21u,0x04u,0x3cu,0x1cu,0x00u,0x0au,0x80u,0x00u,0x80u,
	0x11u,0x1bu,0xefu,0xfcu,0x3eu,0x3fu,0x91u,0x75u,0xd7u,0x5du,0x75u,0xd7u,0x5du,0x75u,0xd7u,0x5du,
	0x75u,0xffu,0xf1u,0xfeu,0x08u,0x20u,0x72u,0x01u,0x84u,0x65u,0xf7u,0xdfu,0x7du,0xf7u,0xdfu,0x7du,
	0xf7u,0xe1u,0xfcu,0x00u,0x20u,0x1cu,0x10u,0x45u,0x00u,0x02u,0x9eu,0xfbu,0xefu,0xbeu,0xfbu,0xefu,
	0xbeu,0xfau,0xddu,0xf7u,0xdfu,0x7du,0xf7u,0xdfu,0x7du,0xf5u,0xbbu,0xefu,0xbeu,0xfbu,0xefu,0xbeu,
	0xfbu,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,
	0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,
	0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,
	0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,
	0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xebu,0xaeu,0xbau,0xf0u
};
static const uint8_t kVcpMulti320Au1[347] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x39u,0xfeu,0xa3u,0x80u,0x01u,0x08u,0xe0u,0x00u,0x4fu,0x13u,
	0xe2u,0x7cu,0x4fu,0x89u,0xf1u,0x3eu,0x27u,0xc4u,0xf8u,0x9fu,0x13u,0xfdu,0x47u,0x00u,0x02u,0x51u,
	0xc0u,0x00u,0x9eu,0x27u,0xc4u,0xf8u,0x9fu,0x13u,0xe2u,0x7cu,0x4fu,0x89u,0xf1u,0x3eu,0x27u,0xcfu,
	0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,
	0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,
	0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,
	0xfcu,0xfeu,0x7fu,0x37u,0xffu,0xe3u,0x82u,0x0fu,0x14u,0x00u,0x04u,0x0eu,0xb1u,0x1eu,0x23u,0xcdu,
	0xffu,0x88u,0x7cu,0x93u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,
	0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xebu,0x11u,0xe2u,0x3cu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,
	0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0xf5u,0x1cu,0x00u,0x09u,0x47u,0x00u,0x02u,0x78u,0x8fu,0x11u,
	0xe2u,0x3cu,0x47u,0x88u,0xf3u,0x43u,0xf1u,0xffu,0x24u,0xfeu,0x7fu,0x34u,0x3fu,0xf0u,0x0eu,0x08u,
	0x30u,0x3cu,0x19u,0x99u,0x7fu,0x51u,0xc0u,0x00u,0x94u,0x70u,0x00u,0x27u,0x88u,0xf1u,0x1eu,0x23u,
	0xc4u,0x78u,0x8fu,0x11u,0xe2u,0x3cu,0x47u,0x88u,0xf3u,0xefu,0x11u,0xe2u,0x3cu,0x47u,0x88u,0xf1u,
	0x1eu,0x6fu,0xfeu,0x18u,0x04u,0x91u,0x1eu,0x23u,0xcdu,0xffu,0x8fu,0xe4u,0x9fu,0x78u,0x8fu,0x11u,
	0xe2u,0x3cu,0x47u,0x88u,0xf1u,0x1eu,0x23u,0xc4u,0x78u,0x8fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,
	0xfcu,0xfeu,0x7fu,0x3fu,0x88u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,
	0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,
	0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,
	0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,
	0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,
	0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,
	0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu
};
static const uint8_t kVcpMulti320Au2[545] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x54u,0x7fu,0xd4u,0x70u,0x00u,0x10u,0x06u,0x8eu,0x00u,0x02u,
	0x00u,0xf8u,0xdfu,0xd8u,0xdfu,0x58u,0xdfu,0xd8u,0xdfu,0x58u,0xdfu,0xd8u,0xdfu,0x58u,0xdfu,0xd8u,
	0xdfu,0x58u,0xdfu,0xdfu,0xa8u,0xe0u,0x00u,0x20u,0x0du,0x1cu,0x00u,0x04u,0x01u,0xf1u,0xbfu,0xb1u,
	0xbeu,0xb1u,0xbfu,0xb1u,0xbeu,0xb1u,0xbfu,0xb1u,0xbeu,0xb1u,0xbfu,0xb1u,0xbeu,0xb1u,0xbfu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,
	0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,
	0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,
	0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,
	0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,
	0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb1u,0x7eu,0xb1u,0x7fu,0xb3u,
	0x7fu,0xc7u,0xf8u,0x24u,0x81u,0xe0u,0xccu,0xcbu,0xfdu,0x8cu,0xf5u,0x8cu,0xfdu,0x8cu,0xf5u,0x8cu,
	0xfdu,0x8cu,0xf5u,0x8cu,0xfdu,0x8cu,0xf5u,0x8cu,0xfdu,0x8cu,0xf5u,0x98u,0x3fu,0x80u,0x04u,0x03u,
	0x86u,0x60u,0x70u,0x81u,0x41u,0x0cu,0xbbu,0x7du,0xdfu,0xb1u,0x9eu,0xb1u,0x9fu,0xb3u,0x7fu,0xc4u,
	0x3fu,0x04u,0x90u,0x3cu,0x1au,0xb2u,0xfdu,0x63u,0x32u,0xe7u,0x63u,0x3du,0x63u,0x3fu,0x63u,0x3du,
	0x63u,0x3fu,0x63u,0x3du,0x62u,0xf5u,0xacu,0x67u,0xecu,0x67u,0xacu,0x67u,0xecu,0x67u,0xacu,0x67u,
	0xecu,0x67u,0xacu,0x67u,0xecu,0x67u,0xacu,0x67u,0xecu,0x5eu,0xb5u,0x8cu,0xfdu,0x8cu,0xf5u,0x8bu,
	0xc5u,0x7du,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xfdu,
	0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,
	0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,
	0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,
	0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x8bu,0xf5u,0x8bu,0xfdu,0x98u,0x3fu,0x88u,0x04u,0x03u,0x82u,
	0x48u,0x1cu,0x10u,0x27u,0x32u,0xfdu,0x63u,0x3fu,0x63u,0x3du,0x62u,0xffu,0x62u,0xfdu,0x62u,0xffu,
	0x62u,0xfdu,0x62u,0xffu,0x62u,0xfdu,0x62u,0xffu,0x62u,0xffu,0x62u,0xfdu,0x62u,0xffu,0x62u,0xfdu,
	0x62u,0xffu,0x62u,0xfdu,0x62u,0xffu,0x62u,0xfdu,0x62u,0xffu,0x62u,0xfdu,0x62u,0xf5u,0xecu,0x67u,
	0xacu,0x67u,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,
	0xacu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,
	0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,
	0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,
	0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,
	0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,0xacu,0x5fu,0xecu,0x5fu,
	0xacu
};
static const uint8_t kVcpMulti320Au3[340] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x63u,0xfeu,0xa3u,0x80u,0x01u,0x08u,0xe0u,0x00u,0x4fu,0x13u,
	0xe2u,0x7cu,0x4fu,0x89u,0xf1u,0x3eu,0x27u,0xc4u,0xf8u,0x9fu,0x13u,0xfeu,0xa3u,0x80u,0x01u,0x08u,
	0xe0u,0x00u,0x4fu,0x13u,0xe2u,0x7cu,0x4fu,0x89u,0xf1u,0x3eu,0x27u,0xc4u,0xf8u,0x9fu,0x13u,0xe7u,
	0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,
	0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,
	0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,
	0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,
	0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,
	0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xfeu,0xa3u,0x80u,0x01u,0x28u,0xe0u,0x00u,
	0x4fu,0x11u,0xe2u,0x3cu,0x47u,0x88u,0xf1u,0x1eu,0x23u,0xc4u,0x78u,0x8fu,0x11u,0xe6u,0x0fu,0xe0u,
	0x01u,0x00u,0xe0u,0x82u,0x28u,0x00u,0x7eu,0x23u,0xc4u,0x78u,0x8fu,0x11u,0xe2u,0x3cu,0x47u,0x88u,
	0xf1u,0x1eu,0x23u,0xcfu,0xacu,0x47u,0x88u,0xf1u,0x1eu,0x23u,0xc4u,0x78u,0x8fu,0x11u,0xe2u,0x3cu,
	0x47u,0x9fu,0x78u,0x8fu,0x11u,0xe2u,0x3cu,0x47u,0x88u,0xf1u,0x1eu,0x23u,0xc4u,0x78u,0x8fu,0x3fu,
	0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xbfu,0xffu,
	0x84u,0x10u,0xe2u,0x80u,0x00u,0x80u,0x97u,0x88u,0xf1u,0x1eu,0x6fu,0xf1u,0xf0u,0xe4u,0x9fu,0xcfu,
	0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,
	0x9fu,0xcfu,0xacu,0x47u,0x9fu,0x59u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,
	0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,
	0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9bu,0xe1u,
	0xfcu,0x39u,0x22u,0x3cu,0x47u,0x9bu,0xe1u,0x8fu,0xf9u,0x27u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,
	0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0xfeu,0x7fu,0x3fu,0x9fu,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu,0x47u,
	0x9fu,0xcfu,0xe7u,0xf0u
};
static vm_offset_t gUbeKva;
static uint64_t gUbePas[VCP_D1_UBE_PAGES];
static vm_offset_t gD8WorkKva;
static uint64_t gD8WorkPagePas[VCP_D8_WORK_PAGES];
static uint32_t gD8Probe[6];
static vm_offset_t gD0BsKva; /* 32 KiB (8x4K) kernel buffer holding SPS/AU0 bitstream */
static uint64_t gD0BsPa;
static uint64_t gD0BsPas[VCP_IDR_MAX_BS_PAGES];
/* Verified ffmpeg libx264 64x64 yuv420p Baseline L3.0 Annex-B SPS (27B) + PPS (9B) = 36B */
static const uint8_t kVcpH264SpsPps64[36] = {
	0x00u, 0x00u, 0x00u, 0x01u, 0x67u, 0x42u, 0xc0u, 0x1eu,
	0xd9u, 0x04u, 0x26u, 0xc0u, 0x44u, 0x00u, 0x00u, 0x03u,
	0x00u, 0x04u, 0x00u, 0x00u, 0x03u, 0x00u, 0xc8u, 0x3cu,
	0x58u, 0xb9u, 0x20u, 0x00u, 0x00u, 0x00u, 0x01u, 0x68u,
	0xcbu, 0x83u, 0xcbu, 0x20u,
};

/* DISP only: short baseline IDR plus filler, preserving the AU length. */
static const uint8_t kVcpDispSlice[] = {0x0,0x0,0x0,0x1,0x65,0x88,0x84,0xa,0xf2,0x62,0x80,0x32,0x72,0x72,0x75,0xd7,0x5d,0x75,0xd7,0x5d,0x75,0xd7,0x5d,0x78,0x0,0x0,0x0,0x1,0xc,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x80};
_Static_assert(sizeof(kVcpH264SpsPps64) + sizeof(kVcpDispSlice) == VCP_DISP_AU_BYTES &&
    VCP_DISP_AU_BYTES <= VCP_PAGE_4K, "invalid DISP fixture");
_Static_assert(sizeof(kVcpH264SpsPps64) + sizeof(kVcpH264Idr64) == VCP_AU_BYTES &&
    VCP_AU_BYTES <= VCP_PAGE_4K, "invalid single-AU fixture");

static const uint8_t kVcpMultiAu0[90] = {
	0x00u,0x00u,0x00u,0x01u,0x67u,0x42u,0xc0u,0x1eu,0xd9u,0x04u,0x26u,0x84u,0x00u,0x00u,0x03u,0x00u,
	0x04u,0x00u,0x00u,0x03u,0x00u,0xc8u,0x3cu,0x58u,0xb9u,0x20u,0x00u,0x00u,0x00u,0x01u,0x68u,0xcbu,
	0x8cu,0xb2u,0x00u,0x00u,0x00u,0x01u,0x65u,0x88u,0x84u,0x3fu,0x11u,0x8au,0x00u,0x02u,0x24u,0xd1u,
	0xc0u,0x00u,0x40u,0xa6u,0x38u,0x00u,0x08u,0x13u,0x49u,0x8au,0x00u,0x02u,0x4bu,0xf2u,0x62u,0x80u,
	0x00u,0x82u,0x44u,0x9du,0x62u,0x80u,0x00u,0x92u,0xfdu,0x75u,0xd7u,0x58u,0xa0u,0x00u,0x21u,0x69u,
	0x7du,0xe2u,0x80u,0x00u,0x82u,0x45u,0xf5u,0xd7u,0x5du,0x78u
};
static const uint8_t kVcpMultiAu1[63] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x39u,0xf5u,0x01u,0x01u,0xa8u,0xe0u,0x00u,0x62u,0x38u,0x00u,
	0x19u,0xc4u,0xffu,0x51u,0xc0u,0x00u,0xc4u,0x70u,0x00u,0x33u,0x89u,0xf3u,0xf9u,0xa2u,0x1fu,0xffu,
	0x87u,0xa2u,0x80u,0x00u,0x82u,0x67u,0xcfu,0xe7u,0xfeu,0xa3u,0x80u,0x01u,0x88u,0xe0u,0x00u,0x67u,
	0x11u,0xfdu,0x47u,0x00u,0x03u,0x11u,0xc0u,0x00u,0xceu,0x23u,0xcfu,0xe7u,0xf3u,0xf9u,0xfcu
};
static const uint8_t kVcpMultiAu2[70] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x54u,0x7fu,0xd4u,0x70u,0x00u,0x10u,0x12u,0x8eu,0x00u,0x02u,
	0x02u,0x78u,0xdfu,0xd9u,0xb0u,0xffu,0xfcu,0x3du,0x14u,0x00u,0x08u,0x7cu,0x4eu,0xb1u,0x7fu,0xb3u,
	0xf9u,0xf5u,0x9fu,0xcdu,0x1fu,0xffu,0xe1u,0xe8u,0xa0u,0x00u,0x20u,0x05u,0xf1u,0x1au,0xc4u,0x62u,
	0x80u,0x00u,0x88u,0x36u,0x27u,0x14u,0x00u,0x04u,0x00u,0xf3u,0xebu,0x3fu,0x9au,0x21u,0xffu,0xf8u,
	0x7au,0x28u,0x00u,0x11u,0xf9u,0xfcu
};
static const uint8_t kVcpMultiAu3[65] = {
	0x00u,0x00u,0x00u,0x01u,0x41u,0x9au,0x63u,0xfeu,0xa3u,0x80u,0x01u,0x68u,0xe0u,0x00u,0x67u,0x13u,
	0xe6u,0xc3u,0xffu,0xf0u,0xf4u,0x50u,0x00u,0x21u,0xf1u,0x3au,0xcfu,0xe7u,0xf3u,0xebu,0x3fu,0xfau,
	0x8eu,0x00u,0x06u,0x23u,0x80u,0x01u,0x9cu,0x46u,0xb3u,0x0cu,0x3fu,0xffu,0x0fu,0x45u,0x00u,0x02u,
	0x1fu,0x11u,0xacu,0xfau,0xcfu,0xe7u,0xd6u,0x68u,0x87u,0xffu,0xe1u,0xe8u,0xa0u,0x00u,0x20u,0x2du,
	0xf0u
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
	case VCP_ST_PERSISTENT_READY: return "PERSISTENT_READY";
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
		&gWinCoreBase, &gWinCoreMisc, &gWinCoreVld, &gWinCoreMc, &gWinCoreAvc, &gWinCorePp, &gWinSmiSys, &gWinSmiSub2, &gWinLatMisc, &gWinTopck, &gWinInfracfg, &gWinVde0Cg, &gWinVde1Cg,
		&gWinSpm, &gWinMminfra, &gWinMdpMmu, &gWinDispMmu, &gWinLarb4, &gWinLarb5,
		&gWinVcpCfg, &gWinVcpCore0, &gWinMbox0, &gWinMbox1, &gWinMbox3, &gWinVcpSramPmsg, &gWinVcpSramLog,
	};
	for (unsigned i = 0; i < sizeof(wins) / sizeof(wins[0]); i++) {
		struct vcp_mmio_win *w = wins[i];
		if ((w == &gWinDispMmu || w == &gWinLarb4 || w == &gWinLarb5 || w == &gWinCoreMc || w == &gWinCoreAvc || w == &gWinCorePp || w == &gWinSmiSys || w == &gWinSmiSub2) && !gVcpCtx.enable_disp_iommu) continue;
		if (w == &gWinCoreBase && phys != VCP_CORE_UFO_CTRL && phys != VCP_VDEC_BASE_REG) continue;
		if (w == &gWinCoreVld && phys != VCP_CORE_VLD_RESET && !gVcpCtx.enable_disp_iommu) continue;
		if (w == &gWinCoreMisc && phys != VCP_CORE_BREAK_REQ && phys != VCP_CORE_BREAK_STA && phys != 0x160250a4ull) continue;
		if (w == &gWinLatMisc && phys != VCP_LAT_BREAK_REQ && phys != VCP_LAT_BREAK_STA && phys != 0x160100a4ull &&
		    !(gVcpCtx.enable_disp_iommu && phys >= 0x16010800ull && phys < 0x16010900ull))
			continue;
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
	if (phys == VCP_CORE_UFO_CTRL && !vcp_map_win(&gWinCoreVld)) return 0xffffffffu;
	volatile uint32_t *p = vcp_resolve_mmio(phys);
	if (p == NULL) {
		printf("vcp: BUG/refused mmio_rd %#llx\n", (unsigned long long)phys);
		return 0xffffffffu;
	}
	uint32_t v = *p;
	__asm__ volatile ("dsb sy" ::: "memory");
	if (phys == VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE && v != 0u && !gDispPtSampledActive) {
		vm_offset_t dkva = ml_io_map_unmappable((vm_offset_t)0x1e802000ull, 0x1000u, VCP_WIMG_IO);
		if (dkva != 0) {
			gDispPtWhenMdpActive = *(const volatile uint32_t *)dkva;
			__asm__ volatile ("dsb sy" ::: "memory");
			gMdpPtWhenActive = v;
			gDispPtSampledActive = true;
		}
	}
	if (phys == VCP_VDE1_CG_BASE + VCP_VDE_CG_LARB_SET_OFF && v != 0u && !gLarbSampledActive) {
		vm_offset_t k4 = ml_io_map_unmappable((vm_offset_t)0x1602e000ull, 0x1000u, VCP_WIMG_IO);
		vm_offset_t k5 = ml_io_map_unmappable((vm_offset_t)0x1600d000ull, 0x1000u, VCP_WIMG_IO);
		if (k4 != 0 && k5 != 0) {
			const volatile uint32_t *l4 = (const volatile uint32_t *)k4, *l5 = (const volatile uint32_t *)k5;
			for (uint32_t i = 0; i < 12u; i++) gLarb4Nsc[i] = l4[224u + i];
			for (uint32_t i = 0; i < 8u; i++) gLarb5Nsc[i] = l5[224u + i];
			__asm__ volatile ("dsb sy" ::: "memory");
			gLarbSampledActive = true;
		}
	}
	return v;
}

static void
xnu_vcp_mmio_wr(__unused void *ctx, uint64_t phys, uint32_t val)
{
	/* Hard driver-level guard: NEVER touch DISP IOMMU, SPM e6c/e70/f08, LARB NON_SEC_CON! */
	if (phys == VCP_CORE_UFO_CTRL || phys == VCP_VDEC_BASE_REG || phys == VCP_CORE_BREAK_STA ||
	    (phys == VCP_CORE_BREAK_REQ && val != 1u) ||
	    (phys >= 0x16020000ull && phys < 0x16025000ull && !(phys == VCP_CORE_VLD_RESET && val <= 1u)) ||
	    (phys >= VCP_LAT_MISC_BASE && phys < VCP_LAT_MISC_BASE + 0x4000ull &&
	    !(phys == VCP_LAT_BREAK_REQ && val == 1u) &&
	    !(phys == VCP_LAT_VLD_RESET && val <= 1u)) ||
	    ((phys >= 0x1e802000ull && phys < 0x1e803000ull && !gVcpCtx.enable_disp_iommu) || (phys >= 0x1e803000ull && phys < 0x1e807000ull)) ||
	    phys == 0x1c001e6cull || phys == 0x1c001e70ull || phys == 0x1c001f08ull ||
	    (phys >= 0x1600d380ull && phys < 0x1600e000ull && phys != 0x1600d524ull) ||
	    (phys >= 0x1602e380ull && phys < 0x1602f000ull && phys != 0x1602e524ull) ||
	    phys == VCP_MDP_IOMMU_BASE + MDP_MMU_WR_LEN_CTRL ||
	    (phys >= 0x1ea1c000ull && phys < 0x1ea24000ull)) {
		printf("vcp: BLOCKED forbidden mmio_wr %#llx = %#x\n",
		    (unsigned long long)phys, val);
		return;
	}
	volatile uint32_t *p;
	if (phys == VCP_LAT_VLD_RESET) {
		/* Write-only LAT VLD pulse shares the 16K LAT MISC mapping. */
		vm_offset_t kva = vcp_map_win(&gWinLatMisc);
		p = kva ? (volatile uint32_t *)(kva + (phys - VCP_LAT_MISC_BASE)) : NULL;
	} else {
		p = vcp_resolve_mmio(phys);
	}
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

static void
xnu_vcp_sleep_ms(__unused void *ctx, uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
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
	if (gVcpCtx.persistent_open || gVcpCtx.p2a.idr.sent || gVcpCtx.p2a.stage) {
		size_t u0 = strlen(gVcpStatusBuf);
		if (u0 > 0u && gVcpStatusBuf[u0 - 1u] == '\n') u0--;
		snprintf(gVcpStatusBuf + u0, sizeof(gVcpStatusBuf) - u0,
		    " pre=(lrc=%d lin=%d llen=%u dma=%#x held=%#x pd=%u rp=%u pas=%d bs=%u)\n",
		    gVcpLastSubmitRc, gVcpLastSubmitInband, gVcpLastSubmitLen,
		    gVcpCtx.dma_pending, gVcpCtx.engine_held,
		    gVcpCtx.p2a.vsi_post_input_driven,
		    gVcpCtx.p2a.idr.pages, gVcpCtx.idr_pas != NULL,
		    gVcpCtx.bs_pages * VCP_PAGE_4K);
		struct vcp_idr_result *dr = &gVcpCtx.p2a.idr;
		size_t used = strlen(gVcpStatusBuf);
		if (used > 0u && gVcpStatusBuf[used - 1u] == '\n') used--;
		snprintf(gVcpStatusBuf + used, sizeof(gVcpStatusBuf) - used,
		    " p2s=(rst=%u wait=%u put=%u disp=%u rxc=%u rx=%#x/%#x/%#x/%#x um=%#x rr=%u/%u/%u f0=%u/%u/%u)\n",
		    gVcpCtx.p2a.stage, dr->wait_us, dr->put_seen, dr->fb_display, gVcpCtx.p2a.rx_count,
		    gVcpCtx.p2a.last_rx_words[0], gVcpCtx.p2a.last_rx_words[1],
		    gVcpCtx.p2a.last_rx_words[2], gVcpCtx.p2a.last_rx_words[3],
		    gVcpCtx.p2a.unexpected_msg_id,
		    dr->final_rings[2].rd, dr->final_rings[2].wr, dr->final_rings[2].count,
		    dr->final_rings[0].rd, dr->final_rings[0].wr, dr->final_rings[0].count);
		{
			size_t used = strlen(gVcpStatusBuf);
			if (used > 0u && gVcpStatusBuf[used - 1u] == '\n') used--;
			snprintf(gVcpStatusBuf + used, sizeof(gVcpStatusBuf) - used,
			    " rd=(st=%u rc=%d en=%u q2=%u/%u/%u q1=%u/%u/%u i=%u m=%#x rq=%d ff=%u/%u/%u fm=%#x)\n",
			    gVcpLastReadStage, gVcpLastReadRc, gVcpLastReadErrno,
			    gVcpLastQ2Rd, gVcpLastQ2Wr, gVcpLastQ2Cnt,
			    gVcpLastQ1Rd, gVcpLastQ1Wr, gVcpLastQ1Cnt,
			    gVcpLastReadIdx, gVcpLastReadMask, gVcpLastRequeueRc,
			    gVcpFbFifoHead, gVcpFbFifoTail, gVcpFbFifoCount, gVcpFbFifoMask);
			if (gVcpCtx.p2a.wa_fail_kind != 0u) {
				size_t used2 = strlen(gVcpStatusBuf);
				if (used2 > 0u && gVcpStatusBuf[used2 - 1u] == '\n') used2--;
				snprintf(gVcpStatusBuf + used2, sizeof(gVcpStatusBuf) - used2,
				    " wa=(k=%u msg=%#x want=%#x rx=%#x/%#x c=%#x/%#x)\n",
				    gVcpCtx.p2a.wa_fail_kind, gVcpCtx.p2a.wa_fail_msg,
				    gVcpCtx.p2a.wa_fail_want, gVcpCtx.p2a.wa_fail_rx0,
				    gVcpCtx.p2a.wa_fail_rx1, gVcpCtx.p2a.wa_fail_rx6,
				    gVcpCtx.p2a.wa_fail_rx7);
			}
		}
	}
	if (gVcpCtx.diag_vsi_mask) {
		size_t used = strlen(gVcpStatusBuf);
		if (used > 0u && gVcpStatusBuf[used - 1u] == '\n') used--;
		snprintf(gVcpStatusBuf + used, sizeof(gVcpStatusBuf) - used,
		    " vsi=(m=%#x pd=%u id=%u pw=%u ph=%u bw=%u bh=%u bd=%u y=%u c=%u dpb=%u res=%#x em=%#x fcc=%#x epw=%u eph=%u ebd=%u)\n",
		    gVcpCtx.diag_vsi_mask, gVcpCtx.diag_vsi[11], gVcpCtx.diag_vsi[12],
		    gVcpCtx.diag_vsi[0], gVcpCtx.diag_vsi[1], gVcpCtx.diag_vsi[2],
		    gVcpCtx.diag_vsi[3], gVcpCtx.diag_vsi[4], gVcpCtx.diag_vsi[5],
		    gVcpCtx.diag_vsi[6], gVcpCtx.diag_vsi[7], gVcpCtx.diag_vsi[8],
		    gVcpCtx.diag_vsi[9], gVcpCtx.diag_vsi[10], gVcpCtx.diag_vsi[13],
		    gVcpCtx.diag_vsi[14], gVcpCtx.diag_vsi[15]);
	}
	if (gVcpCtx.keepalive_ran) {
		size_t used = strlen(gVcpStatusBuf);
		if (used > 0u && gVcpStatusBuf[used - 1u] == '\n')
			used--;
		snprintf(gVcpStatusBuf + used, sizeof(gVcpStatusBuf) - used,
		    " ka=(1,%u,%u,%#x,%#x,%#x,%#x)\n",
		    gVcpCtx.keepalive_actual_ms,
		    gVcpCtx.keepalive_ms,
		    gVcpCtx.keepalive_pc_before, gVcpCtx.keepalive_pc_after,
		    gVcpCtx.keepalive_st_before, gVcpCtx.keepalive_st_after);
	}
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
	if (d->pmsg_valid) {
		char pbuf[97];
		const uint8_t *pb = (const uint8_t *)d->pmsg_words;
		size_t plen = 0;
		for (size_t i = 0; i < 96; i++) {
			uint8_t ch = pb[i];
			if (ch == 0) break;
			pbuf[plen++] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : '.';
		}
		pbuf[plen] = '\0';
		size_t cur = strlen(gVcpReplyBuf);
		if (cur < sizeof(gVcpReplyBuf)) {
			snprintf(gVcpReplyBuf + cur, sizeof(gVcpReplyBuf) - cur,
			    "pmsg=\"%s\" w0=%#x w1=%#x\n"
			    "mbox0=(%#x,%#x) lhdr=(%#x,%#x,%#x,%#x,%#x,%#x)\n",
			    pbuf, d->pmsg_words[0], d->pmsg_words[1],
			    d->mbox0_st, d->mbox0_tx,
			    d->log_hdr[0], d->log_hdr[1], d->log_hdr[2],
			    d->log_hdr[3], d->log_hdr[4], d->log_hdr[5]);
		}
	}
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
	    "lrx9=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
	    "c5t0_sz=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x) d8p=(%#x,%#x,%#x,%#x,%#x,%#x)\n",
	    p->attempted ? 1u : 0u, p->stage, p->init_ok ? 1u : 0u,
	    p->deinit_sent ? 1u : 0u, p->deinit_ok ? 1u : 0u,
	    p->rc, p->elapsed_us, p->rx_count, p->c005_count,
	    p->c005_t0_count, p->d8_pages_used, p->c006_count,
	    p->c009_count, p->c009_seen_mask, p->c009_last_id, p->unexpected_msg_id,
	    p->init_status, p->deinit_status, p->vsi_addr, p->vsi_offset,
	    p->vsi_dpb, p->vsi_err_map, p->vsi_fourcc, p->vsi_input_driven,
	    irx[0], irx[1], irx[2], irx[3], irx[4], irx[5], irx[6], irx[7], irx[8],
	    rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7], rx[8],
	    rx[9], rx[10], rx[11], rx[12], rx[13], rx[14], rx[15], rx[16], rx[17],
	    p->d8_slot_bytes[0], p->d8_slot_bytes[1], p->d8_slot_bytes[2], p->d8_slot_bytes[3],
	    p->d8_slot_bytes[4], p->d8_slot_bytes[5], p->d8_slot_bytes[6], p->d8_slot_bytes[7],
	    gD8Probe[0], gD8Probe[1], gD8Probe[2], gD8Probe[3], gD8Probe[4], gD8Probe[5]);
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

/* Pinned for the cold session. Each 4 KiB page can have an independent PA. */
static int
vcp_alloc_pages_locked(vm_offset_t *kva, uint64_t *pas, uint32_t count)
{
	if (*kva != 0) return VCP_OK;
	vm_size_t size = ((vm_size_t)count * VCP_PAGE_4K + PAGE_MASK) & ~(vm_size_t)PAGE_MASK;
	vm_offset_t va = 0;
	if (kmem_alloc(kernel_map, &va, size, KMA_KOBJECT | KMA_DATA | KMA_ZERO,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) return VCP_ERR_NOMEM;
	for (uint32_t p = 0; p < count; ++p) {
		uint64_t pa = kvtophys(va + (vm_offset_t)p * VCP_PAGE_4K);
		if (!pa || pa >= VCP_DATA_PA_MAX_35BIT || (pa & (VCP_PAGE_4K - 1u))) {
			kmem_free(kernel_map, va, size);
			return VCP_ERR_RANGE;
		}
		pas[p] = pa;
	}
	FlushPoC_DcacheRegion(va, (unsigned)size);
	__asm__ volatile ("dsb sy" ::: "memory");
	*kva = va;
	return VCP_OK;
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

static uint8_t gM2csStrip[120u * 64u];

static uint32_t
vcp_m2cs_take(const uint8_t *raw, uint32_t *pos, uint32_t end, uint32_t bits)
{
	uint32_t cursor = *pos;
	if (cursor + bits > end) {
		*pos = end + 1u;
		return 0u;
	}
	*pos = cursor + bits;
	uint32_t b = cursor >> 3;
	uint32_t pair = (uint32_t)raw[b ^ 15u] << 8;
	uint32_t offset = cursor & 7u;
	if (offset + bits > 8u) pair |= raw[(b + 1u) ^ 15u];
	return (pair >> (16u - offset - bits)) & ((1u << bits) - 1u);
}

static int
vcp_m2cs_delta(const uint8_t *raw, uint32_t *pos, uint32_t end, uint32_t k)
{
	uint32_t q = 0u;
	while (q < k + 7u && vcp_m2cs_take(raw, pos, end, 1u)) ++q;
	if (!q) {
		int m = (int)vcp_m2cs_take(raw, pos, end, k - 1u);
		return (m && vcp_m2cs_take(raw, pos, end, 1u)) ? -m : m;
	}
	uint32_t rest = (q == k + 7u) ? (k >= 4u ? 7u : 8u) : k;
	uint32_t n = (q << k) + vcp_m2cs_take(raw, pos, end, rest);
	int mag = (int)(n >> 1);
	return (n & 1u) ? -mag : mag;
}

static uint32_t
vcp_m2cs_comp(const uint8_t *raw, uint8_t *dst64, uint32_t pos, uint32_t end,
    uint32_t base, uint32_t step)
{
	uint32_t k = 1u + vcp_m2cs_take(raw, &pos, end, 3u);
	int seed = (int)vcp_m2cs_take(raw, &pos, end, 8u);
	uint32_t a = 0u, b = 0u, c = 0u, d = 0u;
	uint32_t width = 16u / step;
	for (uint32_t row = 0u; row < 4u; ++row) {
		int upperRight = 0, right = 0;
		for (uint32_t j = 0u; j < width; ++j) {
			uint32_t prev = (step == 1u) ? d : b;
			int up = (int)(prev >> 24);
			int value = seed;
			if (k != 8u && (row || j)) {
				int pred = row ? up : right;
				if (row && j) {
					int low = up < right ? up : right;
					int high = up + right - low;
					int corner = upperRight;
					if (j + 1u < width && (corner < low || corner > high))
						corner = (int)((prev >> 16) & 255u);
					pred = corner < low ? low : (corner > high ? high : up + right - corner);
				}
				value = (pred + vcp_m2cs_delta(raw, &pos, end, k)) & 255;
			}
			dst64[base + row * 16u + (width - 1u - j) * step] = (uint8_t)value;
			upperRight = up;
			right = value;
			d = (d << 8) | (c >> 24);
			c = (c << 8) | (b >> 24);
			b = (b << 8) | (a >> 24);
			a = (a << 8) | (uint32_t)value;
		}
	}
	return pos;
}

static uint32_t
vcp_m2cs_expand_blk(const uint8_t *raw, uint8_t *dst64, uint32_t idx)
{
	bool chroma = idx >= 32640u;
	uint32_t table = chroma ? 3141760u : 3133440u;
	uint32_t n = chroma ? (idx - 32640u) : idx;
	uint32_t code = (uint32_t)raw[table + n / 4u] >> ((n & 2u) * 2u);
	uint32_t first = 16u + 16u * (code & 3u);
	uint32_t len = (idx & 1u) ? (16u + 16u * ((code >> 2u) & 3u)) : first;
	uint32_t src = (idx / 2u) * 128u + ((idx & 1u) ? first : 0u);
	if (len == 64u) {
		memcpy(dst64, raw + src, 64u);
		return 0u;
	}
	uint32_t bit = src * 8u, end = bit + len * 8u;
	if (chroma) bit = vcp_m2cs_comp(raw, dst64, bit, end, 1u, 2u);
	bit = vcp_m2cs_comp(raw, dst64, bit, end, 0u, chroma ? 2u : 1u);
	return bit > end ? 1u : 0u;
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
		gVcpCtx.ops.sleep_ms = xnu_vcp_sleep_ms;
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
	if (gVcpBinPtr != NULL && gVcpBinLen > 0u) {
		const uint8_t *bptr = gVcpBinPtr;
		size_t blen = gVcpBinLen;
		lck_mtx_unlock(&gVcpLock);
		user_ssize_t boff = uio_offset(uio);
		if (boff < 0 || (size_t)boff >= blen) {
			return 0;
		}
		uint8_t chunk[2048];
		while (uio_resid(uio) > 0) {
			user_ssize_t cur = uio_offset(uio);
			if (cur < 0 || (size_t)cur >= blen) break;
			size_t avail = blen - (size_t)cur;
			user_ssize_t res = uio_resid(uio);
			size_t n = (res > 0 && (size_t)res < avail) ? (size_t)res : avail;
			if (n > sizeof(chunk)) n = sizeof(chunk);
			lck_mtx_lock(&gVcpLock);
			if (gVcpBinPtr != bptr || gVcpBinLen != blen) {
				lck_mtx_unlock(&gVcpLock);
				return EIO;
			}
			memcpy(chunk, bptr + (size_t)cur, n);
			lck_mtx_unlock(&gVcpLock);
			int err = uiomove((char *)chunk, (int)n, uio);
			if (err != 0) return err;
		}
		return 0;
	}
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

/* Explicit test-device reboot via /dev/hakios-vcp (root, 0600).
 * xaga DT watchdog@1c007000/reboot-mode: offset 0x24 mask 0xf,
 * mode-bootloader 3. Reset the SoC, never resume LK with live mappings.
 * Neither loader_return() nor its quarantine checks are changed. */
extern int sync_internal(void);
extern void hakios_mt6895_ufs_twoblock_stop(void);
extern void hakios_mt6895_headset_stop(void);
extern void hakios_mali610_stop(void);
extern void hakios_mt6895_usb_quiesce(void);

static int
xaga_reboot_bootloader(void)
{
	vm_offset_t win = ml_io_map_unmappable(0x1c004000ull, 0x4000u, VCP_WIMG_IO);
	if (!win) return ENOMEM;
	volatile uint32_t *rgu = (volatile uint32_t *)(win + 0x3000u);
	uint32_t old = rgu[0x24u / 4u];
	if (old == 0xffffffffu) {
		ml_io_unmap(win, 0x4000u);
		return EIO;
	}
	(void)sync_internal();
	hakios_mt6895_headset_stop();
	hakios_mali610_stop();
	hakios_mt6895_ufs_twoblock_stop();
	hakios_mt6895_usb_quiesce();
	old = rgu[0x24u / 4u];
	if (old == 0xffffffffu) goto failed;
	rgu[0x24u / 4u] = (old & ~0xfu) | 3u;
	__asm__ volatile ("dsb sy" ::: "memory");
	if ((rgu[0x24u / 4u] & 0xfu) != 3u) goto failed;
	(void)xnu_vcp_smc4(NULL, 0x84000009u, 0, 0, 0, NULL); /* PSCI SYSTEM_RESET */
	/* If PSCI returns, use the MT6895 Linux mtk_wdt_restart sequence.
	 * No counter is armed. Do not change the watchdog timeout. */
	uint32_t mode = rgu[0];
	if (mode != 0xffffffffu) {
		rgu[0] = (mode & ~8u) | 0x22000000u;
		__asm__ volatile ("dsb sy" ::: "memory");
		for (unsigned i = 0; i < 20; i++) {
			rgu[0x14u / 4u] = 0x1209u;
			__asm__ volatile ("dsb sy" ::: "memory");
			delay(5000);
		}
	}
failed:
	ml_io_unmap(win, 0x4000u);
	return EIO;
}

static void
vcp_stream_close_locked(bool *was_open_out, int *deinit_out, int *stop_out)
{
	bool was_open = gVcpCtx.persistent_open;
	int deinit_rc = VCP_OK, stop_rc = VCP_OK;

	if (was_open && gVcpCtx.codec_session_open && gDataKva[0]) {
		deinit_rc = vcp_p2a_deinit_live(&gVcpCtx, 2000u, (const void *)gDataKva[0],
		    gVcpCtx.regions[0].payload_bytes, gD8WorkPagePas, VCP_D8_WORK_PAGES);
		printf("vcp: stream-close deinit rc=%d\n", deinit_rc);
	}
	if (deinit_rc == VCP_OK)
		stop_rc = vcp_p1a_stop_persistent_cold(&gVcpCtx);
	if (deinit_rc == VCP_OK && stop_rc == VCP_OK) {
		vcp_log_ro_diag();
		vcp_release_buffers_locked();
	}
	if (was_open_out) *was_open_out = was_open;
	if (deinit_out) *deinit_out = deinit_rc;
	if (stop_out) *stop_out = stop_rc;
}

static int
vcp_stream_submit_locked(const uint8_t *au, uint32_t len)
{
	uint32_t bs_bytes = gVcpCtx.bs_pages * VCP_PAGE_4K;
	if (!au || len == 0u || len > bs_bytes)
		return VCP_ERR_BAD_ARG;
	if (!gVcpCtx.persistent_open || !gVcpCtx.codec_session_open || !gIdrKva)
		return VCP_ERR_NOT_READY;
	memset((void *)gIdrKva, 0, bs_bytes);
	memcpy((void *)gIdrKva, au, len);
	FlushPoC_DcacheRegion(gIdrKva, bs_bytes);
	__asm__ volatile ("dsb sy" ::: "memory");
	return vcp_p2a_submit_one_au_live(&gVcpCtx, 4000u, len, gD8WorkPagePas, VCP_D8_WORK_PAGES);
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
	gVcpBinPtr = NULL;
	gVcpBinLen = 0u;

	if (strncmp(cmd, "read-fb", 7) == 0 && cmd[7] >= '0' && cmd[7] <= '9' && cmd[8] == '\0') {
		unsigned f = (unsigned)(cmd[7] - '0');
		uint32_t stride_b = (gVcpCtx.fb_pages_per_buf ? gVcpCtx.fb_pages_per_buf : 2u) * VCP_PAGE_4K;
		uint32_t vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : stride_b;
		if (!gVcpCtx.fb_sampled || !gVcpCtx.fb_probe || !gVcpCtx.p2a.idr.retired ||
		    gVcpCtx.dma_pending || gVcpCtx.engine_held || !gVcpCtx.fb_changed[f] || vis_b > stride_b) {
			lck_mtx_unlock(&gVcpLock);
			return ENOENT;
		}
		gVcpBinPtr = gVcpCtx.fb_probe + (size_t)stride_b * f;
		gVcpBinLen = vis_b;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}

	if (strcmp(cmd, "reboot-bootloader") == 0) {
		int rc = xaga_reboot_bootloader();
		lck_mtx_unlock(&gVcpLock);
		return rc;
	}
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
	if (strcmp(cmd, "diag-work") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		size_t pos = 0;
		for (uint32_t i = 0; i < p->c005_t0_count && i < VCP_P2A_MAX_D8_SLOTS; i++) {
			if (sizeof(gVcpReplyBuf) - pos < 16u) break;
			int len = snprintf(gVcpReplyBuf + pos, sizeof(gVcpReplyBuf) - pos,
			    "%u%c%x ", (unsigned)p->d8_slot_type[i],
			    p->d8_slot_active[i] ? '+' : '-', p->d8_slot_bytes[i]);
			if (len <= 0 || (size_t)len >= sizeof(gVcpReplyBuf) - pos) break;
			pos += (size_t)len;
		}
		gVcpReplyBuf[pos++] = '\n';
		gVcpReplyBuf[pos] = 0;
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	/* Same six OVL blocks and primary layers as MiniIOMobileFramebuffer.
	 * Read only on explicit diagnostic request while the panel is active.
	 * Report raw low words, never infer a physical address or MMU mode. */
	if (strcmp(cmd, "diag-ovl") == 0) {
		static const uint32_t base[] = {0x14002000, 0x14402000, 0x14003000,
		    0x14004000, 0x14403000, 0x14404000};
		size_t pos = 0;
		for (unsigned i = 0; i < 6; ++i) {
			vm_offset_t win = ml_io_map_unmappable(base[i] & ~0x3fffu, 0x4000u, VCP_WIMG_IO);
			if (!win) break;
			const volatile uint32_t *reg = (const volatile uint32_t *)(win + (base[i] & 0x3fffu));
			uint32_t src = reg[0x2c/4];
			pos += snprintf(gVcpReplyBuf + pos, sizeof(gVcpReplyBuf) - pos,
			    "ovl=%x src=%x", base[i], src);
			for (unsigned l = 0; l < 4; ++l) {
				if (!(src & (1u << l))) continue;
				unsigned step = 8 * l;
				uint32_t addr = reg[0xf40/4 + step], size = reg[0x38/4 + step];
				uint32_t pitch = reg[0x44/4 + step];
				if (pos + 64 < sizeof(gVcpReplyBuf))
					pos += snprintf(gVcpReplyBuf + pos, sizeof(gVcpReplyBuf) - pos,
					    " l%u=%x,%x,%x", l, addr, size, pitch);
			}
			uint32_t end = reg[0x2c/4];
			__asm__ volatile ("dsb sy" ::: "memory");
			ml_io_unmap(win, 0x4000u);
			if (pos + 64 >= sizeof(gVcpReplyBuf)) break;
			pos += snprintf(gVcpReplyBuf + pos, sizeof(gVcpReplyBuf) - pos, " end=%x\n", end);
		}
		if (!pos) snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "ovl unavailable\n");
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-param") == 0) {
		/* Slot 7 is the initial frame-size ACK. Slots 8..17 follow SET_FB. */
		size_t n = 0;
		for (unsigned k = 0; k <= VCP_IDR_FB_COUNT && n + 96 < sizeof(gVcpReplyBuf); ++k) {
			const uint8_t *msg = (const uint8_t *)gVcpCtx.p2a.idr.stage_text[7u + k];
			n += snprintf(gVcpReplyBuf + n, sizeof(gVcpReplyBuf) - n, "param%u=", k);
			for (unsigned j = 0; j < 80 && msg[j]; ++j)
				gVcpReplyBuf[n++] = msg[j] >= 32 && msg[j] < 127 ? (char)msg[j] : '.';
			gVcpReplyBuf[n++] = '\n';
		}
		gVcpReplyBuf[n] = 0;
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-rings") == 0) {
        const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
        const struct vcp_ring_snapshot *s = p->idr.pending;
        const struct vcp_ring_snapshot *d = &p->idr.final_rings[2];
        const struct vcp_ring_snapshot *fr = &p->idr.final_rings[1];
        const uint64_t *entry = p->idr.display_entry;
        snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
            "start sent=%u ack=%u un=%#x put_seen=%u put_sent=%u (rd,wr,n,owners,faults) bs=(%u,%u,%u,%#x,%#x) "
            "free=(%u,%u,%u,%#x,%#x) display=(%u,%u,%u,%#x,%#x)\n"
            "async_free=(%u,%u,%u,%#x,%#x) async_display=(%u,%u,%u,%#x,%#x) fb_base=%#llx entry=%#llx/%#llx/%#llx/%#llx/%#llx/%#llx\n",
            p->idr.sent ? 1u : 0u, p->idr.acked ? 1u : 0u, p->unexpected_msg_id,
            p->idr.put_seen, p->idr.put_sent,
            s[0].rd,s[0].wr,s[0].count,s[0].owners,s[0].faults,
            s[1].rd,s[1].wr,s[1].count,s[1].owners,s[1].faults,
            s[2].rd,s[2].wr,s[2].count,s[2].owners,s[2].faults,
            fr->rd,fr->wr,fr->count,fr->owners,fr->faults,
            d->rd,d->wr,d->count,d->owners,d->faults,p->idr.fb_iova,
            entry[0],entry[1],entry[2],entry[3],entry[4],entry[5]);
        size_t used = strlen(gVcpReplyBuf);
        for (unsigned k = 0; k < 7 && used + 90 < sizeof(gVcpReplyBuf); ++k) {
            const uint8_t *sram = (const uint8_t *)p->idr.stage_text[k];
            used += snprintf(gVcpReplyBuf + used, sizeof(gVcpReplyBuf) - used, "fw%u=", k);
            for (unsigned b = 0; b < 80 && sram[b]; ++b)
                gVcpReplyBuf[used++] = sram[b] >= 32 && sram[b] < 127 ? (char)sram[b] : '.';
            gVcpReplyBuf[used++] = '\n';
            gVcpReplyBuf[used] = 0;
        }
        gVcpReplyCustom = true;
        lck_mtx_unlock(&gVcpLock);
        return 0;
    }
	if (strcmp(cmd, "diag-translation") == 0) {
		const struct vcp_idr_result *r = &gVcpCtx.p2a.idr;
		const uint32_t *m = r->ns_meta;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "ube_pre=%u pre_us=%u early=%u pending=%u\n"
		    "ns_complete=%u ns_verified=%u ns_timeout=%u retire_d8=%u post(seen,empty,present,unknown)=(%#x,%#x,%#x,%#x) table0 ns_walk=%u equal=%u meta_diff=%u bad=%#llx us=%u samples=%#x match=%#x empty=%#x unknown=%#x meta(d7,sps/au,fb,ube,hw,d8)="
		    "%x/%x %x/%x %x/%x %x/%x %x/%x %x/%x\n",
		    r->ube_pre_pages, r->ube_pre_us, r->ns_early, r->ns_walk - r->ns_early,
		    r->ns_complete ? 1u : 0u, r->ns_verified ? 1u : 0u, r->ns_timeout ? 1u : 0u,
		    r->retired_work, r->post_seen, r->post_empty, r->post_present, r->post_unknown,
		    r->ns_walk, r->ns_equal, r->ns_different, (unsigned long long)r->ns_bad, r->ns_us,
		    r->translated, r->ns_match, r->ns_empty, r->ns_unknown,
		    m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],m[10],m[11]);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
    if (strcmp(cmd, "diag-lat") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		const struct vcp_idr_result *r = &p->idr;
		uint32_t hw = 0, live = 0, pages = 0;
		uint64_t mask = 0;
		for (uint32_t i = 0; i < p->c005_t0_count && i < VCP_P2A_MAX_D8_SLOTS; i++) {
			if (p->d8_slot_type[i] != VCP_VDEC_MEM_TYPE_HW) continue;
			hw++;
			if (i < 64u) mask |= 1ull << i;
			if (p->d8_slot_active[i]) {
				live++;
				pages += (p->d8_slot_bytes[i] + VCP_PAGE_4K - 1u) / VCP_PAGE_4K;
			}
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "lat stg=%u rc=%d dma_pending=%#x base=%#llx seen=%u valid=%u walk_rc=%d "
		    "walk(au,ube,d8)=(%u,%u,%u) bad=%#llx hw(total,live,pages)=(%u,%u,%u) "
		    "hw_mask=%#llx vde_attempt=%u fb=%#llx fb_sync=(%#llx,%#llx) "
		    "d0hw(slots,pages,walk,rc,retired)=(%u,%u,%u,%d,%u) "
		    "ap(tables,leaves,expected)=(%u,%u,%u) sps(iova,checked,rc,retired)=(%#llx,%u,%d,%u)\n",
		    p->stage, p->rc, gVcpCtx.dma_pending, (unsigned long long)r->iova, r->lat_seen ? 1u : 0u,
		    r->lat_valid ? 1u : 0u, r->lat_rc, r->lat_walked[0], r->lat_walked[1],
		    r->lat_walked[2], (unsigned long long)r->lat_bad_iova, hw, live, pages,
		    (unsigned long long)mask, gVcpCtx.vde_pwr.attempted ? 1u : 0u,
		    (unsigned long long)r->fb_iova, (unsigned long long)r->fb_map.r0,
		    (unsigned long long)r->fb_unmap.r0, p->hw_slots,
		    p->hw_pages, p->hw_walked, p->hw_rc, p->hw_retired ? 1u : 0u, r->ap_tables, r->ap_leaves, r->ap_expected, (unsigned long long)p->sps_iova,
		    p->sps_checked ? 1u : 0u, p->sps_sync, p->sps_retired ? 1u : 0u);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-async") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		const struct vcp_idr_result *r = &p->idr;
		const struct vcp_idr_rings *a = &r->before, *b = &r->at_ack, *c = &r->last;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "async stg=%u rc=%d count10=%u/%u/%d blocked_before=%u wait_us=%u un=%#x\n"
		    "timeline_us async=%u core_stop=%u drain=%u ack=%u put=%u deinit=%u\n"
		    "input=%u checked=%u drain=%u/%u/%d drain_us=%u pre_drain=(%u,%u,%u,%#x,%u,%u,%#x,%u)\n"
		    "rings(rd,wr,bs,tags,free,display,err,blocked) pre=(%u,%u,%u,%#x,%u,%u,%#x,%u) "
		    "ack=(%u,%u,%u,%#x,%u,%u,%#x,%u) last=(%u,%u,%u,%#x,%u,%u,%#x,%u)\n"
		    "samples=%u pc=(%#x,%#x,%#x,%#x) h1=(%#x,%#x,%#x,%#x)\n",
		    p->stage, p->rc, r->count_sent ? 1u : 0u, r->count_acked ? 1u : 0u,
		    r->count_status, r->blocked_before, r->wait_us, p->unexpected_msg_id,
		    r->async_start_us, r->core_stop_us, r->drain_sent ? r->async_start_us + r->drain_us : 0u,
		    r->drain_ack_us, r->put_us, r->deinit_us,
		    r->input_bytes, r->drain_checked ? 1u : 0u, r->drain_sent ? 1u : 0u,
		    r->drain_acked ? 1u : 0u, r->drain_status, r->drain_us,
		    r->pre_drain.rd, r->pre_drain.wr, r->pre_drain.bs, r->pre_drain.tags,
		    r->pre_drain.free_fb, r->pre_drain.display, r->pre_drain.err, r->pre_drain.blocked,
		    a->rd, a->wr, a->bs, a->tags, a->free_fb, a->display, a->err, a->blocked,
		    b->rd, b->wr, b->bs, b->tags, b->free_fb, b->display, b->err, b->blocked,
		    c->rd, c->wr, c->bs, c->tags, c->free_fb, c->display, c->err, c->blocked,
		    r->samples, r->pc[0], r->pc[1], r->pc[2], r->pc[3],
		    r->h1[0], r->h1[1], r->h1[2], r->h1[3]);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-idr") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		const struct vcp_idr_result *r = &p->idr;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "idr stg=%u rc=%d sent=%u ack=%u status=%d un=%#x res=%#x err=%#x "
		    "indrv=%u post=%u fb_sent=%u fb_acked=%u fb_status=%d "
		    "bs_free=%u fb_free=%u fb_display=%u pages=%u sync=%d retired=%u "
		    "map=(%#llx,%#llx,%#llx) unmap=%#llx vde_attempt=%u\n",
		    p->stage, p->rc, r->sent ? 1u : 0u, r->acked ? 1u : 0u, r->status,
		    p->unexpected_msg_id, r->result, r->error_map,
		    p->vsi_input_driven, p->vsi_post_input_driven, r->fb_sent, r->fb_acked,
		    r->fb_status, r->bs_free, r->fb_free,
		    r->fb_display, r->pages, r->sync_rc, r->retired ? 1u : 0u,
		    (unsigned long long)r->map.r0, (unsigned long long)r->map.r1,
		    (unsigned long long)r->map.r2, (unsigned long long)r->unmap.r0,
		    gVcpCtx.vde_pwr.attempted ? 1u : 0u);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-ube") == 0) {
		const struct vcp_p2a_init_res *p = &gVcpCtx.p2a;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "ube pages=%u l2=%u active=%u sync_attempt=%u sync_rc=%d map=(%#llx,%#llx,%#llx) "
		    "retired=%u unmap=%#llx vde_attempt=%u stg=%u rc=%d un=%#x\n",
		    p->ube_pages, p->ube_l2_used, p->ube_active ? 1u : 0u, p->ube_sync_attempted ? 1u : 0u, p->ube_sync_rc,
		    (unsigned long long)p->ube_map.r0, (unsigned long long)p->ube_map.r1,
		    (unsigned long long)p->ube_map.r2, p->ube_retired ? 1u : 0u,
		    (unsigned long long)p->ube_unmap.r0, gVcpCtx.vde_pwr.attempted ? 1u : 0u,
		    p->stage, p->rc, p->unexpected_msg_id);
		gVcpReplyCustom = true;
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
		    "pic=(%ux%u) buf=(%ux%u) y/c=(%u,%u) bd=%u dpb=%u res=%#x err=%#x fcc=%#x indrv=%u post=%u\n"
		    "lrx0=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n"
		    "lrx9=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x)\n",
		    p->do_sps_parse ? 1u : 0u, p->stage, p->rc, p->elapsed_us,
		    p->a005_ok ? 1u : 0u, p->a005_status, p->d0_mapped ? 1u : 0u,
		    (unsigned long long)p->d0_ffa7_res.r0, (unsigned long long)p->d0_ffa7_res.r1,
		    (unsigned long long)p->d0_ffa7_res.r2, (unsigned long long)p->d0_ffa7_res.r3,
		    p->a001_ok ? 1u : 0u, p->a001_status, p->deinit_ok ? 1u : 0u, p->unexpected_msg_id,
		    p->vsi_pic_w, p->vsi_pic_h, p->vsi_buf_w, p->vsi_buf_h,
		    p->vsi_y_sz, p->vsi_c_sz, p->vsi_bitdepth, p->vsi_dpb,
		    p->vsi_result, p->vsi_err_map, p->vsi_fourcc, p->vsi_input_driven, p->vsi_post_input_driven,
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
		bool repeat = gVcpCtx.lat_first.engine_reset_sent;
		const struct vcp_vde_pwr_res *first = repeat ? &gVcpCtx.lat_first : vr;
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "vde-pwr att=%u ok=%u rc=%d stp=%u us=%u unlk=%u on=(%u,%u)\n"
		    "lat_baseline=%u req=%#x sta=%#x\n"
		    "lat_break=%u ack=%#x us=%u pulse=%u post=%#x/%#x\n"
		    "late100=%#x/%#x core_cycle=%u\n"
		    "core_ufo=%#x sampled=%u pre=%#x/%#x break=%u ack=%#x us=%u pulse=%u late=%#x/%#x\n"
		    "lat_seq=%u/%u/%u/%u/%u verified=%u gated=%x\n"
		    "core_seq=%u/%u/%u/%u/%u verified=%u gated=%x\n"
		    "pre=(cfg0=%#x,cfg16=%#x,e6c=%#x,cg0=%#x,cg1=%#x,e34=%#x,e38=%#x,ifr=%#x/%#x)\n"
		    "on=(e34=%#x,e38=%#x,ifr=%#x/%#x,cg1=%#x,cfg16=%#x) cg0=(%#x,%#x,%#x) cg1=(%#x,%#x,%#x)\n"
		    "post=(e34=%#x,e38=%#x,ifr=%#x/%#x,e6c=%#x,f34=%#x,f38=%#x)\n",
		    vr->attempted ? 1u : 0u, vr->ok ? 1u : 0u, vr->rc, vr->step,
		    vr->elapsed_us, vr->unlocked_spm ? 1u : 0u,
		    vr->vde0_on ? 1u : 0u, vr->vde1_on ? 1u : 0u,
		    first->engine_sampled ? 1u : 0u, first->engine_req, first->engine_sta,
		    first->engine_requested ? 1u : 0u, first->engine_ack, first->engine_us,
		    first->engine_reset_sent ? 1u : 0u, first->engine_after_req, first->engine_after_sta,
		    first->engine_late_req, first->engine_late_sta, repeat ? 1u : 0u,
		    repeat ? vr->core_ufo : 0u, repeat && vr->engine_sampled ? 1u : 0u,
		    repeat ? vr->engine_req : 0u, repeat ? vr->engine_sta : 0u, repeat && vr->engine_requested ? 1u : 0u,
		    repeat ? vr->engine_ack : 0u, repeat ? vr->engine_us : 0u, repeat && vr->engine_reset_sent ? 1u : 0u,
		    repeat ? vr->engine_late_req : 0u, repeat ? vr->engine_late_sta : 0u,
		    first->cken[0],first->cken[1],first->cken[2],first->cken[3],first->cken[4],
		    first->cken_ok ? 1u : 0u, first->shared[2],
		    repeat ? vr->cken[0] : 0u, repeat ? vr->cken[1] : 0u, repeat ? vr->cken[2] : 0u,
		    repeat ? vr->cken[3] : 0u, repeat ? vr->cken[4] : 0u,
		    repeat && vr->cken_ok ? 1u : 0u, repeat ? vr->shared[2] : 0u,
		    vr->spm_cfg_pre, vr->cfg16_pre, vr->e6c_pre, vr->cg0_pre, vr->cg1_pre,
		    vr->pre_e34, vr->pre_e38, vr->pre_ifr0, vr->pre_ifr1,
		    vr->on_e34, vr->on_e38, vr->on_ifr0, vr->on_ifr1, vr->cg1_on, vr->cfg16_on,
		    vr->on_vde0_cg_core, vr->on_vde0_cg_larb, vr->on_vde0_cg_lat,
		    vr->on_vde1_cg_core, vr->on_vde1_cg_larb, vr->on_vde1_cg_lat,
		    vr->post_e34, vr->post_e38, vr->post_ifr0, vr->post_ifr1,
		    vr->post_e6c, vr->post_f34, vr->post_f38);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-disp-iommu-ro") == 0) {
			uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
			uint32_t cg0 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
			uint32_t cg1 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG1_STA_OFF);
			if (!vcp_spm_mminfra_is_on(e6c) || !vcp_bclk_is_on(cg0)) {
				snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
				    "disp-iommu-ro refused e6c=%#x cg0=%#x cg1=%#x\n", e6c, cg0, cg1);
			} else {
				uint32_t mdp_pt = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
				uint32_t mdp_misc = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL);
				uint32_t mdp_ctrl = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL);
				uint32_t mdp_ivrp = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR);
				uint32_t mdp_fst0 = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST0);
				uint32_t mdp_fst1 = xnu_vcp_mmio_rd(NULL, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST1);
				vm_offset_t kva = ml_io_map_unmappable((vm_offset_t)0x1e802000ull,
				    0x1000u, VCP_WIMG_IO);
				if (kva == 0) {
					snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "disp-iommu-ro map failed\n");
				} else {
					const volatile uint32_t *d = (const volatile uint32_t *)kva;
					uint32_t disp_pt = d[MDP_MMU_PT_BASE >> 2];
					uint32_t disp_misc = d[MDP_MMU_MISC_CTRL >> 2];
					uint32_t disp_ctrl = d[MDP_MMU_CTRL >> 2];
					uint32_t disp_ivrp = d[MDP_MMU_IVRP_PADDR >> 2];
					uint32_t disp_fst0 = d[MDP_MMU_FAULT_ST0 >> 2];
					uint32_t disp_fst1 = d[MDP_MMU_FAULT_ST1 >> 2];
					__asm__ volatile ("dsb sy" ::: "memory");
					snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
					    "disp_iommu pt=%#x misc=%#x ctrl=%#x ivrp=%#x fst=%#x/%#x\n"
					    "mdp_iommu  pt=%#x misc=%#x ctrl=%#x ivrp=%#x fst=%#x/%#x\n"
					    "same_pt=%u active=(%u,disp=%#x,mdp=%#x) cg0=%#x cg1=%#x\n",
					    disp_pt, disp_misc, disp_ctrl, disp_ivrp, disp_fst0, disp_fst1,
					    mdp_pt, mdp_misc, mdp_ctrl, mdp_ivrp, mdp_fst0, mdp_fst1,
					    (disp_pt == mdp_pt && disp_pt != 0u) ? 1u : 0u, gDispPtSampledActive ? 1u : 0u, gDispPtWhenMdpActive, gMdpPtWhenActive, cg0, cg1);
				}
			}
			gVcpReplyCustom = true;
			lck_mtx_unlock(&gVcpLock);
			return 0;
		}
		if (strcmp(cmd, "diag-larb-ro") == 0) {
		uint32_t l0[10] = {0}; int ok = 0;
		vm_offset_t k0 = ml_io_map_unmappable((vm_offset_t)0x14021000ull, 0x1000u, VCP_WIMG_IO);
		if (k0 != 0) {
			const volatile uint32_t *p0 = (const volatile uint32_t *)k0;
			for (uint32_t i = 0; i < 10u; i++) l0[i] = p0[224u + i];
			__asm__ volatile ("dsb sy" ::: "memory"); ok = 1;
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "larb0_ok=%d l0=[%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x]\n"
		    "vde_larb_ok=%u l4=[%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x]\n"
		    "l5=[%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x]\n", ok,
		    l0[0],l0[1],l0[2],l0[3],l0[4],l0[5],l0[6],l0[7],l0[8],l0[9],
		    gLarbSampledActive ? 1u : 0u,
		    gLarb4Nsc[0],gLarb4Nsc[1],gLarb4Nsc[2],gLarb4Nsc[3],gLarb4Nsc[4],gLarb4Nsc[5],
		    gLarb4Nsc[6],gLarb4Nsc[7],gLarb4Nsc[8],gLarb4Nsc[9],gLarb4Nsc[10],gLarb4Nsc[11],
		    gLarb5Nsc[0],gLarb5Nsc[1],gLarb5Nsc[2],gLarb5Nsc[3],gLarb5Nsc[4],gLarb5Nsc[5],gLarb5Nsc[6],gLarb5Nsc[7]);
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-disp-sec-init") == 0) {
		uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		uint32_t cg0 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
		int byp = 0;
		vm_offset_t k0 = ml_io_map_unmappable((vm_offset_t)0x14021000ull, 0x1000u, VCP_WIMG_IO);
		vm_offset_t kd = ml_io_map_unmappable((vm_offset_t)0x1e802000ull, 0x1000u, VCP_WIMG_IO);
		if (k0 != 0) {
			const volatile uint32_t *p0 = (const volatile uint32_t *)k0;
			uint32_t m = (p0[226]|p0[227]|p0[228]|p0[231]|p0[232]|p0[233]) & 1u;
			__asm__ volatile ("dsb sy" ::: "memory"); byp = (m == 0u);
		}
		if (!vcp_spm_mminfra_is_on(e6c) || !vcp_bclk_is_on(cg0) || !byp || !kd) {
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
			    "disp-sec-init refused e6c=%#x cg0=%#x byp=%d\n", e6c, cg0, byp);
		} else {
			const volatile uint32_t *d = (const volatile uint32_t *)kd;
			uint32_t pt_pre = d[MDP_MMU_PT_BASE>>2], f0_pre = d[MDP_MMU_FAULT_ST0>>2];
			struct vcp_smc_res r_init = {0}, r_irq = {0};
			int64_t rc1 = xnu_vcp_smc4(NULL, VCP_SMC_IOMMU_SEC_CTRL, 0x00400ull, 0ull, 0ull, &r_init);
			int64_t rc2 = xnu_vcp_smc4(NULL, VCP_SMC_IOMMU_SEC_CTRL, 0x00401ull, 0ull, 0ull, &r_irq);
			__asm__ volatile ("dsb sy" ::: "memory");
			uint32_t pt_post = d[MDP_MMU_PT_BASE>>2], f0_post = d[MDP_MMU_FAULT_ST0>>2], f1_post = d[MDP_MMU_FAULT_ST1>>2];
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
			    "disp-sec-init byp=1 init=(%lld,%#llx,%#llx) irq0=(%lld,%#llx,%#llx) "
			    "pt=%#x->%#x fst=%#x->%#x/%#x\n",
			    (long long)rc1, (unsigned long long)r_init.r0, (unsigned long long)r_init.r1,
			    (long long)rc2, (unsigned long long)r_irq.r0, (unsigned long long)r_irq.r1,
			    pt_pre, pt_post, f0_pre, f0_post, f1_post);
		}
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-ubepair") == 0) {
		if (!gVcpCtx.lat_sampled || !gVcpCtx.fb_sampled || !gVcpCtx.p2a.idr.retired ||
		    gVcpCtx.engine_held || gVcpCtx.dma_pending || !gUbeKva || !gIdrKva) {
			lck_mtx_unlock(&gVcpLock); return VCP_ERR_NOT_READY;
		}
		uint8_t *bs = (uint8_t *)gIdrKva;
		xnu_vcp_dcache_clean(NULL, bs, VCP_DISP_AU_BYTES);
		xnu_vcp_dcache_clean(NULL, (void *)gUbeKva, sizeof(gVcpCtx.lat_prefix));
		bool same = !memcmp(bs, kVcpH264SpsPps64, sizeof(kVcpH264SpsPps64)) &&
		    !memcmp(bs+sizeof(kVcpH264SpsPps64), kVcpDispSlice, sizeof(kVcpDispSlice));
		unsigned n = snprintf(gVcpReplyBuf,sizeof(gVcpReplyBuf),"au_match=%u",same ? 1u : 0u);
		static const char hex[] = "0123456789abcdef";
		for (unsigned j=0;j<2;++j) {
			const uint8_t *p = j ? (const uint8_t *)gUbeKva : gVcpCtx.lat_prefix;
			gVcpReplyBuf[n++] = ' ';
			for (unsigned i=0;i<sizeof(gVcpCtx.lat_prefix);++i) {
				gVcpReplyBuf[n++] = hex[p[i]>>4];
				gVcpReplyBuf[n++] = hex[p[i]&15];
			}
		}
		gVcpReplyBuf[n]=0;
		gVcpReplyCustom=true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-pixels") == 0) {
		unsigned n = snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "verified=%u sampled=%u changed/tail", gVcpCtx.fb_verified,
		    gVcpCtx.fb_sampled ? 1u : 0u);
		for (unsigned f = 0; f < 10u && n < sizeof(gVcpReplyBuf); ++f)
			n += snprintf(gVcpReplyBuf+n, sizeof(gVcpReplyBuf)-n, " %u/%u",
			    gVcpCtx.fb_changed[f], gVcpCtx.fb_tail[f]);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-fbhash") == 0) {
		static uint32_t kCrcTbl[256];
		static bool kCrcReady;
		if (!kCrcReady) {
			for (uint32_t i = 0; i < 256u; ++i) {
				uint32_t c = i;
				for (unsigned b = 0; b < 8u; ++b)
					c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
				kCrcTbl[i] = c;
			}
			kCrcReady = true;
		}
		if (!gVcpCtx.fb_sampled || !gVcpCtx.fb_probe || !gVcpCtx.p2a.idr.retired ||
		    gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "fbhash unavail\n");
			gVcpReplyCustom = true;
			lck_mtx_unlock(&gVcpLock);
			return 0;
		}
		uint32_t stride_b = (gVcpCtx.fb_pages_per_buf ? gVcpCtx.fb_pages_per_buf : 2u) * VCP_PAGE_4K;
		uint32_t vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : 6144u;
		uint32_t bw = gVcpCtx.p2a.vsi_buf_w, bh = gVcpCtx.p2a.vsi_buf_h;
		uint32_t cw = gVcpCtx.p2a.vsi_pic_w;
		uint32_t bd = gVcpCtx.p2a.vsi_bitdepth ? gVcpCtx.p2a.vsi_bitdepth : 8u;
		uint32_t fcc = gVcpCtx.p2a.vsi_fourcc;
		uint32_t ch = (cw == 1920u) ? 1080u : ((cw == 1280u) ? 720u : ((cw == 320u) ? 180u : gVcpCtx.p2a.vsi_pic_h));
		bool is10 = (bd == 10u);
		bool can_m2cs = (!is10 && fcc == 0x5343324du && bw == 1920u && bh == 1088u &&
		    cw == 1920u && ch == 1080u && vis_b >= 3146048u);
		bool can_detile = (!is10 && !can_m2cs && bw >= cw && bh >= ch && cw >= 16u && ch >= 2u &&
		    (bw & 15u) == 0u && (cw & 15u) == 0u && (ch & 1u) == 0u &&
		    (uint64_t)bw * bh + (uint64_t)bw * (bh / 2u) <= vis_b);
		bool can_detile10 = (is10 && bw >= cw && bh >= ch && cw >= 16u && ch >= 2u &&
		    (bw & 15u) == 0u && (cw & 15u) == 0u && (ch & 1u) == 0u &&
		    ((uint64_t)bw * bh * 15u) / 8u <= vis_b);
		size_t n = (size_t)snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "fbhash codec=%u bd=%u fcc=%#x pic=%ux%u buf=%ux%u vis=%u y/c=(%u,%u) crop=%ux%u detile=%u\n",
		    gVcpCtx.codec_id ? gVcpCtx.codec_id : 1u, bd, fcc,
		    gVcpCtx.p2a.vsi_pic_w, gVcpCtx.p2a.vsi_pic_h, bw, bh, vis_b,
		    gVcpCtx.p2a.vsi_y_sz, gVcpCtx.p2a.vsi_c_sz, cw, ch,
		    can_m2cs ? 2u : (can_detile ? 1u : (can_detile10 ? 10u : 0u)));
		for (unsigned f = 0; f < 10u && n + 100u < sizeof(gVcpReplyBuf); ++f) {
			if (!gVcpCtx.fb_changed[f]) continue;
			const uint8_t *d = gVcpCtx.fb_probe + (size_t)stride_b * f;
			uint32_t c_all = 0xffffffffu, c_y = 0xffffffffu, c_u = 0xffffffffu, c_v = 0xffffffffu;
			if (can_m2cs) {
				uint32_t m2_err = 0u;
				for (uint32_t s = 0u; s < ch / 4u; ++s) {
					uint32_t ty = s >> 3, sub = s & 7u;
					for (uint32_t tx = 0u; tx < 120u; ++tx) {
						uint32_t idx = (ty * 120u + tx) * 8u + sub;
						m2_err |= vcp_m2cs_expand_blk(d, gM2csStrip + tx * 64u, idx);
					}
					for (uint32_t r4 = 0u; r4 < 4u; ++r4) {
						for (uint32_t tx = 0u; tx < 120u; ++tx) {
							const uint8_t *p = gM2csStrip + tx * 64u + r4 * 16u;
							for (uint32_t k = 0u; k < 16u; ++k) {
								uint8_t v = p[k];
								c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
								c_y = kCrcTbl[(c_y ^ v) & 0xffu] ^ (c_y >> 8);
							}
						}
					}
				}
				for (uint32_t s = 0u; s < (ch / 2u) / 4u; ++s) {
					uint32_t ty = s >> 2, sub = s & 3u;
					for (uint32_t tx = 0u; tx < 120u; ++tx) {
						uint32_t idx = 32640u + (ty * 120u + tx) * 4u + sub;
						m2_err |= vcp_m2cs_expand_blk(d, gM2csStrip + tx * 64u, idx);
					}
					for (uint32_t r4 = 0u; r4 < 4u; ++r4) {
						for (uint32_t tx = 0u; tx < 120u; ++tx) {
							const uint8_t *p = gM2csStrip + tx * 64u + r4 * 16u;
							for (uint32_t k = 0u; k < 16u; k += 2u) {
								uint8_t v = p[k];
								c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
								c_u = kCrcTbl[(c_u ^ v) & 0xffu] ^ (c_u >> 8);
							}
						}
					}
				}
				for (uint32_t s = 0u; s < (ch / 2u) / 4u; ++s) {
					uint32_t ty = s >> 2, sub = s & 3u;
					for (uint32_t tx = 0u; tx < 120u; ++tx) {
						uint32_t idx = 32640u + (ty * 120u + tx) * 4u + sub;
						m2_err |= vcp_m2cs_expand_blk(d, gM2csStrip + tx * 64u, idx);
					}
					for (uint32_t r4 = 0u; r4 < 4u; ++r4) {
						for (uint32_t tx = 0u; tx < 120u; ++tx) {
							const uint8_t *p = gM2csStrip + tx * 64u + r4 * 16u;
							for (uint32_t k = 1u; k < 16u; k += 2u) {
								uint8_t v = p[k];
								c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
								c_v = kCrcTbl[(c_v ^ v) & 0xffu] ^ (c_v >> 8);
							}
						}
					}
				}
				n += (size_t)snprintf(gVcpReplyBuf + n, sizeof(gVcpReplyBuf) - n,
				    "fb%u chg=%u tail=%u err=%u i420=%08x y=%08x u=%08x v=%08x\n",
				    f, gVcpCtx.fb_changed[f], gVcpCtx.fb_tail[f], m2_err,
				    c_all ^ 0xffffffffu, c_y ^ 0xffffffffu, c_u ^ 0xffffffffu, c_v ^ 0xffffffffu);
			} else if (can_detile) {
				uint32_t tx_cnt = bw / 16u, y_plane = bw * bh, c_tx = cw / 16u;
				for (uint32_t row = 0; row < ch; ++row) {
					uint32_t ty = row / 32u, ry = row & 31u;
					for (uint32_t tx = 0; tx < c_tx; ++tx) {
						const uint8_t *p = d + ((ty * tx_cnt + tx) * 512u) + ry * 16u;
						for (uint32_t k = 0; k < 16u; ++k) {
							uint8_t v = p[k];
							c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
							c_y = kCrcTbl[(c_y ^ v) & 0xffu] ^ (c_y >> 8);
						}
					}
				}
				for (uint32_t row = 0; row < ch / 2u; ++row) {
					uint32_t ty = row / 16u, ry = row & 15u;
					for (uint32_t tx = 0; tx < c_tx; ++tx) {
						const uint8_t *p = d + y_plane + ((ty * tx_cnt + tx) * 256u) + ry * 16u;
						for (uint32_t k = 0; k < 16u; k += 2u) {
							uint8_t v = p[k];
							c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
							c_u = kCrcTbl[(c_u ^ v) & 0xffu] ^ (c_u >> 8);
						}
					}
				}
				for (uint32_t row = 0; row < ch / 2u; ++row) {
					uint32_t ty = row / 16u, ry = row & 15u;
					for (uint32_t tx = 0; tx < c_tx; ++tx) {
						const uint8_t *p = d + y_plane + ((ty * tx_cnt + tx) * 256u) + ry * 16u;
						for (uint32_t k = 1u; k < 16u; k += 2u) {
							uint8_t v = p[k];
							c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
							c_v = kCrcTbl[(c_v ^ v) & 0xffu] ^ (c_v >> 8);
						}
					}
				}
				n += (size_t)snprintf(gVcpReplyBuf + n, sizeof(gVcpReplyBuf) - n,
				    "fb%u chg=%u tail=%u i420=%08x y=%08x u=%08x v=%08x\n",
				    f, gVcpCtx.fb_changed[f], gVcpCtx.fb_tail[f],
				    c_all ^ 0xffffffffu, c_y ^ 0xffffffffu, c_u ^ 0xffffffffu, c_v ^ 0xffffffffu);
			} else if (can_detile10) {
				/* MTST (0x5453544d): 16x32 Y (640B) / 16x16 UV (320B), each 16x4 sub-block = 80B:
				 * bytes [0..15] = col-major 2-bit LSBs (lsb_r0), bytes [16..79] = 4x16 8-bit MSBs -> P010LE. */
				uint32_t tx_cnt = bw / 16u, c_tx = cw / 16u;
				uint32_t y_plane_10 = (bw * bh * 5u) / 4u;
				uint32_t c_raw = 0xffffffffu, c_p010 = 0xffffffffu;
				for (uint32_t k = 0; k < vis_b; ++k) {
					c_raw = kCrcTbl[(c_raw ^ d[k]) & 0xffu] ^ (c_raw >> 8);
				}
				for (uint32_t row = 0; row < ch; ++row) {
					uint32_t ty = row / 32u, ry = row & 31u;
					uint32_t sub_i = ry >> 2, r4 = ry & 3u, sh = r4 * 2u;
					for (uint32_t tx = 0; tx < c_tx; ++tx) {
						const uint8_t *sub = d + ((ty * tx_cnt + tx) * 640u) + sub_i * 80u;
						const uint8_t *msb = sub + 16u + r4 * 16u;
						for (uint32_t c = 0; c < 16u; ++c) {
							uint16_t p010 = (uint16_t)((((uint32_t)msb[c] << 2) | (((uint32_t)sub[c] >> sh) & 3u)) << 6);
							uint8_t lo = (uint8_t)(p010 & 0xffu), hi = (uint8_t)(p010 >> 8);
							c_p010 = kCrcTbl[(c_p010 ^ lo) & 0xffu] ^ (c_p010 >> 8);
							c_p010 = kCrcTbl[(c_p010 ^ hi) & 0xffu] ^ (c_p010 >> 8);
						}
					}
				}
				const uint8_t *uv_10 = gVcpCtx.p2a.vsi_c_sz
				    ? (d + (((size_t)gVcpCtx.p2a.vsi_y_sz + 4095u) & ~(size_t)4095u))
				    : (d + y_plane_10);
				for (uint32_t row = 0; row < ch / 2u; ++row) {
					uint32_t ty = row / 16u, ry = row & 15u;
					uint32_t sub_i = ry >> 2, r4 = ry & 3u, sh = r4 * 2u;
					for (uint32_t tx = 0; tx < c_tx; ++tx) {
						const uint8_t *sub = uv_10 + ((ty * tx_cnt + tx) * 320u) + sub_i * 80u;
						const uint8_t *msb = sub + 16u + r4 * 16u;
						for (uint32_t c = 0; c < 16u; ++c) {
							uint16_t p010 = (uint16_t)((((uint32_t)msb[c] << 2) | (((uint32_t)sub[c] >> sh) & 3u)) << 6);
							uint8_t lo = (uint8_t)(p010 & 0xffu), hi = (uint8_t)(p010 >> 8);
							c_p010 = kCrcTbl[(c_p010 ^ lo) & 0xffu] ^ (c_p010 >> 8);
							c_p010 = kCrcTbl[(c_p010 ^ hi) & 0xffu] ^ (c_p010 >> 8);
						}
					}
				}
				n += (size_t)snprintf(gVcpReplyBuf + n, sizeof(gVcpReplyBuf) - n,
				    "fb%u chg=%u tail=%u raw=%08x p010=%08x\n",
				    f, gVcpCtx.fb_changed[f], gVcpCtx.fb_tail[f],
				    c_raw ^ 0xffffffffu, c_p010 ^ 0xffffffffu);
			} else {
				for (uint32_t k = 0; k < vis_b; ++k) {
					uint8_t v = d[k];
					c_all = kCrcTbl[(c_all ^ v) & 0xffu] ^ (c_all >> 8);
				}
				n += (size_t)snprintf(gVcpReplyBuf + n, sizeof(gVcpReplyBuf) - n,
				    "fb%u chg=%u tail=%u raw=%08x h0=%02x%02x%02x%02x\n",
				    f, gVcpCtx.fb_changed[f], gVcpCtx.fb_tail[f],
				    c_all ^ 0xffffffffu, d[0], d[1], d[2], d[3]);
			}
		}
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strncmp(cmd, "diag-pxq", 8) == 0 && strlen(cmd) == 13 &&
	    cmd[8] >= '0' && cmd[8] <= '9' && cmd[9] >= '0' && cmd[9] <= '9' &&
	    cmd[10] >= '0' && cmd[10] <= '9' && cmd[11] >= '0' && cmd[11] <= '9' &&
	    cmd[12] >= '0' && cmd[12] <= '9') {
		unsigned f = (unsigned)(cmd[8] - '0');
		uint32_t part = (uint32_t)(cmd[9] - '0') * 1000u + (uint32_t)(cmd[10] - '0') * 100u +
		    (uint32_t)(cmd[11] - '0') * 10u + (uint32_t)(cmd[12] - '0');
		uint32_t stride_b = (gVcpCtx.fb_pages_per_buf ? gVcpCtx.fb_pages_per_buf : 2u) * VCP_PAGE_4K;
		uint32_t vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : 6144u;
		uint64_t off = (uint64_t)part * 480u;
		if (off >= vis_b || !gVcpCtx.fb_sampled || !gVcpCtx.fb_changed[f] ||
		    !gVcpCtx.fb_probe || !gVcpCtx.p2a.idr.retired || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			lck_mtx_unlock(&gVcpLock); return EINVAL;
		}
		uint32_t take = (vis_b - (uint32_t)off >= 480u) ? 480u : (vis_b - (uint32_t)off);
		const uint8_t *data = gVcpCtx.fb_probe + (size_t)stride_b * f + (size_t)off;
		static const char hex[] = "0123456789abcdef";
		for (uint32_t k = 0; k < take; ++k) {
			gVcpReplyBuf[2u * k] = hex[data[k] >> 4];
			gVcpReplyBuf[2u * k + 1u] = hex[data[k] & 15u];
		}
		gVcpReplyBuf[2u * take] = 0; gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock); return 0;
	}
	/* Exactly one of 16 chunks per 64x64 output. No physical addresses
	 * or arbitrary lengths accepted. */
	if (strncmp(cmd, "diag-pxw", 8) == 0 && strlen(cmd) == 12 &&
	    cmd[8] >= '0' && cmd[8] <= '9' && cmd[9] >= '0' && cmd[9] <= '2' &&
	    cmd[10] >= '0' && cmd[10] <= '9' && cmd[11] >= '0' && cmd[11] <= '9') {
		unsigned f = cmd[8]-'0', part = (cmd[9]-'0')*100u + (cmd[10]-'0')*10u + cmd[11]-'0';
		uint32_t stride_b = (gVcpCtx.fb_pages_per_buf ? gVcpCtx.fb_pages_per_buf : 2u) * VCP_PAGE_4K;
		uint32_t vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : 6144u;
		if ((uint64_t)(part + 1u) * 384u > vis_b || !gVcpCtx.fb_sampled || !gVcpCtx.fb_changed[f] ||
		    !gVcpCtx.fb_probe || !gVcpCtx.p2a.idr.retired || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			lck_mtx_unlock(&gVcpLock); return EINVAL;
		}
		const uint8_t *data = gVcpCtx.fb_probe + (size_t)stride_b * f + 384u * part;
		static const char hex[] = "0123456789abcdef";
		for (unsigned k = 0; k < 384u; ++k) {
			gVcpReplyBuf[2*k] = hex[data[k] >> 4];
			gVcpReplyBuf[2*k+1] = hex[data[k] & 15];
		}
		gVcpReplyBuf[768] = 0; gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strncmp(cmd, "diag-px", 7) == 0 && strlen(cmd) == 10 &&
	    cmd[7] >= '0' && cmd[7] <= '9' && cmd[8] >= '0' && cmd[8] <= '1' &&
	    cmd[9] >= '0' && cmd[9] <= '9') {
		unsigned f = cmd[7]-'0', part = (cmd[8]-'0')*10u + cmd[9]-'0';
		if (part >= 16 || !gVcpCtx.fb_sampled || !gVcpCtx.fb_changed[f] ||
		    !gVcpCtx.fb_probe || !gVcpCtx.p2a.idr.retired || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			lck_mtx_unlock(&gVcpLock);
			return EINVAL;
		}
		const uint8_t *data = gVcpCtx.fb_probe + 8192u*f + 384u*part;
		static const char hex[] = "0123456789abcdef";
		for (unsigned k = 0; k < 384u; ++k) {
			gVcpReplyBuf[2*k] = hex[data[k] >> 4];
			gVcpReplyBuf[2*k+1] = hex[data[k] & 15];
		}
		gVcpReplyBuf[768] = 0;
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "diag-engine") == 0) {
		const struct vcp_p2a_init_res *p2 = &gVcpCtx.p2a;
		const struct vcp_idr_result *ir = &p2->idr;
		uint32_t fb_nz = 0, w0 = 0, w1 = 0;
		uint32_t fbnz[10] = {0};
		int first_fb = -1;
		if (gIdrKva != 0) {
			uint32_t bsp = gVcpCtx.bs_pages ? gVcpCtx.bs_pages : 1u;
			uint32_t fbp = gVcpCtx.fb_pages_per_buf ? gVcpCtx.fb_pages_per_buf : 2u;
			uint32_t vs_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : 6144u;
			FlushPoC_DcacheRegion(gIdrKva + (vm_offset_t)bsp * VCP_PAGE_4K, 10u * fbp * VCP_PAGE_4K);
			for (uint32_t f = 0; f < 10u; f++) {
				const uint8_t *fb = (const uint8_t *)(gIdrKva + (vm_offset_t)(bsp + fbp * f) * VCP_PAGE_4K);
				for (uint32_t i = 0; i < vs_b; i++) if (fb[i] && (!gVcpCtx.fb_probe || fb[i] != 0xa0u+f)) fbnz[f]++;
				fb_nz += fbnz[f];
				if (first_fb < 0 && fbnz[f] > 0u) {
					first_fb = (int)f;
					memcpy(&w0, fb, 4u); memcpy(&w1, fb + 4u, 4u);
				}
			}
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "engine cb_mask=%#x cb_cnt=%u last=%#x held=%#x dma_pend=%#x stg=%u rc=%d "
		    "acked=%u st=%d err=%#x disp=%u free=(%u,%u) put=%u/%u dr=%u/%u un=%#x fb_nz=%u w=(%#x,%#x) seq=[%x,%x,%x,%x,%x,%x] dpt=%#x fb=%d nz=[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]\n",
		    gVcpCtx.engine_cb_mask, gVcpCtx.engine_cb_count, gVcpCtx.engine_last_msg,
		    gVcpCtx.engine_held, gVcpCtx.dma_pending, p2->stage, p2->rc,
		    ir->acked ? 1u : 0u, ir->status, ir->error_map, ir->fb_display,
		    ir->bs_free, ir->fb_free, ir->put_seen, ir->put_sent, ir->drain_sent ? 1u : 0u, ir->drain_acked ? 1u : 0u, p2->unexpected_msg_id, fb_nz, w0, w1, gVcpCtx.engine_seq[0], gVcpCtx.engine_seq[1], gVcpCtx.engine_seq[2], gVcpCtx.engine_seq[3], gVcpCtx.engine_seq[4], gVcpCtx.engine_seq[5], gVcpCtx.disp_pt_rb, first_fb, fbnz[0], fbnz[1], fbnz[2], fbnz[3], fbnz[4], fbnz[5], fbnz[6], fbnz[7], fbnz[8], fbnz[9]);
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-hw-ro") == 0) {
		const struct vcp_hw_ro_snap *h = &gVcpCtx.hw_ro;
		uint32_t sd[4] = {0}, sm[4] = {0}, sy[4] = {0}, s2[4] = {0};
		uint32_t e6c = xnu_vcp_mmio_rd(NULL, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		uint32_t cg0 = xnu_vcp_mmio_rd(NULL, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
		int smi_ok = 0;
		if (vcp_spm_mminfra_is_on(e6c) && vcp_bclk_is_on(cg0)) {
			vm_offset_t k0 = ml_io_map_unmappable(0x1e800000ull, 0x4000u, VCP_WIMG_IO);
			vm_offset_t k8 = ml_io_map_unmappable(0x1e808000ull, 0x4000u, VCP_WIMG_IO);
			vm_offset_t kc = ml_io_map_unmappable(0x1e80c000ull, 0x4000u, VCP_WIMG_IO);
			if (k0 && k8 && kc) {
				const volatile uint32_t *dc = (const volatile uint32_t *)(k0 + 0x1000u);
				const volatile uint32_t *yc = (const volatile uint32_t *)(k8 + 0x3000u);
				const volatile uint32_t *c2 = (const volatile uint32_t *)(kc + 0x0000u);
				const volatile uint32_t *mc = (const volatile uint32_t *)(kc + 0x3000u);
				sd[0]=dc[0x100>>2]; sd[1]=dc[0x220>>2]; sd[2]=dc[0x300>>2]; sd[3]=dc[0x444>>2];
				sm[0]=mc[0x100>>2]; sm[1]=mc[0x220>>2]; sm[2]=mc[0x300>>2]; sm[3]=mc[0x444>>2];
				sy[0]=yc[0x100>>2]; sy[1]=yc[0x220>>2]; sy[2]=yc[0x300>>2]; sy[3]=yc[0x444>>2];
				s2[0]=c2[0x100>>2]; s2[1]=c2[0x244>>2]; s2[2]=c2[0x300>>2]; s2[3]=c2[0x444>>2];
				__asm__ volatile ("dsb sy" ::: "memory");
				smi_ok = 1;
			}
			if (k0) ml_io_unmap(k0, 0x4000u);
			if (k8) ml_io_unmap(k8, 0x4000u);
			if (kc) ml_io_unmap(kc, 0x4000u);
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "lat(%u)=(%#x,%#x,%#x,%#x,%#x) core(%u) bsta=%#x mc=(%u,%u,y=%#x,c=%#x)\n"
		    "vld=(vs=%#x,ve=%#x,wp=%#x,rp=%#x,lim=%#x,cyc=%#x)\n"
		    "avc=(bit=%#x,emsg=%#x,done=%#x,eacc=%#x,ferr=%#x)\n"
		    "fsm=(%#x,%#x,%#x,%#x,%#x) crc=(res=%#x,bs=%#x)\n"
		    "lpre(%u) l4=(%#x,%#x,%#x,%#x) l5=(%#x,%#x,%#x,%#x)\n"
		    "smi(%d) disp=(%#x,%#x,%#x,%#x) mdp=(%#x,%#x,%#x,%#x) sys=(%#x,%#x,%#x,%#x) s2=(%#x,%#x,%#x,%#x)\n",
		    h->lat_valid?1u:0u, h->lat_wdma[0],h->lat_wdma[1],h->lat_wdma[2],h->lat_wdma[3],h->lat_wdma[4],
		    h->core_valid?1u:0u, h->core_bsta, h->core_mc[0],h->core_mc[1],h->core_mc[2],h->core_mc[3],
		    h->core_vld[0],h->core_vld[1],h->core_vld[2],h->core_vld[3],h->core_vld[4],h->core_vld[5],
		    h->core_avc[0],h->core_avc[1],h->core_avc[2],h->core_avc[3],h->core_avc[4],
		    h->core_avc[5],h->core_avc[6],h->core_avc[7],h->core_avc[8],h->core_avc[9],
		    h->core_avc[10],h->core_avc[11],
		    h->larb_valid?1u:0u, h->l4_pre[0],h->l4_pre[1],h->l4_pre[2],h->l4_pre[3],
		    h->l5_pre[0],h->l5_pre[1],h->l5_pre[2],h->l5_pre[3],
		    smi_ok, sd[0],sd[1],sd[2],sd[3], sm[0],sm[1],sm[2],sm[3],
		    sy[0],sy[1],sy[2],sy[3], s2[0],s2[1],s2[2],s2[3]);
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-core-live") == 0) {
		const struct vcp_hw_ro_snap *h = &gVcpCtx.hw_ro;
		const struct vcp_p2a_init_res *pr = &gVcpCtx.p2a;
		uint64_t hws[6] = {0}; uint32_t hwb[6] = {0}, hn = 0u;
		for (uint32_t k = 0; k < pr->c005_t0_count && hn < 6u; k++) {
			if (pr->d8_slot_type[k] == VCP_VDEC_MEM_TYPE_HW) {
				hws[hn] = pr->d8_slot_iova[k]; hwb[hn] = pr->d8_slot_bytes[k]; hn++;
			}
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "live(%u) wait=%uus hw_cur=%u/%u\n"
		    "mc=(w=%#x,h=%#x,r88=%#x,y=%#x,c=%#x,p=%#x,mbw=%#x,mbh=%#x,y64=%#x)\n"
		    "pp=(r3=%#x,r9=%#x,y=%#x,c=%#x,fmt=%#x)\n"
		    "vld=(rp=%#x,vs=%#x,ve=%#x,wp=%#x,rpc=%#x)\n"
		    "avc=(r21=%#x,r27=%#x,done=%#x,ferr=%#x)\n"
		    "smi_pre(%u) sys=(%#x,%#x,%#x,%#x) s2=(%#x,%#x,%#x,%#x)\n"
		    "hw0..5=(%#llx:%u,%#llx:%u,%#llx:%u,%#llx:%u,%#llx:%u,%#llx:%u)\n",
		    h->live_valid?1u:0u, h->live_wait_us, pr->hw_pages, pr->hw_iova_cursor,
		    h->live_mc[0],h->live_mc[1],h->live_mc[2],h->live_mc[3],h->live_mc[4],
		    h->live_mc[5],h->live_mc[6],h->live_mc[7],h->live_mc[8],
		    h->live_pp[0],h->live_pp[1],h->live_pp[2],h->live_pp[3],h->live_pp[4],
		    h->live_vld[0],h->live_vld[1],h->live_vld[2],h->live_vld[3],h->live_vld[4],
		    h->live_avc[0],h->live_avc[1],h->live_avc[2],h->live_avc[3],
		    h->smi_sys_saved?1u:0u, h->sys_pre[0],h->sys_pre[1],h->sys_pre[2],h->sys_pre[3],
		    h->s2_pre[0],h->s2_pre[1],h->s2_pre[2],h->s2_pre[3],
		    (unsigned long long)hws[0],hwb[0],(unsigned long long)hws[1],hwb[1],
		    (unsigned long long)hws[2],hwb[2],(unsigned long long)hws[3],hwb[3],
		    (unsigned long long)hws[4],hwb[4],(unsigned long long)hws[5],hwb[5]);
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-vcplog") == 0 || strncmp(cmd, "diag-vcplog-", 12) == 0) {
		const struct vcp_hw_ro_snap *h = &gVcpCtx.hw_ro;
		if (!gDataKva[2]) {
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
			    "vcplog unavail init_rc=%d en_rc=%d l524=(%#x,%#x)\n",
			    h->vcp_log_init_rc, h->vcp_log_en_rc, h->l4_524_pre, h->l5_524_pre);
			gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
		}
		FlushPoC_DcacheRegion(gDataKva[2], 0x100040u);
		__asm__ volatile ("dsb sy" ::: "memory");
		const uint32_t *hdr = (const uint32_t *)gDataKva[2];
		uint32_t rpos = hdr[8], wpos = hdr[9];
		const uint8_t *buf = (const uint8_t *)gDataKva[2] + 0x40u;
		uint32_t blen = 0x100000u;
		uint32_t avail = (wpos <= blen) ? wpos : blen;
		if (strcmp(cmd, "diag-vcplog") == 0) {
			snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
			    "vcplog init_rc=%d en_rc=%d l524=(%#x,%#x) "
			    "hdr=(%#x,%#x,%#x,%#x,%#x) pos=(w=%u,r=%u) "
			    "sram=(%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x) "
			    "ffa4=(chk=%u,fail=%u,va=%#llx,ns=%#x,d8max=%#llx)\n",
			    h->vcp_log_init_rc, h->vcp_log_en_rc, h->l4_524_pre, h->l5_524_pre,
			    hdr[0], hdr[1], hdr[3], hdr[4], hdr[5], wpos, rpos,
			    h->vcp_log_sram[0], h->vcp_log_sram[1], h->vcp_log_sram[2], h->vcp_log_sram[3],
			    h->vcp_log_sram[4], h->vcp_log_sram[5], h->vcp_log_sram[6], h->vcp_log_sram[7],
			    h->ffa4_checked, h->ffa4_fail_cnt,
			    (unsigned long long)h->ffa4_fail_iova, h->ffa4_fail_ns,
			    (unsigned long long)h->d8_max_iova);
		} else {
			uint32_t chunk = 0u;
			for (const char *q = cmd + 12; *q >= '0' && *q <= '9'; q++)
				chunk = chunk * 10u + (uint32_t)(*q - '0');
			uint32_t start = chunk * 900u;
			if (start >= avail) {
				snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf), "EOF w=%u\n", wpos);
			} else {
				uint32_t n = avail - start;
				if (n > 900u) n = 900u;
				uint32_t pos = 0u;
				for (uint32_t k = 0u; k < n && pos + 2u < sizeof(gVcpReplyBuf); k++) {
					uint8_t c = buf[start + k];
					if (c == '\n' || c == '\t' || (c >= 32u && c < 127u))
						gVcpReplyBuf[pos++] = (char)c;
					else if (c != '\r' && c != 0u)
						gVcpReplyBuf[pos++] = '.';
				}
				gVcpReplyBuf[pos] = '\0';
			}
		}
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
	}
	if (strcmp(cmd, "diag-dump") == 0) {
		const struct vcp_p2a_init_res *p2 = &gVcpCtx.p2a;
		const struct vcp_idr_result *ir = &p2->idr;
		uint32_t y_hits=0, y_off=0, fb_refs=0, fb_off=0, fb_mask=0;
		uint32_t u_nz=0,u_o=0,u0=0,u1=0,d_nz=0,d_o=0,d0=0,d1=0,au_nz=0;
		if (gUbeKva) {
			FlushPoC_DcacheRegion(gUbeKva, VCP_D1_UBE_BYTES);
			const uint8_t *u = (const uint8_t *)gUbeKva;
			for (uint32_t i=0; i<VCP_D1_UBE_BYTES; i++) if (u[i]) { if (!u_nz) { u_o=i; uint32_t a=i&~3u; if (a+8u<=VCP_D1_UBE_BYTES) { memcpy(&u0,u+a,4); memcpy(&u1,u+a+4,4); } } u_nz++; }
		}
		if (gD8WorkKva && p2->d8_pages_used) {
			uint32_t nb = p2->d8_pages_used * VCP_PAGE_4K;
			if (nb > VCP_D8_WORK_PAGES * VCP_PAGE_4K) nb = VCP_D8_WORK_PAGES * VCP_PAGE_4K;
			FlushPoC_DcacheRegion(gD8WorkKva, nb);
			const uint8_t *d = (const uint8_t *)gD8WorkKva;
			/* Look for aligned copies of the known test pattern and DMA addresses.
			 * Never dereference a value found in firmware memory. */
			if (ir->retired && ir->fb_iova && !gVcpCtx.dma_pending && !gVcpCtx.engine_held) {
				for (uint32_t i=0; i+4u<=nb; i+=4u) {
					uint32_t word;
					memcpy(&word,d+i,4);
					uint64_t delta = (uint64_t)word - ir->fb_iova;
					if (delta < 81920u && !(delta & 8191u)) {
						if (!fb_refs++) fb_off=i;
						fb_mask |= 1u << (delta >> 13);
					}
					if (word == (gVcpCtx.enable_disp_iommu ? 0x7f7f7f7fu : 0x51515151u) && !(i & 63u) && i+64u<=nb) {
						unsigned j=4;
						while (j<64u && d[i+j]==d[i]) ++j;
						if (j==64u && !y_hits++) y_off=i;
					}
				}
			}
			for (uint32_t i=0; i<nb; i++) if (d[i]) { if (!d_nz) { d_o=i; uint32_t a=i&~3u; if (a+8u<=nb) { memcpy(&d0,d+a,4); memcpy(&d1,d+a+4,4); } } d_nz++; }
		}
		if (gIdrKva) { const uint8_t *a=(const uint8_t *)gIdrKva; for (uint32_t i=0;i<256u;i++) if (a[i]) au_nz++; }
		uint32_t dr[12]={0}, rd=0, wr=0, cnt=0;
		if (gDataKva[0] && p2->vsi_offset + VCP_VDEC_VSI_BYTES <= gVcpCtx.regions[0].payload_bytes) {
			const uint8_t *vsi = (const uint8_t *)gDataKva[0] + p2->vsi_offset;
			FlushPoC_DcacheRegion((vm_offset_t)vsi, VCP_VDEC_VSI_BYTES);
			memcpy(&rd,vsi+0x1a20u,4); memcpy(&wr,vsi+0x1a24u,4); memcpy(&cnt,vsi+0x1a28u,4);
			memcpy(dr,vsi+0xe20u,sizeof(dr));
		}
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "dump fb_map=(%#llx,%#llx,%#llx) fb_iova=%#llx pa0=%#llx pa1=%#llx au_nz=%u\n"
		    "ube_nz=%u@%#x(%#x,%#x) d8_nz=%u@%#x(%#x,%#x)\n"
		    "d8_y64=%u@%#x fb_refs=%u@%#x mask=%#x\n"
		    "disp=(%u,%u,%u) e0=[%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x]\n"
		    "eus=[%u,%u,%u,%u] irq=(lat=%#x,core=%#x) vb=(%#x,%#x) dmmu=(%#x,%#x,%#x,%#x) l4o=(%#x,%#x,%#x,%#x) l5o=(%#x,%#x,%#x,%#x)\n",
		    (unsigned long long)ir->fb_map.r0,(unsigned long long)ir->fb_map.r1,(unsigned long long)ir->fb_map.r2,
		    (unsigned long long)ir->fb_iova,(unsigned long long)gIdrPas[1],(unsigned long long)gIdrPas[2],au_nz,
		    u_nz,u_o,u0,u1,d_nz,d_o,d0,d1,y_hits,y_off,fb_refs,fb_off,fb_mask,rd,wr,cnt,
		    dr[0],dr[1],dr[2],dr[3],dr[4],dr[5],dr[6],dr[7],dr[8],dr[9],dr[10],dr[11],
		    gVcpCtx.engine_us[0],gVcpCtx.engine_us[1],gVcpCtx.engine_us[2],gVcpCtx.engine_us[3],
		    gVcpCtx.lat_irq_sta,gVcpCtx.core_irq_sta,gVcpCtx.lat_vdec_base,gVcpCtx.core_vdec_base,
		    gVcpCtx.disp_mmu_fst0,gVcpCtx.disp_mmu_fst1,gVcpCtx.disp_mmu_fva0,gVcpCtx.disp_mmu_fva1,
		    gVcpCtx.l4_ostdl[0],gVcpCtx.l4_ostdl[1],gVcpCtx.l4_ostdl[2],gVcpCtx.l4_ostdl[3],
		    gVcpCtx.l5_ostdl[0],gVcpCtx.l5_ostdl[1],gVcpCtx.l5_ostdl[2],gVcpCtx.l5_ostdl[3]);
		gVcpReplyCustom = true; lck_mtx_unlock(&gVcpLock); return 0;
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
	if (strcmp(cmd, "stream-cap") == 0) {
		/* Read-only capability probe for the VideoToolbox STREAM seam.
		 * boot-1385 verified the persistent session ioctl ABI
		 * OPEN/SUBMIT/READ_FRAME/CLOSE with real 720p M21S output
		 * (1,413,120 B, FB slot 3->4, display 4->5).  stream=1 is
		 * now backed by that frame path; all other hardware safety
		 * locks stay unchanged (hz_clamp=0, ro=1). */
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "stream=1 seam=p2_persistent_ioctl_frame persist_open=%u codec_open=%u state=%s err=0 hz_clamp=0 ro=1\n",
		    gVcpCtx.persistent_open ? 1u : 0u, gVcpCtx.codec_session_open ? 1u : 0u,
		    vcp_state_name(gVcpCtx.state));
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "stream-close") == 0) {
		bool was_open = false;
		int deinit_rc = VCP_OK, stop_rc = VCP_OK;
		vcp_stream_close_locked(&was_open, &deinit_rc, &stop_rc);
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "stream-close deinit_rc=%d stop_rc=%d was_open=%u codec_open=%u persist_open=%u state=%s err=%d p2a_stage=%u unexp=%#x\n",
		    deinit_rc, stop_rc, was_open ? 1u : 0u,
		    gVcpCtx.codec_session_open ? 1u : 0u, gVcpCtx.persistent_open ? 1u : 0u,
		    vcp_state_name(gVcpCtx.state), gVcpCtx.last_error,
		    gVcpCtx.p2a.stage, gVcpCtx.p2a.unexpected_msg_id);
		gVcpReplyCustom = true;
		lck_mtx_unlock(&gVcpLock);
		return 0;
	}
	if (strcmp(cmd, "stream-submit-720") == 0 || strcmp(cmd, "stream-submit-320") == 0) {
		bool is720 = (strcmp(cmd, "stream-submit-720") == 0);
		const uint8_t *au = is720 ? kVcpMulti720Au1 : kVcpMulti320Au1;
		uint32_t len = is720 ? (uint32_t)sizeof(kVcpMulti720Au1) : (uint32_t)sizeof(kVcpMulti320Au1);
		int rc = vcp_stream_submit_locked(au, len);
		snprintf(gVcpReplyBuf, sizeof(gVcpReplyBuf),
		    "stream-submit rc=%d len=%u fb_disp=%u p2a_stage=%u p2a_rc=%d err_map=%#x unexp=%#x dma=%u held=%u cbmask=%#x cbcount=%u cblast=%#x vde=(%u,%u) rx=%u lastrx=(%#x,%#x,%#x,%#x)\n",
		    rc, len, gVcpCtx.p2a.idr.fb_display, gVcpCtx.p2a.stage,
		    gVcpCtx.p2a.rc, gVcpCtx.p2a.idr.error_map,
		    gVcpCtx.p2a.unexpected_msg_id, gVcpCtx.dma_pending, gVcpCtx.engine_held,
		    gVcpCtx.engine_cb_mask, gVcpCtx.engine_cb_count, gVcpCtx.engine_last_msg,
		    gVcpCtx.vde_pwr.vde0_on ? 1u : 0u, gVcpCtx.vde_pwr.vde1_on ? 1u : 0u,
		    gVcpCtx.p2a.rx_count, gVcpCtx.p2a.last_rx_words[0], gVcpCtx.p2a.last_rx_words[1],
		    gVcpCtx.p2a.last_rx_words[2], gVcpCtx.p2a.last_rx_words[4]);
		gVcpReplyCustom = true;
		printf("vcp: %s", gVcpReplyBuf);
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
				memset(gD8Probe, 0, sizeof(gD8Probe));
				if (gD8WorkKva != 0) {
					const struct vcp_p2a_init_res *p2 = &gVcpCtx.p2a;
					uint32_t nb = p2->d8_pages_used * VCP_PAGE_4K;
					if (nb > 0u && nb <= VCP_D8_WORK_PAGES * VCP_PAGE_4K) {
						FlushPoC_DcacheRegion(gD8WorkKva, (unsigned)nb);
						const uint8_t *db = (const uint8_t *)gD8WorkKva;
						if (p2->c005_t0_count > 3u) { uint32_t o = (uint32_t)(p2->d8_slot_iova[3] - VCP_DOM8_IOVA_BASE); if (o + 4u <= nb) memcpy(&gD8Probe[0], db + o, 4u); }
						if (p2->c005_t0_count > 4u) { uint32_t o = (uint32_t)(p2->d8_slot_iova[4] - VCP_DOM8_IOVA_BASE); if (o + 0x5cu <= nb) { memcpy(&gD8Probe[1], db + o, 4u); memcpy(&gD8Probe[3], db + o + 0x58u, 4u); } }
						if (p2->c005_t0_count > 5u) { uint32_t o = (uint32_t)(p2->d8_slot_iova[5] - VCP_DOM8_IOVA_BASE); if (o + 0xcu <= nb) { memcpy(&gD8Probe[2], db + o, 4u); memcpy(&gD8Probe[4], db + o + 8u, 4u); } }
					}
				}
				gD8Probe[5] = gVcpCtx.p2a.vsi_result;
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
				if (!gVcpCtx.persistent_open)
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
	bool do_lat_map = (strcmp(cmd, "p2b-lat-map-cold") == 0);
	bool do_persist_open_1080 = (strcmp(cmd, "stream-open-1080") == 0);
	bool do_1080 = (strcmp(cmd, "p2b-lat-1080-cold") == 0) || do_persist_open_1080;
	bool do_persist_open_hevc720 = (strcmp(cmd, "stream-open-hevc-720-10b") == 0);
	bool do_hevc720_10b = (strcmp(cmd, "p2b-lat-hevc-720-10b-cold") == 0) || do_persist_open_hevc720;
	bool do_hevc320 = (strcmp(cmd, "p2b-lat-hevc-320-cold") == 0);
	bool do_persist_open_320 = (strcmp(cmd, "stream-open-320") == 0);
	bool do_persist_open_720 = (strcmp(cmd, "stream-open-720") == 0);
	bool do_persist_open = do_persist_open_320 || do_persist_open_720 || do_persist_open_1080 || do_persist_open_hevc720;
	bool do_keepalive = (strcmp(cmd, "p2b-lat-320-keepalive-cold") == 0);
	bool do_320 = (strcmp(cmd, "p2b-lat-320-cold") == 0) || do_keepalive || do_persist_open_320;
	bool do_720 = (strcmp(cmd, "p2b-lat-720-cold") == 0) || do_persist_open_720;
	/* Only the persistent stream-open-720/1080 commands may use the
	 * caller-supplied extradata; a concurrent cold fixture write must keep
	 * the built-in AU0.  The 1080p cold fixture p2b-lat-1080-cold stays on
	 * vdec_1080p_au0 exactly as before. */
	bool use_ext_720 = do_persist_open_720 && gVcpOpenExtActive && gVcpOpenExtLen > 0u &&
	    gVcpOpenExtLen <= VCP_STREAM_EXT_MAX_BYTES;
	bool use_ext_1080 = do_persist_open_1080 && gVcpOpenExtActive && gVcpOpenExtLen > 0u &&
	    gVcpOpenExtLen <= VCP_STREAM_EXT_MAX_BYTES;
	bool use_ext_hevc720 = do_persist_open_hevc720 && gVcpOpenExtActive && gVcpOpenExtLen > 0u &&
	    gVcpOpenExtLen <= VCP_STREAM_EXT_MAX_BYTES;
	bool do_multi = do_1080 || do_hevc720_10b || do_720 || do_hevc320 || do_320 || (strcmp(cmd, "p2b-lat-multi-cold") == 0);
	bool do_disp = do_multi || (strcmp(cmd, "p2b-lat-disp-cold") == 0);
	bool do_fire = do_disp || (strcmp(cmd, "p2b-lat-fire-cold") == 0);
	bool do_d5 = do_fire || (strcmp(cmd, "p2b-d5-cold") == 0);
	bool do_cycle = do_d5 || (strcmp(cmd, "p2b-lat-pwr-cold") == 0);
	bool do_hw = do_cycle || (strcmp(cmd, "p2b-hw-cold") == 0);
	bool do_split = do_hw || (strcmp(cmd, "p2b-fb-cold") == 0);
	bool do_au = do_split || do_lat_map || (strcmp(cmd, "p2b-au-cold") == 0);
	bool do_idr = do_au || (strcmp(cmd, "p2b-idr-cold") == 0);
	bool do_ube = do_idr || (strcmp(cmd, "p2a-sps-ube-cold") == 0);
	if (do_ube || strcmp(cmd, "p2a-init-cold") == 0 || strcmp(cmd, "p2a-sps-cold") == 0 ||
	    strcmp(cmd, "p2a-sps-pwr-cold") == 0) {
		if (do_persist_open && gVcpCtx.persistent_open) {
			printf("vcp: %s rejected: persistent session already open\n", cmd);
			lck_mtx_unlock(&gVcpLock);
			return EBUSY;
		}
		bool do_sps_pwr = (strcmp(cmd, "p2a-sps-pwr-cold") == 0);
		bool do_sps = do_ube || do_sps_pwr || (strcmp(cmd, "p2a-sps-cold") == 0);
		bool big_bs = (do_1080 || do_hevc720_10b || do_720);
		uint32_t bs_p = big_bs ? VCP_IDR_MAX_BS_PAGES : 1u;
		uint32_t fbp = do_1080 ? 800u : (do_hevc720_10b ? 720u : (do_720 ? 360u : (do_hevc320 ? 36u : (do_320 ? 24u : 2u))));
		uint32_t need_d8_p = (do_1080 || do_hevc720_10b || do_720 || do_hevc320) ? VCP_D8_WORK_PAGES : 4096u;
		vcp_log_gicd_ro_snapshot();
		int rc = vcp_p1a_query_hyp_only(&gVcpCtx);
		if (rc == VCP_ERR_HYP_UNSUPPORTED && gVcpCtx.last_hyp_r0 == 1ull) {
			rc = vcp_acquire_buffers_locked();
			/* Cold-fixture scratch buffers are retained across stop/restart
			 * (vcp_release_buffers_locked keeps the pool while dirty), and
			 * vcp_alloc_pages_locked() reuses an existing KVA without
			 * resizing.  Allocate the full maximum once so a smaller first
			 * fixture (320p: 97 IDR pages) can never be reused by a larger
			 * later fixture (720p: 3616 IDR pages) and overflow the buffer. */
			if (rc == VCP_OK)
				rc = vcp_alloc_pages_locked(&gD8WorkKva, gD8WorkPagePas, VCP_D8_WORK_PAGES);
			if (rc == VCP_OK && do_ube)
				rc = vcp_alloc_pages_locked(&gUbeKva, gUbePas, VCP_D1_UBE_PAGES);
			if (rc == VCP_OK && do_idr) {
				rc = vcp_alloc_pages_locked(&gIdrKva, gIdrPas, VCP_IDR_MAX_PAGES);
				if (rc == VCP_OK) {
					uint8_t *dst = (uint8_t *)gIdrKva;
					memset(dst, 0, (size_t)bs_p * VCP_PAGE_4K);
					if (do_1080) {
						if (use_ext_1080) memcpy(dst, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy(dst, vdec_1080p_au0, sizeof(vdec_1080p_au0));
					}
					else if (do_hevc720_10b) {
						if (use_ext_hevc720) memcpy(dst, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy(dst, vdec_hevc_720p_hdr10_au0, sizeof(vdec_hevc_720p_hdr10_au0));
					}
					else if (do_720) {
						if (use_ext_720) memcpy(dst, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy(dst, kVcpMulti720Au0, sizeof(kVcpMulti720Au0));
					}
					else if (do_hevc320) memcpy(dst, kVcpHevc320Au0, sizeof(kVcpHevc320Au0));
					else if (do_320) memcpy(dst, kVcpMulti320Au0, sizeof(kVcpMulti320Au0));
					else if (do_multi) memcpy(dst, kVcpMultiAu0, sizeof(kVcpMultiAu0));
					else {
						if (do_au) { memcpy(dst, kVcpH264SpsPps64, sizeof(kVcpH264SpsPps64)); dst += sizeof(kVcpH264SpsPps64); }
						if (do_disp) memcpy(dst, kVcpDispSlice, sizeof(kVcpDispSlice));
						else memcpy(dst, kVcpH264Idr64, sizeof(kVcpH264Idr64));
					}
					FlushPoC_DcacheRegion(gIdrKva, bs_p * VCP_PAGE_4K);
					__asm__ volatile ("dsb sy" ::: "memory");
				}
			}
			if (rc == VCP_OK && do_sps) {
				rc = vcp_alloc_pages_locked(&gD0BsKva, gD0BsPas, VCP_IDR_MAX_BS_PAGES);
				if (rc == VCP_OK && gD0BsKva) {
					gD0BsPa = gD0BsPas[0];
					memset((void *)gD0BsKva, 0, (size_t)VCP_IDR_MAX_BS_PAGES * VCP_PAGE_4K);
					if (do_1080) {
						if (use_ext_1080) memcpy((void *)gD0BsKva, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy((void *)gD0BsKva, vdec_1080p_au0, sizeof(vdec_1080p_au0));
					}
					else if (do_hevc720_10b) {
						if (use_ext_hevc720) memcpy((void *)gD0BsKva, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy((void *)gD0BsKva, vdec_hevc_720p_hdr10_au0, sizeof(vdec_hevc_720p_hdr10_au0));
					}
					else if (do_720) {
						if (use_ext_720) memcpy((void *)gD0BsKva, gVcpOpenExtBuf, gVcpOpenExtLen);
						else memcpy((void *)gD0BsKva, kVcpMulti720Au0, sizeof(kVcpMulti720Au0));
					}
					else if (do_hevc320) memcpy((void *)gD0BsKva, kVcpHevc320Au0, sizeof(kVcpHevc320Au0));
					else if (do_320) memcpy((void *)gD0BsKva, kVcpMulti320Au0, sizeof(kVcpMulti320Au0));
					else if (do_multi) memcpy((void *)gD0BsKva, kVcpMultiAu0, sizeof(kVcpMultiAu0));
					else {
						memcpy((void *)gD0BsKva, kVcpH264SpsPps64, sizeof(kVcpH264SpsPps64));
						if (do_disp) memcpy((uint8_t *)gD0BsKva + sizeof(kVcpH264SpsPps64), kVcpDispSlice, sizeof(kVcpDispSlice));
					}
					FlushPoC_DcacheRegion(gD0BsKva, VCP_IDR_MAX_BS_PAGES * VCP_PAGE_4K);
					__asm__ volatile ("dsb sy" ::: "memory");
				}
			}
			if (rc == VCP_OK) {
				bool had_rules = gVcpCtx.hyp_rules_registered;
				if (do_sps_pwr) {
					rc = vcp_p2a_run_hyp_sps_pwr_cold(&gVcpCtx, 4000u, 2000u,
					    (void *)gDataKva[0], gVcpCtx.regions[0].payload_bytes,
					    gD8WorkPagePas, need_d8_p,
					    gD0BsPa, (uint32_t)sizeof(kVcpH264SpsPps64));
				} else if (do_sps) {
					if (do_disp && gDataKva[2] && gDataKva[5]) {
						memset((void *)gDataKva[2], 0, 0x1000u);
						uint32_t *lh = (uint32_t *)gDataKva[2];
						lh[0] = 0x504c5402u;
						lh[1] = 0x18u;
						lh[2] = 0u;
						lh[3] = 0x20u;
						lh[4] = 0x40u;
						lh[5] = 0x100000u;
						FlushPoC_DcacheRegion(gDataKva[2], 0x1000u);
						static const char kLogCfg[] = "-codec_log 7 -comhal_log 7 -vpud_log 3";
						memset((void *)gDataKva[5], 0, 0x400u);
						memcpy((void *)gDataKva[5], kLogCfg, sizeof(kLogCfg));
						FlushPoC_DcacheRegion(gDataKva[5], 0x1000u);
						__asm__ volatile ("dsb sy" ::: "memory");
					}
					if (do_disp && gIdrKva) {
						uint8_t *fb = (uint8_t *)gIdrKva + (size_t)bs_p * VCP_PAGE_4K;
						uint32_t fb_stride = fbp * VCP_PAGE_4K;
						for (unsigned f = 0; f < 10u; ++f)
							memset(fb + (size_t)f * fb_stride, 0xa0u+f, fb_stride);
						FlushPoC_DcacheRegion((vm_offset_t)fb, 10u * fb_stride);
						__asm__ volatile ("dsb sy" ::: "memory");
						gVcpCtx.fb_probe = fb;
						gVcpCtx.ube_probe = (uint8_t *)gUbeKva;
						gVcpCtx.lat_sampled = false;
					}
					gVcpCtx.d5_input = do_d5;
					gVcpCtx.lat_cycle = do_fire ? false : do_cycle;
					gVcpCtx.allow_engine_cb = do_fire; gVcpCtx.enable_disp_iommu = do_disp; gVcpCtx.disp_pt_rb = 0u;
					gVcpCtx.engine_held = gVcpCtx.engine_cb_mask = gVcpCtx.engine_cb_count = gVcpCtx.engine_last_msg = 0u;
					gVcpCtx.split_hw = do_hw;
					gVcpCtx.split_fb = do_split;
					gVcpCtx.lat_map = do_lat_map;
					gVcpCtx.full_au = do_au;
					gVcpCtx.idr_pas = do_idr ? gIdrPas : NULL;
					gVcpCtx.ube_pas = do_ube ? gUbePas : NULL;
					gVcpCtx.bs_pages = bs_p;
					gVcpCtx.codec_id = (do_hevc320 || do_hevc720_10b) ? VCP_VDEC_CODEC_H265 : VCP_VDEC_CODEC_H264;
					gVcpCtx.sps_bs_pas = big_bs ? gD0BsPas : NULL;
					gVcpCtx.fb_pages_per_buf = fbp;
					gVcpCtx.expect_bitdepth = do_hevc720_10b ? 10u : 8u;
					gVcpCtx.allow_any_fourcc = do_hevc720_10b;
					gVcpCtx.fb_probe_bytes = (do_1080 || do_hevc720_10b || do_720 || do_hevc320) ? 0u : (do_320 ? 92160u : 6144u);
					if (do_1080) {
						gVcpCtx.expect_pic_w = 1920u;
						gVcpCtx.expect_pic_h = 1080u; gVcpCtx.expect_pic_h_max = 1088u;
						gVcpCtx.expect_buf_w = 1920u; gVcpCtx.expect_buf_w_max = 1920u;
						gVcpCtx.expect_buf_h = 1080u; gVcpCtx.expect_buf_h_max = 1152u;
						gVcpCtx.expect_y_sz_min = 3110400u;
						gVcpCtx.expect_y_sz_max = fbp * VCP_PAGE_4K;
						gVcpCtx.multi_au[0] = use_ext_1080 ? gVcpOpenExtBuf : vdec_1080p_au0;
						gVcpCtx.multi_au_len[0] = use_ext_1080 ? gVcpOpenExtLen : (uint32_t)sizeof(vdec_1080p_au0);
						gVcpCtx.multi_au[1] = vdec_1080p_au1; gVcpCtx.multi_au_len[1] = sizeof(vdec_1080p_au1);
						gVcpCtx.multi_au[2] = vdec_1080p_au2; gVcpCtx.multi_au_len[2] = sizeof(vdec_1080p_au2);
						gVcpCtx.multi_au[3] = vdec_1080p_au3; gVcpCtx.multi_au_len[3] = sizeof(vdec_1080p_au3);
					} else if (do_hevc720_10b) {
						gVcpCtx.expect_pic_w = 1280u;
						gVcpCtx.expect_pic_h = 720u; gVcpCtx.expect_pic_h_max = 736u;
						gVcpCtx.expect_buf_w = 1280u; gVcpCtx.expect_buf_w_max = 1344u;
						gVcpCtx.expect_buf_h = 720u; gVcpCtx.expect_buf_h_max = 768u;
						gVcpCtx.expect_y_sz_min = 1382400u;
						gVcpCtx.expect_y_sz_max = fbp * VCP_PAGE_4K;
						gVcpCtx.multi_au[0] = use_ext_hevc720 ? gVcpOpenExtBuf : vdec_hevc_720p_hdr10_au0;
						gVcpCtx.multi_au_len[0] = use_ext_hevc720 ? gVcpOpenExtLen : (uint32_t)sizeof(vdec_hevc_720p_hdr10_au0);
						gVcpCtx.multi_au[1] = vdec_hevc_720p_hdr10_au1; gVcpCtx.multi_au_len[1] = sizeof(vdec_hevc_720p_hdr10_au1);
						gVcpCtx.multi_au[2] = vdec_hevc_720p_hdr10_au2; gVcpCtx.multi_au_len[2] = sizeof(vdec_hevc_720p_hdr10_au2);
						gVcpCtx.multi_au[3] = vdec_hevc_720p_hdr10_au3; gVcpCtx.multi_au_len[3] = sizeof(vdec_hevc_720p_hdr10_au3);
					} else if (do_720) {
						gVcpCtx.expect_pic_w = 1280u;
						gVcpCtx.expect_pic_h = 720u; gVcpCtx.expect_pic_h_max = 736u;
						gVcpCtx.expect_buf_w = 1280u; gVcpCtx.expect_buf_w_max = 1280u;
						gVcpCtx.expect_buf_h = 720u; gVcpCtx.expect_buf_h_max = 768u;
						gVcpCtx.expect_y_sz_min = 1382400u;
						gVcpCtx.expect_y_sz_max = fbp * VCP_PAGE_4K;
						/* Dynamic extradata is a single caller-supplied
						 * SPS+PPS+IDR AU: submit it as AU0 with its real
						 * length and never feed the built-in fixture's
						 * AU1..3 under the caller's SPS/PPS. */
						gVcpCtx.multi_au[0] = use_ext_720 ? gVcpOpenExtBuf : kVcpMulti720Au0;
						gVcpCtx.multi_au_len[0] = use_ext_720 ? gVcpOpenExtLen : (uint32_t)sizeof(kVcpMulti720Au0);
						gVcpCtx.multi_au[1] = kVcpMulti720Au1; gVcpCtx.multi_au_len[1] = sizeof(kVcpMulti720Au1);
						gVcpCtx.multi_au[2] = kVcpMulti720Au2; gVcpCtx.multi_au_len[2] = sizeof(kVcpMulti720Au2);
						gVcpCtx.multi_au[3] = kVcpMulti720Au3; gVcpCtx.multi_au_len[3] = sizeof(kVcpMulti720Au3);
					} else if (do_hevc320) {
						gVcpCtx.expect_pic_w = 320u;
						gVcpCtx.expect_pic_h = 180u; gVcpCtx.expect_pic_h_max = 192u;
						gVcpCtx.expect_buf_w = 320u; gVcpCtx.expect_buf_w_max = 384u;
						gVcpCtx.expect_buf_h = 184u; gVcpCtx.expect_buf_h_max = 256u;
						gVcpCtx.expect_y_sz_min = 86400u;
						gVcpCtx.expect_y_sz_max = fbp * VCP_PAGE_4K;
						gVcpCtx.multi_au[0] = kVcpHevc320Au0; gVcpCtx.multi_au_len[0] = sizeof(kVcpHevc320Au0);
						gVcpCtx.multi_au[1] = kVcpHevc320Au1; gVcpCtx.multi_au_len[1] = sizeof(kVcpHevc320Au1);
						gVcpCtx.multi_au[2] = kVcpHevc320Au2; gVcpCtx.multi_au_len[2] = sizeof(kVcpHevc320Au2);
						gVcpCtx.multi_au[3] = kVcpHevc320Au3; gVcpCtx.multi_au_len[3] = sizeof(kVcpHevc320Au3);
					} else {
						gVcpCtx.expect_pic_w = do_320 ? 320u : 64u;
						gVcpCtx.expect_pic_h = do_320 ? 192u : 64u; gVcpCtx.expect_pic_h_max = 0u;
						gVcpCtx.expect_buf_w = do_320 ? 320u : 64u; gVcpCtx.expect_buf_w_max = 0u;
						gVcpCtx.expect_buf_h = do_320 ? 192u : 64u; gVcpCtx.expect_buf_h_max = 0u;
						gVcpCtx.expect_y_sz_min = do_320 ? 61440u : 6144u;
						gVcpCtx.expect_y_sz_max = do_320 ? 92160u : 6144u;
						gVcpCtx.multi_au[0] = do_320 ? kVcpMulti320Au0 : kVcpMultiAu0;
						gVcpCtx.multi_au_len[0] = do_320 ? sizeof(kVcpMulti320Au0) : sizeof(kVcpMultiAu0);
						gVcpCtx.multi_au[1] = do_320 ? kVcpMulti320Au1 : kVcpMultiAu1;
						gVcpCtx.multi_au_len[1] = do_320 ? sizeof(kVcpMulti320Au1) : sizeof(kVcpMultiAu1);
						gVcpCtx.multi_au[2] = do_320 ? kVcpMulti320Au2 : kVcpMultiAu2;
						gVcpCtx.multi_au_len[2] = do_320 ? sizeof(kVcpMulti320Au2) : sizeof(kVcpMultiAu2);
						gVcpCtx.multi_au[3] = do_320 ? kVcpMulti320Au3 : kVcpMultiAu3;
						gVcpCtx.multi_au_len[3] = do_320 ? sizeof(kVcpMulti320Au3) : sizeof(kVcpMultiAu3);
					}
					gVcpCtx.multi_au_count = do_multi ? ((use_ext_720 || use_ext_1080 || use_ext_hevc720) ? 1u : 4u) : 0u;
					gVcpCtx.multi_bs_kva = do_multi ? (void *)gIdrKva : NULL;
					uint32_t sps_len = do_1080 ? (use_ext_1080 ? gVcpOpenExtLen : (uint32_t)sizeof(vdec_1080p_au0)) :
					    (do_hevc720_10b ? (use_ext_hevc720 ? gVcpOpenExtLen : (uint32_t)sizeof(vdec_hevc_720p_hdr10_au0)) :
					    (do_720 ? (use_ext_720 ? gVcpOpenExtLen : (uint32_t)sizeof(kVcpMulti720Au0)) :
					    (do_hevc320 ? (uint32_t)sizeof(kVcpHevc320Au0) :
					    (do_320 ? (uint32_t)sizeof(kVcpMulti320Au0) :
					    (do_multi ? (uint32_t)sizeof(kVcpMultiAu0) :
					    (do_disp ? VCP_DISP_AU_BYTES : (uint32_t)sizeof(kVcpH264SpsPps64)))))));
					gVcpCtx.keepalive_ms = do_keepalive ? 1000u : 0u;
					gVcpCtx.keepalive_ran = false;
					gVcpCtx.defer_halt = do_persist_open;
					gVcpCtx.keep_session = do_persist_open;
					rc = vcp_p2a_run_hyp_sps_cold(&gVcpCtx, 4000u,
					    (do_1080 || do_hevc720_10b) ? 6000u : ((do_720 || do_hevc320) ? 4000u : 2000u),
					    (void *)gDataKva[0], gVcpCtx.regions[0].payload_bytes,
					    gD8WorkPagePas, need_d8_p,
					    gD0BsPa, sps_len);
					gVcpCtx.keepalive_ms = 0u;
					if (do_keepalive) {
						printf("vcp: keepalive ran=%u ms=%u actual_ms=%u pc=%#x->%#x st=%#x->%#x\n",
						    gVcpCtx.keepalive_ran ? 1u : 0u,
						    1000u, gVcpCtx.keepalive_actual_ms,
						    gVcpCtx.keepalive_pc_before, gVcpCtx.keepalive_pc_after,
						    gVcpCtx.keepalive_st_before, gVcpCtx.keepalive_st_after);
					}
					if (!gVcpCtx.persistent_open) {
						gVcpCtx.expect_bitdepth = 0u;
						gVcpCtx.allow_any_fourcc = false;
						gVcpCtx.multi_au_count = 0u;
						gVcpCtx.multi_bs_kva = NULL;
						gVcpCtx.sps_bs_pas = NULL;
						gVcpCtx.d5_input = false;
						gVcpCtx.lat_cycle = false;
						gVcpCtx.split_hw = false;
						gVcpCtx.split_fb = false;
						gVcpCtx.lat_map = false;
						gVcpCtx.full_au = false;
						gVcpCtx.idr_pas = NULL;
						gVcpCtx.ube_pas = NULL;
					} else {
						gVcpCtx.last_error = VCP_OK;
					}
				} else {
					rc = vcp_p2a_run_hyp_init_deinit_cold(&gVcpCtx, 4000u, 2000u,
					    (const void *)gDataKva[0], gVcpCtx.regions[0].payload_bytes,
					    gD8WorkPagePas, need_d8_p);
				}
				if (!had_rules && gVcpCtx.el2_dirty) {
					vcp_log_ffa5_table("ffa5", gVcpCtx.ffa5_res,
					    gVcpCtx.hyp_rules_ok_mask);
				}
				vcp_log_p1a2_traces();
				vcp_log_ro_diag();
				if (!gVcpCtx.persistent_open)
					vcp_release_buffers_locked();
			} else {
				gVcpCtx.last_error = rc;
			}
		} else if (rc == VCP_OK) {
			rc = VCP_ERR_HYP_UNSUPPORTED;
			gVcpCtx.last_error = rc;
		}
		if (do_persist_open) {
			if (gVcpCtx.persistent_open) gVcpCtx.multi_au_count = 0u;
			printf("vcp: %s rc=%d persist_open=%u codec_open=%u state=%s\n",
			    cmd, rc, gVcpCtx.persistent_open ? 1u : 0u,
			    gVcpCtx.codec_session_open ? 1u : 0u, vcp_state_name(gVcpCtx.state));
		}
		vcp_format_status_locked();
		if (do_sps_pwr) {
			const struct vcp_vde_pwr_res *vr = &gVcpCtx.vde_pwr;
			printf("vcp: %s rc=%d vde_pwr=(ok=%u rc=%d stp=%u pre=%#x,%#x on=%#x,%#x post=%#x,%#x) %s",
			    cmd, rc, vr->ok ? 1u : 0u, vr->rc, vr->step,
			    vr->pre_e34, vr->pre_e38, vr->on_e34, vr->on_e38,
			    vr->post_e34, vr->post_e38, gVcpStatusBuf);
		} else {
			printf("vcp: %s rc=%d %s", cmd, rc, gVcpStatusBuf);
		}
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

/* Strict Annex-B SPS(7) -> PPS(8) -> optional SEI(6)/AUD(9) -> IDR(5)
 * header validation for the caller-supplied extradata ABI (shared with the
 * host ABI test via hakios.mt6895_vcp_ioctl.h).  Rejects in-band SPS/PPS
 * after the first IDR: the firmware 0xc005 parser trap is what kills the
 * session.  Both 3-byte and 4-byte start codes are accepted. */
static int
vcp_stream_ext_validate(uint32_t codec, const uint8_t *buf, uint32_t len)
{
	if (codec == HK_VCP_CODEC_H264)
		return hk_vcp_stream_ext_validate_h264(buf, len) ? 0 : EINVAL;
	if (codec == HK_VCP_CODEC_HEVC)
		return hk_vcp_stream_ext_validate_hevc(buf, len) ? 0 : EINVAL;
	return EINVAL;
}

struct vcp_stream_open_outcome {
	bool     ready;
	int      werr;
	uint32_t session_id;
	uint32_t state;
	int      status;
	uint32_t fourcc;
	uint32_t pic_w, pic_h;
	uint32_t buf_w, buf_h;
	uint32_t raw_bytes;
};

/* Serialize the extradata staging + vcp_cdev_write() window with the
 * legacy STREAM_OPEN path, then report the resulting persistent session
 * state.  When want_meta is true the exact first-IDR VSI/fb metadata must
 * be present or the session is closed and the open fails closed. */
static int
vcp_stream_open_with_ext(const char *cmd, const uint8_t *ext, uint32_t len,
    bool want_meta, struct vcp_stream_open_outcome *out)
{
	memset(out, 0, sizeof(*out));
	out->state = HK_VCP_STREAM_STATE_ERROR;
	out->status = VCP_ERR_NOT_READY;
	char cmd_buf[32];
	size_t cmd_len = strlen(cmd);
	if (cmd_len == 0u || cmd_len >= sizeof(cmd_buf)) return EINVAL;
	memcpy(cmd_buf, cmd, cmd_len + 1u);
	char uio_buf[UIO_SIZEOF(1)];
	uio_t uio = uio_createwithbuffer(1, 0, UIO_SYSSPACE, UIO_WRITE, uio_buf, sizeof(uio_buf));
	if (uio == NULL) return ENOMEM;

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if (gVcpCtx.persistent_open || gVcpOpenExtActive || gVcpStreamOpenInProgress) {
		lck_mtx_unlock(&gVcpLock);
		return EBUSY;
	}
	memcpy(gVcpOpenExtBuf, ext, len);
	gVcpOpenExtLen = len;
	gVcpOpenExtActive = true;
	gVcpStreamOpenInProgress = true;
	lck_mtx_unlock(&gVcpLock);

	uio_addiov(uio, CAST_USER_ADDR_T(cmd_buf), cmd_len);
	int werr = vcp_cdev_write(0, uio, 0);

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	gVcpOpenExtActive = false;
	gVcpOpenExtLen = 0u;
	gVcpStreamOpenInProgress = false;
	bool ready = gVcpCtx.persistent_open && gVcpCtx.codec_session_open &&
	    gVcpCtx.state == VCP_ST_PERSISTENT_READY;
	uint32_t fcc = gVcpCtx.p2a.vsi_fourcc;
	uint32_t pw = gVcpCtx.p2a.vsi_pic_w, ph = gVcpCtx.p2a.vsi_pic_h;
	uint32_t bw = gVcpCtx.p2a.vsi_buf_w, bh = gVcpCtx.p2a.vsi_buf_h;
	uint32_t raw = gVcpCtx.fb_probe_bytes;
	uint64_t max_b = (uint64_t)gVcpCtx.fb_pages_per_buf * VCP_PAGE_4K;
	bool meta_bad = false;
	if (ready && want_meta &&
	    (fcc == 0u || pw == 0u || ph == 0u || bw == 0u || bh == 0u ||
	     raw == 0u || raw > max_b)) {
		bool was_open = false;
		int deinit_rc = VCP_OK, stop_rc = VCP_OK;
		printf("vcp: %s missing/invalid VSI metadata fcc=%#x pic=%ux%u buf=%ux%u raw=%u max=%llu\n",
		    cmd, fcc, pw, ph, bw, bh, raw, (unsigned long long)max_b);
		vcp_stream_close_locked(&was_open, &deinit_rc, &stop_rc);
		ready = false;
		meta_bad = true;
	}
	out->werr = werr;
	if (ready) {
		gVcpStreamRequeuedMask = 0u;
		gVcpStreamServedThisAu = 0u;
		gVcpStreamDrainMode = 0u;
		vcp_fb_fifo_reset();
		out->ready = true;
		out->session_id = 1u;
		out->state = HK_VCP_STREAM_STATE_READY;
		out->status = VCP_OK;
		out->fourcc = fcc;
		out->pic_w = pw; out->pic_h = ph;
		out->buf_w = bw; out->buf_h = bh;
		out->raw_bytes = raw;
	} else {
		out->session_id = 0u;
		out->state = (meta_bad || gVcpCtx.state == VCP_ST_QUARANTINED) ?
		    HK_VCP_STREAM_STATE_ERROR : HK_VCP_STREAM_STATE_CLOSED;
		out->status = meta_bad ? VCP_ERR_NOT_READY :
		    (gVcpCtx.last_error != VCP_OK ? gVcpCtx.last_error : VCP_ERR_NOT_READY);
	}
	lck_mtx_unlock(&gVcpLock);
	return 0;
}

static int
vcp_stream_open_ioctl_ext(struct hakios_vcp_stream_open_ext *req)
{
	req->session_id = 0u;
	req->state = HK_VCP_STREAM_STATE_ERROR;
	req->status = VCP_ERR_BAD_ARG;
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->flags != 0u ||
	    req->reserved != 0u || req->extradata_ptr == 0u || req->extradata_len < 12u ||
	    req->extradata_len > VCP_STREAM_EXT_MAX_BYTES)
		return EINVAL;
	/* Frozen 56-byte ABI: 720p H.264 keeps stream-open-720; 1080p H.264 maps
	 * to stream-open-1080; HEVC 720p Main10 maps to stream-open-hevc-720-10b. */
	const char *cmd = NULL;
	if (req->codec == HK_VCP_CODEC_H264 && req->bitdepth == 8u) {
		if (req->width == 1280u && req->height == 720u) cmd = "stream-open-720";
		else if (req->width == 1920u && req->height == 1080u) cmd = "stream-open-1080";
	} else if (req->codec == HK_VCP_CODEC_HEVC && req->bitdepth == 10u &&
	    req->width == 1280u && req->height == 720u) {
		cmd = "stream-open-hevc-720-10b";
	}
	if (!cmd) return EOPNOTSUPP;
	uint32_t len = req->extradata_len;
	uint8_t *tmp = kalloc_data(len, Z_WAITOK);
	if (!tmp) return ENOMEM;
	int err = copyin((user_addr_t)req->extradata_ptr, tmp, len);
	if (err == 0) err = vcp_stream_ext_validate(req->codec, tmp, len);
	if (err != 0) { kfree_data(tmp, len); return err; }

	struct vcp_stream_open_outcome out;
	int oerr = vcp_stream_open_with_ext(cmd, tmp, len, false, &out);
	kfree_data(tmp, len);
	if (oerr != 0) return oerr;
	req->session_id = out.session_id;
	req->state = out.state;
	req->status = out.status;
	printf("vcp: ioctl stream-open-ext cmd=%s werr=%d status=%d state=%u session=%u\n",
	    cmd, out.werr, req->status, req->state, req->session_id);
	if (out.werr != 0 && !out.ready) return out.werr;
	return 0;
}

static int
vcp_stream_open_ioctl_v2(struct hakios_vcp_stream_open_v2 *req)
{
	req->session_id = 0u;
	req->state = HK_VCP_STREAM_STATE_ERROR;
	req->status = VCP_ERR_BAD_ARG;
	req->fourcc = 0u;
	req->pic_w = 0u; req->pic_h = 0u;
	req->buf_w = 0u; req->buf_h = 0u;
	req->raw_bytes = 0u;
	if (req->abi_version != HAKIOS_VCP_STREAM_OPEN_V2_ABI || req->flags != 0u ||
	    req->extradata_ptr == 0u || req->extradata_len < 12u ||
	    req->extradata_len > VCP_STREAM_EXT_MAX_BYTES)
		return EINVAL;
	/* Whitelist: 1920x1080 8-bit H.264 and 1280x720 10-bit HEVC Main10.
	 * Everything else is fail-closed (never falls back to a cold fixture). */
	const char *cmd = NULL;
	if (req->codec == HK_VCP_CODEC_H264 && req->width == 1920u &&
	    req->height == 1080u && req->bitdepth == 8u)
		cmd = "stream-open-1080";
	else if (req->codec == HK_VCP_CODEC_HEVC && req->width == 1280u &&
	    req->height == 720u && req->bitdepth == 10u)
		cmd = "stream-open-hevc-720-10b";
	if (!cmd) return EOPNOTSUPP;
	uint32_t len = req->extradata_len;
	uint8_t *tmp = kalloc_data(len, Z_WAITOK);
	if (!tmp) return ENOMEM;
	int err = copyin((user_addr_t)req->extradata_ptr, tmp, len);
	if (err == 0) err = vcp_stream_ext_validate(req->codec, tmp, len);
	if (err != 0) { kfree_data(tmp, len); return err; }

	struct vcp_stream_open_outcome out;
	int oerr = vcp_stream_open_with_ext(cmd, tmp, len, true, &out);
	kfree_data(tmp, len);
	if (oerr != 0) return oerr;
	req->session_id = out.session_id;
	req->state = out.state;
	req->status = out.status;
	req->fourcc = out.fourcc;
	req->pic_w = out.pic_w; req->pic_h = out.pic_h;
	req->buf_w = out.buf_w; req->buf_h = out.buf_h;
	req->raw_bytes = out.raw_bytes;
	printf("vcp: ioctl stream-open-v2 cmd=%s werr=%d status=%d state=%u session=%u fcc=%#x pic=%ux%u buf=%ux%u raw=%u\n",
	    cmd, out.werr, req->status, req->state, req->session_id,
	    req->fourcc, req->pic_w, req->pic_h, req->buf_w, req->buf_h, req->raw_bytes);
	if (out.werr != 0 && !out.ready) return out.werr;
	return 0;
}

static int
vcp_stream_open_ioctl(struct hakios_vcp_stream_open *req)
{
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->flags != 0u ||
	    req->reserved != 0u)
		return EINVAL;
	const char *cmd = NULL;
	if (req->codec == HK_VCP_CODEC_H264 && req->bitdepth == 8u) {
		if (req->width == 320u && (req->height == 180u || req->height == 192u)) {
			cmd = "stream-open-320";
		} else if (req->width == 1280u && req->height == 720u) {
			cmd = "stream-open-720";
		}
	}
	req->session_id = 0u;
	req->state = HK_VCP_STREAM_STATE_ERROR;
	req->status = VCP_ERR_BAD_ARG;
	if (!cmd) return EOPNOTSUPP;

	char cmd_buf[32];
	size_t cmd_len = strlen(cmd);
	if (cmd_len >= sizeof(cmd_buf)) return EINVAL;
	memcpy(cmd_buf, cmd, cmd_len + 1u);
	char uio_buf[UIO_SIZEOF(1)];
	uio_t uio = uio_createwithbuffer(1, 0, UIO_SYSSPACE, UIO_WRITE, uio_buf, sizeof(uio_buf));
	if (uio == NULL) return ENOMEM;

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	bool busy = gVcpCtx.persistent_open || gVcpStreamOpenInProgress;
	if (!busy) gVcpStreamOpenInProgress = true;
	lck_mtx_unlock(&gVcpLock);
	if (busy) return EBUSY;

	uio_addiov(uio, CAST_USER_ADDR_T(cmd_buf), cmd_len);
	int werr = vcp_cdev_write(0, uio, 0);

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	gVcpStreamOpenInProgress = false;
	bool ready = gVcpCtx.persistent_open && gVcpCtx.codec_session_open &&
	    gVcpCtx.state == VCP_ST_PERSISTENT_READY;
	req->session_id = ready ? 1u : 0u;
	if (ready) {
		gVcpStreamRequeuedMask = 0u;
		gVcpStreamServedThisAu = 0u;
		gVcpStreamDrainMode = 0u;
		vcp_fb_fifo_reset();
	}
	req->state = ready ? HK_VCP_STREAM_STATE_READY :
	    (gVcpCtx.state == VCP_ST_QUARANTINED ? HK_VCP_STREAM_STATE_ERROR : HK_VCP_STREAM_STATE_CLOSED);
	req->status = ready ? VCP_OK :
	    (gVcpCtx.last_error != VCP_OK ? gVcpCtx.last_error : VCP_ERR_NOT_READY);
	lck_mtx_unlock(&gVcpLock);
	printf("vcp: ioctl stream-open cmd=%s werr=%d status=%d state=%u session=%u\n",
	    cmd, werr, req->status, req->state, req->session_id);
	if (werr != 0 && !ready) return werr;
	return 0;
}

static int
vcp_stream_submit_ioctl(struct hakios_vcp_stream_submit *req)
{
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->session_id != 1u ||
	    req->flags != 0u || req->au_len == 0u ||
	    req->au_len > HK_VCP_STREAM_MAX_AU_BYTES || req->au_ptr == 0u)
		return EINVAL;

	uint32_t len = req->au_len;
	uint8_t *kbuf = kalloc_data(len, Z_WAITOK);
	if (kbuf == NULL) return ENOMEM;
	int err = copyin((user_addr_t)req->au_ptr, kbuf, len);
	if (err != 0) {
		kfree_data(kbuf, len);
		return err;
	}

	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if ((gVcpCtx.dma_pending || gVcpCtx.engine_held) &&
	    gVcpCtx.persistent_open && gVcpCtx.codec_session_open) {
		int qrc = vcp_live_quiesce_callbacks(&gVcpCtx, 1000u, gD8WorkPagePas, VCP_D8_WORK_PAGES);
		printf("vcp: ioctl stream-submit pre-quiesce rc=%d dma=%#x held=%#x\n",
		    qrc, gVcpCtx.dma_pending, gVcpCtx.engine_held);
	}
	if (!gVcpCtx.persistent_open || !gVcpCtx.codec_session_open) {
		lck_mtx_unlock(&gVcpLock);
		kfree_data(kbuf, len);
		req->result = VCP_ERR_NOT_READY;
		req->fb_display = gVcpCtx.p2a.idr.fb_display;
		req->stage = gVcpCtx.p2a.stage;
		req->error_map = gVcpCtx.p2a.idr.error_map;
		req->unexpected_msg = gVcpCtx.p2a.unexpected_msg_id;
		req->out_flags = 0u;
		return ENOTCONN;
	}
	gVcpStreamRequeuedMask = 0u;
	gVcpStreamServedThisAu = 0u;
	gVcpStreamDrainMode = 0u;
	int rc;
	/* In-band SPS/PPS (or HEVC VPS/SPS/PPS) on the SUBMIT seam trips the
	 * firmware 0xc005 parser trap; parameter sets belong in the open
	 * extradata only. */
	uint32_t vcp_codec = (gVcpCtx.codec_id == VCP_VDEC_CODEC_H265) ?
	    HK_VCP_CODEC_HEVC : HK_VCP_CODEC_H264;
	if (hk_vcp_au_has_param_set(vcp_codec, kbuf, len)) {
		printf("vcp: ioctl stream-submit reject in-band parameter set len=%u\n", len);
		rc = VCP_ERR_BAD_ARG;
	} else {
		rc = vcp_stream_submit_locked(kbuf, len);
	}
	req->result = rc;
	gVcpLastSubmitRc = rc; gVcpLastSubmitLen = len; gVcpLastSubmitInband = (rc == VCP_ERR_BAD_ARG && hk_vcp_au_has_param_set(vcp_codec, kbuf, len)) ? 1 : 0;
	req->fb_display = gVcpCtx.p2a.idr.fb_display;
	req->stage = gVcpCtx.p2a.stage;
	req->error_map = gVcpCtx.p2a.idr.error_map;
	req->unexpected_msg = gVcpCtx.p2a.unexpected_msg_id;
	req->out_flags = (gVcpCtx.dma_pending ? HK_VCP_STREAM_OUT_DMA_PENDING : 0u) |
	    (gVcpCtx.engine_held ? HK_VCP_STREAM_OUT_ENGINE_HELD : 0u) |
	    (gVcpCtx.vde_pwr.vde0_on ? HK_VCP_STREAM_OUT_VDE0_ON : 0u) |
	    (gVcpCtx.vde_pwr.vde1_on ? HK_VCP_STREAM_OUT_VDE1_ON : 0u);
	lck_mtx_unlock(&gVcpLock);
	kfree_data(kbuf, len);
	printf("vcp: ioctl stream-submit rc=%d len=%u fb_disp=%u stage=%u flags=%#x\n",
	    rc, len, req->fb_display, req->stage, req->out_flags);
	return 0;
}

/* End-of-stream drain: see vcp_p2a_eos_drain_live. Sends A004 DRAIN so the
 * last reordered frames leave the firmware DPB and become visible to
 * READ_FRAME. Safe to call more than once; a second call when the session is
 * already drained just gets a status-0 DRAIN_ACK back from the firmware. */
static int
vcp_stream_drain_ioctl(struct hakios_vcp_stream_drain *req)
{
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->session_id != 1u ||
	    req->flags != 0u || req->reserved != 0u)
		return EINVAL;
	uint32_t timeout_ms = req->deadline_ms ? req->deadline_ms : 2000u;
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if (!gVcpCtx.persistent_open || !gVcpCtx.codec_session_open) {
		lck_mtx_unlock(&gVcpLock);
		req->status = VCP_ERR_NOT_READY;
		return ENOTCONN;
	}
	if (gVcpCtx.dma_pending || gVcpCtx.engine_held) {
		int qrc = vcp_live_quiesce_callbacks(&gVcpCtx, 1000u, gD8WorkPagePas, VCP_D8_WORK_PAGES);
		if (qrc != VCP_OK || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			req->status = VCP_ERR_NOT_READY;
			lck_mtx_unlock(&gVcpLock);
			return EBUSY;
		}
	}
	int rc = vcp_p2a_eos_drain_live(&gVcpCtx, timeout_ms, gD8WorkPagePas, VCP_D8_WORK_PAGES);
	/* The last normal AU left "one frame per AU" set, and the drain flushes
	 * the firmware DPB into the display ring/FIFO *after* that.  Clear it so
	 * each subsequent READ_FRAME may pop one of the drained frames instead of
	 * returning EAGAIN forever. */
	if (rc == VCP_OK) {
		gVcpStreamServedThisAu = 0u;
		gVcpStreamDrainMode = 1u;
	}
	req->status = rc;
	gVcpLastDrainRc = rc;
	lck_mtx_unlock(&gVcpLock);
	printf("vcp: ioctl stream-drain status=%d\n", rc);
	return 0;
}

static int
vcp_stream_close_ioctl(struct hakios_vcp_stream_close *req)
{
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->session_id != 1u ||
	    req->flags != 0u)
		return EINVAL;
	bool was_open = false;
	int deinit_rc = VCP_OK, stop_rc = VCP_OK;
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if (gVcpStreamOpenInProgress) {
		lck_mtx_unlock(&gVcpLock);
		req->was_open = 0u;
		req->deinit_rc = VCP_OK;
		req->stop_rc = VCP_OK;
		req->status = VCP_ERR_BAD_ARG;
		req->state = HK_VCP_STREAM_STATE_ERROR;
		return EBUSY;
	}
	gVcpStreamRequeuedMask = 0u;
	if (gVcpCtx.persistent_open)
		vcp_stream_close_locked(&was_open, &deinit_rc, &stop_rc);
	req->was_open = was_open ? 1u : 0u;
	req->deinit_rc = deinit_rc;
	req->stop_rc = stop_rc;
	req->status = deinit_rc != VCP_OK ? deinit_rc : stop_rc;
	req->state = (deinit_rc == VCP_OK && stop_rc == VCP_OK && !gVcpCtx.persistent_open) ?
	    HK_VCP_STREAM_STATE_CLOSED : HK_VCP_STREAM_STATE_ERROR;
	lck_mtx_unlock(&gVcpLock);
	printf("vcp: ioctl stream-close was_open=%u deinit=%d stop=%d status=%d state=%u\n",
	    req->was_open, deinit_rc, stop_rc, req->status, req->state);
	return 0;
}

/* Copy the most recently decoded FB out of the persistent codec session.
 * The FW display counter increments once per displayed frame; FB slots are
 * recycled 0..9. The frame bytes are copied through a kernel bounce buffer so
 * the VCP lock is never held across copyout. */
static int
vcp_stream_read_frame_ioctl(struct hakios_vcp_stream_read_frame *req)
{
	if (req->abi_version != HAKIOS_VCP_STREAM_ABI_VERSION || req->session_id != 1u ||
	    req->flags != 0u || req->dst_ptr == 0u || req->dst_len == 0u)
		return EINVAL;

	uint32_t stride_b = 0u, vis_b = 0u;
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if (!gVcpCtx.persistent_open || !gVcpCtx.codec_session_open) {
		lck_mtx_unlock(&gVcpLock);
		return ENOTCONN;
	}
	if (!gVcpCtx.fb_probe || gVcpCtx.fb_pages_per_buf == 0u) {
		lck_mtx_unlock(&gVcpLock);
		return EBUSY;
	}
	stride_b = gVcpCtx.fb_pages_per_buf * VCP_PAGE_4K;
	vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : stride_b;
	if (vis_b == 0u || vis_b > stride_b) {
		lck_mtx_unlock(&gVcpLock);
		return EIO;
	}
	if (req->dst_len < vis_b) {
		req->bytes = vis_b;
		lck_mtx_unlock(&gVcpLock);
		return EOVERFLOW;
	}
	lck_mtx_unlock(&gVcpLock);

	uint8_t *kbuf = kalloc_data(vis_b, Z_WAITOK);
	if (kbuf == NULL) return ENOMEM;

	uint32_t idx = 0u, disp = 0u, fcc = 0u, pw = 0u, ph = 0u, bw = 0u, bh = 0u;
	int err = 0;
	uint32_t stage = 0u;
	gVcpLastReadRc = 0; gVcpLastReadStage = 0u; gVcpLastReadErrno = 0u;
	gVcpLastReadIdx = 0u; gVcpLastReadMask = 0u; gVcpLastRequeueRc = 0;
	lck_mtx_lock(&gVcpLock);
	vcp_init_ops_locked();
	if (!gVcpCtx.persistent_open || !gVcpCtx.codec_session_open) {
		err = ENOTCONN;
		goto out_unlock;
	}
	if (!gVcpCtx.fb_probe || gVcpCtx.fb_pages_per_buf == 0u) {
		err = EBUSY;
		goto out_unlock;
	}
	if (gVcpCtx.dma_pending || gVcpCtx.engine_held) {
		stage = 1u;
		int qrc = vcp_live_quiesce_callbacks(&gVcpCtx, 1000u, gD8WorkPagePas, VCP_D8_WORK_PAGES);
		gVcpLastRequeueRc = qrc;
		if (qrc != VCP_OK || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			err = EBUSY;
			goto out_unlock;
		}
	}
	stride_b = gVcpCtx.fb_pages_per_buf * VCP_PAGE_4K;
	vis_b = gVcpCtx.fb_probe_bytes ? gVcpCtx.fb_probe_bytes : stride_b;
	if (vis_b == 0u || vis_b > stride_b || req->dst_len < vis_b) {
		err = (req->dst_len < vis_b) ? EOVERFLOW : EIO;
		req->bytes = vis_b;
		goto out_unlock;
	}
	uint8_t *vsi = (uint8_t *)gVcpCtx.persist_shm0_va + gVcpCtx.p2a.vsi_offset;
	uint32_t rd = 0u, wr = 0u, cnt = 0u;
	uint32_t q1_rd = 0u, q1_wr = 0u, q1_cnt = 0u;
	uint32_t q1_mask = 0u, requeue_mask = 0u;
	bool ring_ok = false, display_ok = false, served_frame = false;
	for (uint32_t tries = 0u; tries < 40u; tries++) {
		FlushPoC_DcacheRegion((vm_offset_t)vsi, 0x1a30u);
		memcpy(&rd, vsi + 0x1a20, 4);
		memcpy(&wr, vsi + 0x1a24, 4);
		memcpy(&cnt, vsi + 0x1a28, 4);
		memcpy(&q1_rd, vsi + 0xe10, 4);
		memcpy(&q1_wr, vsi + 0xe14, 4);
		memcpy(&q1_cnt, vsi + 0xe18, 4);
		/* Display ring wr/cnt can differ while FW holds reorder frames
		 * (observed +1/+2 delta); trust bounds and consume by rd/cnt. */
		display_ok = (rd < 64u && wr < 64u && cnt <= 64u);
		if (display_ok) { ring_ok = true; break; }
		if (tries != 0u && tries % 8u == 0u)
			printf("vcp: stream-read-frame ring wait#%u q2=(%u,%u,%u) q1=(%u,%u,%u)\n",
			    tries, rd, wr, cnt, q1_rd, q1_wr, q1_cnt);
		delay(50);
	}
	gVcpLastQ2Rd = rd; gVcpLastQ2Wr = wr; gVcpLastQ2Cnt = cnt;
	gVcpLastQ1Rd = q1_rd; gVcpLastQ1Wr = q1_wr; gVcpLastQ1Cnt = q1_cnt;
	if (!ring_ok) {
		stage = 2u;
		printf("vcp: ioctl stream-read-frame bad display ring q2=(%u,%u,%u) q1=(%u,%u,%u)\n",
		    rd, wr, cnt, q1_rd, q1_wr, q1_cnt);
		err = EIO;
		goto out_unlock;
	}
	/* Parse q1 free ring (firmware-released FB handles), then fully drain
	 * q2 display ring into the kernel FIFO like stock PUT_FB callback. */
	for (uint32_t i = 0u; i < q1_cnt; i++) {
		uint64_t handle = 0ull;
		uint32_t ent = (q1_rd + i) & 63u;
		memcpy(&handle, vsi + 0x210u + ent * 48u, 8);
		if (handle < VCP_STREAM_FB_COOKIE ||
		    (handle - VCP_STREAM_FB_COOKIE) >= VCP_IDR_FB_COUNT) {
			stage = 4u;
			printf("vcp: ioctl stream-read-frame bad free handle=%#llx ent=%u\n",
			    (unsigned long long)handle, ent);
			err = EIO;
			goto out_unlock;
		}
		q1_mask |= (1u << (uint32_t)(handle - VCP_STREAM_FB_COOKIE));
	}
	if (q1_cnt > 0u) {
		uint32_t zero_cnt = 0u;
		memcpy(vsi + 0xe10, &q1_wr, 4);
		memcpy(vsi + 0xe18, &zero_cnt, 4);
	}
	if (cnt > 0u) {
		for (uint32_t i = 0u; i < cnt; i++) {
			uint64_t handle = 0ull;
			uint32_t ent = (rd + i) & 63u;
			memcpy(&handle, vsi + 0xe20u + ent * 48u, 8);
			if (handle < VCP_STREAM_FB_COOKIE ||
			    (handle - VCP_STREAM_FB_COOKIE) >= VCP_IDR_FB_COUNT) {
				stage = 5u;
				printf("vcp: ioctl stream-read-frame bad fb handle=%#llx ent=%u\n",
				    (unsigned long long)handle, ent);
				err = EIO;
				goto out_unlock;
			}
			if (gVcpFbFifoCount >= VCP_FB_FIFO_CAP) {
				stage = 12u;
				printf("vcp: stream-read-frame fb fifo full cnt=%u\n", gVcpFbFifoCount);
				err = EOVERFLOW;
				goto out_unlock;
			}
			uint32_t fidx = (uint32_t)(handle - VCP_STREAM_FB_COOKIE);
			gVcpFbFifo[gVcpFbFifoTail] = fidx;
			gVcpFbFifoTail = (gVcpFbFifoTail + 1u) & (VCP_FB_FIFO_CAP - 1u);
			gVcpFbFifoCount++;
		}
		/* Advance consumer over all queued display entries (stock behavior). */
		memcpy(vsi + 0x1a20, &wr, 4);
		uint32_t zero_cnt = 0u;
		memcpy(vsi + 0x1a28, &zero_cnt, 4);
		gVcpCtx.p2a.idr.fb_display = 0u;
		vcp_fb_fifo_recompute_mask();
	}
	if (q1_cnt > 0u || cnt > 0u) FlushPoC_DcacheRegion((vm_offset_t)vsi, 0x1a30u);
	if (gVcpStreamServedThisAu != 0u && gVcpStreamDrainMode == 0u) {
		/* q1 slots already returned to FW are safe to recycle even while
		 * this AU has emitted its single display frame. */
		requeue_mask |= (q1_mask & ~gVcpFbFifoMask);
		if (requeue_mask == 0u) {
			stage = 11u;
			err = EAGAIN;
			goto out_unlock;
		}
	} else if (gVcpFbFifoCount > 0u) {
		served_frame = true;
		gVcpStreamServedThisAu = 1u;
		idx = gVcpFbFifo[gVcpFbFifoHead];
		gVcpFbFifoHead = (gVcpFbFifoHead + 1u) & (VCP_FB_FIFO_CAP - 1u);
		gVcpFbFifoCount--;
		vcp_fb_fifo_recompute_mask();
		gVcpLastReadIdx = idx;
		const uint8_t *src = gVcpCtx.fb_probe + (size_t)stride_b * idx;
		FlushPoC_DcacheRegion((vm_offset_t)src, vis_b);
		memcpy(kbuf, src, vis_b);
		requeue_mask |= (1u << idx);
		/* Deferred q1 handles for other FIFO-held slots stay parked until
		 * their frame is consumed; q1 handles for non-held slots return now. */
		requeue_mask |= (q1_mask & ~gVcpFbFifoMask);
	} else {
		gVcpLastReadIdx = 0u;
		requeue_mask |= (q1_mask & ~gVcpFbFifoMask);
		if (requeue_mask == 0u) {
			stage = 6u;
			err = EAGAIN;
			goto out_unlock;
		}
	}
	gVcpLastReadMask = requeue_mask;
	for (uint32_t slot = 0u; slot < VCP_IDR_FB_COUNT; slot++) {
		if (!(requeue_mask & (1u << slot)))
			continue;
		if (gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			int qrc0 = vcp_live_quiesce_callbacks(&gVcpCtx, 1000u, gD8WorkPagePas, VCP_D8_WORK_PAGES);
			gVcpLastRequeueRc = qrc0;
			if (qrc0 != VCP_OK || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
				stage = 7u;
				err = EBUSY;
				goto out_unlock;
			}
		}
		int rrc = vcp_p2a_requeue_fb_live(&gVcpCtx, 500u,
		    gVcpCtx.persist_shm0_va, slot, gD8WorkPagePas, VCP_D8_WORK_PAGES);
		gVcpLastRequeueRc = rrc;
		if (rrc != VCP_OK) {
			stage = 8u;
			printf("vcp: ioctl stream-read-frame requeue idx=%u rc=%d\n", slot, rrc);
			err = (rrc < 0) ? -rrc : rrc;
			goto out_unlock;
		}
		gVcpStreamRequeuedMask |= (1u << slot);
		if (gVcpCtx.dma_pending || gVcpCtx.engine_held) {
			int qrc1 = vcp_live_quiesce_callbacks(&gVcpCtx, 1000u, gD8WorkPagePas, VCP_D8_WORK_PAGES);
			gVcpLastRequeueRc = qrc1;
			if (qrc1 != VCP_OK || gVcpCtx.dma_pending || gVcpCtx.engine_held) {
				stage = 9u;
				err = EBUSY;
				goto out_unlock;
			}
		}
	}
	if (!served_frame) {
		/* only q1/free slots were recycled; no display frame yet */
		stage = 10u;
		err = EAGAIN;
		goto out_unlock;
	}
	fcc = gVcpCtx.p2a.vsi_fourcc;
	pw = gVcpCtx.p2a.vsi_pic_w;
	ph = gVcpCtx.p2a.vsi_pic_h;
	bw = gVcpCtx.p2a.vsi_buf_w;
	bh = gVcpCtx.p2a.vsi_buf_h;
	req->bytes = vis_b;
	req->fb_index = idx;
	req->fb_display = disp;
	req->fourcc = fcc;
	req->pic_w = pw;
	req->pic_h = ph;
	req->buf_w = bw;
	req->buf_h = bh;
	gVcpLastReadStage = stage; gVcpLastReadErrno = 0u; gVcpLastReadRc = 0;
out_unlock:
	if (err != 0) {
		gVcpLastReadStage = stage;
		gVcpLastReadErrno = (uint32_t)(err < 0 ? -err : err);
		gVcpLastReadRc = (err < 0) ? err : -err;
	}
	lck_mtx_unlock(&gVcpLock);
	if (err == 0)
		err = copyout(kbuf, (user_addr_t)req->dst_ptr, vis_b);
	kfree_data(kbuf, vis_b);
	if (err == 0)
		printf("vcp: ioctl stream-read-frame idx=%u disp=%u q2=(%u,%u,%u) q1m=%#x mask=%#x newrd=%u newcnt=%u fb_sent=%u bytes=%u fourcc=%#x pic=%ux%u buf=%ux%u\n",
		    idx, disp, rd, wr, cnt, q1_mask, requeue_mask,
		    (rd + 1u) & 63u, cnt ? cnt - 1u : 0u,
		    gVcpCtx.p2a.idr.fb_sent, vis_b, fcc, pw, ph, bw, bh);
	return err;
}

static int
vcp_cdev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data,
    __unused int fflag, __unused struct proc *p)
{
	switch (cmd) {
	case VCPIOC_STREAM_OPEN: {
		struct hakios_vcp_stream_open req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_open_ioctl(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_OPEN_EXT: {
		struct hakios_vcp_stream_open_ext req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_open_ioctl_ext(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_OPEN_V2: {
		struct hakios_vcp_stream_open_v2 req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_open_ioctl_v2(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_SUBMIT: {
		struct hakios_vcp_stream_submit req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_submit_ioctl(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_CLOSE: {
		struct hakios_vcp_stream_close req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_close_ioctl(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_READ_FRAME: {
		struct hakios_vcp_stream_read_frame req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_read_frame_ioctl(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	case VCPIOC_STREAM_DRAIN: {
		struct hakios_vcp_stream_drain req;
		memcpy(&req, data, sizeof(req));
		int rc = vcp_stream_drain_ioctl(&req);
		memcpy(data, &req, sizeof(req));
		return rc;
	}
	default:
		return ENOTTY;
	}
}

static const struct cdevsw gVcpCdevsw = {
	.d_open = vcp_cdev_open,
	.d_close = vcp_cdev_close,
	.d_read = vcp_cdev_read,
	.d_write = vcp_cdev_write,
	.d_ioctl = vcp_cdev_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = eno_strat,
	.d_type = 0,
};

/* Ask, before loader_return() stops the other processors, whether the VCP is
 * in a state that can be handed back.  False means the RETURN must be refused
 * and the running system kept whole (cold reset is required to clear VCP). */
bool
hakios_vcp_can_return(void)
{
	if (!gVcpInited) {
		return true;
	}
	return vcp_p1a_can_return_for_return(&gVcpCtx);
}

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
	/* Group mobile (gid 501): mediaserverd runs as UserName=mobile and opens
	 * /dev/hakios-vcp from the injected VideoToolbox decoder.  Keep it 0660
	 * rather than 0666 so only root and mobile can issue VCP ioctls. */
	if (devfs_make_node(makedev(gVcpMajor, 0), DEVFS_CHAR, UID_ROOT, 501,
	    0660, VCP_DEV_NAME) == NULL) {
		printf("vcp: devfs_make_node /dev/%s failed\n", VCP_DEV_NAME);
		return;
	}
	printf("vcp: /dev/%s registered (major %d, idle/zero boot MMIO writes)\n",
	    VCP_DEV_NAME, gVcpMajor);
}
