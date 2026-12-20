/*
 * The Wi-Fi base of the Redmi Note 11T Pro (xaga): the MT6895's CONNSYS, mapped and
 * probed, never driven yet. Only with boot-arg wifi=2.
 *
 * WHAT THIS IS, AND WHAT IT IS NOT
 *
 * xaga has no separate Wi-Fi chip. The MAC, the PHY and the firmware run on CONNSYS,
 * a subsystem inside the MT6895 die with an MCU of its own, reached at 0x180xxxxx and
 * 0x184xxxxx through seven windows (wf-top / wf-cfg / wf-mcu / wf-misc on 0x184x, plus
 * the 0x180x CSR set). What sits *outside* the die is only the radio front end: Qorvo
 * FEMs (wlan7207h / wlan7207c / wlan7205c / qm42195 / qm45197) selected through the
 * connfem node. So the driver to port is MediaTek's own wlan_drv_gen4m, not a
 * Qualcomm WCN stack -- adding a second radio chip to this port would be inventing
 * hardware the phone does not have.
 *
 * This file deliberately stops before "start the radio". Three things must be true
 * before firmware is even loaded, and each of them fails silently when it is wrong:
 *
 *   1. every window must map without an External Abort. A wrong address does not
 *      return an error on this platform: it aborts the kernel on the first read.
 *   2. CONNSYS's EMI region must be the factory physical address, byte for byte.
 *      The EMI MPU is programmed by the boot loader for that one address; a region
 *      allocated elsewhere is not "slower", it is invisible to the conn MCU, and the
 *      symptom is a driver that loads, reports success, and never sees an AP.
 *   3. the calibration and the MAC address have to come out of nvdata, read-only.
 *
 * nvdata is the phone's own calibration store, in the APRDEB section of the nvdata
 * partition. It is read here and never written -- not because this port lacks the
 * write path (it has one, through the loader's UFS page code), but because a wrong
 * write to nvdata costs the phone its radio calibration permanently, while a wrong
 * write to anything else costs a reflash.
 *
 * WHERE THE ADDRESSES COME FROM
 *
 * Not from another phone's driver. Two independent sources agree:
 *   - the phone's own device tree: mt6895.dts mint6895.dts, wifi@18000000
 *     ("mediatek,wifi", 0x700000, GIC SPI 522 and 537, emi-size 0x1400000,
 *     flavor_bin "b") -- and the clock table that puts wifi and conn_mcu in the
 *     same XO_BBCK2 domain.
 *   - Cyber-Mobile/xaga-qemu's MT6895 machine model, which lists each window it
 *     models and names the drivers that probe them (wlan_drv_gen4m_6895.ko,
 *     bt_drv_6895.ko).
 * hakios_mt6895_wireless_addrs.h is generated from the second and checked against
 * the first; tools/gen_xaga_wireless_addrs.py rebuilds it from a qemu checkout.
 *
 * The one address that cannot be generated is the EMI physical base: it is a
 * boot-loader decision, recorded in Android's /reserved-memory. Pass it in with
 * consys_emi_pa=0x... after reading it off the phone; there is no default, because
 * a guessed value would pass every check in this file except the one that matters.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#if !defined(HAKIOS_HOST_TEST)
#define HAKIOS_MT6895_CONNSYS_NVDATA_IMPLEMENTATION
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/hakios.net.h>
#include <sys/hakios.pmif.h>
#include <sys/hakios.sta.h>
#include <sys/hakios.wpa.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/random.h>
#include <sys/systm.h>
#include <sys/uio.h>
extern kern_return_t thread_terminate(thread_t thread);
extern void hakios_bt_sk_start(void);
extern void hakios_bt_sk_rx(const uint8_t *p, unsigned n);
extern int  hakios_bt_sk_connected(void);
extern int  hakios_bt_sk_uuid(uint8_t *out16);
#endif

#include "hakios_mt6895_wireless_addrs.h"
#include "hakios_mt6895_connsys_nvdata.h"
#if !defined(HAKIOS_HOST_TEST)
#include "hakios.mt6895_bt_fw.h"
#include "hakios.mt6895_wf_rom_fw.h"
#include "hakios.mt6895_wf_ram_fw.h"
#else
#define BT_FW_MCU_EMI_OFFSET  0x00000000u
#define BT_FW_MCU_BYTE_LEN    64u
#define BT_FW_MCU_WORD_COUNT  16u
static const uint32_t bt_fw_mcu_words[16] = { 0 };
#define BT_FW_BT_EMI_OFFSET   0x0005bc00u
#define BT_FW_BT_BYTE_LEN     64u
#define BT_FW_BT_WORD_COUNT   16u
static const uint32_t bt_fw_bt_words[16] = { 0 };
#define WF_FW_ROM_EMI_OFFSET  0x00380000u
#define WF_FW_ROM_DATE_OFFSET 0x004954e0u
#define WF_FW_ROM_BYTE_LEN    64u
#define WF_FW_ROM_WORD_COUNT  16u
static const uint32_t wf_fw_rom_date_words[4] = { 0 };
static const uint32_t wf_fw_rom_words[16] = { 0 };
#define WF_FW_RAM_BYTE_LEN    64u
#define WF_FW_RAM_WORD_COUNT  16u
#define WF_FW_RAM_REGION_NUM  1u
#define WF_FW_PHY_TLV_LEN     16u
#define WF_FW_PHY_TLV_WORDS   4u
struct wf_fw_ram_region {
	uint32_t file_off;
	uint32_t dest_addr;
	uint32_t byte_len;
	uint8_t  feature_set;
};
static const struct wf_fw_ram_region wf_fw_ram_regions[1] = { { 0u, 0x00904000u, 16u, 0u } };
static const uint32_t wf_fw_phy_tlv_words[4] = { 0 };
static const uint32_t wf_fw_ram_words[16] = { 0 };
#endif

/*
 * XNU supplies the primitives below; the host-side check (tools/check-wireless.sh)
 * supplies stubs so the same source compiles without a kernel tree.
 */
#include <stdarg.h>

#if defined(HAKIOS_HOST_TEST)
typedef unsigned long vm_offset_t;
typedef unsigned long vm_size_t;
typedef int kern_return_t;
typedef int wait_result_t;
typedef void *thread_t;
typedef void (*thread_continue_t)(void *param, wait_result_t);
typedef int pmif_status_t;
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef KERN_SUCCESS
#define KERN_SUCCESS 0
#endif
#ifndef NSEC_PER_MSEC
#define NSEC_PER_MSEC 1000000u
#endif
#ifndef PMIF_OK
#define PMIF_OK 0
#endif
#ifndef PMIF_SID_MT6363
#define PMIF_SID_MT6363 4u
#endif
#ifndef PMIF_SID_MT6368
#define PMIF_SID_MT6368 5u
#endif
#ifndef PMIF_SID_MT6685
#define PMIF_SID_MT6685 9u
#endif
extern int printf(const char *fmt, ...);
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
extern void delay(int microseconds);
extern void delay_for_interval(uint32_t interval, uint32_t scale_factor);
extern kern_return_t kernel_thread_start(thread_continue_t continuation,
                                         void *parameter, thread_t *new_thread);
extern void thread_deallocate(thread_t thread);
extern thread_t current_thread(void);
extern kern_return_t thread_terminate(thread_t thread);
extern pmif_status_t pmif_init(void);
extern pmif_status_t pmif_read8(uint32_t sid, uint32_t addr, uint8_t *out);
extern pmif_status_t pmif_write8(uint32_t sid, uint32_t addr, uint32_t value);
#endif
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
/* the walker hands its lines back through this, so the window values reach the log */
extern int vprintf(const char *fmt, va_list ap);

/* Boot arguments, as the loader passes them (mtkloader sets the ones it needs). */
#define WIFI_ARG        "wifi"
#define EMI_PA_ARG      "consys_emi_pa"
#define EMI_SIZE_ARG    "consys_emi_size"

/* CONNSYS EMI is 20 MiB in the device tree (emi-size 0x1400000). The check in
 * connsys_nvdata.h wants at least 2 MiB; anything under the real size still fails
 * the MPU, so refuse it here as well rather than accept a smaller region. */
#define CONNSYS_EMI_MIN (2u * 1024u * 1024u)

/*
 * Factory /reserved-memory physical addresses verified from xaga-live.dts:
 *   - mblock-46-shared-dma-pool_wifi-reserve-memory_dma: 0xBD000000 (20 MiB, wifi@18000000)
 *   - mblock-45-consys_emi_reserved:                     0x8E500000 ( 8 MiB, conninfra/BT)
 * Pass consys_emi_pa=0xbd000000 (or override per-device) at boot.
 */
#define XAGA_LIVE_WIFI_EMI_PA    0xBD000000ULL
#define XAGA_LIVE_WIFI_EMI_SIZE  0x01400000ULL
#define XAGA_LIVE_CONSYS_EMI_PA  0x8E500000ULL
#define XAGA_LIVE_CONSYS_EMI_SIZE 0x00800000ULL

struct hakios_connsys_state {
	bool        mapped;
	bool        conn_powered;
	bool        adie_ready;
	bool        adie_full_init;
	bool        is_52m;
	uint32_t    adie_id;
	vm_offset_t wf_top;
	vm_offset_t wf_cfg;
	vm_offset_t wf_mcu;
	vm_offset_t wf_misc;
	vm_offset_t conn_cfg;
	vm_offset_t consys_emi;
	vm_offset_t wf_emi;
	struct mtk_connsys_emi_region emi;
	struct mtk_nvdata_wireless_ids ids;
};

static struct hakios_connsys_state gConnsys;

/*
 * The four Wi-Fi windows as descriptors, so the map calls and the probe
 * callback agree on one set of numbers -- both read the generated header.
 */
static const struct mtk_mmio_window win_wf_top  = {
	"wf-top",  XAGA_WIN_WF_TOP_BASE,  XAGA_WIN_WF_TOP_SIZE,  0 };
static const struct mtk_mmio_window win_wf_cfg  = {
	"wf-cfg",  XAGA_WIN_WF_CFG_BASE,  XAGA_WIN_WF_CFG_SIZE,  0 };
static const struct mtk_mmio_window win_wf_mcu  = {
	"wf-mcu",  XAGA_WIN_WF_MCU_BASE,  XAGA_WIN_WF_MCU_SIZE,  0 };
static const struct mtk_mmio_window win_wf_misc = {
	"wf-misc", XAGA_WIN_WF_MISC_BASE, XAGA_WIN_WF_MISC_SIZE, 0 };

/* ---------------------------------------------------------------------------
 * 1. Mapping. One window at a time, and stop at the first failure: a fault on
 *    this platform is fatal, so there is no "try the rest and see" loop.
 * ------------------------------------------------------------------------- */

static vm_offset_t
connsys_map_window(const struct mtk_mmio_window *w)
{
	vm_offset_t kva = ml_io_map((vm_offset_t)w->phys_base, (vm_size_t)w->size);

	if (kva == 0) {
		printf("connsys: %s at 0x%llx did not map\n",
		       w->name, (unsigned long long)w->phys_base);
		return 0;
	}
	return kva;
}

/*
 * The probe callback the generic walker in connsys_nvdata.h calls. It reads the
 * first 32 bits of each window through the mapped address rather than through
 * the physical one: ml_io_map has already established the translation, so a
 * window that survived this read is genuinely reachable from this kernel.
 */
static uint32_t
connsys_probe_read32(void *ctx, uint64_t pa)
{
	struct hakios_connsys_state *st = ctx;
	vm_offset_t kva = 0;
	uint32_t size = 0;

	if (pa == XAGA_WIN_WF_TOP_BASE) {
		kva = st->wf_top; size = XAGA_WIN_WF_TOP_SIZE;
	} else if (pa == XAGA_WIN_WF_CFG_BASE) {
		kva = st->wf_cfg; size = XAGA_WIN_WF_CFG_SIZE;
	} else if (pa == XAGA_WIN_WF_MCU_BASE) {
		kva = st->wf_mcu; size = XAGA_WIN_WF_MCU_SIZE;
	} else if (pa == XAGA_WIN_WF_MISC_BASE) {
		kva = st->wf_misc; size = XAGA_WIN_WF_MISC_SIZE;
	} else if (pa == XAGA_WIN_CONSYS_6_BASE && st->conn_cfg != 0) {
		kva = st->conn_cfg; size = XAGA_WIN_CONSYS_6_SIZE;
	} else {
		/*
		 * The remaining 0x180x/0x188x/0x18Cx CSR windows belong to gated
		 * sub-domains (BGF/GPS/WFSYS/MD) and are not mapped here yet:
		 * reading an unpowered sub-domain causes a fatal External Abort.
		 * Report them as "not probed" instead of reading an unmapped page.
		 */
		return 0xFFFFFFFFu;
	}

	if (kva == 0 || size < 4u) {
		return 0xFFFFFFFFu;
	}
	return *(volatile uint32_t *)kva;
}

/* ---------------------------------------------------------------------------
 * 2. EMI. The single check that decides whether the conn MCU can see its own
 *    memory. Fails closed.
 * ------------------------------------------------------------------------- */

static int
connsys_lock_emi(void)
{
	uint64_t expect_pa = 0, size = 0;
	struct hakios_connsys_state *st = &gConnsys;
	int rc;

	if (!PE_parse_boot_argn(EMI_PA_ARG, &expect_pa, sizeof(expect_pa)) ||
	    expect_pa == 0) {
		printf("connsys: no %s= boot argument. The EMI physical base is a "
		       "boot-loader decision and cannot be guessed: read it from "
		       "Android's /reserved-memory and pass it in. Refusing to start.\n",
		       EMI_PA_ARG);
		return -1;
	}

	if (!PE_parse_boot_argn(EMI_SIZE_ARG, &size, sizeof(size)) ||
	    size < CONNSYS_EMI_MIN) {
		size = 20u * 1024u * 1024u;
	}

	st->emi.expected_factory_pa = expect_pa;
	st->emi.mapped_pa = expect_pa;   /* this port does not relocate it */
	st->emi.size = size;

	rc = mtk_connsys_verify_emi_lock(&st->emi);
	if (rc != 0) {
		/*
		 * -13 here is the interesting case: the region is 4 KiB aligned and
		 * big enough, and still not the factory address. That is the failure
		 * that looks like success everywhere else -- firmware loads, the
		 * driver reports OK, and no AP is ever seen.
		 */
		printf("connsys: EMI lock refused (rc=%d): expected_pa=0x%llx "
		       "mapped_pa=0x%llx size=0x%llx. A mismatched base is invisible "
		       "to the conn MCU, not merely slower.\n",
		       rc, (unsigned long long)st->emi.expected_factory_pa,
		       (unsigned long long)st->emi.mapped_pa,
		       (unsigned long long)st->emi.size);
		return rc;
	}
	printf("connsys: EMI locked at 0x%llx (0x%llx bytes), matches factory\n",
	       (unsigned long long)expect_pa, (unsigned long long)size);
	return 0;
}

/* ---------------------------------------------------------------------------
 * 3. The MT6895 CONN power sequence (verified against vendor k-xaga-16.2):
 *
 *      SPM (power-controller@1c001000)
 *        mtk-scpsys-mt6895.c:30-61 & mt6895_pos_gen.c:234-361:
 *        - POWERON_CONFIG_EN @ +0x0000: write 0x0B160001 (mask 0xFFFF0001)
 *        - MD1_PWR_CON       @ +0x0E00 (read-only telemetry here)
 *        - CONN_PWR_CON      @ +0x0E04 (MTK_SCPD_IS_PWR_CON_ON: bits[31:30]
 *          are PWR_ACK / PWR_ACK_2ND; no sram_pdn_bits on CONN)
 *        - PWR_STATUS / 2ND  @ +0x0F34 / +0x0F38 (read-only telemetry)
 *
 *      INFRACFG_AO (syscon@10001000)
 *        scpsys.h:286-289 & mt6895_pos_gen.c:311-361:
 *        - MCU_CONNSYS_PROTECT_EN/CLR/RDY_0 @ +0x0C90/+0x0C98/+0x0C9C:
 *          bit0 = AP2CONN AHB RX, bit1 = CONN2AP AXI TX
 *        - INFRASYS_PROTECT_EN/CLR/RDY_1    @ +0x0C50/+0x0C58/+0x0C5C:
 *          bit12 = AP2CONN AHB TX
 *        - INFRASYS_PROTECT_EN/CLR/RDY_0    @ +0x0C40/+0x0C48/+0x0C4C:
 *          bit8 = CONN2AP AXI RX
 *
 *      TOPCKGEN (syscon@10000000)
 *        mt6895_pos.c:84-85 & mt6895_pos_gen.c:475-501:
 *        - CLK_CFG_20_CLR (+0x158)=0xF, SET (+0x154)=0x1, UPDATE2 (+0x00C)=0x40000
 *
 *      CONN_CFG (0x18011000, only read after CONN ACK + bus_prot clear)
 *        mt6895_pos_gen.c:503-542:
 *        - IP_VERSION @ +0x0000: expects 0x02050100 (CONSYS_GEN_CONN_HW_VER)
 *
 *      MD1 sequencer (0x1C803000, read-only telemetry)
 *        md_sys1_platform.c:414-505 (0x0D124000 was md_l2sram_base, not ctrl):
 *        - CTRL @ +0x0204, STA @ +0x0310 (0x04040040=enabled, 0x01010001=disabled)
 *
 *    Reads only unless boot-arg connsys_power=1.
 * ------------------------------------------------------------------------- */

#define SCPSYS_PHYS                  0x1C001000ULL
#define SCPSYS_SIZE                  0x1000u
#define INFRACFG_AO_PHYS             0x10001000ULL
#define INFRACFG_AO_SIZE             0x1000u
#define TOPCKGEN_PHYS                0x10000000ULL
#define TOPCKGEN_SIZE                0x1000u
#define CONN_CFG_PHYS                0x18011000ULL
#define CONN_CFG_SIZE                0x1000u
#define MD1_SEQ_PHYS                 0x1C803000ULL
#define MD1_SEQ_SIZE                 0x1000u

/* SPM registers (base 0x1C001000) */
#define SPM_POWERON_CONFIG_EN        0x0000u
#define SPM_POWERON_CONFIG_MASK      0xFFFF0001u
#define SPM_POWERON_CONFIG_UNLOCK    0x0B160001u
#define SPM_MD1_PWR_CON              0x0E00u
#define SPM_CONN_PWR_CON             0x0E04u
#define SPM_PWR_STATUS               0x0F34u
#define SPM_PWR_STATUS_2ND           0x0F38u

#define SPM_PWR_RST_B_BIT            (1u << 0)
#define SPM_PWR_ISO_BIT              (1u << 1)
#define SPM_PWR_ON_BIT               (1u << 2)
#define SPM_PWR_ON_2ND_BIT           (1u << 3)
#define SPM_PWR_CLK_DIS_BIT          (1u << 4)
#define SPM_PWR_ACK_BIT              (1u << 30)
#define SPM_PWR_ACK_2ND_BIT          (1u << 31)
#define SPM_PWR_ACK_BOTH             (SPM_PWR_ACK_BIT | SPM_PWR_ACK_2ND_BIT)

/* INFRACFG_AO bus protection registers (base 0x10001000) */
#define INFRA_PROT_EN_0              0x0C40u
#define INFRA_PROT_CLR_0             0x0C48u
#define INFRA_PROT_RDY_0             0x0C4Cu
#define INFRA_PROT_EN_1              0x0C50u
#define INFRA_PROT_CLR_1             0x0C58u
#define INFRA_PROT_RDY_1             0x0C5Cu
#define MCU_CONNSYS_PROT_EN_0        0x0C90u
#define MCU_CONNSYS_PROT_CLR_0       0x0C98u
#define MCU_CONNSYS_PROT_RDY_0       0x0C9Cu

#define INFRA_PROT_CONN2AP_AXI_RX    (1u << 8)   /* INFRASYS_PROTECT_0 */
#define INFRA_PROT_AP2CONN_AHB_TX    (1u << 12)  /* INFRASYS_PROTECT_1 */
#define INFRA_PROT_AP2CONN_AHB_RX    (1u << 0)   /* MCU_CONNSYS_PROTECT_0 */
#define INFRA_PROT_CONN2AP_AXI_TX    (1u << 1)   /* MCU_CONNSYS_PROTECT_0 */

/* TOPCKGEN AP2CONN HCLK registers (base 0x10000000) */
#define TOPCKGEN_CLK_CFG_UPDATE2     0x000Cu
#define TOPCKGEN_CLK_CFG_20          0x0150u
#define TOPCKGEN_CLK_CFG_20_SET      0x0154u
#define TOPCKGEN_CLK_CFG_20_CLR      0x0158u
#define TOPCKGEN_AP2CONN_HCLK_CLR    0x0000000Fu
#define TOPCKGEN_AP2CONN_HCLK_SET    0x00000001u
#define TOPCKGEN_AP2CONN_HCLK_UPD    0x00040000u

/* GPIO diagnostic snapshot registers (base 0x10005000, read-only) */
#define GPIO_DIAG_PHYS               0x10005000ULL
#define GPIO_DIAG_SIZE               0x1000u
#define GPIO_G3_DIR                  0x0030u
#define GPIO_G3_DOUT                 0x0130u
#define GPIO_G3_DIN                  0x0230u
#define GPIO_G4_DIR                  0x0040u
#define GPIO_G4_DOUT                 0x0140u
#define GPIO_G4_DIN                  0x0240u
#define GPIO_MODE13                  0x03D0u
#define GPIO_MODE14                  0x03E0u
#define GPIO_MODE16                  0x0400u
#define GPIO_MODE20                  0x0440u
#define GPIO_MODE21                  0x0450u

/* CONN_CFG D-die IP version (base 0x18011000) */
#define CONN_CFG_IP_VERSION          0x0000u
#define CONN_CFG_HW_VER_EXPECT       0x02050100u

/* MD1 sequencer telemetry (base 0x1C803000, read-only) */
#define MD1_SEQ_CTRL                 0x0204u
#define MD1_SEQ_STA                  0x0310u
#define MD1_SEQ_STA_ENABLED          0x04040040u
#define MD1_SEQ_STA_DISABLED         0x01010001u

#define POWER_ARG                    "connsys_power"
#define READID_ARG                   "connsys_readid"
#define DELAY_S_ARG                  "connsys_delay_s"
#define POS3_ARG                     "connsys_pos3"
#define ADIE_ARG                     "connsys_adie"

/*
 * CONNINFRA POS Part 3 D-die & Step 2.3A-2 A-die register windows (verified
 * against k-xaga-16.2 mt6895_pos.c, mt6895_pos_gen.{h,c}, conn_semaphore.h).
 */
#define CONN_RGU_ON_PHYS             0x18000000ULL
#define CONN_RGU_ON_SIZE             0x1000u
#define CONN_CFG_ON_PHYS             0x18001000ULL
#define CONN_CFG_ON_SIZE             0x1000u
#define CONN_WT_SLP_CTL_PHYS         0x18003000ULL
#define CONN_WT_SLP_CTL_SIZE         0x1000u
#define CONN_BUS_CR_ON_PHYS          0x1800E000ULL
#define CONN_BUS_CR_ON_SIZE          0x1000u
#define CONN_CLKGEN_TOP_PHYS         0x18012000ULL
#define CONN_CLKGEN_TOP_SIZE         0x1000u
#define CONN_AFE_CTL_PHYS            0x18041000ULL
#define CONN_AFE_CTL_SIZE            0x1000u
#define CONN_RF_SPI_MST_PHYS         0x18042000ULL
#define CONN_RF_SPI_MST_SIZE         0x1000u
#define CONN_BUS_CR_PHYS             0x1804B000ULL
#define CONN_BUS_CR_SIZE             0x1000u
#define CONN_OFF_DBG_CTRL_AO_PHYS    0x1804D000ULL
#define CONN_OFF_DBG_CTRL_AO_SIZE    0x1000u
#define CONN_INFRA_SYSRAM_PHYS       0x18050000ULL
#define CONN_INFRA_SYSRAM_SIZE       0x5000u   /* 20 KiB: 0x18050000..0x18054FFF */
#define CONN_INFRA_SW_CR_ADIE_ID_OFS 0x3800u   /* 0x18053800 */
#define CONN_INFRA_SW_CR_EFUSE_OFS   0x3820u   /* 0x18053820 */
#define CONN_HOST_CSR_TOP_PHYS       0x18060000ULL
#define CONN_HOST_CSR_TOP_SIZE       0x1000u
#define CONN_SEMAPHORE_PHYS          0x18070000ULL
#define CONN_SEMAPHORE_SIZE          0x3000u   /* covers M2_OWN_STA/REL @ +0x2000/+0x2200 */
#define CONN_SEMA_RFSPI_INDEX        12u
#define CONN_SEMA_M2_OWN_STA(idx)    (0x2000u + ((idx) * 4u))
#define CONN_SEMA_M2_OWN_REL(idx)    (0x2200u + ((idx) * 4u))

/* D-die <-> A-die IOCFG pads (mt6895_pos_gen.h:106-124) */
#define IOCFG_RT_PHYS                0x11C30000ULL
#define IOCFG_RT_SIZE                0x1000u
#define IOCFG_RTT_PHYS               0x11EA0000ULL
#define IOCFG_RTT_SIZE               0x1000u
#define IOCFG_TR_PHYS                0x11EB0000ULL
#define IOCFG_TR_SIZE                0x1000u
#define GPIO_G5_DIR                  0x0050u
#define GPIO_G5_DOUT                 0x0150u

/* MT6363 (SID=4) / MT6368 (SID=5) / MT6685 (SID=9) PMIC registers
 * Verified directly from xaga shipped mt6363-regulator.ko (mt6363_regulators[]),
 * k-xaga-16.2 mt6895_pmic.h, mtk_power_gs_6363_array.c, mt6895_consys_reg_offset.h:
 *   VRFIO18: vsel=0x1F2C[3:0] (ldo_volt_table3[11]=1.70V -> 0x0B), vocal=0x1F2B[3:0],
 *            con0=0x1BCD (bit0=SW_EN, bit1=SW_LP), mon=0x1BD1
 *   VCN13  : vsel=0x1B3F[3:0] (ldo_volt_table1[4]=1.30V -> 0x04), vocal=0x1F88[3:0] (+50mV -> 0x05 = 1.35V),
 *            con0=0x1D07 (bit0=SW_EN, bit1=SW_LP), mon=0x1D0B
 */
#define PMIC_HWCID_LO                0x0008u
#define PMIC_HWCID_HI                0x0009u
#define MT6363_LDO_VRFIO18_CON0      0x1BCDu
#define MT6363_LDO_VRFIO18_MON       0x1BD1u
#define MT6363_LDO_VRFIO18_VOSEL     0x1F2Cu
#define MT6363_LDO_VRFIO18_VOCAL     0x1F2Bu
#define MT6363_LDO_VCN13_CON0        0x1D07u
#define MT6363_LDO_VCN13_MON         0x1D0Bu
#define MT6363_LDO_VCN13_VOSEL       0x1B3Fu
#define MT6363_LDO_VCN13_VOCAL       0x1F88u
#define MT6368_LDO_VCN33_1_CON0      0x1CC0u
#define MT6368_LDO_VCN33_1_MON       0x1CC4u
#define MT6368_LDO_VCN33_1_VOSEL     0x1DB1u
#define MT6368_LDO_VCN33_1_VOCAL     0x1DB0u
#define MT6368_LDO_VCN33_2_CON0      0x1CCEu
#define MT6368_LDO_VCN33_2_MON       0x1CD2u
#define MT6368_LDO_VCN33_2_VOSEL     0x1DB5u
#define MT6368_LDO_VCN33_2_VOCAL     0x1DB4u
#define MT6368_LDO_VANT18_MON        0x1C27u
#define MT6685_DCXO_DIGCLK_ELR       0x07F4u

/* Step 2.4: Bluetooth (BGF) + A-die full init + AP BTIF windows
 * Verified against xaga_live.dts (bt@18000000, btif@1100c000, syscon@11036000)
 * and k-xaga-16.2 platform_mt6895.h / mt6895_pos_gen.c / clk-mt6895-peri.c.
 */
#define CONNSYS_PRESET_ARG           "connsys"
#define BT_BRINGUP_ARG               "connsys_bt"
#define CONN_DBG_PC_PHYS             0x18023000ULL
#define CONN_DBG_PC_SIZE             0x1000u
#define BGF_SW_IRQ_PHYS              0x1803F000ULL
#define BGF_SW_IRQ_SIZE              0x1000u
#define CONN_THERM_CTL_PHYS          0x18040000ULL
#define CONN_THERM_CTL_SIZE          0x1000u
#define BGF_REG_PHYS                 0x18800000ULL
#define BGF_REG_SIZE                 0x1000u
/* NOTE: xaga_live.dts bt@18000000 maps BGF_REG_INFO_BASE_ADDR at 0x18812000 (not 0x18810000) */
#define BGF_INFO_PHYS                0x18812000ULL
#define BGF_INFO_SIZE                0x1000u
#define BGF_DLY_PHYS                 0x18820000ULL
#define BGF_DLY_SIZE                 0x1000u
#define BGF_IP_VER_EXPECT            0x02060000u
#define BGF_MCU_IDLE_EXPECT          0x00001D1Eu
#define CONSYS_BT_EMI_MAP_SIZE       0x00100000u /* 1 MiB covers MCU@0x0 + coredump@0x43c00 + BT@0x5bc00..0xee558 */
/* MT6895 BTSYS coredump EMI layout (mt6895_coredump.c:54 & connsys_coredump_emi.h:25-44) */
#define BT_COREDUMP_EMI_OFS          0x00043C00u
#define BT_COREDUMP_EMI_SIZE         0x00018000u /* 96 KiB: 0x43C00..0x5BC00 */
#define BT_COREDUMP_PRINT_OFS        (BT_COREDUMP_EMI_OFS + 0x0100u) /* 0x43D00, 0x7F00 B */
#define BT_COREDUMP_PRINT_MAX        0x00007F00u
#define BT_COREDUMP_DUMP_OFS         (BT_COREDUMP_EMI_OFS + 0x8000u) /* 0x4BC00, 0x8000 B */
#define BT_COREDUMP_DUMP_MAX         0x00008000u
#define CONN_INFRA_SW_CR_EFUSE0_OFS  0x3804u
#define CONN_INFRA_SW_CR_EFUSE1_OFS  0x3808u
#define CONN_INFRA_SW_CR_EFUSE2_OFS  0x380Cu
#define CONN_INFRA_SW_CR_EFUSE3_OFS  0x3810u
#define CONN_INFRA_SW_CR_RADIO_OFS   0x3834u
#define CONN_INFRA_SW_CR_CLKTYPE_OFS 0x383Cu
#define PERICFG_AO_PHYS              0x11036000ULL
#define PERICFG_AO_SIZE              0x1000u
#define PERICFG_AO_PERAO0_CG_OFS     0x003Cu
#define PERAO0_BTIF_CG_BIT           (1u << 14) /* active-low gate: 0 = enabled */
#define AP_BTIF_PHYS                 0x1100C000ULL
#define AP_BTIF_SIZE                 0x1000u
#define SRCLKEN_RC_PHYS              0x1C00D000ULL
#define SRCLKEN_RC_SIZE              0x1000u
#define SRCLKEN_RC_CENTRAL_CFG1_OFS  0x0004u
#define INFRACFG_BGF_CCIF_ON_OFS     0x0BF0u /* 0x10001BF0[31:24] = 0xFF (bgfsys_ccif_on) */

/* Step 2.5A: Wi-Fi (WFSYS) power-on + ROM EMI + WF MCU idle (0x1D1E) + WFDMA probe
 * Verified verbatim against k-xaga-16.2 soc7_0.c:1180-1514 & CODA headers.
 */
#define WF_BRINGUP_ARG               "connsys_wf"
#define WF_WFDMA_HOST_DMA0_PHYS      0x18024000ULL
#define WF_WFDMA_HOST_DMA0_SIZE      0x1000u
#define WF_MCU_BUS_CR_PHYS           0x18400000ULL
#define WF_MCU_BUS_CR_SIZE           0x1000u
#define WF_TOP_CFG_PHYS              0x184B0000ULL
#define WF_TOP_CFG_SIZE              0x1000u
#define WF_TOP_CFG_ON_PHYS           0x184C1000ULL
#define WF_TOP_CFG_ON_SIZE           0x1000u
#define WF_TOP_SLPPROT_ON_PHYS       0x184C3000ULL
#define WF_TOP_SLPPROT_ON_SIZE       0x1000u
#define WF_MCU_CONFG_LS_PHYS         0x184F0000ULL
#define WF_MCU_CONFG_LS_SIZE         0x1000u
#define WF_HIF_DMASHDL_PHYS          0x18026000ULL
#define WF_HIF_DMASHDL_SIZE          0x1000u
#define WF_CONN_DBG_CTL_PHYS         0x18023000ULL
#define WF_CONN_DBG_CTL_SIZE         0x1000u
#define WF_HIF_DRAM_PHYS             XAGA_LIVE_WIFI_EMI_PA /* 0xBD000000 (20 MiB reserved) */
#define WF_HIF_DRAM_SIZE             0x00300000u           /* 3.0 MiB for TX0/15/16 + RX0/1/2/3 + bufs */
#define WF_AP2WF_REMAP1_WIN_PHYS     0x18500000ULL
#define WF_AP2WF_REMAP1_WIN_SIZE     0x10000u              /* 64 KiB BUS_REMAP_SIZE */
#define WF_IP_VER_EXPECT             0x02040100u
#define WF_MCU_ROM_DONE_EXPECT       0x00001D1Eu
#define WF_EMI_MAP_PHYS              (XAGA_LIVE_CONSYS_EMI_PA + WF_FW_ROM_EMI_OFFSET) /* 0x8E880000 */
#define WF_EMI_MAP_SIZE              0x00300000u /* 3 MiB covers +0x380000..+0x680000 (ROM+RAM EMI) */
#define WF_COREDUMP_REL_OFS          (0x00495400u - WF_FW_ROM_EMI_OFFSET) /* 0x115400 */
#define WF_COREDUMP_SIZE             0x00018000u /* 96 KiB */
#define WF_DATE_REL_OFS              (WF_FW_ROM_DATE_OFFSET - WF_FW_ROM_EMI_OFFSET) /* 0x1154E0 */

static inline uint32_t
connsys_rd32(vm_offset_t base, uint32_t ofs)
{
	return *(volatile uint32_t *)(base + (vm_offset_t)ofs);
}

static inline void
connsys_wr32(vm_offset_t base, uint32_t ofs, uint32_t val)
{
	*(volatile uint32_t *)(base + (vm_offset_t)ofs) = val;
}

static inline void
connsys_rmw32(vm_offset_t base, uint32_t ofs, uint32_t mask, uint32_t val)
{
	uint32_t v = connsys_rd32(base, ofs);
	connsys_wr32(base, ofs, (v & ~mask) | (val & mask));
}

static inline void
connsys_set32(vm_offset_t base, uint32_t ofs, uint32_t bits)
{
	connsys_wr32(base, ofs, connsys_rd32(base, ofs) | bits);
}

static inline void
connsys_clr32(vm_offset_t base, uint32_t ofs, uint32_t bits)
{
	connsys_wr32(base, ofs, connsys_rd32(base, ofs) & ~bits);
}

static bool
connsys_poll_bit(vm_offset_t base, uint32_t ofs, uint32_t mask, uint32_t expect,
                 int tries, int step_us, uint32_t *last_out)
{
	uint32_t v = 0;

	for (int i = 0; i < tries; i++) {
		v = connsys_rd32(base, ofs);
		if ((v & mask) == expect) {
			if (last_out != NULL) {
				*last_out = v;
			}
			return true;
		}
		delay(step_us);
	}
	if (last_out != NULL) {
		*last_out = v;
	}
	return false;
}

static void
connsys_dump_diag(vm_offset_t gpio, vm_offset_t topckgen, const char *tag)
{
	if (gpio != 0) {
		uint32_t g4_dir  = connsys_rd32(gpio, GPIO_G4_DIR);
		uint32_t g4_dout = connsys_rd32(gpio, GPIO_G4_DOUT);
		uint32_t g4_din  = connsys_rd32(gpio, GPIO_G4_DIN);
		uint32_t m16     = connsys_rd32(gpio, GPIO_MODE16);
		uint32_t g3_dir  = connsys_rd32(gpio, GPIO_G3_DIR);
		uint32_t g3_dout = connsys_rd32(gpio, GPIO_G3_DOUT);
		uint32_t g3_din  = connsys_rd32(gpio, GPIO_G3_DIN);
		uint32_t m13     = connsys_rd32(gpio, GPIO_MODE13);
		uint32_t m14     = connsys_rd32(gpio, GPIO_MODE14);
		uint32_t m20     = connsys_rd32(gpio, GPIO_MODE20);
		uint32_t m21     = connsys_rd32(gpio, GPIO_MODE21);

		printf("connsys: GPIO135 %-6s: DIR=0x%08x DOUT=0x%08x DIN=0x%08x MODE16=0x%08x (mode=%u din=%u)\n",
		       tag, g4_dir, g4_dout, g4_din, m16, (m16 >> 28) & 0xFu, (g4_din >> 7) & 1u);
		printf("connsys: GPIO109-112 %-6s: DIR=0x%08x DOUT=0x%08x DIN=0x%08x MODE13=0x%08x MODE14=0x%08x\n",
		       tag, g3_dir, g3_dout, g3_din, m13, m14);
		printf("connsys: GPIO_CONN %-6s: MODE20(0x440)=0x%08x MODE21(0x450)=0x%08x\n",
		       tag, m20, m21);
	}
	if (topckgen != 0) {
		printf("connsys: TOPCKGEN %-6s: 0x150=0x%08x 0x154=0x%08x 0x158=0x%08x 0x00C=0x%08x\n",
		       tag,
		       connsys_rd32(topckgen, TOPCKGEN_CLK_CFG_20),
		       connsys_rd32(topckgen, TOPCKGEN_CLK_CFG_20_SET),
		       connsys_rd32(topckgen, TOPCKGEN_CLK_CFG_20_CLR),
		       connsys_rd32(topckgen, TOPCKGEN_CLK_CFG_UPDATE2));
	}
}

struct hakios_connsys_power {
	vm_offset_t scpsys;
	vm_offset_t infracfg;
	vm_offset_t topckgen;
	vm_offset_t gpio;
	vm_offset_t md1_seq;
	vm_offset_t conn_cfg;
	bool        scpsys_on;
	bool        bus_prot_clear;
	bool        chipid_ok;
	bool        md1_on;
	uint32_t    chipid;
};

static int
connsys_power_check(struct hakios_connsys_power *p, uint32_t power_level,
                    uint32_t readid)
{
	uint32_t conn_con, md1_con, pwr_sta, pwr_sta2;
	uint32_t mcu_en0, mcu_rdy0, ifr_en1, ifr_rdy1, ifr_en0, ifr_rdy0;
	uint32_t md1_ctrl, md1_sta;

	p->scpsys   = ml_io_map((vm_offset_t)SCPSYS_PHYS,      (vm_size_t)SCPSYS_SIZE);
	p->infracfg = ml_io_map((vm_offset_t)INFRACFG_AO_PHYS, (vm_size_t)INFRACFG_AO_SIZE);
	p->topckgen = ml_io_map((vm_offset_t)TOPCKGEN_PHYS,    (vm_size_t)TOPCKGEN_SIZE);
	p->gpio     = ml_io_map((vm_offset_t)GPIO_DIAG_PHYS,   (vm_size_t)GPIO_DIAG_SIZE);
	p->md1_seq  = ml_io_map((vm_offset_t)MD1_SEQ_PHYS,     (vm_size_t)MD1_SEQ_SIZE);
	if (p->scpsys == 0 || p->infracfg == 0 || p->topckgen == 0 || p->md1_seq == 0) {
		printf("connsys: power controllers did not map "
		       "(spm=%d infra=%d topck=%d gpio=%d md1_seq=%d)\n",
		       p->scpsys != 0, p->infracfg != 0, p->topckgen != 0,
		       p->gpio != 0, p->md1_seq != 0);
		return -1;
	}

	/* 1. Read-only baseline telemetry (Run A & pre-power-on bisect) */
	conn_con = connsys_rd32(p->scpsys, SPM_CONN_PWR_CON);
	md1_con  = connsys_rd32(p->scpsys, SPM_MD1_PWR_CON);
	pwr_sta  = connsys_rd32(p->scpsys, SPM_PWR_STATUS);
	pwr_sta2 = connsys_rd32(p->scpsys, SPM_PWR_STATUS_2ND);

	mcu_en0  = connsys_rd32(p->infracfg, MCU_CONNSYS_PROT_EN_0);
	mcu_rdy0 = connsys_rd32(p->infracfg, MCU_CONNSYS_PROT_RDY_0);
	ifr_en1  = connsys_rd32(p->infracfg, INFRA_PROT_EN_1);
	ifr_rdy1 = connsys_rd32(p->infracfg, INFRA_PROT_RDY_1);
	ifr_en0  = connsys_rd32(p->infracfg, INFRA_PROT_EN_0);
	ifr_rdy0 = connsys_rd32(p->infracfg, INFRA_PROT_RDY_0);

	p->scpsys_on = (conn_con & SPM_PWR_ACK_BOTH) == SPM_PWR_ACK_BOTH;
	p->bus_prot_clear =
		((mcu_rdy0 & INFRA_PROT_AP2CONN_AHB_RX) == 0u) &&
		((ifr_rdy1 & INFRA_PROT_AP2CONN_AHB_TX) == 0u) &&
		((ifr_en0  & INFRA_PROT_CONN2AP_AXI_RX) == 0u) &&
		((mcu_en0  & INFRA_PROT_CONN2AP_AXI_TX) == 0u);

	printf("connsys: SPM CONN_PWR_CON(0x0e04)=0x%08x MD1_PWR_CON(0x0e00)=0x%08x "
	       "PWR_STA=0x%08x/0x%08x -> CONN %s\n",
	       conn_con, md1_con, pwr_sta, pwr_sta2,
	       p->scpsys_on ? "powered" : "NOT powered");
	printf("connsys: INFRACFG prot mcu0 en/rdy=0x%08x/0x%08x "
	       "ifr1 en/rdy=0x%08x/0x%08x ifr0 en/rdy=0x%08x/0x%08x -> bus_prot %s\n",
	       mcu_en0, mcu_rdy0, ifr_en1, ifr_rdy1, ifr_en0, ifr_rdy0,
	       p->bus_prot_clear ? "CLEAR" : "ACTIVE");

	md1_ctrl = connsys_rd32(p->md1_seq, MD1_SEQ_CTRL);
	md1_sta  = connsys_rd32(p->md1_seq, MD1_SEQ_STA);
	p->md1_on = (md1_sta == MD1_SEQ_STA_ENABLED);
	printf("connsys: MD1_SEQ(0x1c803000) ctrl=0x%08x sta=0x%08x -> %s\n",
	       md1_ctrl, md1_sta,
	       p->md1_on ? "enabled" :
	       (md1_sta == MD1_SEQ_STA_DISABLED ? "disabled" : "unknown"));

	connsys_dump_diag(p->gpio, p->topckgen, "before");

	/*
	 * 2. MT6895 CONN power-on sequence (mt6895_pos_gen.c:248-362 + 503-542):
	 *    connsys_power=0:  read-only baseline
	 *    connsys_power>=1: SPM CONN MTCMOS + INFRACFG_AO 4 bus_prot clear
	 *                      (TOPCKGEN untouched; LK leaves ap2conn_host_sel=1).
	 *    connsys_readid=0: (default) safe power-on; skips 0x18011000 & 39-window probe.
	 *    connsys_readid=1: also reads CONN_CFG (0x18011000) IP_VERSION (0x02050100)
	 *                      and runs the 39-window MMIO probe.
	 */
	if (power_level >= 1u) {
		uint32_t v;
		bool ack1_ok = true, ack2_ok = true;
		bool rx_ok, tx_ok;

		printf("connsys: raising CONN domain (connsys_power=%u, connsys_readid=%u, no TOPCKGEN write)\n",
		       power_level, readid);

		/* Step 1: SPM CONN MTCMOS */
		if (!p->scpsys_on) {
			/* Unlock SPM register writes (project code 0x0B16 | BCLK_CG_EN) */
			v = connsys_rd32(p->scpsys, SPM_POWERON_CONFIG_EN);
			connsys_wr32(p->scpsys, SPM_POWERON_CONFIG_EN,
				     (v & ~SPM_POWERON_CONFIG_MASK) | SPM_POWERON_CONFIG_UNLOCK);

			/* Assert primary PWR_ON (bit2) and wait for PWR_ACK (bit30) */
			v = connsys_rd32(p->scpsys, SPM_CONN_PWR_CON) | SPM_PWR_ON_BIT;
			connsys_wr32(p->scpsys, SPM_CONN_PWR_CON, v);
			ack1_ok = connsys_poll_bit(p->scpsys, SPM_CONN_PWR_CON,
						   SPM_PWR_ACK_BIT, SPM_PWR_ACK_BIT,
						   10, 500, &conn_con);

			/* Assert secondary PWR_ON_2ND (bit3) and wait for PWR_ACK_2ND (bit31) */
			v = connsys_rd32(p->scpsys, SPM_CONN_PWR_CON) | SPM_PWR_ON_2ND_BIT;
			connsys_wr32(p->scpsys, SPM_CONN_PWR_CON, v);
			ack2_ok = connsys_poll_bit(p->scpsys, SPM_CONN_PWR_CON,
						   SPM_PWR_ACK_2ND_BIT, SPM_PWR_ACK_2ND_BIT,
						   10, 500, &conn_con);

			if (ack1_ok && ack2_ok) {
				/* CLK_DIS=0 -> 1us -> ISO=0 -> RST_B=1 -> 500us */
				v = connsys_rd32(p->scpsys, SPM_CONN_PWR_CON) & ~SPM_PWR_CLK_DIS_BIT;
				connsys_wr32(p->scpsys, SPM_CONN_PWR_CON, v);
				delay(1);

				v &= ~SPM_PWR_ISO_BIT;
				connsys_wr32(p->scpsys, SPM_CONN_PWR_CON, v);

				v |= SPM_PWR_RST_B_BIT;
				connsys_wr32(p->scpsys, SPM_CONN_PWR_CON, v);
				delay(500);

				conn_con = connsys_rd32(p->scpsys, SPM_CONN_PWR_CON);
				p->scpsys_on = (conn_con & SPM_PWR_ACK_BOTH) == SPM_PWR_ACK_BOTH;
			}
			printf("connsys: SPM CONN_PWR_CON now 0x%08x (ack1=%d ack2=%d) -> %s\n",
			       conn_con, ack1_ok, ack2_ok,
			       p->scpsys_on ? "UP" : "FAILED");
		}

		/* Step 2: INFRACFG_AO bus_prot clear */
		if (p->scpsys_on) {
			connsys_wr32(p->infracfg, MCU_CONNSYS_PROT_CLR_0, INFRA_PROT_AP2CONN_AHB_RX);
			rx_ok = connsys_poll_bit(p->infracfg, MCU_CONNSYS_PROT_RDY_0,
						 INFRA_PROT_AP2CONN_AHB_RX, 0u,
						 100, 500, &mcu_rdy0);

			connsys_wr32(p->infracfg, INFRA_PROT_CLR_1, INFRA_PROT_AP2CONN_AHB_TX);
			tx_ok = connsys_poll_bit(p->infracfg, INFRA_PROT_RDY_1,
						 INFRA_PROT_AP2CONN_AHB_TX, 0u,
						 100, 500, &ifr_rdy1);

			connsys_wr32(p->infracfg, INFRA_PROT_CLR_0, INFRA_PROT_CONN2AP_AXI_RX);
			connsys_wr32(p->infracfg, MCU_CONNSYS_PROT_CLR_0, INFRA_PROT_CONN2AP_AXI_TX);
			delay(5000);

			mcu_en0  = connsys_rd32(p->infracfg, MCU_CONNSYS_PROT_EN_0);
			mcu_rdy0 = connsys_rd32(p->infracfg, MCU_CONNSYS_PROT_RDY_0);
			ifr_en1  = connsys_rd32(p->infracfg, INFRA_PROT_EN_1);
			ifr_rdy1 = connsys_rd32(p->infracfg, INFRA_PROT_RDY_1);
			ifr_en0  = connsys_rd32(p->infracfg, INFRA_PROT_EN_0);
			ifr_rdy0 = connsys_rd32(p->infracfg, INFRA_PROT_RDY_0);

			p->bus_prot_clear = rx_ok && tx_ok;
			printf("connsys: INFRACFG prot after clear rx_ok=%d tx_ok=%d "
			       "mcu0=0x%08x/0x%08x ifr1=0x%08x/0x%08x ifr0=0x%08x/0x%08x\n",
			       rx_ok, tx_ok, mcu_en0, mcu_rdy0,
			       ifr_en1, ifr_rdy1, ifr_en0, ifr_rdy0);
		}

		/* Step 3: Optional CONN_CFG (0x18011000) IP_VERSION read (gated by connsys_readid=1) */
		if (p->scpsys_on && p->bus_prot_clear) {
			if (readid != 0u) {
				p->conn_cfg = ml_io_map((vm_offset_t)CONN_CFG_PHYS,
							(vm_size_t)CONN_CFG_SIZE);
				if (p->conn_cfg == 0) {
					printf("connsys: CONN_CFG (0x18011000) did not map\n");
				} else {
					uint32_t ver = 0;
					int tries = 0;

					for (int i = 0; i < 11; i++) {
						tries = i + 1;
						ver = connsys_rd32(p->conn_cfg, CONN_CFG_IP_VERSION);
						if (ver == CONN_CFG_HW_VER_EXPECT) {
							p->chipid_ok = true;
							break;
						}
						delay(1000);
					}
					p->chipid = ver;
					printf("connsys: CONN_CFG IP_VERSION(0x18011000)=0x%08x "
					       "(expect 0x%08x, tries=%d) -> %s\n",
					       ver, CONN_CFG_HW_VER_EXPECT, tries,
					       p->chipid_ok ? "MATCH" : "MISMATCH");
				}
			} else {
				printf("connsys: CONN_CFG (0x18011000) read skipped (connsys_readid=0)\n");
			}
		}

		connsys_dump_diag(p->gpio, p->topckgen, "after");
	}

	if (!p->scpsys_on) {
		printf("connsys: CONN domain is down (0x18011000 NOT touched; "
		       "pass connsys_power=1 to raise it).\n");
	} else if (!p->bus_prot_clear) {
		printf("connsys: CONN domain is up but INFRACFG bus_prot still active "
		       "(0x18011000 NOT touched).\n");
	}
	return (p->scpsys_on && p->bus_prot_clear) ? 0 : -1;
}

/* ---------------------------------------------------------------------------
 * 4. nvdata. Supplied by the caller: this file does not read flash.
 *
 *    The buffer has to come from the phone's own nvdata partition, copied into
 *    RAM once, read-only. On this port the read goes through the loader's UFS
 *    page code (the same path /private/var uses); on the bench it can come from
 *    a dump. Either way it arrives here as a flat array and leaves untouched.
 * ------------------------------------------------------------------------- */

int
hakios_mt6895_connsys_set_nvdata(const uint8_t *wifi_nv, size_t wifi_len,
                                const uint8_t *bt_nv, size_t bt_len)
{
	struct hakios_connsys_state *st = &gConnsys;
	int rc;

	rc = mtk_nvdata_parse_wireless_ids(wifi_nv, wifi_len, bt_nv, bt_len, &st->ids);
	if (rc != 0) {
		printf("connsys: nvdata parse failed (rc=%d)\n", rc);
		return rc;
	}
	if (st->ids.wifi_mac_valid) {
		printf("connsys: Wi-Fi MAC %02x:%02x:%02x:%02x:%02x:%02x from nvdata\n",
		       st->ids.wifi_mac[0], st->ids.wifi_mac[1], st->ids.wifi_mac[2],
		       st->ids.wifi_mac[3], st->ids.wifi_mac[4], st->ids.wifi_mac[5]);
	} else {
		/*
		 * Not fatal for the probe, fatal for association: a zero or multicast
		 * MAC is refused by every AP. Say so rather than carry on quietly.
		 */
		printf("connsys: nvdata holds no valid unicast Wi-Fi MAC\n");
	}
	return 0;
}

const struct mtk_nvdata_wireless_ids *
hakios_mt6895_connsys_ids(void)
{
	return &gConnsys.ids;
}

/* ---------------------------------------------------------------------------
 * 5. Entry. Called from the kernel's driver start path when CONFIG_HAKIOS_
 *    MT6895_CONNSYS is built and boot-arg wifi=2 is present.
 * ------------------------------------------------------------------------- */

/*
 * Said for each window the walker reads. The walker gives the format and the values and says
 * nothing itself when no logger is set, which is why the four 0x184x read-backs were missing
 * from every log until now: the whole point of the read is what each window answers.
 */
static void
connsys_probe_log(void *ctx, const char *fmt, ...)
{
	va_list ap;

	(void)ctx;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

/*
 * MT6895 CONN_INFRA CMDBT restore microcode (1024 x 32-bit = 4096 bytes),
 * extracted verbatim from vendor k-xaga-16.2 mt6895_pos_gen.c:35-128.
 * Indices [509..1023] are zero-initialized by C.
 */
static const uint32_t g_cmdbt_dwn_value_ary_mt6895[1024] = {
	0x16001040u, 0x16011801u, 0x16100001u, 0x16110000u, 0x31000100u, 0x16000400u, 0x16011805u, 0x16100A00u,
	0x16111805u, 0x1620006Fu, 0x16210000u, 0xCCCCCCCCu, 0x16001044u, 0x16011801u, 0x1610FFFEu, 0x1611FFFFu,
	0x31000100u, 0x16002060u, 0x16011801u, 0x1610FFFFu, 0x1611FFFFu, 0x31000100u, 0x16002070u, 0x16011801u,
	0x1610FFFFu, 0x16110000u, 0x31000100u, 0x1600C000u, 0x16011801u, 0x16100000u, 0x16110000u, 0x31000100u,
	0x1600C008u, 0x16011801u, 0x16100000u, 0x16110000u, 0x31000100u, 0x1600D00Cu, 0x16011801u, 0x161000BFu,
	0x16110000u, 0x31000100u, 0x16000740u, 0x16011805u, 0x16100D40u, 0x16111805u, 0x1620002Du, 0x16210000u,
	0xCCCCCCCCu, 0x16001040u, 0x16011801u, 0x32100000u, 0x16200002u, 0x16210000u, 0x19300102u, 0x31000300u,
	0x1600071Cu, 0x16011805u, 0x16100D1Cu, 0x16111805u, 0x16200009u, 0x16210000u, 0xCCCCCCCCu, 0x16001044u,
	0x16011801u, 0x32100000u, 0x1620FFFDu, 0x1621FFFFu, 0x17300102u, 0x31000300u, 0x160005C4u, 0x16011805u,
	0x16100BC4u, 0x16111805u, 0x1620001Bu, 0x16210000u, 0xCCCCCCCCu, 0x1600C0D0u, 0x16011801u, 0x16100001u,
	0x16110000u, 0x31000100u, 0x16000630u, 0x16011805u, 0x16100C30u, 0x16111805u, 0x1620003Bu, 0x16210000u,
	0xCCCCCCCCu, 0x160005BCu, 0x16011805u, 0x16100BBCu, 0x16111805u, 0x16200002u, 0x16210000u, 0xCCCCCCCCu,
	0x1600D000u, 0x16011804u, 0x16100200u, 0x16110000u, 0x31000100u, 0x1600D000u, 0x16011804u, 0x16100200u,
	0x161107F4u, 0x31000100u, 0x1600D000u, 0x16011804u, 0x16100204u, 0x161107F4u, 0x31000100u, 0x1600D000u,
	0x16011804u, 0x1610020Cu, 0x161107F4u, 0x31000100u, 0x1600D000u, 0x16011804u, 0x1610001Cu, 0x161107F4u,
	0x31000100u, 0x06000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x16000400u, 0x16011805u, 0x16100A00u, 0x16111805u, 0x16200071u, 0x16210000u, 0xBBBBBBBBu, 0x16002060u,
	0x16011801u, 0x1610FFFFu, 0x1611FFFFu, 0x31000100u, 0x16002070u, 0x16011801u, 0x1610FFFFu, 0x16110000u,
	0x31000100u, 0x160005C4u, 0x16011805u, 0x16100BC4u, 0x16111805u, 0x16200056u, 0x16210000u, 0xBBBBBBBBu,
	0x1600C000u, 0x16011801u, 0x16100000u, 0x16110000u, 0x31000100u, 0x1600C008u, 0x16011801u, 0x16100000u,
	0x16110000u, 0x31000100u, 0x1600071Cu, 0x16011805u, 0x16100D1Cu, 0x16111805u, 0x16200009u, 0x16210000u,
	0xBBBBBBBBu, 0x1600D00Cu, 0x16011801u, 0x161000BFu, 0x16110000u, 0x31000100u, 0x16000740u, 0x16011805u,
	0x16100D40u, 0x16111805u, 0x1620002Du, 0x16210000u, 0xBBBBBBBBu, 0x06000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
	0x18041014u, 0x180410F4u, 0x1804100Cu, 0x18041040u, 0x18041044u, 0x18041100u, 0x18011050u, 0x18011100u,
	0x18011104u, 0x18012000u, 0x18012004u, 0x18012008u, 0x18012020u, 0x18012050u, 0x1804B000u, 0x1804B004u,
	0x1804B008u, 0x1804B010u, 0x1804B024u, 0x1804B070u, 0x1804B074u, 0x1804B350u, 0x1804B354u, 0x1804B358u,
	0x1804B35Cu, 0x1804B360u, 0x1804B364u, 0x1804B368u, 0x1804B36Cu, 0x1804B370u, 0x1804B374u, 0x1804B378u,
	0x1804B37Cu, 0x1804B380u, 0x1804B384u, 0x1804B388u, 0x1804B38Cu, 0x1804B390u, 0x1804B394u, 0x1804B398u,
	0x1804B39Cu, 0x1804B3A0u, 0x1804B3A4u, 0x1804B3A8u, 0x1804B3ACu, 0x1804B3B0u, 0x1804B3B4u, 0x1804B3B8u,
	0x1804B3BCu, 0x1804B3C0u, 0x1804B3C4u, 0x1804B3C8u, 0x1804B3CCu, 0x1804B3D0u, 0x1804B3D4u, 0x1804B3D8u,
	0x1804B3DCu, 0x1804B3E0u, 0x1804B3E4u, 0x1804B3E8u, 0x1804B3ECu, 0x18040004u, 0x18040008u, 0x1804000Cu,
	0x18040010u, 0x18040014u, 0x18040018u, 0x18040000u, 0x1804001Cu, 0x18040020u, 0x18040024u, 0x18040028u,
	0x18042008u, 0x18012030u, 0x18012038u, 0x18016308u, 0x1801630Cu, 0x18016310u, 0x18016314u, 0x18016318u,
	0x1801631Cu, 0x18016320u, 0x18016324u, 0x18016328u, 0x1801632Cu, 0x18016330u, 0x18016334u, 0x18016338u,
	0x1801633Cu, 0x18016340u, 0x18016344u, 0x18016348u, 0x1801634Cu, 0x18016350u, 0x18016354u, 0x18016358u,
	0x1801635Cu, 0x18016360u, 0x18016364u, 0x180030A8u, 0x18003120u, 0x18003124u, 0x18003128u, 0x1800312Cu,
	0x18003130u, 0x18003134u, 0x18041024u, 0x18041028u, 0x1804102Cu, 0x18041030u, 0x18041034u, 0x18012060u,
	0x18012070u, 0x1801C000u, 0x1801C004u, 0x1801C008u, 0x1801C0C0u, 0x1801C0C8u, 0x1801C0D4u, 0x1801C0D8u,
	0x1801C0DCu, 0x1801C0E0u, 0x1801C0E4u, 0x1801C0E8u, 0x1801C0ECu, 0x1801C0F0u, 0x1801C0F4u, 0x1801C0F8u,
	0x1801C0FCu, 0x1801C100u, 0x1801C104u, 0x1801C108u, 0x1801C10Cu, 0x1801C110u, 0x1801C114u, 0x1801C118u,
	0x1801C11Cu, 0x1801C120u, 0x1801C124u, 0x1801C128u, 0x1801C0D0u, 0x1801C200u, 0x1801C204u, 0x1801C208u,
	0x1801C214u, 0x1801C230u, 0x1801C238u, 0x1801C23Cu, 0x1801C2C0u, 0x1801C2C4u, 0x1801C2C8u, 0x1801C2CCu,
	0x1801C2D0u, 0x1801C2D4u, 0x1801C2D8u, 0x1801C2DCu, 0x1801C400u, 0x1801C404u, 0x1801C408u, 0x1801C464u,
	0x1801C468u, 0x1801C46Cu, 0x1801C4D0u, 0x1801C530u, 0x1801C534u, 0x1801C58Cu, 0x1801C590u, 0x1801C594u,
	0x1801C598u, 0x1801C59Cu, 0x1801C5A0u, 0x1801C5A4u, 0x1801C5A8u, 0x1801C5ACu, 0x1801C5B0u, 0x1801C5B4u,
	0x1801C5B8u, 0x1801C5BCu, 0x1801C5C0u, 0x1801C5C4u, 0x1801C5C8u, 0x1801C5CCu, 0x1801C5D0u, 0x1801C5D4u,
	0x1801C5D8u, 0x1801C5E0u, 0x1801C5E4u, 0x1801C654u, 0x1801C754u, 0x1801C7B0u, 0x1801C7B4u, 0x1801C7C0u,
	0x1801C7E0u, 0x1801C800u, 0x1801C830u, 0x1801C254u, 0x1801C258u, 0x1801C294u, 0x1801C298u, 0x1801D00Cu,
	0x1801D008u, 0x1801D024u, 0x1801D028u, 0x1801D02Cu, 0x1801D03Cu, 0x1801D04Cu, 0x1801D054u, 0x1801D058u,
	0x1801D000u, 0x1801D004u, 0x1801B04Cu, 0x1801B0BCu, 0x1801B070u, 0x1801B074u, 0x1801B500u, 0x1801A000u,
	0x1801A004u, 0x1801A008u, 0x1801A00Cu, 0x1801A018u, 0x1801A024u, 0x1801A028u, 0x1801A02Cu, 0x1801A110u,
	0x1801A200u, 0x1801A204u, 0x1801A208u, 0x1801A20Cu, 0x1801A210u, 0x1801A214u, 0x1801A218u, 0x1801A21Cu,
	0x1801A228u, 0x1801A22Cu, 0x1801A230u, 0x1801A234u, 0x1801A238u, 0x1801A23Cu, 0x1801A240u, 0x1801A244u,
	0x1801A248u, 0x1801A304u, 0x1801A30Cu, 0x1801A310u, 0x1801A314u, 0x1801A604u, 0x1801A608u, 0x1801A610u,
	0x1801A620u, 0x1801A630u, 0x1801A640u, 0x1801A650u, 0x1801A660u,
};

/*
 * Step 2.3A-1: CONNINFRA POS Part 3 D-die foundation (zero PMIC writes, zero
 * GPIO pinmux writes, and does NOT enter dsleep yet so Step 2.3A-2 A-die SPI
 * and Step 2.4 BGF bringup can access 0x180x directly).
 *
 * Staged cumulatively via connsys_pos3=1..5:
 *   1: EMI Remap (0x1804B354 + 4 peri bases)
 *   2: + SYSRAM 20KiB zero + EMI path + D-die Efuse + RGU sleep ctl
 *   3: + WT_SLP 11-reg A-die routing table (0x18003070..0x98)
 *   4: + Subsys PLL 26M initial (0x180410F4/04/0C)
 *   5: + Bus DCM/timeout + clocks + CMDBT 4KiB download
 */
static int
connsys_pos3_d_die_init(struct hakios_connsys_state *st, uint32_t max_stage)
{
	vm_offset_t rgu_on, wt_slp, bus_cr_on, conn_cfg, clkgen;
	vm_offset_t afe_ctl, bus_cr, off_dbg, sysram, host_csr;
	uint32_t mcu_remap, wf_peri, bt_peri, gps_peri, scp_sram;
	uint32_t d_die_efuse, efuse_rb, emi_s, emi_e;
	uint32_t wt_wf_ck, wt_gps_l5;
	uint32_t pll_stb, dig_en02, dig_top01;
	uint32_t cmdbt_addr, cmdbt_w0, cmdbt_w128, cmdbt_w508, ckgen_bus;
	const uint32_t emi_remap_val = (uint32_t)(XAGA_LIVE_CONSYS_EMI_PA >> 16);

	if (!st->conn_powered) {
		printf("connsys: pos3 skipped (CONN domain not powered)\n");
		return -1;
	}

	rgu_on    = ml_io_map((vm_offset_t)CONN_RGU_ON_PHYS,          (vm_size_t)CONN_RGU_ON_SIZE);
	wt_slp    = ml_io_map((vm_offset_t)CONN_WT_SLP_CTL_PHYS,      (vm_size_t)CONN_WT_SLP_CTL_SIZE);
	bus_cr_on = ml_io_map((vm_offset_t)CONN_BUS_CR_ON_PHYS,       (vm_size_t)CONN_BUS_CR_ON_SIZE);
	conn_cfg  = (st->conn_cfg != 0)
		    ? st->conn_cfg
		    : ml_io_map((vm_offset_t)CONN_CFG_PHYS,           (vm_size_t)CONN_CFG_SIZE);
	clkgen    = ml_io_map((vm_offset_t)CONN_CLKGEN_TOP_PHYS,      (vm_size_t)CONN_CLKGEN_TOP_SIZE);
	afe_ctl   = ml_io_map((vm_offset_t)CONN_AFE_CTL_PHYS,         (vm_size_t)CONN_AFE_CTL_SIZE);
	bus_cr    = ml_io_map((vm_offset_t)CONN_BUS_CR_PHYS,          (vm_size_t)CONN_BUS_CR_SIZE);
	off_dbg   = ml_io_map((vm_offset_t)CONN_OFF_DBG_CTRL_AO_PHYS, (vm_size_t)CONN_OFF_DBG_CTRL_AO_SIZE);
	sysram    = ml_io_map((vm_offset_t)CONN_INFRA_SYSRAM_PHYS,    (vm_size_t)CONN_INFRA_SYSRAM_SIZE);
	host_csr  = ml_io_map((vm_offset_t)CONN_HOST_CSR_TOP_PHYS,    (vm_size_t)CONN_HOST_CSR_TOP_SIZE);

	if (!rgu_on || !wt_slp || !bus_cr_on || !conn_cfg || !clkgen ||
	    !afe_ctl || !bus_cr || !off_dbg || !sysram || !host_csr) {
		printf("connsys: pos3 map failed (rgu=%d wt=%d bco=%d cfg=%d clk=%d "
		       "afe=%d bc=%d dbg=%d sram=%d hcsr=%d)\n",
		       rgu_on != 0, wt_slp != 0, bus_cr_on != 0, conn_cfg != 0,
		       clkgen != 0, afe_ctl != 0, bus_cr != 0, off_dbg != 0,
		       sysram != 0, host_csr != 0);
		return -1;
	}
	st->conn_cfg = conn_cfg;

	printf("connsys: pos3 D-die init starting (max_stage=%u, consys_emi=0x%llx -> remap=0x%05x)\n",
	       max_stage, (unsigned long long)XAGA_LIVE_CONSYS_EMI_PA, emi_remap_val);

	/* 1. EMI Remap (mt6895_pos_gen.c:544-599) */
	connsys_rmw32(bus_cr, 0x354u, 0x000FFFFFu, emi_remap_val);
	connsys_rmw32(bus_cr, 0x364u, 0x000FFFFFu, 0x00001000u);
	connsys_rmw32(bus_cr, 0x368u, 0x000FFFFFu, 0x00001E00u);
	connsys_rmw32(bus_cr, 0x36Cu, 0x000FFFFFu, 0x00001000u);
	connsys_rmw32(bus_cr, 0x370u, 0x000FFFFFu, 0x00001C60u);

	mcu_remap = connsys_rd32(bus_cr, 0x354u);
	wf_peri   = connsys_rd32(bus_cr, 0x364u);
	bt_peri   = connsys_rd32(bus_cr, 0x368u);
	gps_peri  = connsys_rd32(bus_cr, 0x36Cu);
	scp_sram  = connsys_rd32(bus_cr, 0x370u);
	printf("connsys: pos3[1] EMI remap 0x354=0x%08x (%s) wf=0x%08x bt=0x%08x gps=0x%08x scp=0x%08x\n",
	       mcu_remap,
	       ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? "MATCH" : "MISMATCH",
	       wf_peri, bt_peri, gps_peri, scp_sram);

	if (max_stage < 2u) {
		printf("connsys: pos3 stopped after stage 1 (connsys_pos3=%u)\n", max_stage);
		return ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? 0 : -1;
	}

	/* 2. SYSRAM zero (20 KiB) + EMI path window + D-die Efuse + RGU sleep ctl */
	for (uint32_t ofs = 0; ofs < CONN_INFRA_SYSRAM_SIZE; ofs += 4u) {
		connsys_wr32(sysram, ofs, 0u);
	}
	connsys_wr32(bus_cr, 0x070u, 0x04000000u);
	connsys_wr32(bus_cr, 0x074u, 0x043FFFFFu);

	d_die_efuse = connsys_rd32(conn_cfg, 0x020u);
	connsys_wr32(sysram, CONN_INFRA_SW_CR_EFUSE_OFS, d_die_efuse);
	efuse_rb = connsys_rd32(sysram, CONN_INFRA_SW_CR_EFUSE_OFS);

	connsys_wr32(rgu_on, 0x050u, 0u);
	connsys_wr32(rgu_on, 0x054u, 3u);
	connsys_wr32(rgu_on, 0x070u, 0u);
	connsys_wr32(rgu_on, 0x074u, 1u);

	emi_s = connsys_rd32(bus_cr, 0x070u);
	emi_e = connsys_rd32(bus_cr, 0x074u);
	printf("connsys: pos3[2] SYSRAM(20KiB) zeroed, emi_path=0x%08x..0x%08x, "
	       "efuse=0x%08x->0x%08x (%s), rgu=0x%x/0x%x/0x%x/0x%x\n",
	       emi_s, emi_e, d_die_efuse, efuse_rb,
	       (efuse_rb == d_die_efuse) ? "OK" : "MISMATCH",
	       connsys_rd32(rgu_on, 0x050u), connsys_rd32(rgu_on, 0x054u),
	       connsys_rd32(rgu_on, 0x070u), connsys_rd32(rgu_on, 0x074u));

	if (max_stage < 3u) {
		printf("connsys: pos3 stopped after stage 2 (connsys_pos3=%u)\n", max_stage);
		return ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? 0 : -1;
	}

	/* 3. WT_SLP / SPI Master A-die routing table (11 regs: 0x18003070..0x98) */
	connsys_rmw32(wt_slp, 0x070u, 0x0FFF0FFFu, 0x0AF40A04u);
	connsys_rmw32(wt_slp, 0x074u, 0x0FFF0FFFu, 0x00A00090u);
	connsys_rmw32(wt_slp, 0x078u, 0x0FFF0FFFu, 0x009C008Cu);
	connsys_rmw32(wt_slp, 0x07Cu, 0x00000FFFu, 0x00000A08u);
	connsys_rmw32(wt_slp, 0x080u, 0x00000FFFu, 0x00000094u);
	connsys_rmw32(wt_slp, 0x084u, 0x00000FFFu, 0x00000A00u);
	connsys_rmw32(wt_slp, 0x088u, 0x0FFF0FFFu, 0x0AFC0A0Cu);
	connsys_rmw32(wt_slp, 0x08Cu, 0x00000FFFu, 0x000000F0u);
	connsys_rmw32(wt_slp, 0x090u, 0x00000FFFu, 0x000000F4u);
	connsys_rmw32(wt_slp, 0x094u, 0x00000FFFu, 0x000000FCu);
	connsys_rmw32(wt_slp, 0x098u, 0x00000FFFu, 0x000000F8u);

	wt_wf_ck  = connsys_rd32(wt_slp, 0x070u);
	wt_gps_l5 = connsys_rd32(wt_slp, 0x098u);
	printf("connsys: pos3[3] WT_SLP table set (0x70=0x%08x 0x98=0x%08x)\n",
	       wt_wf_ck, wt_gps_l5);

	if (max_stage < 4u) {
		printf("connsys: pos3 stopped after stage 3 (connsys_pos3=%u)\n", max_stage);
		return ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? 0 : -1;
	}

	/* 4. Subsys PLL initial (XTAL 26M, mt6895_pos_gen.c:1703-1719) */
	connsys_rmw32(afe_ctl, 0x0F4u, 0x7FFF7FFFu, 0x03140521u);
	connsys_rmw32(afe_ctl, 0x004u, 0x000300CFu, 0x00030047u);
	connsys_rmw32(afe_ctl, 0x00Cu, 0x00078000u, 0x00068000u);

	pll_stb   = connsys_rd32(afe_ctl, 0x0F4u);
	dig_en02  = connsys_rd32(afe_ctl, 0x004u);
	dig_top01 = connsys_rd32(afe_ctl, 0x00Cu);
	printf("connsys: pos3[4] Subsys PLL 0xF4=0x%08x 0x04=0x%08x 0x0C=0x%08x\n",
	       pll_stb, dig_en02, dig_top01);

	if (max_stage < 5u) {
		printf("connsys: pos3 stopped after stage 4 (connsys_pos3=%u)\n", max_stage);
		return ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? 0 : -1;
	}

	/* 5. Bus timeouts/DCM + CONN_INFRA clocks + CMDBT download (NO dsleep bit0 yet) */
	connsys_rmw32(rgu_on, 0x020u, 0xFFFF0040u, 0x42540000u);
	connsys_rmw32(rgu_on, 0x010u, 0xFFFF0040u, 0x57460000u);

	connsys_set32(conn_cfg, 0x100u, (1u << 18));
	connsys_rmw32(conn_cfg, 0x100u, 0x00007FF0u, 0x00003FF0u);
	connsys_set32(conn_cfg, 0x100u, (1u << 15));

	connsys_set32(bus_cr_on, 0x110u, (1u << 14));
	connsys_set32(bus_cr_on, 0x110u, (1u << 16));
	connsys_set32(bus_cr_on, 0x104u, (1u << 14));
	connsys_set32(bus_cr_on, 0x104u, (1u << 16));

	connsys_rmw32(bus_cr, 0x374u, 0x00000C63u, 0x00000C63u);

	connsys_rmw32(bus_cr, 0x024u, 0x000007F8u, 0x00000110u);
	connsys_set32(bus_cr, 0x024u, (1u << 0));
	connsys_rmw32(bus_cr_on, 0x038u, 0x000007F8u, 0x00000188u);
	connsys_set32(bus_cr_on, 0x038u, (1u << 0));
	connsys_rmw32(bus_cr_on, 0x024u, 0x000007F8u, 0x00000498u);
	connsys_set32(bus_cr_on, 0x024u, (1u << 0));

	connsys_set32(off_dbg, 0x000u, (1u << 9));
	connsys_rmw32(off_dbg, 0x000u, 0xFFFF0000u, 0x07F40000u);
	connsys_set32(off_dbg, 0x000u, (1u << 2));
	connsys_set32(off_dbg, 0x000u, (1u << 3));
	connsys_set32(off_dbg, 0x000u, (1u << 4));
	connsys_clr32(off_dbg, 0x000u, (1u << 9));

	connsys_set32(clkgen, 0x000u, (1u << 0));
	connsys_set32(clkgen, 0x004u, (1u << 0));
	connsys_set32(clkgen, 0x008u, (1u << 0));
	connsys_set32(clkgen, 0x00Cu, (1u << 0));

	connsys_clr32(clkgen, 0x038u, (1u << 7));
	connsys_set32(clkgen, 0x038u, (1u << 6));
	connsys_set32(clkgen, 0x038u, (1u << 4));

	connsys_set32(host_csr, 0x380u, (1u << 31));
	connsys_set32(host_csr, 0x380u, (1u << 0));

	connsys_wr32(clkgen, 0x060u, 0xFFFFFFFFu);
	connsys_rmw32(clkgen, 0x070u, 0x0000FFFFu, 0x0000FFFFu);
	connsys_clr32(clkgen, 0x050u, (1u << 0));

	/* CMDBT_FETCH_START_ADDR0 (0x18011050) is 20-bit [19:0] (CODA/conn_cfg.h:268) */
	connsys_wr32(conn_cfg, 0x050u, 0x18050200u);
	for (uint32_t i = 0; i < 1024u; i++) {
		connsys_wr32(sysram, i * 4u, g_cmdbt_dwn_value_ary_mt6895[i]);
	}

	cmdbt_addr = connsys_rd32(conn_cfg, 0x050u);
	cmdbt_w0   = connsys_rd32(sysram, 0x000u);
	cmdbt_w128 = connsys_rd32(sysram, 128u * 4u);
	cmdbt_w508 = connsys_rd32(sysram, 508u * 4u);
	ckgen_bus  = connsys_rd32(clkgen, 0x050u);
	printf("connsys: pos3[5] clocks+CMDBT done: fetch=0x%08x w0=0x%08x w128=0x%08x "
	       "w508=0x%08x ckgen_bus=0x%08x (%s, dsleep NOT entered)\n",
	       cmdbt_addr, cmdbt_w0, cmdbt_w128, cmdbt_w508, ckgen_bus,
	       ((cmdbt_addr & 0x000FFFFFu) == 0x00050200u &&
		cmdbt_w0   == g_cmdbt_dwn_value_ary_mt6895[0] &&
		cmdbt_w128 == g_cmdbt_dwn_value_ary_mt6895[128] &&
		cmdbt_w508 == g_cmdbt_dwn_value_ary_mt6895[508]) ? "VERIFY OK" : "MISMATCH");

	return ((mcu_remap & 0x000FFFFFu) == emi_remap_val) ? 0 : -1;
}

/*
 * Step 2.3A-2 preflight: read-only MT6363 / MT6368 HWCID & wireless LDO
 * telemetry through the shared PMIF SWINF_2 driver (zero PMIC writes).
 */
static void
connsys_pmic_dump_status(void)
{
	pmif_status_t st;
	uint8_t id63_lo = 0, id63_hi = 0, id68_lo = 0, id68_hi = 0;
	uint8_t vrf18_con0 = 0, vrf18_mon = 0;
	uint8_t vcn13_con0 = 0, vcn13_mon = 0;
	uint8_t vcn33_1_mon = 0, vcn33_2_mon = 0, vant18_mon = 0;
	pmif_status_t r1, r2, r3, r4;
	pmif_status_t s1, s2, s3, s4, s5, s6, s7;

	st = pmif_init();
	if (st != PMIF_OK) {
		printf("connsys: PMIC preflight skipped (pmif_init=%d)\n", (int)st);
		return;
	}

	r1 = pmif_read8(PMIF_SID_MT6363, PMIC_HWCID_LO, &id63_lo);
	r2 = pmif_read8(PMIF_SID_MT6363, PMIC_HWCID_HI, &id63_hi);
	r3 = pmif_read8(PMIF_SID_MT6368, PMIC_HWCID_LO, &id68_lo);
	r4 = pmif_read8(PMIF_SID_MT6368, PMIC_HWCID_HI, &id68_hi);

	s1 = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_CON0, &vrf18_con0);
	s2 = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_MON,  &vrf18_mon);
	s3 = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_CON0,   &vcn13_con0);
	s4 = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_MON,    &vcn13_mon);
	s5 = pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_MON,  &vcn33_1_mon);
	s6 = pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_MON,  &vcn33_2_mon);
	s7 = pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VANT18_MON,   &vant18_mon);

	printf("connsys: PMIC[RO] HWCID MT6363(SID4 0x08/09)=0x%02x/0x%02x(rc=%d/%d) "
	       "MT6368(SID5 0x08/09)=0x%02x/0x%02x(rc=%d/%d)\n",
	       id63_lo, id63_hi, (int)r1, (int)r2,
	       id68_lo, id68_hi, (int)r3, (int)r4);
	printf("connsys: PMIC[RO] MT6363 VRFIO18 con0(0x1bcd)=0x%02x(rc=%d) mon(0x1bd1)=0x%02x(rc=%d) "
	       "VCN13 con0(0x1d07)=0x%02x(rc=%d) mon(0x1d0b)=0x%02x(rc=%d)\n",
	       vrf18_con0, (int)s1, vrf18_mon, (int)s2,
	       vcn13_con0, (int)s3, vcn13_mon, (int)s4);
	printf("connsys: PMIC[RO] MT6368 VCN33_1_MON(0x1cc4)=0x%02x(rc=%d) "
	       "VCN33_2_MON(0x1cd2)=0x%02x(rc=%d) VANT18_MON(0x1c27)=0x%02x(rc=%d)\n",
	       vcn33_1_mon, (int)s5, vcn33_2_mon, (int)s6, vant18_mon, (int)s7);
}

/*
 * Safe bounded PMIC read-modify-write with pre-snapshot & post-readback verify.
 * Fails closed on any SPMI error or readback mismatch.
 */
static bool
connsys_pmic_rmw8(uint32_t sid, uint32_t addr, uint8_t mask, uint8_t val,
                  const char *name)
{
	uint8_t before = 0, after = 0, target;
	pmif_status_t rc;

	rc = pmif_read8(sid, addr, &before);
	if (rc != PMIF_OK) {
		printf("connsys: adie[PMIC] %s(SID%u 0x%04x) pre-read FAILED rc=%d\n",
		       name, sid, addr, (int)rc);
		return false;
	}
	target = (uint8_t)((before & (uint8_t)(~mask)) | (val & mask));
	rc = pmif_write8(sid, addr, (uint32_t)target);
	if (rc != PMIF_OK) {
		printf("connsys: adie[PMIC] %s(SID%u 0x%04x) write 0x%02x->0x%02x FAILED rc=%d\n",
		       name, sid, addr, before, target, (int)rc);
		return false;
	}
	rc = pmif_read8(sid, addr, &after);
	if (rc != PMIF_OK || (after & mask) != (val & mask)) {
		printf("connsys: adie[PMIC] %s(SID%u 0x%04x) verify FAILED "
		       "(0x%02x->0x%02x rb=0x%02x mask=0x%02x rc=%d)\n",
		       name, sid, addr, before, target, after, mask, (int)rc);
		return false;
	}
	printf("connsys: adie[PMIC] %s(SID%u 0x%04x): 0x%02x -> 0x%02x (rb=0x%02x OK)\n",
	       name, sid, addr, before, target, after);
	return true;
}

/*
 * Step 2.3A-2: Enable MT6363 VRFIO18 (1.70V) + VCN13 (1.35V), configure
 * D-die <-> A-die Aux1 pinmux + pads, enable A-die dig_top_ck, deassert A-die
 * reset, acquire RFSPI semaphore 12, and read MT6637 CHIP_ID (0x66378A00/01).
 */
static int
connsys_adie_probe_mt6637(struct hakios_connsys_state *st)
{
	pmif_status_t pst;
	uint8_t vrf18_vsel = 0, vrf18_vcal = 0, vrf18_con0 = 0, vrf18_mon = 0;
	uint8_t vcn13_vsel = 0, vcn13_vcal = 0, vcn13_con0 = 0, vcn13_mon = 0;
	uint8_t dcxo_elr = 0;
	pmif_status_t elr_rc;
	bool is_52m = false;
	vm_offset_t gpio, iocfg_rt, iocfg_rtt, iocfg_tr;
	vm_offset_t cfg_on, wt_slp, rfspi, sema, sysram;
	uint32_t m20_before, m21_before, m20_after, m21_after;
	uint32_t ck_sta = 0, adie_ctl = 0, spi_sta = 0, adie_id = 0;
	bool ck_ok, sema_ok, spi1_ok = false, spi2_ok = false;

	if (!st->conn_powered) {
		printf("connsys: adie skipped (CONN domain not powered)\n");
		return -1;
	}

	pst = pmif_init();
	if (pst != PMIF_OK) {
		printf("connsys: adie aborted (pmif_init=%d)\n", (int)pst);
		return -1;
	}

	/* 1. Read-only PMIC pre-snapshot (VRFIO18, VCN13, MT6685 DCXO_DIGCLK_ELR) */
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_VOSEL, &vrf18_vsel);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_VOCAL, &vrf18_vcal);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_CON0,  &vrf18_con0);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_MON,   &vrf18_mon);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_VOSEL,   &vcn13_vsel);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_VOCAL,   &vcn13_vcal);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_CON0,    &vcn13_con0);
	(void)pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_MON,     &vcn13_mon);
	elr_rc = pmif_read8(PMIF_SID_MT6685, MT6685_DCXO_DIGCLK_ELR, &dcxo_elr);
	if (elr_rc == PMIF_OK && (dcxo_elr & 0x01u) != 0u) {
		is_52m = true;
	}

	printf("connsys: adie[1] PMIC before: VRFIO18 vsel=0x%02x vcal=0x%02x con0=0x%02x mon=0x%02x | "
	       "VCN13 vsel=0x%02x vcal=0x%02x con0=0x%02x mon=0x%02x | "
	       "MT6685 ELR(0x7f4)=0x%02x(rc=%d -> %s)\n",
	       vrf18_vsel, vrf18_vcal, vrf18_con0, vrf18_mon,
	       vcn13_vsel, vcn13_vcal, vcn13_con0, vcn13_mon,
	       dcxo_elr, (int)elr_rc, is_52m ? "52M" : "26M");

	/* Enable VRFIO18: set voltage 1.70V (index 0x0B) first, then SW_EN=1 SW_LP=0 */
	if (!connsys_pmic_rmw8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_VOSEL,
			       0x0Fu, 0x0Bu, "VRFIO18_VOSEL(1.70V)") ||
	    !connsys_pmic_rmw8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_CON0,
			       0x03u, 0x01u, "VRFIO18_CON0(EN=1,LP=0)")) {
		printf("connsys: adie aborted on VRFIO18 write failure\n");
		return -1;
	}
	delay(500);
	pst = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VRFIO18_MON, &vrf18_mon);
	printf("connsys: adie[1] VRFIO18_MON(0x1bd1)=0x%02x (rc=%d -> %s)\n",
	       vrf18_mon, (int)pst, (pst == PMIF_OK && vrf18_mon != 0u) ? "UP" : "STILL OFF");
	if (pst != PMIF_OK || vrf18_mon == 0u) {
		printf("connsys: adie STOPPED: VRFIO18_MON did not assert\n");
		return -1;
	}

	/* Enable VCN13: set voltage 1.30V (0x04) + 50mV trim (0x05) = 1.35V, then SW_EN=1 SW_LP=0 */
	if (!connsys_pmic_rmw8(PMIF_SID_MT6363, MT6363_LDO_VCN13_VOSEL,
			       0x0Fu, 0x04u, "VCN13_VOSEL(1.30V)") ||
	    !connsys_pmic_rmw8(PMIF_SID_MT6363, MT6363_LDO_VCN13_VOCAL,
			       0x0Fu, 0x05u, "VCN13_VOCAL(+50mV)") ||
	    !connsys_pmic_rmw8(PMIF_SID_MT6363, MT6363_LDO_VCN13_CON0,
			       0x03u, 0x01u, "VCN13_CON0(EN=1,LP=0)")) {
		printf("connsys: adie aborted on VCN13 write failure\n");
		return -1;
	}
	delay(500);
	pst = pmif_read8(PMIF_SID_MT6363, MT6363_LDO_VCN13_MON, &vcn13_mon);
	printf("connsys: adie[1] VCN13_MON(0x1d0b)=0x%02x (rc=%d -> %s)\n",
	       vcn13_mon, (int)pst, (pst == PMIF_OK && vcn13_mon != 0u) ? "UP" : "STILL OFF");
	if (pst != PMIF_OK || vcn13_mon == 0u) {
		printf("connsys: adie STOPPED: VCN13_MON did not assert\n");
		return -1;
	}
	delay(1000);

	/* 2. Map D-die <-> A-die pad/control/SPI/semaphore windows */
	gpio      = ml_io_map((vm_offset_t)GPIO_DIAG_PHYS,        (vm_size_t)GPIO_DIAG_SIZE);
	iocfg_rt  = ml_io_map((vm_offset_t)IOCFG_RT_PHYS,         (vm_size_t)IOCFG_RT_SIZE);
	iocfg_rtt = ml_io_map((vm_offset_t)IOCFG_RTT_PHYS,        (vm_size_t)IOCFG_RTT_SIZE);
	iocfg_tr  = ml_io_map((vm_offset_t)IOCFG_TR_PHYS,         (vm_size_t)IOCFG_TR_SIZE);
	cfg_on    = ml_io_map((vm_offset_t)CONN_CFG_ON_PHYS,      (vm_size_t)CONN_CFG_ON_SIZE);
	wt_slp    = ml_io_map((vm_offset_t)CONN_WT_SLP_CTL_PHYS,  (vm_size_t)CONN_WT_SLP_CTL_SIZE);
	rfspi     = ml_io_map((vm_offset_t)CONN_RF_SPI_MST_PHYS,  (vm_size_t)CONN_RF_SPI_MST_SIZE);
	sema      = ml_io_map((vm_offset_t)CONN_SEMAPHORE_PHYS,   (vm_size_t)CONN_SEMAPHORE_SIZE);
	sysram    = ml_io_map((vm_offset_t)CONN_INFRA_SYSRAM_PHYS,(vm_size_t)CONN_INFRA_SYSRAM_SIZE);

	if (!gpio || !iocfg_rt || !iocfg_rtt || !iocfg_tr ||
	    !cfg_on || !wt_slp || !rfspi || !sema || !sysram) {
		printf("connsys: adie map failed (gpio=%d rt=%d rtt=%d tr=%d "
		       "cfgon=%d wt=%d spi=%d sema=%d sram=%d)\n",
		       gpio != 0, iocfg_rt != 0, iocfg_rtt != 0, iocfg_tr != 0,
		       cfg_on != 0, wt_slp != 0, rfspi != 0, sema != 0, sysram != 0);
		return -1;
	}

	/* Pinmux Aux1 + driving + PUPD (mt6895_pos_gen.c:158-185) */
	m20_before = connsys_rd32(gpio, GPIO_MODE20);
	m21_before = connsys_rd32(gpio, GPIO_MODE21);
	connsys_rmw32(gpio, GPIO_MODE20, 0x77700000u, 0x11100000u);
	connsys_rmw32(gpio, GPIO_MODE21, 0x77777777u, 0x11111111u);
	connsys_rmw32(iocfg_rt,  0x020u, 0x00E00000u, 0x00200000u);
	connsys_rmw32(iocfg_rtt, 0x000u, 0x00000038u, 0x00000008u);
	connsys_rmw32(iocfg_tr,  0x010u, 0x00000E00u, 0x00000200u);
	connsys_rmw32(iocfg_tr,  0x000u, 0x0003FFC0u, 0x00009240u);
	connsys_set32(iocfg_rtt, 0x050u, (1u << 2));
	connsys_set32(iocfg_rt,  0x0A0u, (1u << 16));
	m20_after = connsys_rd32(gpio, GPIO_MODE20);
	m21_after = connsys_rd32(gpio, GPIO_MODE21);
	printf("connsys: adie[2] pinmux MODE20 0x%08x->0x%08x MODE21 0x%08x->0x%08x\n",
	       m20_before, m20_after, m21_before, m21_after);

	/* 3. CONN_WF_CTRL2 clock-strap GPIO + A-die top_ck_en + deassert reset
	 *    (mt6895_pos.c:274-276, mt6895_pos_gen.c:710-820) */
	connsys_rmw32(gpio, GPIO_MODE21, 0x00700000u, 0x00000000u);
	if (is_52m) {
		connsys_set32(gpio, GPIO_G5_DOUT, (1u << 13));
	} else {
		connsys_clr32(gpio, GPIO_G5_DOUT, (1u << 13));
	}
	connsys_set32(gpio, GPIO_G5_DIR, (1u << 13));

	/* Enable A-die dig_top_ck (WB_SLP_TOP_CK_0 bit0=1, poll bit1==0) */
	connsys_set32(wt_slp, 0x120u, (1u << 0));
	ck_ok = connsys_poll_bit(wt_slp, 0x120u, (1u << 1), 0u, 100, 5, &ck_sta);

	/* Deassert A-die reset (CONN_CFG_ON + 0x010 bit0=1) */
	connsys_set32(cfg_on, 0x010u, (1u << 0));
	delay(1000);
	adie_ctl = connsys_rd32(cfg_on, 0x010u);
	printf("connsys: adie[3] strap=%s WB_SLP_TOP_CK_0=0x%08x(ok=%d) ADIE_CTL=0x%08x\n",
	       is_52m ? "52M(H)" : "26M(L)", ck_sta, ck_ok ? 1 : 0, adie_ctl);

	/* 4. Acquire RFSPI semaphore 12 + SYS_SPI_TOP read 0x02C (MT6637 CHIP_ID) */
	sema_ok = connsys_poll_bit(sema, CONN_SEMA_M2_OWN_STA(CONN_SEMA_RFSPI_INDEX),
				   1u, 1u, 1000, 10, NULL);
	if (sema_ok) {
		spi1_ok = connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, &spi_sta);
		if (spi1_ok) {
			connsys_wr32(rfspi, 0x050u, 0x0000B000u | 0x02Cu);
			connsys_wr32(rfspi, 0x054u, 0u);
			delay(1);
			spi2_ok = connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, &spi_sta);
			if (spi2_ok) {
				adie_id = connsys_rd32(rfspi, 0x058u);
			}
		}
		/* Always release RFSPI semaphore 12 */
		connsys_wr32(sema, CONN_SEMA_M2_OWN_REL(CONN_SEMA_RFSPI_INDEX), 1u);
		delay(2);
	}

	/* Always switch CONN_WF_CTRL2 back to CONN mode (mt6895_pos_gen.c:1345) */
	connsys_rmw32(gpio, GPIO_MODE21, 0x00700000u, 0x00100000u);

	if ((adie_id & 0xFFFF0000u) == 0x66370000u) {
		connsys_wr32(sysram, CONN_INFRA_SW_CR_ADIE_ID_OFS, adie_id);
		st->adie_ready = true;
		st->adie_id = adie_id;
		st->is_52m = is_52m;
		printf("connsys: adie[4] MT6637 CHIP_ID=0x%08x (%s) -> MATCH! "
		       "(sema=%d spi1=%d spi2=%d)\n",
		       adie_id,
		       (adie_id == 0x66378A00u) ? "MT6637E1" :
		       (adie_id == 0x66378A01u) ? "MT6637E2" : "MT6637",
		       sema_ok ? 1 : 0, spi1_ok ? 1 : 0, spi2_ok ? 1 : 0);
		return 0;
	}

	printf("connsys: adie[4] MT6637 CHIP_ID READ FAILED: id=0x%08x "
	       "(sema=%d spi1=%d spi2=%d spi_sta=0x%08x ck_sta=0x%08x adie_ctl=0x%08x)\n",
	       adie_id, sema_ok ? 1 : 0, spi1_ok ? 1 : 0, spi2_ok ? 1 : 0,
	       spi_sta, ck_sta, adie_ctl);
	return -1;
}

/* ---------------------------------------------------------------------------
 * Step 2.4: Bluetooth (BGF) bringup — A-die full init + VCN33_1 + Dual FW
 * EMI load + bgfsys_power_on() + AP BTIF clock ungate + WMT FUNC_CTRL.
 * Gated by boot-arg connsys_bt=1 (up to MCU idle 0x1D1E) / 2 (+ BTIF WMT).
 * ------------------------------------------------------------------------- */

static bool
connsys_adie_top_ck_en(vm_offset_t wt_slp, bool enable)
{
	uint32_t st = 0;

	if (enable) {
		connsys_set32(wt_slp, 0x120u, (1u << 0));
	} else {
		connsys_clr32(wt_slp, 0x120u, (1u << 0));
	}
	return connsys_poll_bit(wt_slp, 0x120u, (1u << 1), 0u, 100, 5, &st);
}

static bool
connsys_rfspi_top_read(vm_offset_t rfspi, uint32_t addr, uint32_t *out)
{
	if (!connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, NULL)) {
		return false;
	}
	connsys_wr32(rfspi, 0x050u, 0x0000B000u | (addr & 0x0FFFu));
	connsys_wr32(rfspi, 0x054u, 0u);
	delay(1);
	if (!connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, NULL)) {
		return false;
	}
	if (out != NULL) {
		*out = connsys_rd32(rfspi, 0x058u);
	}
	return true;
}

static bool
connsys_rfspi_top_write(vm_offset_t rfspi, uint32_t addr, uint32_t val)
{
	if (!connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, NULL)) {
		return false;
	}
	connsys_wr32(rfspi, 0x050u, 0x0000A000u | (addr & 0x0FFFu));
	connsys_wr32(rfspi, 0x054u, val);
	delay(1);
	return connsys_poll_bit(rfspi, 0x000u, (1u << 5), 0u, 100, 50, NULL);
}

static void
connsys_rfspi_top_write_range(vm_offset_t rfspi, uint32_t addr, uint32_t src_val,
                              uint32_t reg_ofs, uint32_t val_ofs, uint32_t width)
{
	uint32_t cur = 0, field, mask;

	if (width == 0u || width >= 32u) {
		return;
	}
	if (!connsys_rfspi_top_read(rfspi, addr, &cur)) {
		return;
	}
	field = ((src_val >> val_ofs) & ((1u << width) - 1u)) << reg_ofs;
	mask  = (((1u << width) - 1u) << reg_ofs);
	(void)connsys_rfspi_top_write(rfspi, addr, (cur & ~mask) | field);
}

static bool
connsys_sema_acquire(vm_offset_t sema, uint32_t idx)
{
	return connsys_poll_bit(sema, CONN_SEMA_M2_OWN_STA(idx), 1u, 1u, 1000, 10, NULL);
}

static void
connsys_sema_release(vm_offset_t sema, uint32_t idx)
{
	connsys_wr32(sema, CONN_SEMA_M2_OWN_REL(idx), 1u);
	delay(2);
}

/*
 * Step 2.4[1]: Finish MT6637 A-die POS (PART1, A-die Efuse -> SYSRAM, PART2,
 * WT_SLP sleep_mode_1, AFE SW patch, AFE WBG RC/TX cal, subsys PLL 26M,
 * SYSRAM RADIO_STATUS BT bit, BT XO_BUF 0xB18=0x7) + enable MT6368 VCN33_1 (3.30V).
 */
static int
connsys_bt_adie_and_pmic_prep(struct hakios_connsys_state *st,
                              vm_offset_t cfg_on, vm_offset_t wt_slp,
                              vm_offset_t therm, vm_offset_t afe_ctl,
                              vm_offset_t rfspi, vm_offset_t sysram,
                              vm_offset_t sema)
{
	const uint32_t hw_ver_id = st->adie_id & 0xFFFFu;
	uint32_t efuse_ctrl = 0, efuse[4] = { 0, 0, 0, 0 };
	uint32_t rc_cfg1 = 0;
	bool efuse_valid = false, spi_ok = true, rc_mode = false;
	uint8_t vcn33_vsel = 0, vcn33_vcal = 0, vcn33_con0 = 0, vcn33_mon = 0;
	pmif_status_t pst;
	vm_offset_t srclken_rc, infracfg;

	/* Record clock type in SYSRAM (1 = 26M co-clock, 2 = 52M) */
	connsys_wr32(sysram, CONN_INFRA_SW_CR_CLKTYPE_OFS, st->is_52m ? 2u : 1u);

	/* Ensure A-die top_ck_en is active before RFSPI transactions */
	(void)connsys_adie_top_ck_en(wt_slp, true);

	if (!connsys_sema_acquire(sema, CONN_SEMA_RFSPI_INDEX)) {
		printf("connsys: bt[1] RFSPI sema 12 acquire FAILED\n");
		return -1;
	}

	/* --- A-die PART1 (mt6895_pos_gen.c:854-894) --- */
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x064u, 0x7700u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x0BCu, 0x0021u);
	connsys_rmw32(rfspi, 0x00Cu, 0x000080FFu, 0x0u);
	connsys_wr32(therm,  0x018u, 0x50305A00u);

	/* --- A-die Efuse read -> SYSRAM 0x18053804..0x18053810 (mt6895_pos_gen.c:896-1130) --- */
	if (connsys_rfspi_top_read(rfspi, 0x108u, &efuse_ctrl)) {
		efuse_ctrl &= ~(1u << 30);
		(void)connsys_rfspi_top_write(rfspi, 0x108u, efuse_ctrl);
		if (connsys_rfspi_top_read(rfspi, 0x108u, &efuse_ctrl)) {
			efuse_ctrl = (efuse_ctrl & ~0x43FF00C0u) | 0x40000000u;
			(void)connsys_rfspi_top_write(rfspi, 0x108u, efuse_ctrl);
			for (int r = 0; r < 70; r++) {
				if (!connsys_rfspi_top_read(rfspi, 0x108u, &efuse_ctrl) ||
				    (efuse_ctrl & (1u << 30)) == 0u) {
					break;
				}
				delay(30);
			}
			if (connsys_rfspi_top_read(rfspi, 0x108u, &efuse_ctrl) &&
			    ((efuse_ctrl >> 29) & 1u) != 0u) {
				efuse_valid = true;
			}
		}
	}
	if (efuse_valid) {
		(void)connsys_rfspi_top_read(rfspi, 0x130u, &efuse[0]);
		(void)connsys_rfspi_top_read(rfspi, 0x134u, &efuse[1]);
		(void)connsys_rfspi_top_read(rfspi, 0x138u, &efuse[2]);
		(void)connsys_rfspi_top_read(rfspi, 0x13Cu, &efuse[3]);
		connsys_wr32(sysram, CONN_INFRA_SW_CR_EFUSE0_OFS, efuse[0]);
		connsys_wr32(sysram, CONN_INFRA_SW_CR_EFUSE1_OFS, efuse[1]);
		connsys_wr32(sysram, CONN_INFRA_SW_CR_EFUSE2_OFS, efuse[2]);
		connsys_wr32(sysram, CONN_INFRA_SW_CR_EFUSE3_OFS, efuse[3]);
		if ((efuse[1] & (1u << 7)) != 0u) {
			connsys_rfspi_top_write_range(rfspi, 0x034u, efuse[1], 12u, 3u, 4u);
			connsys_rfspi_top_write_range(rfspi, 0x038u, efuse[1], 23u, 0u, 3u);
		}
		if ((efuse[1] & (1u << 15)) != 0u) {
			connsys_rfspi_top_write_range(rfspi, 0x038u, efuse[1], 26u, 13u, 2u);
		}
	}

	/* --- A-die PART2 (mt6895_pos_gen.c:1132-1247) --- */
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x380u, 0x000E8002u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x390u, 0x000E8002u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x384u, 0x00002008u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x394u, 0x00002008u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x358u, 0x000F000Bu);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xDF8u, 0x000C000Cu);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x304u, 0x00020003u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x308u, 0x0001000Bu);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x430u, 0x00010004u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x438u, 0x00020003u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xFFCu, 0x00150008u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xB04u, 0x88000000u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xB08u, 0x00000000u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xB18u, 0x00000000u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x070u, 0x00000005u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x160u, 0x00000035u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x00Cu, 0xA6AAAA44u);
	if (hw_ver_id == 0x8A01u) {
		spi_ok &= connsys_rfspi_top_write(rfspi, 0x344u, 0x0000E008u);
		spi_ok &= connsys_rfspi_top_write(rfspi, 0x374u, 0x0000E008u);
	}
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x754u, 0x000E440Au);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0x758u, 0x000E401Au);

	connsys_sema_release(sema, CONN_SEMA_RFSPI_INDEX);

	/* --- WT_SLP power saving ctrl sleep_mode_1 (mt6895_pos_gen.c:1352-1398) --- */
	connsys_rmw32(wt_slp, 0x004u, 0x1Fu, 0x06u);
	connsys_wr32(wt_slp, 0x010u, 0x0000A03Cu);
	connsys_wr32(wt_slp, 0x014u, 0x0000A03Cu);
	connsys_wr32(wt_slp, 0x018u, 0x0000AB00u);
	connsys_wr32(wt_slp, 0x01Cu, 0x0000AB00u);
	connsys_wr32(wt_slp, 0x020u, 0x0000AB00u);
	connsys_wr32(wt_slp, 0x024u, 0x0000A0C8u);
	connsys_wr32(wt_slp, 0x030u, 0x00000000u);
	connsys_wr32(wt_slp, 0x034u, 0x00000000u);
	connsys_wr32(wt_slp, 0x038u, 0xC0000000u);
	connsys_wr32(wt_slp, 0x03Cu, 0xF8000000u);
	connsys_wr32(wt_slp, 0x040u, 0xFC000000u);
	connsys_wr32(wt_slp, 0x044u, 0x00000000u);
	connsys_wr32(wt_slp, 0x050u, 0x57400000u);
	connsys_wr32(wt_slp, 0x054u, 0x57400000u);
	connsys_wr32(wt_slp, 0x058u, 0x00000000u);
	connsys_wr32(wt_slp, 0x05Cu, 0x00000000u);
	connsys_wr32(wt_slp, 0x060u, 0xC4000000u);
	connsys_wr32(wt_slp, 0x064u, 0x00000001u);

	/* --- AFE SW patch (mt6895_pos_gen.c:1514-1542) --- */
	connsys_wr32(afe_ctl, 0x040u, 0x21D9F417u);
	connsys_wr32(afe_ctl, 0x044u, 0x0A9100A9u);
	connsys_wr32(afe_ctl, 0x100u, 0x01D9F417u);
	connsys_wr32(afe_ctl, 0x024u, 0x58200665u);
	connsys_wr32(afe_ctl, 0x028u, 0x5504004Cu);
	connsys_wr32(afe_ctl, 0x02Cu, 0x8A1E0465u);
	connsys_wr32(afe_ctl, 0x030u, 0x5504004Du);
	connsys_wr32(afe_ctl, 0x034u, 0xE0380409u);

	/* --- AFE WBG RC & TX calibration (mt6895_pos_gen.c:1544-1701) --- */
	if (connsys_sema_acquire(sema, CONN_SEMA_RFSPI_INDEX)) {
		spi_ok &= connsys_rfspi_top_write(rfspi, 0x070u, 0x80000000u);
		connsys_sema_release(sema, CONN_SEMA_RFSPI_INDEX);
	}
	connsys_set32(afe_ctl, 0x000u, (1u << 0));
	delay(60);
	connsys_clr32(afe_ctl, 0x000u, (1u << 0));
	connsys_rmw32(afe_ctl, 0x058u, 0x03C00000u, 0x0u);
	connsys_rmw32(afe_ctl, 0x078u, 0x03C00000u, 0x0u);
	connsys_rmw32(afe_ctl, 0x094u, 0x03C00000u, 0x0u);
	connsys_set32(afe_ctl, 0x008u, (1u << 21));
	delay(30);
	connsys_set32(afe_ctl, 0x008u, (1u << 20));
	delay(60);
	connsys_set32(afe_ctl, 0x000u, (1u << 21) | (1u << 20) | (1u << 19));
	delay(800);
	connsys_clr32(afe_ctl, 0x000u, (1u << 21) | (1u << 20) | (1u << 19));
	connsys_clr32(afe_ctl, 0x008u, (1u << 21) | (1u << 20));
	connsys_rmw32(afe_ctl, 0x058u, 0x03C00000u, 0x01000000u);
	connsys_rmw32(afe_ctl, 0x078u, 0x03C00000u, 0x01000000u);
	connsys_rmw32(afe_ctl, 0x094u, 0x03C00000u, 0x01000000u);
	if (connsys_sema_acquire(sema, CONN_SEMA_RFSPI_INDEX)) {
		spi_ok &= connsys_rfspi_top_write(rfspi, 0x070u, 0x00000005u);
		connsys_sema_release(sema, CONN_SEMA_RFSPI_INDEX);
	}

	/* Re-apply subsys PLL 26M initial after AFE cal (consys_hw.c:381) */
	connsys_rmw32(afe_ctl, 0x0F4u, 0x7FFF7FFFu, 0x03140521u);
	connsys_rmw32(afe_ctl, 0x004u, 0x000300CFu, 0x00030047u);
	connsys_rmw32(afe_ctl, 0x00Cu, 0x00078000u, 0x00068000u);

	/* Mark BT radio active in SYSRAM SW_CR_RADIO_STATUS (bit 0 = CONNDRV_TYPE_BT) */
	connsys_set32(sysram, CONN_INFRA_SW_CR_RADIO_OFS, (1u << 0));

	/* Turn on A-die BT/FM/GPS XO_BUF (SYS_SPI_TOP 0xB18 = 0x7), then release top_ck_en */
	if (connsys_sema_acquire(sema, CONN_SEMA_RFSPI_INDEX)) {
		spi_ok &= connsys_rfspi_top_write(rfspi, 0xB18u, 0x00000007u);
		connsys_sema_release(sema, CONN_SEMA_RFSPI_INDEX);
	}
	(void)connsys_adie_top_ck_en(wt_slp, false);

	/* Configure CONN_CFG_ON RC_CTL / OSC_CTL (mt6895_pos_gen.c:1776-1937) so
	 * BGF BT clock/OSC requests & conn_srcclkena_ack are unmasked. */
	srclken_rc = ml_io_map((vm_offset_t)SRCLKEN_RC_PHYS, (vm_size_t)SRCLKEN_RC_SIZE);
	if (srclken_rc != 0) {
		rc_cfg1 = connsys_rd32(srclken_rc, SRCLKEN_RC_CENTRAL_CFG1_OFS);
		rc_mode = (rc_cfg1 & 1u) != 0u;
	}
	connsys_rmw32(cfg_on, 0x200u, 0x0000F000u, 0x00001000u);
	if (!rc_mode) {
		connsys_clr32(cfg_on, 0x340u, (1u << 7));
		connsys_rmw32(cfg_on, 0x300u, 0x00FFFFFFu, 0x00080706u);
		connsys_clr32(cfg_on, 0x304u, (1u << 16));
	} else {
		connsys_wr32(cfg_on,  0x354u, 0x02080706u);
		connsys_clr32(cfg_on, 0x350u, (1u << 15));
		connsys_wr32(cfg_on,  0x364u, 0x02080706u);
		connsys_clr32(cfg_on, 0x360u, (1u << 15));
		connsys_wr32(cfg_on,  0x374u, 0x02080706u);
		connsys_clr32(cfg_on, 0x370u, (1u << 15));
		connsys_wr32(cfg_on,  0x384u, 0x02080706u);
		connsys_clr32(cfg_on, 0x380u, (1u << 15));
		connsys_set32(cfg_on, 0x348u, (1u << 3));
		delay(30);
		connsys_set32(cfg_on, 0x348u, (1u << 0) | (1u << 1) | (1u << 2));
		connsys_set32(cfg_on, 0x340u, (1u << 4) | (1u << 5) | (1u << 6));
		connsys_set32(cfg_on, 0x348u, (1u << 20));
		connsys_clr32(cfg_on, 0x340u, (1u << 31) | (1u << 0));
		connsys_rmw32(cfg_on, 0x300u, 0x00FFFFFFu, 0x00080706u);
		connsys_clr32(cfg_on, 0x304u, (1u << 16));
		connsys_set32(cfg_on, 0x340u, (1u << 30));
		connsys_rmw32(cfg_on, 0x348u, 0x000000F0u, 0x000000C0u);
		connsys_set32(cfg_on, 0x348u, (1u << 21));
	}

	/* MD coex CCIF indication (platform_mt6895.h:206 bgfsys_ccif_on) */
	infracfg = ml_io_map((vm_offset_t)INFRACFG_AO_PHYS, (vm_size_t)INFRACFG_AO_SIZE);
	if (infracfg != 0) {
		connsys_wr32(infracfg, INFRACFG_BGF_CCIF_ON_OFS, 0xFF000000u);
	}

	printf("connsys: bt[1] A-die PART1/2+AFE+XO_BUF(0xB18=7) spi_ok=%d "
	       "rc_mode=%d(cfg1=0x%08x rc0=0x%08x rc1=0x%08x) "
	       "efuse(valid=%d)=[%08x %08x %08x %08x]\n",
	       spi_ok ? 1 : 0, rc_mode ? 1 : 0, rc_cfg1,
	       connsys_rd32(cfg_on, 0x340u), connsys_rd32(cfg_on, 0x348u),
	       efuse_valid ? 1 : 0, efuse[0], efuse[1], efuse[2], efuse[3]);

	/* Enable MT6368 VCN33_1 (3.30V = index 0x0D in ldo_volt_table4) for BT RF PA */
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_VOSEL, &vcn33_vsel);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_VOCAL, &vcn33_vcal);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_CON0,  &vcn33_con0);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_MON,   &vcn33_mon);
	printf("connsys: bt[1] VCN33_1 before: vsel=0x%02x vcal=0x%02x con0=0x%02x mon=0x%02x\n",
	       vcn33_vsel, vcn33_vcal, vcn33_con0, vcn33_mon);

	if (!connsys_pmic_rmw8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_VOSEL,
			       0x0Fu, 0x0Du, "VCN33_1_VOSEL(3.30V)") ||
	    !connsys_pmic_rmw8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_CON0,
			       0x03u, 0x01u, "VCN33_1_CON0(EN=1,LP=0)")) {
		printf("connsys: bt[1] VCN33_1 enable FAILED\n");
		return -1;
	}
	delay(500);
	pst = pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_1_MON, &vcn33_mon);
	printf("connsys: bt[1] VCN33_1_MON(0x1cc4)=0x%02x (rc=%d -> %s)\n",
	       vcn33_mon, (int)pst, (pst == PMIF_OK && vcn33_mon != 0u) ? "UP" : "STILL OFF");
	if (pst != PMIF_OK || vcn33_mon == 0u) {
		printf("connsys: bt[1] STOPPED: VCN33_1_MON did not assert\n");
		return -1;
	}

	st->adie_full_init = true;
	return 0;
}

/*
 * Step 2.4[2]: Copy dual BT firmware payloads (48B EMI header already stripped)
 * into consys_emi_reserved (0x8E500000) using 32-bit MMIO-safe writes, zero the
 * 96 KiB BTSYS coredump region (0x43C00..0x5BC00, matching connsys_coredump_init),
 * and issue DSB.
 */
static int
connsys_bt_load_emi_fw(struct hakios_connsys_state *st)
{
	vm_offset_t emi;
	uint32_t mcu_w12, mcu_wmid, bt_w0, bt_wlast;
	const uint32_t mcu_mid = BT_FW_MCU_WORD_COUNT / 2u;

	emi = (st->consys_emi != 0)
	      ? st->consys_emi
	      : ml_io_map((vm_offset_t)XAGA_LIVE_CONSYS_EMI_PA,
			  (vm_size_t)CONSYS_BT_EMI_MAP_SIZE);
	if (emi == 0) {
		printf("connsys: bt[2] failed to map EMI 0x%llx (size 0x%x)\n",
		       (unsigned long long)XAGA_LIVE_CONSYS_EMI_PA,
		       CONSYS_BT_EMI_MAP_SIZE);
		return -1;
	}
	st->consys_emi = emi;

	for (uint32_t i = 0; i < BT_FW_MCU_WORD_COUNT; i++) {
		connsys_wr32(emi, BT_FW_MCU_EMI_OFFSET + i * 4u, bt_fw_mcu_words[i]);
	}
	for (uint32_t i = 0; i < (BT_COREDUMP_EMI_SIZE / 4u); i++) {
		connsys_wr32(emi, BT_COREDUMP_EMI_OFS + i * 4u, 0u);
	}
	for (uint32_t i = 0; i < BT_FW_BT_WORD_COUNT; i++) {
		connsys_wr32(emi, BT_FW_BT_EMI_OFFSET + i * 4u, bt_fw_bt_words[i]);
	}
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif

	mcu_w12  = connsys_rd32(emi, BT_FW_MCU_EMI_OFFSET + 12u * 4u);
	mcu_wmid = connsys_rd32(emi, BT_FW_MCU_EMI_OFFSET + mcu_mid * 4u);
	bt_w0    = connsys_rd32(emi, BT_FW_BT_EMI_OFFSET + 0u);
	bt_wlast = connsys_rd32(emi, BT_FW_BT_EMI_OFFSET + (BT_FW_BT_WORD_COUNT - 1u) * 4u);

	if (mcu_w12 != bt_fw_mcu_words[12] || mcu_wmid != bt_fw_mcu_words[mcu_mid] ||
	    bt_w0 != bt_fw_bt_words[0] || bt_wlast != bt_fw_bt_words[BT_FW_BT_WORD_COUNT - 1u]) {
		printf("connsys: bt[2] EMI FW VERIFY MISMATCH: "
		       "mcu[12]=0x%08x(exp 0x%08x) mcu[mid]=0x%08x(exp 0x%08x) "
		       "bt[0]=0x%08x(exp 0x%08x) bt[last]=0x%08x(exp 0x%08x)\n",
		       mcu_w12, bt_fw_mcu_words[12], mcu_wmid, bt_fw_mcu_words[mcu_mid],
		       bt_w0, bt_fw_bt_words[0], bt_wlast, bt_fw_bt_words[BT_FW_BT_WORD_COUNT - 1u]);
		return -1;
	}

	printf("connsys: bt[2] EMI FW loaded @ 0x%llx: MCU +0x%x (%u B, w12=0x%08x) "
	       "coredump +0x%x (%u B zeroed) BT +0x%x (%u B, w0=0x%08x last=0x%08x) -> VERIFY OK\n",
	       (unsigned long long)XAGA_LIVE_CONSYS_EMI_PA,
	       BT_FW_MCU_EMI_OFFSET, BT_FW_MCU_BYTE_LEN, mcu_w12,
	       BT_COREDUMP_EMI_OFS, BT_COREDUMP_EMI_SIZE,
	       BT_FW_BT_EMI_OFFSET, BT_FW_BT_BYTE_LEN, bt_w0, bt_wlast);
	return 0;
}

/*
 * Step 2.4[3]: bgfsys_power_on() (verbatim MT6895 sequence from
 * k-xaga-16.2 bt/mt66xx/include/btif/platform_mt6895.h:1052-1302).
 */
static int
connsys_bgfsys_power_on(vm_offset_t rgu_on, vm_offset_t cfg_on,
                        vm_offset_t conn_cfg, vm_offset_t host_csr)
{
	vm_offset_t bgf_reg, bgf_info, bgf_dly, dbg_pc, sw_irq;
	uint32_t v = 0, bgf_ver = 0, mcu_idle = 0, mcu_pc = 0;
	bool ok;

	bgf_reg  = ml_io_map((vm_offset_t)BGF_REG_PHYS,  (vm_size_t)BGF_REG_SIZE);
	bgf_info = ml_io_map((vm_offset_t)BGF_INFO_PHYS, (vm_size_t)BGF_INFO_SIZE);
	bgf_dly  = ml_io_map((vm_offset_t)BGF_DLY_PHYS,  (vm_size_t)BGF_DLY_SIZE);
	dbg_pc   = ml_io_map((vm_offset_t)CONN_DBG_PC_PHYS, (vm_size_t)CONN_DBG_PC_SIZE);
	sw_irq   = ml_io_map((vm_offset_t)BGF_SW_IRQ_PHYS,  (vm_size_t)BGF_SW_IRQ_SIZE);
	if (!bgf_reg || !bgf_info || !bgf_dly || !dbg_pc || !sw_irq) {
		printf("connsys: bt[3] BGF window map failed\n");
		return -1;
	}

	/* 0. bgfsys_check_conninfra_ready(): wake conn_infra for BT */
	connsys_set32(host_csr, 0x1A8u, (1u << 0));
	delay(200);
	ok = connsys_poll_bit(conn_cfg, 0x000u, 0xFFFFFFFFu, CONN_CFG_HW_VER_EXPECT, 10, 1000, &v);
	if (!ok) {
		printf("connsys: bt[3] conninfra cfg_ver timeout: 0x%08x\n", v);
		goto fail;
	}
	ok = connsys_poll_bit(cfg_on, 0x210u, (1u << 16), (1u << 16), 20, 500, &v);
	if (!ok) {
		printf("connsys: bt[3] conninfra pwrctrl1 RDY timeout: 0x%08x\n", v);
		goto fail;
	}

	/* 1. Hold N10 CPU core in reset */
	connsys_clr32(rgu_on, 0x124u, (1u << 0));

	/* 2. Power on bgfsys_on_top + poll ISO_EN == BIT(18) */
	v = 0x42540080u | (connsys_rd32(rgu_on, 0x020u) & ~(0xFFFF0000u | (1u << 7)));
	connsys_wr32(rgu_on, 0x020u, v);
	if (!connsys_poll_bit(host_csr, 0xA10u, (3u << 18), (1u << 18), 100, 500, &v)) {
		printf("connsys: bt[3] BGFSYS_ON_ISO_EN timeout: 0x%08x\n", v);
		goto fail;
	}

	/* 3. Enable BT_FUNC_EN_B + poll bgfsys off top power acks (bit24 & bit0) */
	connsys_set32(cfg_on, 0x208u, (1u << 0));
	if (!connsys_poll_bit(rgu_on, 0x424u, (1u << 24), (1u << 24), 100, 500, &v)) {
		printf("connsys: bt[3] BGF_OFF_PWR_ACK_B timeout: 0x%08x\n", v);
		goto fail;
	}
	if (!connsys_poll_bit(rgu_on, 0x424u, (1u << 0), (1u << 0), 100, 500, &v)) {
		printf("connsys: bt[3] BGF_OFF_PWR_ACK_S timeout: 0x%08x\n", v);
		goto fail;
	}

	/* 4. Clear 4 GALS sleep protections (conn2bt rx/tx, bt2conn rx/tx) */
	connsys_clr32(cfg_on, 0x450u, (1u << 4));
	if (!connsys_poll_bit(cfg_on, 0x454u, (1u << 22), 0u, 100, 500, &v)) {
		printf("connsys: bt[3] conn2bt rx slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}
	connsys_clr32(cfg_on, 0x450u, (1u << 0));
	if (!connsys_poll_bit(cfg_on, 0x454u, (1u << 23), 0u, 100, 500, &v)) {
		printf("connsys: bt[3] conn2bt tx slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}
	connsys_clr32(cfg_on, 0x460u, (1u << 4));
	if (!connsys_poll_bit(cfg_on, 0x464u, (1u << 22), 0u, 100, 500, &v)) {
		printf("connsys: bt[3] bt2conn rx slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}
	connsys_clr32(cfg_on, 0x460u, (1u << 0));
	if (!connsys_poll_bit(cfg_on, 0x464u, (1u << 23), 0u, 100, 500, &v)) {
		printf("connsys: bt[3] bt2conn tx slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}
	delay(420);

	/* 5. Milestone 1: Read BGF_IP_VERSION (0x18812000 == 0x02060000) */
	bgf_ver = connsys_rd32(bgf_info, 0x000u);
	printf("connsys: bt[3] M1 BGF_IP_VERSION(0x18812000)=0x%08x (expect 0x%08x) -> %s\n",
	       bgf_ver, BGF_IP_VER_EXPECT,
	       (bgf_ver == BGF_IP_VER_EXPECT) ? "MATCH!" : "MISMATCH");
	if (bgf_ver != BGF_IP_VER_EXPECT) {
		goto fail;
	}

	/* 6. BGF AHB / delay chain / hclk freeze window */
	connsys_clr32(bgf_reg, 0x100u, (1u << 31));
	connsys_wr32(bgf_reg,  0x104u, (1u << 2));
	v = 0x80000u | (connsys_rd32(bgf_dly, 0x284u) & ~0x000F0000u);
	connsys_wr32(bgf_dly,  0x284u, v);
	connsys_set32(bgf_info, 0x100u, (1u << 2));

	/* 7. Milestone 2: Wait conn_infra cmdbt restore done (0x18060C00 bit15 == 1) */
	v = 0x00300001u | (connsys_rd32(host_csr, 0xC04u) & 0xFFC00000u);
	connsys_wr32(host_csr, 0xC04u, v);
	ok = connsys_poll_bit(host_csr, 0xC00u, (1u << 15), (1u << 15), 100, 500, &v);
	printf("connsys: bt[3] M2 CONNINFRA_READY(0x18060C00)=0x%08x (bit15=%u) -> %s\n",
	       v, (v >> 15) & 1u, ok ? "OK!" : "TIMEOUT");
	if (!ok) {
		goto fail;
	}

	/* 8. Clear FW own IRQs, release N10 CPU core, clear debug sel */
	connsys_wr32(host_csr, 0x034u, (1u << 0));
	connsys_wr32(host_csr, 0x03Cu, (1u << 0));
	connsys_set32(rgu_on,  0x124u, (1u << 0));
	connsys_wr32(host_csr, 0xC04u, connsys_rd32(host_csr, 0xC04u) & 0xFFC00000u);

	/* 9. Milestone 3: Poll BGF_MCU_CFG_SW_DBG_CTL (0x1880016C) == 0x1D1E */
	connsys_wr32(dbg_pc, 0xA04u, 0xC0010D2Au);
	ok = false;
	for (int i = 0; i < 100; i++) {
		mcu_pc   = connsys_rd32(dbg_pc, 0xA00u);
		mcu_idle = connsys_rd32(bgf_reg, 0x16Cu);
		if (i < 3 || (i % 15) == 0 || mcu_idle == BGF_MCU_IDLE_EXPECT) {
			printf("connsys: bt[3] M3 poll[%d] MCU pc=0x%08x sw_dbg_ctl=0x%08x\n",
			       i, mcu_pc, mcu_idle);
		}
		if (mcu_idle == BGF_MCU_IDLE_EXPECT) {
			ok = true;
			break;
		}
		delay(5000);
	}
	if (!ok) {
		printf("connsys: bt[3] M3 MCU IDLE TIMEOUT (pc=0x%08x sw_dbg_ctl=0x%08x "
		       "lpctl=0x%08x mbox=0x%08x)\n",
		       mcu_pc, mcu_idle,
		       connsys_rd32(host_csr, 0x030u), connsys_rd32(host_csr, 0x268u));
		goto fail;
	}

	/* 10. Reset BGF_SW_IRQ + release conn_infra BT force-on */
	connsys_set32(sw_irq, 0x014u, (1u << 0));
	connsys_set32(sw_irq, 0x014u, (1u << 1));
	connsys_clr32(host_csr, 0x1A8u, (1u << 0));

	printf("connsys: bt[3] BGFSYS POWER ON COMPLETE! (ver=0x%08x idle=0x%08x lpctl=0x%08x)\n",
	       bgf_ver, mcu_idle, connsys_rd32(host_csr, 0x030u));
	return 0;

fail:
	connsys_clr32(host_csr, 0x1A8u, (1u << 0));
	return -1;
}

/* --- Minimal self-contained AP BTIF PIO helpers (Step 2.4B) --- */
static void
connsys_btif_wr_sync(vm_offset_t btif, uint32_t ofs, uint32_t val)
{
	connsys_wr32(btif, ofs, val);
	(void)connsys_rd32(btif, ofs);
}

static bool
connsys_btif_tx_bytes(vm_offset_t btif, const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		bool sent = false;
		for (int t = 0; t < 5000; t++) {
			uint32_t lsr = connsys_rd32(btif, 0x14u);
			if ((lsr & ((1u << 5) | (1u << 6))) != 0u) {
				connsys_wr32(btif, 0x00u, (uint32_t)buf[i]);
				sent = true;
				break;
			}
			delay(10);
		}
		if (!sent) {
			return false;
		}
	}
	return true;
}

static int
connsys_btif_rx_bytes(vm_offset_t btif, uint8_t *out, size_t max_len,
                      int first_timeout_ms, int inter_timeout_ms)
{
	size_t n = 0;

	while (n < max_len) {
		int limit = (n == 0) ? (first_timeout_ms * 10) : (inter_timeout_ms * 10);
		bool got = false;
		for (int t = 0; t < limit; t++) {
			uint32_t lsr = connsys_rd32(btif, 0x14u);
			if ((lsr & (1u << 0)) != 0u) {
				out[n++] = (uint8_t)(connsys_rd32(btif, 0x00u) & 0xFFu);
				got = true;
				break;
			}
			delay(100);
		}
		if (!got) {
			break;
		}
		/* Stop once a complete H4 Event frame [0x04][evt][plen][payload...] is received */
		if (n >= 3u && out[0] == 0x04u && n >= (size_t)(3u + out[2])) {
			break;
		}
	}
	return (int)n;
}

static void
connsys_btif_log_hex(const char *tag, const uint8_t *buf, int len)
{
	printf("connsys: bt[4] %s (%d B):", tag, len);
	for (int i = 0; i < len && i < 32; i++) {
		printf(" %02x", buf[i]);
	}
	printf("\n");
}

static void
connsys_bt_dump_emi_text(vm_offset_t emi, const char *tag,
                         uint32_t base_ofs, uint32_t byte_len, uint32_t cap)
{
	char line[120];
	uint32_t line_len = 0;
	uint32_t limit = (byte_len < cap) ? byte_len : cap;
	uint32_t words = (limit + 3u) / 4u;

	for (uint32_t w = 0; w < words; w++) {
		uint32_t word = connsys_rd32(emi, base_ofs + w * 4u);
		for (uint32_t b = 0; b < 4u; b++) {
			uint32_t idx = w * 4u + b;
			uint8_t ch;
			if (idx >= limit) {
				break;
			}
			ch = (uint8_t)((word >> (b * 8u)) & 0xFFu);
			if (ch == '\0' || ch == '\r' || ch == '\n') {
				if (line_len > 0u) {
					line[line_len] = '\0';
					printf("connsys: bt[4] %s: %s\n", tag, line);
					line_len = 0u;
				}
				continue;
			}
			line[line_len++] = (ch >= 0x20u && ch <= 0x7Eu) ? (char)ch : '.';
			if (line_len >= (uint32_t)(sizeof(line) - 1u)) {
				line[line_len] = '\0';
				printf("connsys: bt[4] %s: %s\n", tag, line);
				line_len = 0u;
			}
		}
	}
	if (line_len > 0u) {
		line[line_len] = '\0';
		printf("connsys: bt[4] %s: %s\n", tag, line);
	}
}

static void
connsys_bt_dump_coredump(vm_offset_t emi)
{
	uint32_t w0, state, outband, print_idx, dump_idx, cr_idx;

	if (emi == 0) {
		return;
	}
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
	w0        = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x00u);
	state     = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x04u);
	outband   = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x08u);
	print_idx = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x0Cu);
	dump_idx  = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x10u);
	cr_idx    = connsys_rd32(emi, BT_COREDUMP_EMI_OFS + 0x14u);

	printf("connsys: bt[4] COREDUMP ctrl @+0x%x: w0=0x%08x state=0x%08x outband=0x%08x "
	       "print_idx=%u dump_idx=%u cr_idx=%u\n",
	       BT_COREDUMP_EMI_OFS, w0, state, outband, print_idx, dump_idx, cr_idx);

	if (dump_idx > 0u && dump_idx <= BT_COREDUMP_DUMP_MAX) {
		connsys_bt_dump_emi_text(emi, "CD_DUMP", BT_COREDUMP_DUMP_OFS, dump_idx, 2048u);
	}
	if (print_idx > 0u && print_idx <= BT_COREDUMP_PRINT_MAX) {
		connsys_bt_dump_emi_text(emi, "CD_PRINT", BT_COREDUMP_PRINT_OFS, print_idx, 2048u);
	}
	if ((dump_idx == 0u || dump_idx > BT_COREDUMP_DUMP_MAX) &&
	    (print_idx == 0u || print_idx > BT_COREDUMP_PRINT_MAX)) {
		printf("connsys: bt[4] COREDUMP raw +0x43d00=[%08x %08x %08x %08x] "
		       "+0x4bc00=[%08x %08x %08x %08x]\n",
		       connsys_rd32(emi, BT_COREDUMP_PRINT_OFS + 0x00u),
		       connsys_rd32(emi, BT_COREDUMP_PRINT_OFS + 0x04u),
		       connsys_rd32(emi, BT_COREDUMP_PRINT_OFS + 0x08u),
		       connsys_rd32(emi, BT_COREDUMP_PRINT_OFS + 0x0Cu),
		       connsys_rd32(emi, BT_COREDUMP_DUMP_OFS + 0x00u),
		       connsys_rd32(emi, BT_COREDUMP_DUMP_OFS + 0x04u),
		       connsys_rd32(emi, BT_COREDUMP_DUMP_OFS + 0x08u),
		       connsys_rd32(emi, BT_COREDUMP_DUMP_OFS + 0x0Cu));
		connsys_bt_dump_emi_text(emi, "CD_DUMP_SCAN",  BT_COREDUMP_DUMP_OFS,  512u, 512u);
		connsys_bt_dump_emi_text(emi, "CD_PRINT_SCAN", BT_COREDUMP_PRINT_OFS, 512u, 512u);
	}
}

/*
 * Step 2.4[4]: Ungate PERICFG_AO (0x1103603C bit14 = peraop_0_btif), init
 * AP BTIF (0x1100C000) in polled PIO mode (IER=0) with proper FIFOCTRL
 * set+clear pulses (btif_plat.c:508-515) and 150us BTIF_WAK pulse
 * (btif_plat.c:1109-1120), run 2-byte internal loopback self-test, assert
 * BGF Driver Own (btmtk_cif_fw_own_clr), send WMT FUNC_CTRL ON
 * (01 6F FC 06 01 06 02 00 00 01), verify 04 E4 05 02 06 01 00 00 ACK,
 * then probe standard HCI Reset (01 03 0C 00) + Read_BD_ADDR (01 09 10 00).
 */
static void connsys_bt_bridge_start(vm_offset_t btif);

static int
connsys_btif_probe_and_wmt(struct hakios_connsys_state *st,
                           vm_offset_t cfg_on, vm_offset_t host_csr)
{
	static const uint8_t cmd_wmt_on[]      = { 0x01u, 0x6Fu, 0xFCu, 0x06u, 0x01u, 0x06u, 0x02u, 0x00u, 0x00u, 0x01u };
	static const uint8_t exp_wmt_ack[]     = { 0x04u, 0xE4u, 0x05u, 0x02u, 0x06u, 0x01u, 0x00u, 0x00u };
	static const uint8_t cmd_hci_rst[]     = { 0x01u, 0x03u, 0x0Cu, 0x00u };
	static const uint8_t cmd_read_ver[]    = { 0x01u, 0x01u, 0x10u, 0x00u };
	static const uint8_t cmd_read_bda[]    = { 0x01u, 0x09u, 0x10u, 0x00u };
	/* Live xaga factory BD_ADDR bc:61:93:b5:10:93 in HCI little-endian byte order */
	static const uint8_t xaga_bda_le[6]    = { 0x93u, 0x10u, 0xB5u, 0x93u, 0x61u, 0xBCu };
	static const uint8_t cmd_set_bda_1a[]  = { 0x01u, 0x1Au, 0xFCu, 0x06u, 0x93u, 0x10u, 0xB5u, 0x93u, 0x61u, 0xBCu };
	static const uint8_t cmd_set_bda_22[]  = { 0x01u, 0x22u, 0xFCu, 0x06u, 0x93u, 0x10u, 0xB5u, 0x93u, 0x61u, 0xBCu };
	static const uint8_t cmd_evt_mask[]    = { 0x01u, 0x01u, 0x0Cu, 0x08u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x3Fu };
	static const uint8_t cmd_le_evt_mask[] = { 0x01u, 0x01u, 0x20u, 0x08u, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
	static const uint8_t cmd_le_scan_par[] = { 0x01u, 0x0Bu, 0x20u, 0x07u, 0x00u, 0x60u, 0x00u, 0x30u, 0x00u, 0x00u, 0x00u };
	static const uint8_t cmd_le_scan_on[]  = { 0x01u, 0x0Cu, 0x20u, 0x02u, 0x01u, 0x01u };
	static const uint8_t cmd_le_scan_off[] = { 0x01u, 0x0Cu, 0x20u, 0x02u, 0x00u, 0x00u };
	vm_offset_t pericfg, btif, dbg_pc, bgf_reg, sw_irq;
	uint32_t cg_before, cg_after, lsr_pre, iir_pre, lsr, iir, hsk, slp, lpctl;
	uint32_t wak_pre, wat_pre, wak_lo, wak_hi, wat_hi, lsr_imm;
	uint8_t rx[128];
	bool drv_own_ok, bda_set_ok = false;
	int n;

	pericfg = ml_io_map((vm_offset_t)PERICFG_AO_PHYS, (vm_size_t)PERICFG_AO_SIZE);
	btif    = ml_io_map((vm_offset_t)AP_BTIF_PHYS,    (vm_size_t)AP_BTIF_SIZE);
	dbg_pc  = ml_io_map((vm_offset_t)CONN_DBG_PC_PHYS,(vm_size_t)CONN_DBG_PC_SIZE);
	bgf_reg = ml_io_map((vm_offset_t)BGF_REG_PHYS,    (vm_size_t)BGF_REG_SIZE);
	sw_irq  = ml_io_map((vm_offset_t)BGF_SW_IRQ_PHYS, (vm_size_t)BGF_SW_IRQ_SIZE);
	if (!pericfg || !btif) {
		printf("connsys: bt[4] map pericfg/btif failed\n");
		return -1;
	}

	/* Snapshot BTIF before and after ungating peraop_0_btif (clear bit 14 of PERICFG_AO + 0x3C) */
	cg_before = connsys_rd32(pericfg, PERICFG_AO_PERAO0_CG_OFS);
	lsr_pre   = connsys_rd32(btif, 0x14u);
	iir_pre   = connsys_rd32(btif, 0x08u);
	connsys_clr32(pericfg, PERICFG_AO_PERAO0_CG_OFS, PERAO0_BTIF_CG_BIT);
	delay(50);
	cg_after = connsys_rd32(pericfg, PERICFG_AO_PERAO0_CG_OFS);

	lsr = connsys_rd32(btif, 0x14u);
	iir = connsys_rd32(btif, 0x08u);
	hsk = connsys_rd32(btif, 0x6Cu);
	slp = connsys_rd32(btif, 0x48u);
	printf("connsys: bt[4] PERAO0_CG(0x1103603c) 0x%08x->0x%08x | "
	       "BTIF pre(LSR=0x%08x IIR=0x%08x) post(LSR=0x%08x IIR=0x%08x HSK=0x%08x SLP=0x%08x)\n",
	       cg_before, cg_after, lsr_pre, iir_pre, lsr, iir, hsk, slp);

	if (lsr == 0xFFFFFFFFu) {
		printf("connsys: bt[4] AP BTIF still unreadable (0xFFFFFFFF), aborting TX\n");
		return -1;
	}

	/* Configure BTIF in polled PIO mode (btif_plat.c:488-534):
	 * CRITICAL: FIFOCTRL (0x08 write-only; read is IIR!) CLR_RX (bit1) and
	 * CLR_TX (bit2) are LEVEL-triggered reset bits, NOT self-clearing!
	 * Always set then explicitly clear back to 0x00. */
	connsys_btif_wr_sync(btif, 0x0Cu, 0x0u);                                    /* FAKELCR = normal */
	connsys_btif_wr_sync(btif, 0x6Cu, 0x1u);                                    /* HANDSHAKE enable */
	connsys_btif_wr_sync(btif, 0x48u, connsys_rd32(btif, 0x48u) & ~(1u << 0));  /* SLEEP_EN = 0 */
	connsys_btif_wr_sync(btif, 0x08u, 0x02u);                                   /* FIFOCTRL CLR_RX = 1 */
	connsys_btif_wr_sync(btif, 0x08u, 0x00u);                                   /* FIFOCTRL CLR_RX = 0 */
	connsys_btif_wr_sync(btif, 0x08u, 0x04u);                                   /* FIFOCTRL CLR_TX = 1 */
	connsys_btif_wr_sync(btif, 0x08u, 0x00u);                                   /* FIFOCTRL CLR_TX = 0 */
	connsys_btif_wr_sync(btif, 0x60u, (8u << 0) | (1u << 4));                   /* TRI_LVL TX=8 RX=1, loopback=0 */
	connsys_btif_wr_sync(btif, 0x4Cu, (1u << 2));                               /* DMA_EN PIO + AUTORST */
	connsys_btif_wr_sync(btif, 0x04u, 0x0u);                                    /* IER = 0 (polled) */

	/* NOTE: Do NOT run TRI_LOOP_EN loopback TX after bgfsys_power_on()!
	 * MTK BTIF loopback still leaks TX bytes onto the BGF RX line, so
	 * sending {0xA5, 0x5A} poisons BGF hcit_mtk_uart.c (#412 assert on
	 * invalid HCI packet indicator byte != 0x01/0x02/0x03/0x05/0xFF). */

	/* Assert BGF Driver Own (btmtk_btif_main.c:391-439) */
	connsys_wr32(host_csr, 0x030u, (1u << 1));
	drv_own_ok = connsys_poll_bit(host_csr, 0x030u, (1u << 2), 0u, 40, 500, &lpctl);
	if (drv_own_ok) {
		connsys_wr32(host_csr, 0x034u, (1u << 0));
	}

	/* Raise BTIF_WAK pulse > 1/32kHz (btif_plat.c:1109-1120) and log WAK/WAT */
	wak_pre = connsys_rd32(btif, 0x64u);
	wat_pre = connsys_rd32(btif, 0x68u);
	connsys_btif_wr_sync(btif, 0x64u, 0x0u);
	wak_lo  = connsys_rd32(btif, 0x64u);
	delay(160);
	connsys_btif_wr_sync(btif, 0x64u, 0x1u);
	wak_hi  = connsys_rd32(btif, 0x64u);
	wat_hi  = connsys_rd32(btif, 0x68u);
	delay(500);
	printf("connsys: bt[4] DRV_OWN lpctl=0x%08x(ok=%d) pwrctrl1=0x%08x | "
	       "WAK 0x%x->0x%x->0x%x WAT 0x%x->0x%x RTO=0x%x\n",
	       lpctl, drv_own_ok ? 1 : 0, connsys_rd32(cfg_on, 0x210u),
	       wak_pre, wak_lo, wak_hi, wat_pre, wat_hi, connsys_rd32(btif, 0x54u));

	if (dbg_pc && bgf_reg && sw_irq) {
		connsys_wr32(dbg_pc, 0xA04u, 0xC0010D2Au);
		printf("connsys: bt[4] pre-TX MCU pc=0x%08x sw_dbg=0x%08x sw_irq=0x%08x "
		       "irq1=0x%08x irq2=0x%08x mbox=0x%08x\n",
		       connsys_rd32(dbg_pc, 0xA00u), connsys_rd32(bgf_reg, 0x16Cu),
		       connsys_rd32(sw_irq, 0x010u), connsys_rd32(host_csr, 0x034u),
		       connsys_rd32(host_csr, 0x03Cu), connsys_rd32(host_csr, 0x268u));
	}

	/* Drain any stale RX bytes */
	for (int d = 0; d < 32 && (connsys_rd32(btif, 0x14u) & 1u) != 0u; d++) {
		(void)connsys_rd32(btif, 0x00u);
	}

	/* 1. Send WMT FUNC_CTRL ON (allow 3000ms for cold on-chip BT RF calibration) */
	if (!connsys_btif_tx_bytes(btif, cmd_wmt_on, sizeof(cmd_wmt_on))) {
		printf("connsys: bt[4] WMT FUNC_CTRL TX timeout (LSR=0x%08x)\n",
		       connsys_rd32(btif, 0x14u));
		return -1;
	}
	lsr_imm = connsys_rd32(btif, 0x14u);
	memset(rx, 0, sizeof(rx));
	n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 3000, 100);
	connsys_btif_log_hex("WMT FUNC_CTRL RX", rx, n);
	if (n < (int)sizeof(exp_wmt_ack) || memcmp(rx, exp_wmt_ack, sizeof(exp_wmt_ack)) != 0) {
		printf("connsys: bt[4] WMT FUNC_CTRL ACK did not match "
		       "(LSR_imm=0x%08x LSR=0x%08x IIR=0x%08x lpctl=0x%08x pwrctrl1=0x%08x)\n",
		       lsr_imm, connsys_rd32(btif, 0x14u), connsys_rd32(btif, 0x08u),
		       connsys_rd32(host_csr, 0x030u), connsys_rd32(cfg_on, 0x210u));
		if (dbg_pc && bgf_reg && sw_irq) {
			uint32_t pcs[5];
			connsys_wr32(dbg_pc, 0xA04u, 0xC0010D2Au);
			for (int k = 0; k < 5; k++) {
				pcs[k] = connsys_rd32(dbg_pc, 0xA00u);
				delay(10000);
			}
			printf("connsys: bt[4] post-WMT MCU pcs=[%08x %08x %08x %08x %08x] "
			       "sw_dbg=0x%08x sw_irq=0x%08x irq1=0x%08x irq2=0x%08x mbox=0x%08x\n",
			       pcs[0], pcs[1], pcs[2], pcs[3], pcs[4],
			       connsys_rd32(bgf_reg, 0x16Cu), connsys_rd32(sw_irq, 0x010u),
			       connsys_rd32(host_csr, 0x034u), connsys_rd32(host_csr, 0x03Cu),
			       connsys_rd32(host_csr, 0x268u));
		}
		connsys_bt_dump_coredump(st->consys_emi);
		/* Probe HCI Reset as diagnostic even if WMT did not answer */
		if (connsys_btif_tx_bytes(btif, cmd_hci_rst, sizeof(cmd_hci_rst))) {
			memset(rx, 0, sizeof(rx));
			n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 300, 50);
			connsys_btif_log_hex("diag HCI Reset RX", rx, n);
		}
		return -1;
	}
	printf("connsys: bt[4] WMT FUNC_CTRL ON -> WMT_EVT_SUCCESS (04 E4 05 02 06 01 00 00)!\n");

	/* 2. Probe standard HCI Reset (01 03 0C 00) */
	if (connsys_btif_tx_bytes(btif, cmd_hci_rst, sizeof(cmd_hci_rst))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Reset RX", rx, n);
	}

	/* 3. Probe HCI Read_Local_Version_Information (01 01 10 00) */
	if (connsys_btif_tx_bytes(btif, cmd_read_ver, sizeof(cmd_read_ver))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Read_Local_Version RX", rx, n);
		if (n >= 15 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[6] == 0x00u) {
			uint16_t hci_rev = (uint16_t)(rx[8] | ((uint16_t)rx[9] << 8));
			uint16_t mfr     = (uint16_t)(rx[11] | ((uint16_t)rx[12] << 8));
			uint16_t lmp_sub = (uint16_t)(rx[13] | ((uint16_t)rx[14] << 8));
			printf("connsys: bt[4] HCI ver=0x%02x rev=0x%04x LMP ver=0x%02x mfr=0x%04x lmp_sub=0x%04x\n",
			       rx[7], hci_rev, rx[10], mfr, lmp_sub);
		}
	}

	/* 4. Read default BD_ADDR, program factory BD_ADDR (0xFC1A -> fallback 0xFC22), verify */
	if (connsys_btif_tx_bytes(btif, cmd_read_bda, sizeof(cmd_read_bda))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Read_BD_ADDR (before) RX", rx, n);
	}
	if (connsys_btif_tx_bytes(btif, cmd_set_bda_1a, sizeof(cmd_set_bda_1a))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Set_BD_ADDR(0xFC1A) RX", rx, n);
		if (n >= 7 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[6] == 0x00u) {
			bda_set_ok = true;
		}
	}
	if (!bda_set_ok && connsys_btif_tx_bytes(btif, cmd_set_bda_22, sizeof(cmd_set_bda_22))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Set_BD_ADDR(0xFC22) RX", rx, n);
		if (n >= 7 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[6] == 0x00u) {
			bda_set_ok = true;
		}
	}
	if (connsys_btif_tx_bytes(btif, cmd_read_bda, sizeof(cmd_read_bda))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 500, 100);
		connsys_btif_log_hex("HCI Read_BD_ADDR (after) RX", rx, n);
		if (n >= 13 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[6] == 0x00u) {
			bool match = (memcmp(&rx[7], xaga_bda_le, 6u) == 0);
			printf("connsys: bt[4] BD_ADDR=%02x:%02x:%02x:%02x:%02x:%02x -> %s\n",
			       rx[12], rx[11], rx[10], rx[9], rx[8], rx[7],
			       match ? "FACTORY MATCH!" : "DIFFERENT");
		}
	}

	/* 5. Over-the-air 2.4GHz BLE passive scan (1.5s) to prove live RF reception */
	if (connsys_btif_tx_bytes(btif, cmd_evt_mask, sizeof(cmd_evt_mask))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 300, 50);
		connsys_btif_log_hex("HCI Set_Event_Mask RX", rx, n);
	}
	if (connsys_btif_tx_bytes(btif, cmd_le_evt_mask, sizeof(cmd_le_evt_mask))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 300, 50);
		connsys_btif_log_hex("HCI LE_Set_Event_Mask RX", rx, n);
	}
	if (connsys_btif_tx_bytes(btif, cmd_le_scan_par, sizeof(cmd_le_scan_par))) {
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 300, 50);
		connsys_btif_log_hex("HCI LE_Set_Scan_Params RX", rx, n);
	}
	if (connsys_btif_tx_bytes(btif, cmd_le_scan_on, sizeof(cmd_le_scan_on))) {
		int adv_cnt = 0;
		memset(rx, 0, sizeof(rx));
		n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 300, 50);
		connsys_btif_log_hex("HCI LE_Set_Scan_Enable(1) RX", rx, n);
		if (n >= 7 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[6] == 0x00u) {
			for (int k = 0; k < 12 && adv_cnt < 8; k++) {
				memset(rx, 0, sizeof(rx));
				n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 250, 30);
				if (n <= 0) {
					continue;
				}
				if (n >= 15 && rx[0] == 0x04u && rx[1] == 0x3Eu && rx[3] == 0x02u) {
					uint8_t dlen = rx[13];
					int rssi = (14 + (int)dlen < n) ? (int)(int8_t)rx[14 + dlen] : 0;
					adv_cnt++;
					printf("connsys: bt[4] BLE ADV #%d: %02x:%02x:%02x:%02x:%02x:%02x "
					       "(atype=%u dlen=%u rssi=%d dBm)\n",
					       adv_cnt, rx[12], rx[11], rx[10], rx[9], rx[8], rx[7],
					       rx[6], dlen, rssi);
				} else {
					connsys_btif_log_hex("BLE scan evt", rx, n);
				}
			}
			printf("connsys: bt[4] BLE OTA scan summary: %d advertising reports received\n", adv_cnt);
		}
		if (connsys_btif_tx_bytes(btif, cmd_le_scan_off, sizeof(cmd_le_scan_off))) {
			for (int d = 0; d < 6; d++) {
				memset(rx, 0, sizeof(rx));
				n = connsys_btif_rx_bytes(btif, rx, sizeof(rx), 200, 30);
				if (n <= 0) {
					break;
				}
				if (n >= 7 && rx[0] == 0x04u && rx[1] == 0x0Eu && rx[4] == 0x0Cu && rx[5] == 0x20u) {
					connsys_btif_log_hex("HCI LE_Set_Scan_Enable(0) RX", rx, n);
					break;
				}
			}
		}
	}

	/* 6. Start iOS 16.5 bluetoothd Skywalk + kern_control HCI bridge */
	connsys_bt_bridge_start(btif);
	return 0;
}

#if !defined(HAKIOS_HOST_TEST)
/* ---------------------------------------------------------------------------
 * Step 2.4D: iOS 16.5 bluetoothd / BlueTool Skywalk + kern_control HCI bridge
 * Adapted from UniXNU-meizu21 (D247/D269/D271-D280) onto MT6895 AP BTIF:
 *   - /dev/btwake, /dev/btreset, /dev/btpoweroff stub char nodes
 *   - Skywalk NEXUS_TYPE_KERNEL_PIPE (nx_kpipe_uart.c) + 16B UUID getopt 0x40105412
 *   - Multi-client stream kern_control sockets:
 *       "com.apple.uart.bluetooth" and "com.apple.uart.sk.bluetooth"
 *   - H4 RX pump + iOS 16.5 bluetoothd HCI shim (0x1002 Erroneous Data Reporting,
 *     0x0C5B status, OGF 0x3F BCM VSC echo +8B, LE random->public own-addr + 0x0C,
 *     and 0x1009 factory BD_ADDR preservation across host HCI Reset).
 * ------------------------------------------------------------------------- */
struct connsys_bt_ctl_slot {
	kern_ctl_ref ref;
	uint32_t     unit;
	int          used;
};

static LCK_GRP_DECLARE(gBtBridgeLckGrp, "hakios-bt-bridge");
static LCK_MTX_DECLARE(gBtTxLock, &gBtBridgeLckGrp);
static struct connsys_bt_ctl_slot gBtSlots[4];
static kern_ctl_ref gBtCtlRefs[2];
static vm_offset_t gBtBridgeBtif;
static int gBtBridgeStarted;
static unsigned gBtTraceLeft = 600;
static unsigned gBtRxPkts, gBtTxPkts, gBtRxDrop, gBtEnqFail;
static uint16_t gBtVscOp[32];
static uint8_t  gBtVscP0[32];
static unsigned gBtVscN;

static void
connsys_bt_trace(const char *dir, const uint8_t *p, unsigned n)
{
	char line[112];
	unsigned u = 0;
	bool priority = false;

	if (p == NULL || n == 0u) {
		return;
	}
	/* Always trace connection/pairing/ACL-head milestones even after gBtTraceLeft == 0 */
	if ((n >= 3u && p[0] == 0x01u && ((p[1] == 0x05u && p[2] == 0x04u) ||
	                                  (p[1] == 0x0Du && p[2] == 0x20u) ||
	                                  (p[1] == 0x09u && p[2] == 0x04u))) ||
	    (n >= 2u && p[0] == 0x04u && (p[1] == 0x03u || p[1] == 0x04u ||
	                                  p[1] == 0x05u || p[1] == 0x07u ||
	                                  p[1] == 0x2Fu || p[1] == 0x31u ||
	                                  p[1] == 0x36u)) ||
	    (n >= 4u && p[0] == 0x04u && p[1] == 0x3Eu && p[3] != 0x02u)) {
		static unsigned prio_cnt;
		if (++prio_cnt <= 200u) {
			priority = true;
		}
	}
	if (p[0] == 0x02u || p[0] == 0x03u) {
		static unsigned acl_cnt;
		if (++acl_cnt <= 24u) {
			priority = true;
		} else {
			return;
		}
	} else if (n >= 2u && p[0] == 0x04u && p[1] == 0x13u) {
		static unsigned nocp_cnt;
		if (++nocp_cnt > 12u) {
			return;
		}
	} else if (n >= 4u && p[0] == 0x04u && p[1] == 0x3Eu && p[3] == 0x02u) {
		static unsigned adv_cnt;
		if (++adv_cnt > 30u) {
			return;
		}
	}
	if (!priority) {
		if (gBtTraceLeft == 0u) {
			return;
		}
		gBtTraceLeft--;
	}
	for (unsigned i = 0; i < n && i < 28u && u + 4u < sizeof(line); i++) {
		u += (unsigned)snprintf(line + u, sizeof(line) - u, "%02x ", p[i]);
	}
	line[u] = '\0';
	printf("connsys: bt-sk %s (%u B): %s%s\n", dir, n, line, (n > 28u) ? "..." : "");
}

static void
connsys_bt_vsc_note(const uint8_t *p, unsigned n)
{
	if (n >= 5u && p[0] == 0x01u && p[2] >= 0xFCu) {
		const uint16_t op = (uint16_t)(p[1] | ((uint16_t)p[2] << 8));
		unsigned i = 0;
		for (; i < gBtVscN && gBtVscOp[i] != op; i++) {
		}
		if (i == gBtVscN) {
			if (gBtVscN < 32u) {
				gBtVscN++;
			} else {
				i = 31u;
			}
		}
		gBtVscOp[i] = op;
		gBtVscP0[i] = p[4];
	}
}

static void
connsys_bt_locked_tx(const uint8_t *p, unsigned n)
{
	if (gBtBridgeBtif == 0 || p == NULL || n == 0u) {
		return;
	}
	lck_mtx_lock(&gBtTxLock);
	(void)connsys_btif_tx_bytes(gBtBridgeBtif, p, (size_t)n);
	lck_mtx_unlock(&gBtTxLock);
}

/* Called by nx_kpipe_uart.c (Skywalk TX ring) for each H4 packet from bluetoothd */
void
hakios_bt_uart_tx(const uint8_t *p, unsigned n)
{
	uint8_t cp[300];

	if (p == NULL || n == 0u) {
		return;
	}
	/*
	 * BT 5.0 Core Spec Vol 4 Part E §3.1.1: issuing ANY Extended/Periodic
	 * Advertising command (such as 0x204A LE_Read_Periodic_Advertiser_List_Size)
	 * latches the controller into Extended Mode and causes ALL subsequent
	 * Legacy LE Scan/Adv commands (0x200B/0x200C/0x2006/0x200A) to fail with
	 * 0x0C (Command Disallowed). Intercept 0x204A locally if bluetoothd still
	 * sends it despite cleared 0x1002/0x2003 bits so MT6637 stays in Legacy Mode.
	 */
	if (n >= 4u && p[0] == 0x01u && p[1] == 0x4Au && p[2] == 0x20u) {
		static const uint8_t rep[8] = { 0x04u, 0x0Eu, 0x05u, 0x01u, 0x4Au, 0x20u, 0x00u, 0x00u };
		printf("connsys: bt-sk shim: intercept 0x204a locally (preserve Legacy LE mode)\n");
		connsys_bt_trace("tx", p, n);
		gBtTxPkts++;
		gBtRxPkts++;
		connsys_bt_trace("rx", rep, sizeof(rep));
		if (hakios_bt_sk_connected()) {
			hakios_bt_sk_rx(rep, sizeof(rep));
		}
		return;
	}
	/* LE own-address-type shim: random(1)/resolvable(2,3) -> public(0) */
	if (n >= 10u && n <= sizeof(cp) && p[0] == 0x01u && p[2] == 0x20u) {
		const unsigned op = (unsigned)p[1] | ((unsigned)p[2] << 8);
		unsigned at = 0;
		memcpy(cp, p, n);
		if (op == 0x200Bu || op == 0x2006u) {
			at = 9u;
		} else if (op == 0x200Du && n >= 17u) {
			at = 16u;
		}
		if (at != 0u && at < n && cp[at] != 0u) {
			static unsigned said;
			if (said < 20u) {
				said++;
				printf("connsys: bt-sk shim: LE cmd 0x%04x own_addr_type %u -> 0\n",
				       op, cp[at]);
			}
			cp[at] = 0u;
		}
		p = cp;
	}
	connsys_bt_trace("tx", p, n);
	gBtTxPkts++;
	connsys_bt_vsc_note(p, n);
	connsys_bt_locked_tx(p, n);
}

static errno_t
bt_ctl_connect(kern_ctl_ref ref, struct sockaddr_ctl *sac, void **unitinfo)
{
	const int which = (ref == gBtCtlRefs[1]) ? 1 : 0;
	int slot = -1;

	(void)unitinfo;
	for (int i = 0; i < 4; i++) {
		if (!gBtSlots[i].used) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		printf("connsys: bt-sk control connect refused (4 clients)\n");
		return EBUSY;
	}
	gBtSlots[slot].ref  = ref;
	gBtSlots[slot].unit = sac->sc_unit;
	gBtSlots[slot].used = 1;
	printf("connsys: bt-sk control connect %s unit=%u pid=%d slot=%d\n",
	       which ? "uart.sk.bluetooth" : "uart.bluetooth",
	       (unsigned)sac->sc_unit, proc_selfpid(), slot);
	return 0;
}

static errno_t
bt_ctl_disconnect(kern_ctl_ref ref, u_int32_t unit, void *unitinfo)
{
	(void)unitinfo;
	for (int i = 0; i < 4; i++) {
		if (gBtSlots[i].used && gBtSlots[i].ref == ref && gBtSlots[i].unit == unit) {
			gBtSlots[i].used = 0;
		}
	}
	printf("connsys: bt-sk control disconnect unit=%u (tx=%u rx=%u drop=%u)\n",
	       (unsigned)unit, gBtTxPkts, gBtRxPkts, gBtRxDrop);
	return 0;
}

static errno_t
bt_ctl_send(kern_ctl_ref ref, u_int32_t unit, void *unitinfo, mbuf_t m, int flags)
{
	uint8_t buf[2048];
	unsigned n = 0;

	(void)ref;
	(void)unit;
	(void)unitinfo;
	(void)flags;
	for (mbuf_t c = m; c != NULL; c = mbuf_next(c)) {
		const size_t l = mbuf_len(c);
		if (n + l > sizeof(buf)) {
			printf("connsys: bt-sk ctl send >%u B truncated\n", (unsigned)sizeof(buf));
			break;
		}
		memcpy(buf + n, mbuf_data(c), l);
		n += (unsigned)l;
	}
	mbuf_freem(m);
	if (n == 0u) {
		return 0;
	}
	connsys_bt_trace("ctl-tx", buf, n);
	gBtTxPkts++;
	connsys_bt_vsc_note(buf, n);
	connsys_bt_locked_tx(buf, n);
	return 0;
}

static errno_t
bt_ctl_setopt(kern_ctl_ref ref, u_int32_t unit, void *unitinfo, int opt, void *data, size_t len)
{
	uint32_t v = 0;

	(void)ref;
	(void)unit;
	(void)unitinfo;
	if (data != NULL && len >= 4u) {
		memcpy(&v, data, 4u);
	}
	printf("connsys: bt-sk ctl setopt opt=0x%x len=%u w0=0x%x\n",
	       opt, (unsigned)len, v);
	return 0;
}

static errno_t
bt_ctl_getopt(kern_ctl_ref ref, u_int32_t unit, void *unitinfo, int opt, void *data, size_t *len)
{
	(void)ref;
	(void)unit;
	(void)unitinfo;
	printf("connsys: bt-sk ctl getopt opt=0x%x len=%u\n",
	       opt, (len != NULL) ? (unsigned)*len : 0u);
	if (opt == 0x40105412 && data != NULL && len != NULL && *len >= 16u) {
		const int e = hakios_bt_sk_uuid((uint8_t *)data);
		if (e == 0) {
			*len = 16u;
			printf("connsys: bt-sk ctl getopt -> Skywalk nexus UUID handed out!\n");
			return 0;
		}
		printf("connsys: bt-sk no nexus UUID yet (%d)\n", e);
		return e;
	}
	if (len != NULL) {
		*len = 0u;
	}
	return 0;
}

static int
bt_bridge_rx_byte(vm_offset_t btif, int timeout_ms)
{
	const int loops = timeout_ms * 10;

	for (int i = 0; i < loops; i++) {
		if ((connsys_rd32(btif, 0x14u) & 1u) != 0u) {
			return (int)(connsys_rd32(btif, 0x00u) & 0xFFu);
		}
		delay(100);
	}
	return -1;
}

static unsigned
bt_bridge_read_packet(vm_offset_t btif, uint8_t *pk, unsigned cap)
{
	int t;
	unsigned hdr, body, n = 0;

	t = bt_bridge_rx_byte(btif, 50);
	if (t < 0) {
		return 0u;
	}
	pk[n++] = (uint8_t)t;
	if (t == 0x04) {
		hdr = 2u;
	} else if (t == 0x02) {
		hdr = 4u;
	} else if (t == 0x03) {
		hdr = 3u;
	} else {
		printf("connsys: bt-sk stray byte 0x%02x on BTIF\n", t);
		return 0u;
	}
	for (unsigned i = 0; i < hdr; i++) {
		int v = bt_bridge_rx_byte(btif, 300);
		if (v < 0) {
			return 0u;
		}
		pk[n++] = (uint8_t)v;
	}
	body = (t == 0x04) ? (unsigned)pk[2]
	     : (t == 0x02) ? ((unsigned)pk[3] | ((unsigned)pk[4] << 8))
	     : (unsigned)pk[3];
	if (n + body > cap) {
		printf("connsys: bt-sk oversized H4 pkt %u > %u\n", n + body, cap);
		return 0u;
	}
	for (unsigned i = 0; i < body; i++) {
		int v = bt_bridge_rx_byte(btif, 300);
		if (v < 0) {
			return 0u;
		}
		pk[n++] = (uint8_t)v;
	}
	return n;
}

static void
connsys_bt_rx_pump(__unused void *param, __unused wait_result_t wres)
{
	static const uint8_t rom_def_bda[6] = { 0x01u, 0x61u, 0x67u, 0x46u, 0x00u, 0x00u };
	static const uint8_t xaga_bda_le[6] = { 0x93u, 0x10u, 0xB5u, 0x93u, 0x61u, 0xBCu };
	static uint8_t pk[1100];

	for (;;) {
		unsigned n;
		bool any_ctl = false;

		if (gBtBridgeBtif == 0 || (connsys_rd32(gBtBridgeBtif, 0x14u) & 1u) == 0u) {
			delay_for_interval(2, NSEC_PER_MSEC);
			continue;
		}
		n = bt_bridge_read_packet(gBtBridgeBtif, pk, sizeof(pk));
		if (n == 0u) {
			continue;
		}
		/*
		 * iOS 16.5 bluetoothd HCI shims (UniXNU D272-D280 + MT6637 0x0F fix):
		 * MediaTek MT6637 answers unknown HCI commands (0x0C5B and Broadcom/Apple
		 * OGF 0x3F VSCs 0xFC00..0xFFFF) with Command Status (0x0F: status=pk[3],
		 * ncmd=pk[4], opc=pk[5..6]) instead of Command Complete (0x0E).
		 * Convert rejected 0x0F replies for 0x0C5B / OGF 0x3F into Command Complete
		 * (0x0E) so the unified 0x0E shim rewrites status->00 (and appends the 8B
		 * sub-opcode echo payload required by bluetoothd's bcm_vsc.c).
		 */
		if (pk[0] == 0x04u && pk[1] == 0x0Fu && n == 7u && pk[3] != 0u) {
			const uint8_t st   = pk[3];
			const uint8_t ncmd = pk[4];
			const uint8_t olo  = pk[5];
			const uint8_t ohi  = pk[6];
			const unsigned opc = (unsigned)olo | ((unsigned)ohi << 8);
			if (opc == 0x0C5Bu || ohi >= 0xFCu) {
				pk[1] = 0x0Eu;
				pk[2] = 0x04u;
				pk[3] = ncmd;
				pk[4] = olo;
				pk[5] = ohi;
				pk[6] = st;
			} else {
				printf("connsys: bt-sk CS err opc=0x%04x status=0x%02x\n", opc, st);
			}
		}
		if (pk[0] == 0x04u && pk[1] == 0x0Eu && n >= 7u) {
			const unsigned opc = (unsigned)pk[4] | ((unsigned)pk[5] << 8);
			if (opc == 0x1002u && n >= 7u + 64u && pk[6] == 0u) {
				pk[7u + 18u] |= 0x0Cu; /* Read/Write Default Erroneous Data Reporting */
				/* Clear Extended/Periodic Adv commands (0x2035..0x204A) per BT 5.0 §3.1.1
				 * so bluetoothd keeps MT6637 in Legacy LE Mode for 0x200B/0x200C scanning. */
				pk[7u + 36u] &= 0x01u;
				pk[7u + 37u]  = 0x00u;
				pk[7u + 38u] &= 0x80u;
				printf("connsys: bt-sk shim: 0x1002 +ErrData, -ExtAdv(0x2035..0x204A)\n");
			} else if (opc == 0x2003u && n >= 7u + 8u && pk[6] == 0u) {
				/* Clear LE Extended Advertising (bit 12) & Periodic Advertising (bit 13) */
				pk[7u + 1u] &= (uint8_t)~0x30u;
				printf("connsys: bt-sk shim: 0x2003 LE_Features[1]=0x%02x (-Ext/PerAdv)\n",
				       pk[7u + 1u]);
			} else if (opc == 0x1009u && n == 13u && pk[6] == 0u &&
				   memcmp(&pk[7], rom_def_bda, 6u) == 0) {
				memcpy(&pk[7], xaga_bda_le, 6u);
			} else if (pk[5] == 0x20u && n == 7u && pk[6] == 0x0Cu) {
				static unsigned said;
				if (said < 40u) {
					said++;
					printf("connsys: bt-sk shim: LE cmd 0x%04x status 0c -> 00\n", opc);
				}
				pk[6] = 0u;
			} else if (opc == 0x0C5Bu && n == 7u && pk[6] != 0u) {
				printf("connsys: bt-sk shim: 0x0c5b status 0x%02x -> 00\n", pk[6]);
				pk[6] = 0u;
			} else if (pk[5] >= 0xFCu && n == 7u && pk[6] != 0u) {
				static unsigned said;
				if (said < 40u) {
					said++;
					printf("connsys: bt-sk shim: VSC 0x%04x status 0x%02x -> 00 (+8B)\n",
					       opc, pk[6]);
				}
				pk[6] = 0u;
				if (n + 8u <= sizeof(pk)) {
					memset(pk + n, 0, 8u);
					for (unsigned i = 0; i < gBtVscN; i++) {
						if (gBtVscOp[i] == opc) {
							pk[n] = gBtVscP0[i];
							break;
						}
					}
					n += 8u;
					pk[2] = (uint8_t)(pk[2] + 8u);
				}
			}
		}
		gBtRxPkts++;
		connsys_bt_trace("rx", pk, n);
		if (hakios_bt_sk_connected()) {
			hakios_bt_sk_rx(pk, n);
		}
		for (int i = 0; i < 4; i++) {
			if (gBtSlots[i].used && gBtSlots[i].ref != gBtCtlRefs[1]) {
				errno_t e;
				any_ctl = true;
				e = ctl_enqueuedata(gBtSlots[i].ref, gBtSlots[i].unit, pk, n, CTL_DATA_EOR);
				if (e != 0 && ++gBtEnqFail < 5u) {
					printf("connsys: bt-sk ctl_enqueuedata err=%d\n", e);
				}
			}
		}
		if (!any_ctl && !hakios_bt_sk_connected()) {
			gBtRxDrop++;
		}
	}
}

static const char *
bt_dev_name(dev_t d)
{
	int m = minor(d);
	return (m == 0) ? "btwake" : (m == 1) ? "btreset" : (m == 2) ? "btpoweroff" : "bt?";
}

static int
bt_dev_open(dev_t d, __unused int flags, __unused int devtype, struct proc *p)
{
	printf("connsys: bt-sk /dev/%s open pid=%d\n", bt_dev_name(d), proc_pid(p));
	return 0;
}

static int
bt_dev_close(dev_t d, __unused int flags, __unused int devtype, struct proc *p)
{
	printf("connsys: bt-sk /dev/%s close pid=%d\n", bt_dev_name(d), proc_pid(p));
	return 0;
}

static int
bt_dev_read(__unused dev_t d, __unused struct uio *u, __unused int flags)
{
	return 0;
}

static int
bt_dev_write(dev_t d, struct uio *u, __unused int flags)
{
	printf("connsys: bt-sk /dev/%s write %d B ignored\n", bt_dev_name(d), (int)uio_resid(u));
	uio_setresid(u, 0);
	return 0;
}

static int
bt_dev_ioctl(dev_t d, u_long cmd, __unused caddr_t data, __unused int flags, __unused struct proc *p)
{
	printf("connsys: bt-sk /dev/%s ioctl 0x%lx ignored\n", bt_dev_name(d), cmd);
	return 0;
}

static const struct cdevsw bt_stub_cdevsw = {
	.d_open = bt_dev_open, .d_close = bt_dev_close,
	.d_read = bt_dev_read, .d_write = bt_dev_write,
	.d_ioctl = bt_dev_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
connsys_bt_bridge_start(vm_offset_t btif)
{
	static const char *const ctl_names[2] = {
		"com.apple.uart.bluetooth",
		"com.apple.uart.sk.bluetooth"
	};
	int major;
	thread_t th = THREAD_NULL;

	if (gBtBridgeStarted) {
		return;
	}
	gBtBridgeStarted = 1;
	gBtBridgeBtif = btif;

	major = cdevsw_add(-1, &bt_stub_cdevsw);
	if (major >= 0) {
		(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btwake");
		(void)devfs_make_node(makedev(major, 1), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btreset");
		(void)devfs_make_node(makedev(major, 2), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "btpoweroff");
	}
	hakios_bt_sk_start();
	for (unsigned i = 0; i < 2u; i++) {
		struct kern_ctl_reg reg;
		kern_ctl_ref ref = NULL;
		errno_t e;

		memset(&reg, 0, sizeof(reg));
		reg.ctl_flags      = CTL_FLAG_REG_SOCK_STREAM;
		reg.ctl_connect    = bt_ctl_connect;
		reg.ctl_disconnect = bt_ctl_disconnect;
		reg.ctl_send       = bt_ctl_send;
		reg.ctl_setopt     = bt_ctl_setopt;
		reg.ctl_getopt     = bt_ctl_getopt;
		strlcpy(reg.ctl_name, ctl_names[i], sizeof(reg.ctl_name));
		e = ctl_register(&reg, &ref);
		gBtCtlRefs[i] = ref;
		printf("connsys: bt-sk ctl_register %s -> err=%d\n", ctl_names[i], e);
	}
	if (kernel_thread_start(connsys_bt_rx_pump, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
	printf("connsys: bt-sk iOS bluetoothd bridge STARTED (cdev major=%d, Skywalk+kctl+RX pump)\n",
	       major);
}
#else
static void
connsys_bt_bridge_start(vm_offset_t btif)
{
	(void)btif;
}
#endif

static int
connsys_bt_bringup(struct hakios_connsys_state *st, uint32_t bt_level)
{
	vm_offset_t rgu_on, cfg_on, wt_slp, conn_cfg, therm, afe_ctl, rfspi, sysram, host_csr, sema;
	int rc;

	if (!st->conn_powered || !st->adie_ready) {
		printf("connsys: bt skipped (conn_powered=%d adie_ready=%d)\n",
		       st->conn_powered ? 1 : 0, st->adie_ready ? 1 : 0);
		return -1;
	}

	rgu_on   = ml_io_map((vm_offset_t)CONN_RGU_ON_PHYS,       (vm_size_t)CONN_RGU_ON_SIZE);
	cfg_on   = ml_io_map((vm_offset_t)CONN_CFG_ON_PHYS,       (vm_size_t)CONN_CFG_ON_SIZE);
	wt_slp   = ml_io_map((vm_offset_t)CONN_WT_SLP_CTL_PHYS,   (vm_size_t)CONN_WT_SLP_CTL_SIZE);
	conn_cfg = (st->conn_cfg != 0)
		   ? st->conn_cfg
		   : ml_io_map((vm_offset_t)CONN_CFG_PHYS,        (vm_size_t)CONN_CFG_SIZE);
	therm    = ml_io_map((vm_offset_t)CONN_THERM_CTL_PHYS,    (vm_size_t)CONN_THERM_CTL_SIZE);
	afe_ctl  = ml_io_map((vm_offset_t)CONN_AFE_CTL_PHYS,      (vm_size_t)CONN_AFE_CTL_SIZE);
	rfspi    = ml_io_map((vm_offset_t)CONN_RF_SPI_MST_PHYS,   (vm_size_t)CONN_RF_SPI_MST_SIZE);
	sysram   = ml_io_map((vm_offset_t)CONN_INFRA_SYSRAM_PHYS, (vm_size_t)CONN_INFRA_SYSRAM_SIZE);
	host_csr = ml_io_map((vm_offset_t)CONN_HOST_CSR_TOP_PHYS, (vm_size_t)CONN_HOST_CSR_TOP_SIZE);
	sema     = ml_io_map((vm_offset_t)CONN_SEMAPHORE_PHYS,    (vm_size_t)CONN_SEMAPHORE_SIZE);

	if (!rgu_on || !cfg_on || !wt_slp || !conn_cfg || !therm ||
	    !afe_ctl || !rfspi || !sysram || !host_csr || !sema) {
		printf("connsys: bt bringup map failed\n");
		return -1;
	}

	rc = connsys_bt_adie_and_pmic_prep(st, cfg_on, wt_slp, therm, afe_ctl, rfspi, sysram, sema);
	if (rc != 0) {
		return rc;
	}
	rc = connsys_bt_load_emi_fw(st);
	if (rc != 0) {
		return rc;
	}
	rc = connsys_bgfsys_power_on(rgu_on, cfg_on, conn_cfg, host_csr);
	if (rc != 0) {
		return rc;
	}
	if (bt_level >= 2u) {
		rc = connsys_btif_probe_and_wmt(st, cfg_on, host_csr);
	}
	return rc;
}

/* ---------------------------------------------------------------------------
 * Step 2.5A: Wi-Fi (WFSYS) bringup — A-die WF XO_BUF + MT6368 VCN33_2 (3.30V)
 * + ROM EMI load (soc7_0_ram_wmmcu_1b_t_1_hdr.bin @ 0x8E500000+0x380000) +
 * soc7_0 wf_pwr_on_consys_mcu() -> WF_IP_VERSION (0x02040100) + WF MCU ROM
 * idle (0x18060B10 == 0x1D1E) + BN0_LPCTL DRV_OWN + WFDMA telemetry.
 * Gated by connsys=3 (preset) or connsys_wf=1.
 * ------------------------------------------------------------------------- */

static int
connsys_wf_adie_and_pmic_prep(struct hakios_connsys_state *st,
                              vm_offset_t wt_slp, vm_offset_t rfspi,
                              vm_offset_t sysram, vm_offset_t sema)
{
	bool spi_ok = true;
	uint8_t vsel = 0, vcal = 0, con0 = 0, mon = 0;
	pmif_status_t pst;

	if (!st->adie_full_init) {
		printf("connsys: wf[1] WARNING: shared A-die full init not run yet (run connsys=3)\n");
	}

	/* Mark Wi-Fi radio active in SYSRAM SW_CR_RADIO_STATUS (bit 3 = CONNDRV_TYPE_WIFI) */
	connsys_set32(sysram, CONN_INFRA_SW_CR_RADIO_OFS, (1u << 3));

	/* Turn on A-die WF XO_BUF (mt6895_pos_gen.c:2234-2235: 0xB04=0xFE000000, 0xB08=0xE0000000) */
	(void)connsys_adie_top_ck_en(wt_slp, true);
	if (!connsys_sema_acquire(sema, CONN_SEMA_RFSPI_INDEX)) {
		(void)connsys_adie_top_ck_en(wt_slp, false);
		printf("connsys: wf[1] RFSPI sema 12 acquire FAILED\n");
		return -1;
	}
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xB04u, 0xFE000000u);
	spi_ok &= connsys_rfspi_top_write(rfspi, 0xB08u, 0xE0000000u);
	connsys_sema_release(sema, CONN_SEMA_RFSPI_INDEX);
	(void)connsys_adie_top_ck_en(wt_slp, false);

	printf("connsys: wf[1] A-die WF XO_BUF(0xB04=0xfe000000 0xB08=0xe0000000) spi_ok=%d radio=0x%08x\n",
	       spi_ok ? 1 : 0, connsys_rd32(sysram, CONN_INFRA_SW_CR_RADIO_OFS));

	/* Enable MT6368 VCN33_2 (3.30V = index 0x0D) for Wi-Fi 2.4G/5G RF PA */
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_VOSEL, &vsel);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_VOCAL, &vcal);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_CON0,  &con0);
	(void)pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_MON,   &mon);
	printf("connsys: wf[1] VCN33_2 before: vsel=0x%02x vcal=0x%02x con0=0x%02x mon=0x%02x\n",
	       vsel, vcal, con0, mon);

	if (!connsys_pmic_rmw8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_VOSEL,
			       0x0Fu, 0x0Du, "VCN33_2_VOSEL(3.30V)") ||
	    !connsys_pmic_rmw8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_CON0,
			       0x03u, 0x01u, "VCN33_2_CON0(EN=1,LP=0)")) {
		printf("connsys: wf[1] VCN33_2 enable FAILED\n");
		return -1;
	}
	delay(500);
	pst = pmif_read8(PMIF_SID_MT6368, MT6368_LDO_VCN33_2_MON, &mon);
	printf("connsys: wf[1] VCN33_2_MON(0x1cd2)=0x%02x (rc=%d -> %s)\n",
	       mon, (int)pst, (pst == PMIF_OK && mon != 0u) ? "UP" : "STILL OFF");
	if (pst != PMIF_OK || mon == 0u) {
		printf("connsys: wf[1] STOPPED: VCN33_2_MON did not assert\n");
		return -1;
	}

	return 0;
}

static int
connsys_wf_load_rom_emi(struct hakios_connsys_state *st)
{
	vm_offset_t wf_emi;
	uint32_t w0, wmid, d0;
	const uint32_t mid = WF_FW_ROM_WORD_COUNT / 2u;

	wf_emi = (st->wf_emi != 0)
		 ? st->wf_emi
		 : ml_io_map((vm_offset_t)WF_EMI_MAP_PHYS, (vm_size_t)WF_EMI_MAP_SIZE);
	if (wf_emi == 0) {
		printf("connsys: wf[2] failed to map WF EMI 0x%llx (size 0x%x)\n",
		       (unsigned long long)WF_EMI_MAP_PHYS, WF_EMI_MAP_SIZE);
		return -1;
	}
	st->wf_emi = wf_emi;

	/* Clear 96 KiB WFSYS coredump region (+0x495400..+0x4AD400) before writing date at +0x4954E0 */
	for (uint32_t i = 0; i < (WF_COREDUMP_SIZE / 4u); i++) {
		connsys_wr32(wf_emi, WF_COREDUMP_REL_OFS + i * 4u, 0u);
	}
	for (uint32_t i = 0; i < WF_FW_ROM_WORD_COUNT; i++) {
		connsys_wr32(wf_emi, i * 4u, wf_fw_rom_words[i]);
	}
	for (uint32_t i = 0; i < 4u; i++) {
		connsys_wr32(wf_emi, WF_DATE_REL_OFS + i * 4u, wf_fw_rom_date_words[i]);
	}
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif

	w0   = connsys_rd32(wf_emi, 0u);
	wmid = connsys_rd32(wf_emi, mid * 4u);
	d0   = connsys_rd32(wf_emi, WF_DATE_REL_OFS);
	if (w0 != wf_fw_rom_words[0] || wmid != wf_fw_rom_words[mid] || d0 != wf_fw_rom_date_words[0]) {
		printf("connsys: wf[2] ROM EMI VERIFY MISMATCH: w0=0x%08x(exp 0x%08x) "
		       "wmid=0x%08x(exp 0x%08x) date0=0x%08x(exp 0x%08x)\n",
		       w0, wf_fw_rom_words[0], wmid, wf_fw_rom_words[mid],
		       d0, wf_fw_rom_date_words[0]);
		return -1;
	}

	printf("connsys: wf[2] ROM EMI loaded @ 0x%llx (+0x%x): %u B (w0=0x%08x date0=0x%08x) "
	       "coredump +0x495400 zeroed -> VERIFY OK\n",
	       (unsigned long long)WF_EMI_MAP_PHYS, WF_FW_ROM_EMI_OFFSET,
	       WF_FW_ROM_BYTE_LEN, w0, d0);
	return 0;
}

static int
connsys_wfsys_power_on(struct hakios_connsys_state *st,
                       vm_offset_t rgu_on, vm_offset_t cfg_on,
                       vm_offset_t conn_cfg, vm_offset_t host_csr)
{
	vm_offset_t clkgen, wf_top_cfg, wf_top_on, wf_slp, wf_ls, wf_bus, wf_remap, wfdma;
	uint32_t v = 0, wf_ver = 0, mon = 0, lpctl = 0;
	bool ok, drv_own_ok;

	clkgen     = ml_io_map((vm_offset_t)CONN_CLKGEN_TOP_PHYS,    (vm_size_t)CONN_CLKGEN_TOP_SIZE);
	wf_top_cfg = ml_io_map((vm_offset_t)WF_TOP_CFG_PHYS,         (vm_size_t)WF_TOP_CFG_SIZE);
	wf_top_on  = ml_io_map((vm_offset_t)WF_TOP_CFG_ON_PHYS,      (vm_size_t)WF_TOP_CFG_ON_SIZE);
	wf_slp     = ml_io_map((vm_offset_t)WF_TOP_SLPPROT_ON_PHYS,  (vm_size_t)WF_TOP_SLPPROT_ON_SIZE);
	wf_ls      = ml_io_map((vm_offset_t)WF_MCU_CONFG_LS_PHYS,    (vm_size_t)WF_MCU_CONFG_LS_SIZE);
	wf_bus     = ml_io_map((vm_offset_t)WF_MCU_BUS_CR_PHYS,      (vm_size_t)WF_MCU_BUS_CR_SIZE);
	wf_remap   = ml_io_map((vm_offset_t)WF_AP2WF_REMAP1_WIN_PHYS,(vm_size_t)WF_AP2WF_REMAP1_WIN_SIZE);
	wfdma      = ml_io_map((vm_offset_t)WF_WFDMA_HOST_DMA0_PHYS, (vm_size_t)WF_WFDMA_HOST_DMA0_SIZE);
	if (!clkgen || !wf_top_cfg || !wf_top_on || !wf_slp ||
	    !wf_ls || !wf_bus || !wf_remap || !wfdma) {
		printf("connsys: wf[3] WFSYS window map failed\n");
		return -1;
	}

	/* 1. Wake conn_infra off domain for Wi-Fi (soc7_0.c:1126-1178) */
	connsys_set32(host_csr, 0x1A4u, (1u << 0));
	delay(200);
	if (!connsys_poll_bit(conn_cfg, 0x000u, 0xFFFFFFFFu, CONN_CFG_HW_VER_EXPECT, 10, 1000, &v)) {
		printf("connsys: wf[3] conninfra cfg_ver timeout: 0x%08x\n", v);
		goto fail;
	}
	if (!connsys_poll_bit(cfg_on, 0x210u, (1u << 16), (1u << 16), 20, 500, &v)) {
		printf("connsys: wf[3] conninfra pwrctrl1 RDY timeout: 0x%08x\n", v);
		goto fail;
	}

	/* 2. Enable COEX/PTA clocks (soc7_0.c:1217-1224) */
	connsys_wr32(clkgen, 0x064u, 0x01010101u);
	connsys_wr32(clkgen, 0x074u, 0x00000101u);

	/* 3. Hold WF WM CPU in SW reset + clear conn2wf bus sleep protect (soc7_0.c:1232-1243) */
	connsys_clr32(rgu_on, 0x120u, (1u << 0));
	connsys_clr32(cfg_on, 0x440u, (1u << 0));

	/* 4. Turn on wfsys_top_on (key 0x5746, bit7=1) + ensure WFSYS_SW_RST_B(0x140 bit0)=1 */
	v = 0x57460080u | (connsys_rd32(rgu_on, 0x010u) & ~(0xFFFF0000u | (1u << 7)));
	connsys_wr32(rgu_on, 0x010u, v);
	connsys_set32(rgu_on, 0x140u, (1u << 0));

	/* 5. Poll wfsys_rgu_off_hreset_rst_b (0x18060A10 bit30 == 1) */
	if (!connsys_poll_bit(host_csr, 0xA10u, (1u << 30), (1u << 30), 50, 500, &v)) {
		printf("connsys: wf[3] WFSYS_RGU_OFF timeout: pwr_states=0x%08x\n", v);
		goto fail;
	}
	/* 6. Poll conn2wf/wf2conn sleep protect clear (0x18001444 bits 29,31 == 0) */
	if (!connsys_poll_bit(cfg_on, 0x444u, (1u << 29) | (1u << 31), 0u, 100, 500, &v)) {
		printf("connsys: wf[3] conn2wf slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}
	/* 7. Poll WFDMA2CONN AXI TX/RX sleep protect clear (0x184C300C bits 23,21 == 0) */
	if (!connsys_poll_bit(wf_slp, 0x00Cu, (1u << 23) | (1u << 21), 0u, 100, 500, &v)) {
		printf("connsys: wf[3] WFDMA2CONN slp_prot timeout: 0x%08x\n", v);
		goto fail;
	}

	/* 8. Milestone WF-M1: Poll WF_TOP_CFG_IP_VERSION (0x184B0010 == 0x02040100) */
	ok = connsys_poll_bit(wf_top_cfg, 0x010u, 0xFFFFFFFFu, WF_IP_VER_EXPECT, 20, 500, &wf_ver);
	printf("connsys: wf[3] WF-M1 WF_IP_VERSION(0x184b0010)=0x%08x (expect 0x%08x) -> %s\n",
	       wf_ver, WF_IP_VER_EXPECT, ok ? "MATCH!" : "MISMATCH");
	if (!ok) {
		goto fail;
	}

	/* 9. WFSYS bus timeout & DEBUG_CTRL_AO init via AP2WF_REMAP_1 (soc7_0.c:1372-1450) */
	connsys_rmw32(wf_ls, 0x440u, 0x000000FFu, 0x00000003u);
	connsys_set32(wf_ls, 0x440u, (1u << 28) | (1u << 31));
	connsys_wr32(wf_bus, 0x120u, 0x810F0000u);
	connsys_set32(wf_remap, 0x000u, (1u << 3));
	connsys_set32(wf_remap, 0x000u, (1u << 9));
	connsys_clr32(wf_remap, 0x000u, (1u << 9));
	connsys_rmw32(wf_remap, 0x000u, 0xFFFF0000u, 0x04F50000u);
	connsys_set32(wf_remap, 0x00Cu, (1u << 8));
	connsys_set32(wf_remap, 0x000u, (1u << 4) | (1u << 3) | (1u << 2));

	/* 10. Load ROM EMI firmware (soc7_0_ram_wmmcu_1b_t_1_hdr.bin) before CPU release */
	if (connsys_wf_load_rom_emi(st) != 0) {
		goto fail;
	}

	/* 11. Route WF MCU monitor flag to host CSR 0x18060B10 + release WF CPU SW reset */
	connsys_set32(host_csr, 0xB00u, (1u << 0));
	connsys_rmw32(host_csr, 0xB04u, 0x1Fu, 0x0Cu);
	connsys_set32(rgu_on, 0x120u, (1u << 0));

	/* 12. Milestone WF-M2: Poll WF_ON_MONFLG_OUT (0x18060B10 == 0x1D1E) */
	ok = false;
	for (int i = 0; i < 1000; i++) {
		mon = connsys_rd32(host_csr, 0xB10u);
		if (i < 3 || (i % 100) == 0 || mon == WF_MCU_ROM_DONE_EXPECT) {
			printf("connsys: wf[3] WF-M2 poll[%d] monflg(0x18060b10)=0x%08x rom_idx=0x%08x\n",
			       i, mon, connsys_rd32(wf_top_on, 0x604u));
		}
		if (mon == WF_MCU_ROM_DONE_EXPECT) {
			ok = true;
			break;
		}
		delay(1000);
	}

	/* Always release conn_infra WF force-on */
	connsys_clr32(host_csr, 0x1A4u, (1u << 0));

	if (!ok) {
		printf("connsys: wf[3] WF-M2 ROM IDLE TIMEOUT (mon=0x%08x rom_idx=0x%08x)\n",
		       mon, connsys_rd32(wf_top_on, 0x604u));
		return -1;
	}

	/* 13. Milestone WF-M3: Assert BN0_LPCTL DRV_OWN (BIT(1) = CLR_FW_OWN!) + probe WFDMA */
	connsys_wr32(host_csr, 0x010u, (1u << 1));
	drv_own_ok = connsys_poll_bit(host_csr, 0x010u, (1u << 2), 0u, 40, 500, &lpctl);
	if (drv_own_ok) {
		connsys_wr32(host_csr, 0x014u, (1u << 0));
	}

	printf("connsys: wf[3] WFSYS POWER ON + ROM IDLE COMPLETE! (ver=0x%08x mon=0x%08x "
	       "bn0_lpctl=0x%08x drv_own=%d)\n",
	       wf_ver, mon, lpctl, drv_own_ok ? 1 : 0);
	printf("connsys: wf[3] WFDMA(0x18024000): INT_STA=0x%08x INT_ENA=0x%08x GLO_CFG=0x%08x "
	       "TX15=0x%08x TX16=0x%08x RX0=0x%08x RX2=0x%08x\n",
	       connsys_rd32(wfdma, 0x200u), connsys_rd32(wfdma, 0x204u), connsys_rd32(wfdma, 0x208u),
	       connsys_rd32(wfdma, 0x3F0u), connsys_rd32(wfdma, 0x400u),
	       connsys_rd32(wfdma, 0x500u), connsys_rd32(wfdma, 0x520u));
	return 0;

fail:
	connsys_clr32(host_csr, 0x1A4u, (1u << 0));
	return -1;
}

/* ---------------------------------------------------------------------------
 * Step 2.5B: Wi-Fi WFDMA + DMASHDL + Dynamic Memory Map RAM Firmware Download
 * Verified verbatim against MiCode MTK_kernel_modules (bsp-rodin-v-oss)
 * soc7_0.c, hal_dmashdl_soc7_0.c, hal_pdma.c, kal_pdma.c, cmm_asic_connac2x.c,
 * fw_dl.c, and wsys_cmd_handler_fw.h.
 * ------------------------------------------------------------------------- */
struct connsys_wf_hif {
	vm_offset_t wfdma;
	vm_offset_t dmashdl;
	vm_offset_t host_csr;
	vm_offset_t wf_bus;
	vm_offset_t wf_remap;
	vm_offset_t dbg_ctl;
	vm_offset_t hif_dram;
	uint32_t    tx0_cidx;
	uint32_t    tx15_cidx;
	uint32_t    tx16_cidx;
	uint32_t    rx0_cidx;
	uint32_t    rx1_cidx;
	uint32_t    rx2_cidx;
	uint32_t    rx3_cidx;
	uint32_t    tx_buf_slot;
	uint32_t    tx0_buf_slot;
	uint16_t    tx0_token;
	uint16_t    mgmt_seq;
	uint8_t     cmd_seq;
	uint8_t     scan_seq;
	uint8_t     ch_token;
	uint8_t     mac_addr[6];
	bool        fw_ready;
	bool        powered;
};

#define WF_RING_CNT          128u
#define WF_TX15_RING_OFS     0x000000u /* 0xBD000000 (AP CMD + MGMT) */
#define WF_TX16_RING_OFS     0x004000u /* 0xBD004000 (FWDL) */
#define WF_RX2_RING_OFS      0x008000u /* 0xBD008000 (AP EVENT + MGMT RX) */
#define WF_RX0_RING_OFS      0x00C000u /* 0xBD00C000 (AP DATA0) */
#define WF_RX1_RING_OFS      0x010000u /* 0xBD010000 (AP DATA1) */
#define WF_TX0_RING_OFS      0x014000u /* 0xBD014000 (AP DATA0 TX) */
#define WF_RX3_RING_OFS      0x016000u /* 0xBD016000 (AP TDONE) */
#define WF_TX_BUF_BASE_OFS   0x018000u /* 0xBD018000 (16 x 4 KiB) */
#define WF_RX2_BUF_BASE_OFS  0x030000u /* 0xBD030000 (128 x 4 KiB) */
#define WF_RX0_BUF_BASE_OFS  0x100000u /* 0xBD100000 (128 x 4 KiB) */
#define WF_RX1_BUF_BASE_OFS  0x180000u /* 0xBD180000 (128 x 4 KiB) */
#define WF_TX0_BUF_BASE_OFS  0x200000u /* 0xBD200000 (64 x 2 KiB = 128 KiB) */
#define WF_TX0_BUF_CNT       64u
#define WF_TX0_BUF_STRIDE    0x000800u
#define WF_RX3_BUF_BASE_OFS  0x240000u /* 0xBD240000 (128 x 4 KiB = 512 KiB) */
#define WF_PKT_BUF_STRIDE    0x001000u
#define WF_BMC_WLAN_IDX      4u        /* WTBL broadcast/GTK index for BSS 0 */
#define WF_AP_WLAN_IDX       5u        /* WTBL unicast/PTK index for AP STA 0 */

static struct connsys_wf_hif gWfHif;
#if !defined(HAKIOS_HOST_TEST)
static LCK_GRP_DECLARE(gWfLckGrp, "hakios-mt6895-wf");
static LCK_MTX_DECLARE(gWfLock, &gWfLckGrp);
static LCK_MTX_DECLARE(gWfTx0Lock, &gWfLckGrp);
#define WF_BSS_MAX 64u
static struct hakios_sta_bss gWfBss[WF_BSS_MAX];
static unsigned gWfBssCount;
static bool gWfScanning;
static bool gWfJoining;
static bool gWfJoined;
static bool gWfProtected;
static struct hakios_sta_bss gWfJoinedBss;
static struct lx_wpa gWfWpa;
static uint8_t gWfRsnIe[22];
static uint8_t gWfNetTxBuf[1600];
static bool gWfWpaActive;
static bool gWfRxThreadStarted;
#endif

static void
connsys_wf_dsb(void)
{
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#endif
}

static void
connsys_wf_dmashdl_init(vm_offset_t d)
{
	/* soc7_0DmashdlInit (hal_dmashdl_soc7_0.c / hal_dmashdl_soc7_0.h) */
	connsys_wr32(d, 0x1Cu, (0x18u << 16) | 0x01u); /* PSE=0x18, PLE=0x01 max page */
	connsys_wr32(d, 0x10u, 0xFFF00000u);           /* groups 0..3 refill on, 4..15 off */
	connsys_wr32(d, 0x20u, 0x02000010u);           /* group 0: max 0x200 min 0x10 */
	connsys_wr32(d, 0x24u, 0x02000010u);           /* group 1 */
	connsys_wr32(d, 0x28u, 0x02000010u);           /* group 2 */
	connsys_wr32(d, 0x2Cu, 0x01FF0010u);           /* group 3 */
	for (uint32_t g = 4u; g < 15u; g++) {
		connsys_wr32(d, 0x20u + g * 4u, 0u);
	}
	connsys_wr32(d, 0x5Cu, 0x00300030u);           /* group 15 (CMD): max 0x30 min 0x30 */
	connsys_wr32(d, 0x60u, 0x21112000u);           /* queue 0..7 -> group */
	connsys_wr32(d, 0x64u, 0x21112000u);           /* queue 8..15 -> group */
	connsys_wr32(d, 0x68u, 0x11111000u);           /* queue 16..23 -> group */
	connsys_wr32(d, 0x6Cu, 0x11111000u);           /* queue 24..31 -> group */
	connsys_wr32(d, 0x70u, 0x76543210u);           /* prio 0..7 -> group 0..7 */
	connsys_wr32(d, 0x74u, 0xFEDCBA98u);           /* prio 8..15 -> group 8..15 */
	connsys_clr32(d, 0x0Cu, (1u << 16));           /* slot arbiter off */
	connsys_wr32(d, 0x08u, (0x4u << 16) | 0x8007u);/* HIF ack th=4, act map=0x8007 */
	connsys_wf_dsb();
	printf("connsys: wf[4] DMASHDL init opt=0x%08x page=0x%08x refill=0x%08x g0=0x%08x g15=0x%08x\n",
	       connsys_rd32(d, 0x08u), connsys_rd32(d, 0x0Cu), connsys_rd32(d, 0x10u),
	       connsys_rd32(d, 0x20u), connsys_rd32(d, 0x5Cu));
}

static void
connsys_wf_rx_ring_fill(vm_offset_t hif_dram, uint32_t ring_ofs, uint32_t buf_base_ofs)
{
	for (uint32_t i = 0; i < WF_RING_CNT; i++) {
		const uint32_t desc_ofs = ring_ofs + i * 16u;
		const uint32_t buf_ofs  = buf_base_ofs + i * WF_PKT_BUF_STRIDE;
		const uint32_t buf_pa   = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
		for (uint32_t w = 0; w < 16u; w++) {
			connsys_wr32(hif_dram, buf_ofs + w * 4u, 0u);
		}
		connsys_wr32(hif_dram, desc_ofs + 0u, buf_pa);
		connsys_wr32(hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
		connsys_wr32(hif_dram, desc_ofs + 8u, 0u);
		connsys_wr32(hif_dram, desc_ofs + 12u, 0u);
	}
}

static void
connsys_wf_wfdma_init(struct connsys_wf_hif *h)
{
	uint32_t v = 0;

	/* 1. pdmaSetup(FALSE): disable TX/RX DMA and wait idle */
	connsys_clr32(h->wfdma, 0x208u,
	              (1u << 0) | (1u << 2) | (1u << 15) | (1u << 21) | (1u << 27) | (1u << 28));
	(void)connsys_poll_bit(h->wfdma, 0x208u, (1u << 1) | (1u << 3), 0u, 100, 1000, &v);

	/* 2. Zero TX0/15/16 descriptors and populate RX0/1/2/3 rings */
	for (uint32_t i = 0; i < (WF_RING_CNT * 4u); i++) {
		connsys_wr32(h->hif_dram, WF_TX0_RING_OFS  + i * 4u, 0u);
		connsys_wr32(h->hif_dram, WF_TX15_RING_OFS + i * 4u, 0u);
		connsys_wr32(h->hif_dram, WF_TX16_RING_OFS + i * 4u, 0u);
	}
	connsys_wf_rx_ring_fill(h->hif_dram, WF_RX0_RING_OFS, WF_RX0_BUF_BASE_OFS);
	connsys_wf_rx_ring_fill(h->hif_dram, WF_RX1_RING_OFS, WF_RX1_BUF_BASE_OFS);
	connsys_wf_rx_ring_fill(h->hif_dram, WF_RX2_RING_OFS, WF_RX2_BUF_BASE_OFS);
	connsys_wf_rx_ring_fill(h->hif_dram, WF_RX3_RING_OFS, WF_RX3_BUF_BASE_OFS);
	connsys_wf_dsb();

	/* 3. Program TX0 (AP DATA0), TX15 (AP CMD/MGMT), TX16 (FWDL), RX0/RX1 (DATA), RX2 (EVT/MGMT), RX3 (TDONE) */
	h->tx0_cidx  = 0u;
	h->tx15_cidx = 0u;
	h->tx16_cidx = 0u;
	h->rx0_cidx  = WF_RING_CNT - 1u;
	h->rx1_cidx  = WF_RING_CNT - 1u;
	h->rx2_cidx  = WF_RING_CNT - 1u;
	h->rx3_cidx  = WF_RING_CNT - 1u;
	h->tx_buf_slot = 0u;
	h->tx0_buf_slot = 0u;
	h->tx0_token = 0u;
	h->mgmt_seq = 0u;
	h->cmd_seq = 0u;
	h->scan_seq = 0u;
	h->ch_token = 0u;

	connsys_wr32(h->wfdma, 0x300u, (uint32_t)WF_HIF_DRAM_PHYS + WF_TX0_RING_OFS);
	connsys_wr32(h->wfdma, 0x304u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x308u, 0u);

	connsys_wr32(h->wfdma, 0x3F0u, (uint32_t)WF_HIF_DRAM_PHYS + WF_TX15_RING_OFS);
	connsys_wr32(h->wfdma, 0x3F4u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x3F8u, 0u);

	connsys_wr32(h->wfdma, 0x400u, (uint32_t)WF_HIF_DRAM_PHYS + WF_TX16_RING_OFS);
	connsys_wr32(h->wfdma, 0x404u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x408u, 0u);

	connsys_wr32(h->wfdma, 0x500u, (uint32_t)WF_HIF_DRAM_PHYS + WF_RX0_RING_OFS);
	connsys_wr32(h->wfdma, 0x504u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x508u, h->rx0_cidx);

	connsys_wr32(h->wfdma, 0x510u, (uint32_t)WF_HIF_DRAM_PHYS + WF_RX1_RING_OFS);
	connsys_wr32(h->wfdma, 0x514u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x518u, h->rx1_cidx);

	connsys_wr32(h->wfdma, 0x520u, (uint32_t)WF_HIF_DRAM_PHYS + WF_RX2_RING_OFS);
	connsys_wr32(h->wfdma, 0x524u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x528u, h->rx2_cidx);

	connsys_wr32(h->wfdma, 0x530u, (uint32_t)WF_HIF_DRAM_PHYS + WF_RX3_RING_OFS);
	connsys_wr32(h->wfdma, 0x534u, WF_RING_CNT);
	connsys_wr32(h->wfdma, 0x538u, h->rx3_cidx);
	connsys_wf_dsb();

	/* 4. soc7_0asicConnac2xWfdmaManualPrefetch (soc7_0.c:1078-1141) */
	connsys_clr32(h->wfdma, 0x208u, (1u << 15));
	connsys_wr32(h->wfdma, 0x680u, 0x00000004u);
	connsys_wr32(h->wfdma, 0x684u, 0x00400004u);
	connsys_wr32(h->wfdma, 0x688u, 0x00800004u);
	connsys_wr32(h->wfdma, 0x68Cu, 0x00C00004u);
	connsys_wr32(h->wfdma, 0x690u, 0x01000004u);
	connsys_wr32(h->wfdma, 0x694u, 0x01400004u);
	connsys_wr32(h->wfdma, 0x698u, 0x01800004u);
	connsys_wr32(h->wfdma, 0x69Cu, 0x01C00004u);
	connsys_wr32(h->wfdma, 0x600u, 0x02000004u);
	connsys_wr32(h->wfdma, 0x604u, 0x02400004u);
	connsys_wr32(h->wfdma, 0x608u, 0x02800004u);
	connsys_wr32(h->wfdma, 0x63Cu, 0x02C00004u);
	connsys_wr32(h->wfdma, 0x640u, 0x03000004u);
	connsys_wr32(h->wfdma, 0x620u, 0x03400004u);
	connsys_wr32(h->wfdma, 0x624u, 0x03800004u);
	connsys_wr32(h->wfdma, 0x628u, 0x03C00004u);
	connsys_wr32(h->wfdma, 0x638u, 0x04000004u);
	connsys_wr32(h->wfdma, 0x20Cu, 0xFFFFFFFFu); /* RST_DTX_PTR */
	connsys_wr32(h->wfdma, 0x280u, 0xFFFFFFFFu); /* RST_DRX_PTR */
	connsys_wr32(h->wfdma, 0x508u, h->rx0_cidx);
	connsys_wr32(h->wfdma, 0x518u, h->rx1_cidx);
	connsys_wr32(h->wfdma, 0x528u, h->rx2_cidx);
	connsys_wr32(h->wfdma, 0x538u, h->rx3_cidx);
	connsys_wf_dsb();

	/* 5. DMASHDL init */
	connsys_wf_dmashdl_init(h->dmashdl);

	/* 6. pdmaSetup(TRUE): exact field_conn2x bits (cmm_asic_connac2x.c:655 + soc7_0.c:1268) */
	connsys_set32(h->wfdma, 0x208u,
	              (1u << 0)  | /* tx_dma_en */
	              (1u << 2)  | /* rx_dma_en */
	              (3u << 4)  | /* pdma_bt_size = 3 */
	              (1u << 6)  | /* tx_wb_ddone */
	              (1u << 10) | /* csr_wfdma_dummy_reg */
	              (1u << 12) | /* fifo_little_endian */
	              (1u << 15) | /* csr_disp_base_ptr_chain_en */
	              (1u << 21) | /* omit_rx_info_pfet2 */
	              (1u << 26) | /* pdma_addr_ext_en */
	              (1u << 28) | /* omit_tx_info */
	              (1u << 30)); /* clk_gate_dis */
	connsys_set32(h->host_csr, 0x018u, (1u << 0)); /* BN0_IRQ_ENA */
	connsys_wr32(h->wfdma, 0x1F4u, 0xFFFFu);       /* MCU2HOST SW int mask */
	connsys_wr32(h->wfdma, 0x228u, 0x2EC8007Fu);   /* HOST_INT_ENA_SET */
	connsys_wf_dsb();

	printf("connsys: wf[4] WFDMA ready: GLO=0x%08x INT_ENA=0x%08x LPCTL=0x%08x "
	       "TX15=%u/%u TX16=%u/%u RX2=%u/%u PC=0x%08x\n",
	       connsys_rd32(h->wfdma, 0x208u), connsys_rd32(h->wfdma, 0x204u),
	       connsys_rd32(h->host_csr, 0x010u),
	       connsys_rd32(h->wfdma, 0x3F8u), connsys_rd32(h->wfdma, 0x3FCu),
	       connsys_rd32(h->wfdma, 0x408u), connsys_rd32(h->wfdma, 0x40Cu),
	       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu),
	       connsys_rd32(h->dbg_ctl, 0x610u));
}

static int
connsys_wf_poll_rx_evt(struct connsys_wf_hif *h, const char *tag, unsigned wait_ms)
{
	int got = 0;

	for (unsigned t = 0; t <= wait_ms; t++) {
		const uint32_t didx = connsys_rd32(h->wfdma, 0x52Cu) & 0xFFFu;
		const uint32_t next = (h->rx2_cidx + 1u) % WF_RING_CNT;
		const uint32_t desc_ofs = WF_RX2_RING_OFS + next * 16u;
		const uint32_t w1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);

		if (didx != ((h->rx2_cidx + 1u) % WF_RING_CNT) || (w1 & (1u << 31)) != 0u) {
			if ((w1 & (1u << 31)) != 0u) {
				const uint32_t rxlen = (w1 >> 16) & 0x3FFFu;
				const uint32_t buf_ofs = WF_RX2_BUF_BASE_OFS + next * WF_PKT_BUF_STRIDE;
				const uint32_t buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
				uint32_t d[12];
				for (uint32_t i = 0; i < 12u; i++) {
					d[i] = connsys_rd32(h->hif_dram, buf_ofs + i * 4u);
				}
				printf("connsys: wf[4] RX2[%s] slot=%u len=%u didx=%u w1=0x%08x "
				       "d0..7=[%08x %08x %08x %08x | %08x %08x %08x %08x] "
				       "d8..11=[%08x %08x %08x %08x]\n",
				       tag, next, rxlen, didx, w1,
				       d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7],
				       d[8], d[9], d[10], d[11]);
				/* Recycle RX descriptor */
				connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
				connsys_wr32(h->hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
				connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
				connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
				connsys_wf_dsb();
				h->rx2_cidx = next;
				connsys_wr32(h->wfdma, 0x528u, h->rx2_cidx);
				connsys_wf_dsb();
				got++;
				continue;
			}
		}
		if (got > 0) {
			break;
		}
		if (t < wait_ms) {
			delay(1000);
		}
	}
	if (got == 0) {
		printf("connsys: wf[4] RX2[%s] timeout (cidx=%u didx=%u int_sta=0x%08x sw_int=0x%08x pc=0x%08x)\n",
		       tag, connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu),
		       connsys_rd32(h->wfdma, 0x200u), connsys_rd32(h->wfdma, 0x1F0u),
		       connsys_rd32(h->dbg_ctl, 0x610u));
	}
	return got;
}

static bool
connsys_wf_send_init_cmd(struct connsys_wf_hif *h, uint32_t ring_idx, uint8_t cid,
                         const uint32_t *body_words, uint32_t body_bytes)
{
	const uint32_t total = (64u + body_bytes + 3u) & ~3u;
	const uint32_t total_words = total / 4u;
	const uint32_t bslot = (h->tx_buf_slot++) & 0xFu;
	const uint32_t buf_ofs = WF_TX_BUF_BASE_OFS + bslot * WF_PKT_BUF_STRIDE;
	const uint32_t buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	uint32_t *cidx_ptr = (ring_idx == 15u) ? &h->tx15_cidx : &h->tx16_cidx;
	const uint32_t ring_ofs = (ring_idx == 15u) ? WF_TX15_RING_OFS : WF_TX16_RING_OFS;
	const uint32_t cidx_reg = (ring_idx == 15u) ? 0x3F8u : 0x408u;
	const uint32_t didx_reg = (ring_idx == 15u) ? 0x3FCu : 0x40Cu;
	const uint32_t slot = *cidx_ptr;
	const uint32_t desc_ofs = ring_ofs + slot * 16u;
	const uint8_t seq = ++h->cmd_seq;
	uint32_t didx = 0u, txd1 = 0u;

	if (total > WF_PKT_BUF_STRIDE) {
		return false;
	}
	/* Zero header + write 32B HW_MAC_CONNAC2X_TX_DESC + 32B INIT_HIF_TX_HEADER */
	for (uint32_t w = 0; w < 16u; w++) {
		connsys_wr32(h->hif_dram, buf_ofs + w * 4u, 0u);
	}
	/* DW0: TX_BYTE_COUNT[15:0] | INIT_PKT_FT_CMD(2)<<23; DW1: HEADER_FORMAT_COMMAND(1)<<16 */
	connsys_wr32(h->hif_dram, buf_ofs + 0u, (total & 0xFFFFu) | (2u << 23));
	connsys_wr32(h->hif_dram, buf_ofs + 4u, (1u << 16));
	/* INIT_HIF_TX_HEADER @ +32: u2TxByteCount=(total-32), u2PQ_ID=0x8000 */
	connsys_wr32(h->hif_dram, buf_ofs + 32u, ((total - 32u) & 0xFFFFu) | (0x8000u << 16));
	/* INIT_WIFI_CMD @ +36: ucCID, ucPktTypeID=0xA0, ucReserved=0, ucSeqNum */
	connsys_wr32(h->hif_dram, buf_ofs + 36u,
	             (uint32_t)cid | (0xA0u << 8) | ((uint32_t)seq << 24));
	/* Payload @ +64 */
	for (uint32_t w = 16u; w < total_words; w++) {
		connsys_wr32(h->hif_dram, buf_ofs + w * 4u,
		             (body_words != NULL) ? body_words[w - 16u] : 0u);
	}
	/* WFDMA TXD_STRUCT */
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, ((total & 0x3FFFu) << 16) | (1u << 30));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();

	*cidx_ptr = (slot + 1u) % WF_RING_CNT;
	connsys_wr32(h->wfdma, cidx_reg, *cidx_ptr);
	connsys_wf_dsb();

	for (unsigned i = 0; i < 400u; i++) {
		didx = connsys_rd32(h->wfdma, didx_reg) & 0xFFFu;
		txd1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
		if (didx == *cidx_ptr) {
			break;
		}
		delay(1000);
	}
	printf("connsys: wf[4] INIT_CMD ring=%u cid=0x%02x seq=%u len=%u cidx=%u didx=%u txd1=0x%08x\n",
	       ring_idx, cid, seq, total, *cidx_ptr, didx, txd1);
	return (didx == *cidx_ptr);
}

#if !defined(HAKIOS_HOST_TEST)
/* ---------------------------------------------------------------------------
 * Step 2.5C-1: Post-WIFI_START CONNAC2X host commands (GET_NIC_CAPABILITY,
 * BASIC_CONFIG, SCAN_REQ_V2), RX0/RX1 802.11 Beacon/ProbeResp parser,
 * hakios_net_attach(en1) + HakiosWLANStart("en1", mac) + hakios_sta_attach().
 * ------------------------------------------------------------------------- */
struct wf_param_ssid {
	uint32_t len;
	uint8_t  ssid[32];
};

struct wf_channel_info {
	uint8_t band;        /* 1 = 2.4 GHz, 2 = 5 GHz */
	uint8_t channel_num;
};

struct wf_cmd_scan_req_v2 {
	uint8_t                seq_num;
	uint8_t                bss_index;
	uint8_t                scan_type;      /* 0=PASSIVE, 1=ACTIVE */
	uint8_t                ssid_type;      /* BIT(0)=WILDCARD, BIT(2)=SPECIFIED */
	uint8_t                ssid_num;
	uint8_t                num_probe_req;
	uint8_t                scn_func_mask;
	uint8_t                version[1];
	struct wf_param_ssid   ssid[4];
	uint16_t               probe_delay_time;
	uint16_t               channel_dwell_time;
	uint16_t               timeout_value;
	uint8_t                channel_type;   /* 0=FULL, 1=2G4, 4=SPECIFIED, 7=FULL_NO_DFS */
	uint8_t                channel_list_num;
	struct wf_channel_info channel_list[32];
	uint16_t               ie_len;
	uint8_t                ie[600];
	uint8_t                channel_list_ext_num;
	uint8_t                ssid_ext_num;
	uint16_t               channel_min_dwell_time;
	struct wf_channel_info channel_list_ext[32];
	struct wf_param_ssid   ssid_ext[6];
	uint8_t                bssid[6];
	uint8_t                random_mac[6];
	uint8_t                ext_bssid[4][6];
	uint8_t                short_ssid_num;
	uint8_t                bssid_match_ch[4];
	uint8_t                bssid_match_ssid_ind[4];
	uint8_t                padding_1[3];
	uint32_t               scn_func_mask_ext;
	uint8_t                scn_source_mask;
	uint16_t               op_ch_stay_time_ms;
	uint8_t                dfs_ch_dwell_time_ms;
	uint8_t                per_scan_channel_cnt;
	uint8_t                padding_3[19];
};

static bool
connsys_wf_send_wifi_cmd(struct connsys_wf_hif *h, uint8_t cid, uint8_t ext_cid,
                         bool set_query, const void *body, uint32_t body_bytes)
{
	const uint32_t total = (64u + body_bytes + 3u) & ~3u;
	const uint32_t bslot = (h->tx_buf_slot++) & 0xFu;
	const uint32_t buf_ofs = WF_TX_BUF_BASE_OFS + bslot * WF_PKT_BUF_STRIDE;
	const uint32_t buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	const uint32_t slot = h->tx15_cidx;
	const uint32_t desc_ofs = WF_TX15_RING_OFS + slot * 16u;
	const uint8_t seq = ++h->cmd_seq;
	const uint8_t *bp = (const uint8_t *)body;
	uint32_t didx = 0u, txd1 = 0u;

	if (total > WF_PKT_BUF_STRIDE) {
		printf("connsys: wf[5] WIFI_CMD cid=0x%02x too large (%u B)\n", cid, total);
		return false;
	}
	for (uint32_t w = 0; w < 16u; w++) {
		connsys_wr32(h->hif_dram, buf_ofs + w * 4u, 0u);
	}
	/* HW_MAC_CONNAC2X_TX_DESC (32 B) */
	connsys_wr32(h->hif_dram, buf_ofs + 0u, (total & 0xFFFFu) | (2u << 23));
	connsys_wr32(h->hif_dram, buf_ofs + 4u, (1u << 16));
	/* CONNAC2X_WIFI_CMD header @ +32..+63 */
	connsys_wr32(h->hif_dram, buf_ofs + 32u, ((total - 32u) & 0xFFFFu) | (0x8000u << 16));
	connsys_wr32(h->hif_dram, buf_ofs + 36u,
	             (uint32_t)cid | (0xA0u << 8) | ((set_query ? 1u : 0u) << 16) | ((uint32_t)seq << 24));
	connsys_wr32(h->hif_dram, buf_ofs + 40u,
	             ((uint32_t)ext_cid << 8) | ((ext_cid != 0u ? 1u : 0u) << 24));
	/* Copy payload @ +64 using aligned 32-bit writes */
	for (uint32_t off = 0; off < body_bytes; off += 4u) {
		uint32_t w = 0u;
		for (uint32_t b = 0; b < 4u && (off + b) < body_bytes; b++) {
			w |= ((uint32_t)bp[off + b]) << (b * 8u);
		}
		connsys_wr32(h->hif_dram, buf_ofs + 64u + off, w);
	}
	/* WFDMA TX15 descriptor */
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, ((total & 0x3FFFu) << 16) | (1u << 30));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();

	h->tx15_cidx = (slot + 1u) % WF_RING_CNT;
	connsys_wr32(h->wfdma, 0x3F8u, h->tx15_cidx);
	connsys_wf_dsb();

	for (unsigned i = 0; i < 400u; i++) {
		didx = connsys_rd32(h->wfdma, 0x3FCu) & 0xFFFu;
		txd1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
		if (didx == h->tx15_cidx) {
			break;
		}
		delay(1000);
	}
	printf("connsys: wf[5] WIFI_CMD cid=0x%02x set=%u seq=%u len=%u didx=%u/%u txd1=0x%08x\n",
	       cid, set_query ? 1u : 0u, seq, total, didx, h->tx15_cidx, txd1);
	return (didx == h->tx15_cidx);
}

static int
connsys_wf_rx2_pop_raw(struct connsys_wf_hif *h, uint8_t *out, uint32_t cap)
{
	const uint32_t next = (h->rx2_cidx + 1u) % WF_RING_CNT;
	const uint32_t desc_ofs = WF_RX2_RING_OFS + next * 16u;
	const uint32_t w1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
	uint32_t rxlen, copy_len;
	uint32_t buf_ofs, buf_pa;

	if ((w1 & (1u << 31)) == 0u) {
		return 0;
	}
	rxlen = (w1 >> 16) & 0x3FFFu;
	buf_ofs = WF_RX2_BUF_BASE_OFS + next * WF_PKT_BUF_STRIDE;
	buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	copy_len = (rxlen < cap) ? rxlen : cap;
	for (uint32_t off = 0; off < copy_len; off += 4u) {
		const uint32_t w = connsys_rd32(h->hif_dram, buf_ofs + off);
		for (uint32_t b = 0; b < 4u && (off + b) < copy_len; b++) {
			out[off + b] = (uint8_t)((w >> (b * 8u)) & 0xFFu);
		}
	}
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();
	h->rx2_cidx = next;
	connsys_wr32(h->wfdma, 0x528u, h->rx2_cidx);
	connsys_wf_dsb();
	return (int)copy_len;
}

static uint16_t
connsys_wf_ch_to_freq(uint8_t ch, uint8_t rf_band)
{
	if (rf_band == 0u) {
		if (ch >= 1u && ch <= 13u) {
			return (uint16_t)(2407u + (uint16_t)ch * 5u);
		}
		if (ch == 14u) {
			return 2484u;
		}
	}
	if (ch >= 36u && ch <= 177u) {
		return (uint16_t)(5000u + (uint16_t)ch * 5u);
	}
	return 2412u;
}

static void
connsys_wf_record_beacon(const uint8_t *frm, uint32_t flen, uint8_t hw_ch,
                         uint8_t rf_band, int16_t rssi)
{
	uint8_t bssid[6];
	uint8_t ssid[32];
	uint8_t ssid_len = 0u;
	uint8_t ds_ch = 0u;
	uint16_t bcn_int, cap, freq;
	uint32_t ie_len;
	unsigned idx;
	bool is_new = false;

	if (flen < 36u) {
		return;
	}
	if (frm[0] != 0x80u && frm[0] != 0x50u) { /* Beacon or Probe Response */
		return;
	}
	memcpy(bssid, frm + 16u, 6u);
	bcn_int = (uint16_t)frm[32] | ((uint16_t)frm[33] << 8);
	cap     = (uint16_t)frm[34] | ((uint16_t)frm[35] << 8);
	ie_len  = flen - 36u;
	if (ie_len > HAKIOS_STA_ELEMENTS_MOST) {
		ie_len = HAKIOS_STA_ELEMENTS_MOST;
	}
	memset(ssid, 0, sizeof(ssid));
	for (uint32_t p = 0; p + 2u <= ie_len; ) {
		const uint8_t tag = frm[36u + p];
		const uint8_t tlen = frm[36u + p + 1u];
		if (p + 2u + tlen > ie_len) {
			break;
		}
		if (tag == 0u && tlen <= 32u) {
			ssid_len = tlen;
			if (tlen > 0u) {
				memcpy(ssid, frm + 36u + p + 2u, tlen);
			}
		} else if (tag == 3u && tlen == 1u) {
			ds_ch = frm[36u + p + 2u];
		}
		p += 2u + tlen;
	}
	freq = connsys_wf_ch_to_freq((ds_ch != 0u && rf_band == 0u) ? ds_ch : hw_ch, rf_band);

	lck_mtx_lock(&gWfLock);
	for (idx = 0u; idx < gWfBssCount; idx++) {
		if (memcmp(gWfBss[idx].bssid, bssid, 6u) == 0) {
			break;
		}
	}
	if (idx == gWfBssCount) {
		if (gWfBssCount >= WF_BSS_MAX) {
			lck_mtx_unlock(&gWfLock);
			return;
		}
		idx = gWfBssCount++;
		is_new = true;
		memset(&gWfBss[idx], 0, sizeof(gWfBss[idx]));
		memcpy(gWfBss[idx].bssid, bssid, 6u);
	}
	if (ssid_len > 0u || gWfBss[idx].ssid_length == 0u) {
		memcpy(gWfBss[idx].ssid, ssid, ssid_len);
		gWfBss[idx].ssid_length = ssid_len;
	}
	gWfBss[idx].frequency       = freq;
	gWfBss[idx].rssi            = rssi;
	gWfBss[idx].beacon_interval = bcn_int;
	gWfBss[idx].capability      = cap;
	gWfBss[idx].age_ms          = 0u;
	gWfBss[idx].elements_length = (uint16_t)ie_len;
	memcpy(gWfBss[idx].elements, frm + 36u, ie_len);
	lck_mtx_unlock(&gWfLock);

	if (is_new && idx < 16u) {
		char sbuf[33];
		for (uint8_t k = 0; k < ssid_len; k++) {
			sbuf[k] = (ssid[k] >= 32u && ssid[k] < 127u) ? (char)ssid[k] : '?';
		}
		sbuf[ssid_len] = '\0';
		printf("connsys: wf[5] BSS #%u: \"%s\" bssid=%02x:%02x:%02x:%02x:%02x:%02x "
		       "freq=%uMHz rssi=%ddBm ie=%uB\n",
		       idx, sbuf, bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5],
		       freq, (int)rssi, ie_len);
	}
}

static void
connsys_wf_parse_rx_frame(uint32_t ring_idx, const uint8_t *pkt, uint32_t rxlen)
{
	static unsigned raw_logged;
	uint32_t dw0, dw1, dw2, dw3, grp, hdr_pad, ofs;
	uint8_t pkt_type, ch_num, rf_band;
	int16_t rssi = -60;

	if (rxlen < 24u) {
		return;
	}
	dw0 = (uint32_t)pkt[0]  | ((uint32_t)pkt[1] << 8)  | ((uint32_t)pkt[2] << 16)  | ((uint32_t)pkt[3] << 24);
	dw1 = (uint32_t)pkt[4]  | ((uint32_t)pkt[5] << 8)  | ((uint32_t)pkt[6] << 16)  | ((uint32_t)pkt[7] << 24);
	dw2 = (uint32_t)pkt[8]  | ((uint32_t)pkt[9] << 8)  | ((uint32_t)pkt[10] << 16) | ((uint32_t)pkt[11] << 24);
	dw3 = (uint32_t)pkt[12] | ((uint32_t)pkt[13] << 8) | ((uint32_t)pkt[14] << 16) | ((uint32_t)pkt[15] << 24);
	pkt_type = (uint8_t)((dw0 >> 27) & 0x1Fu);
	grp      = (dw1 >> 11) & 0x1Fu;
	rf_band  = (uint8_t)((dw1 >> 28) & 1u);
	hdr_pad  = ((dw2 >> 14) & 3u) << 1;
	ch_num   = (uint8_t)((dw3 >> 8) & 0xFFu);

	/* nic_rxd_v2_fill_rfb (nic_rxd_v2.c:167-220, nic_connac2x_rx.h:144-156):
	 * Base=24, Grp4(bit3)=16, Grp1(bit0)=16, Grp2(bit1)=8, Grp3(bit2)=8 (RCPI0 @ +4), Grp5(bit4)=64 */
	ofs = 24u;
	if (grp & (1u << 3)) { ofs += 16u; }
	if (grp & (1u << 0)) { ofs += 16u; }
	if (grp & (1u << 1)) { ofs += 8u;  }
	if (grp & (1u << 2)) {
		if (ofs + 8u <= rxlen) {
			const uint8_t rcpi = pkt[ofs + 4u];
			if (rcpi > 0u && rcpi < 220u) {
				rssi = (int16_t)(rcpi / 2u) - 110;
			}
		}
		ofs += 8u;
	}
	if (grp & (1u << 4)) {
		ofs += 64u;
	}
	ofs += hdr_pad;
	if (raw_logged < 8u) {
		raw_logged++;
		printf("connsys: wf[5] RX%u frm #%u len=%u sw=0x%04x pt=%u grp=0x%x ch=%u band=%u "
		       "ofs=%u rssi=%d fc=%02x %02x %02x %02x\n",
		       ring_idx, raw_logged, rxlen, (dw0 >> 16) & 0xFFFFu, pkt_type, grp, ch_num,
		       rf_band, ofs, (int)rssi,
		       (ofs < rxlen) ? pkt[ofs] : 0u, (ofs + 1u < rxlen) ? pkt[ofs + 1u] : 0u,
		       (ofs + 2u < rxlen) ? pkt[ofs + 2u] : 0u, (ofs + 3u < rxlen) ? pkt[ofs + 3u] : 0u);
	}
	if (ofs + 36u <= rxlen) {
		connsys_wf_record_beacon(pkt + ofs, rxlen - ofs, ch_num, rf_band, rssi);
	}
}

static unsigned
connsys_wf_rx_data_drain(struct connsys_wf_hif *h, uint32_t ring_idx)
{
	static uint8_t pkt[2048];
	uint32_t *cidx_ptr = (ring_idx == 0u) ? &h->rx0_cidx : &h->rx1_cidx;
	const uint32_t ring_ofs = (ring_idx == 0u) ? WF_RX0_RING_OFS : WF_RX1_RING_OFS;
	const uint32_t buf_base = (ring_idx == 0u) ? WF_RX0_BUF_BASE_OFS : WF_RX1_BUF_BASE_OFS;
	const uint32_t cidx_reg = (ring_idx == 0u) ? 0x508u : 0x518u;
	unsigned cnt = 0u;

	for (unsigned iter = 0; iter < 32u; iter++) {
		const uint32_t next = (*cidx_ptr + 1u) % WF_RING_CNT;
		const uint32_t desc_ofs = ring_ofs + next * 16u;
		const uint32_t w1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
		const uint32_t buf_ofs = buf_base + next * WF_PKT_BUF_STRIDE;
		const uint32_t buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
		uint32_t rxlen;

		if ((w1 & (1u << 31)) == 0u) {
			break;
		}
		rxlen = (w1 >> 16) & 0x3FFFu;
		if (rxlen > sizeof(pkt)) {
			rxlen = sizeof(pkt);
		}
		for (uint32_t off = 0; off < rxlen; off += 4u) {
			const uint32_t w = connsys_rd32(h->hif_dram, buf_ofs + off);
			for (uint32_t b = 0; b < 4u && (off + b) < rxlen; b++) {
				pkt[off + b] = (uint8_t)((w >> (b * 8u)) & 0xFFu);
			}
		}
		connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
		connsys_wr32(h->hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
		connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
		connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
		connsys_wf_dsb();
		*cidx_ptr = next;
		connsys_wr32(h->wfdma, cidx_reg, *cidx_ptr);
		connsys_wf_dsb();
		cnt++;
		connsys_wf_parse_rx_frame(ring_idx, pkt, rxlen);
	}
	return cnt;
}

static int
connsys_wf_do_scan(struct connsys_wf_hif *h, const struct hakios_sta_scan *what)
{
	static const struct wf_channel_info def_ch[22] = {
		{ 1u, 1u }, { 1u, 2u }, { 1u, 3u }, { 1u, 4u }, { 1u, 5u }, { 1u, 6u }, { 1u, 7u },
		{ 1u, 8u }, { 1u, 9u }, { 1u, 10u }, { 1u, 11u }, { 1u, 12u }, { 1u, 13u },
		{ 2u, 36u }, { 2u, 40u }, { 2u, 44u }, { 2u, 48u },
		{ 2u, 149u }, { 2u, 153u }, { 2u, 157u }, { 2u, 161u }, { 2u, 165u },
	};
	static struct wf_cmd_scan_req_v2 req;
	static uint8_t pkt[2048];
	static unsigned evt_other_logged;
	bool scan_done = false;
	unsigned rx_frames = 0u;

	if (!h->fw_ready || !h->powered) {
		return EIO;
	}
	memset(&req, 0, sizeof(req));
	req.seq_num = ++h->scan_seq;
	req.bss_index = 0u;
	req.scan_type = (what != NULL && what->passive) ? 0u : 1u; /* ACTIVE */
	req.ssid_type = 1u; /* SCAN_REQ_SSID_WILDCARD */
	if (what != NULL && what->ssid_length > 0u && what->ssid_length <= 32u) {
		req.ssid_type = (1u << 2); /* SCAN_REQ_SSID_SPECIFIED (wildcard + specified) */
		req.ssid_num = 1u;
		req.ssid[0].len = what->ssid_length;
		memcpy(req.ssid[0].ssid, what->ssid, what->ssid_length);
	}
	req.num_probe_req = 2u;
	req.version[0] = 1u;
	req.probe_delay_time = 0u;
	req.channel_dwell_time = (what != NULL && what->dwell_ms != 0u) ? what->dwell_ms : 50u;
	req.channel_min_dwell_time = 20u;
	req.timeout_value = 5000u;
	req.channel_type = 4u; /* SCAN_CHANNEL_SPECIFIED */
	req.channel_list_num = (uint8_t)(sizeof(def_ch) / sizeof(def_ch[0]));
	memcpy(req.channel_list, def_ch, sizeof(def_ch));
	req.scn_source_mask = 0u;

	lck_mtx_lock(&gWfLock);
	gWfBssCount = 0u;
	gWfScanning = true;
	lck_mtx_unlock(&gWfLock);

	/* Drain any stale frames before scan */
	(void)connsys_wf_rx_data_drain(h, 0u);
	(void)connsys_wf_rx_data_drain(h, 1u);
	while (connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt)) > 0) {
		/* discard stale pre-scan RX2 entries */
	}

	if (!connsys_wf_send_wifi_cmd(h, 0x03u /* CMD_ID_SCAN_REQ_V2 */, 0u, true,
	                              &req, (uint32_t)sizeof(req))) {
		lck_mtx_lock(&gWfLock);
		gWfScanning = false;
		lck_mtx_unlock(&gWfLock);
		return EIO;
	}

	for (unsigned t = 0u; t < 5500u; t += 10u) {
		int len;
		rx_frames += connsys_wf_rx_data_drain(h, 0u);
		rx_frames += connsys_wf_rx_data_drain(h, 1u);
		while ((len = connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt))) > 0) {
			if (len < 24) {
				continue;
			}
			const uint32_t dw0 = (uint32_t)pkt[0] | ((uint32_t)pkt[1] << 8) |
			                     ((uint32_t)pkt[2] << 16) | ((uint32_t)pkt[3] << 24);
			const uint16_t sw_type = (uint16_t)((dw0 >> 16) & 0xFFFFu);
			if ((sw_type & 0x380Fu) == 0x3801u) {
				/* CONNAC2X 802.11 Management frame (Beacon / ProbeResp) on RX2! */
				rx_frames++;
				connsys_wf_parse_rx_frame(2u, pkt, (uint32_t)len);
			} else if ((sw_type & 0x380Fu) == 0x3800u && len >= 36) {
				const uint8_t eid = pkt[28];
				const uint8_t eseq = pkt[29];
				if (eid == 0x0Du /* EVENT_ID_SCAN_DONE */) {
					const uint8_t *sd = pkt + 36;
					uint32_t bcn_cnt = 0u;
					if (len >= 36 + 12) {
						bcn_cnt = (uint32_t)sd[8] | ((uint32_t)sd[9] << 8) |
						          ((uint32_t)sd[10] << 16) | ((uint32_t)sd[11] << 24);
					}
					printf("connsys: wf[5] EVENT_ID_SCAN_DONE (eseq=%u sseq=%u ch_done=%u "
					       "state=%u ver=%u fw_bcn=%u rx_frames=%u bss=%u)\n",
					       eseq, (len >= 37) ? sd[0] : 0u, (len >= 41) ? sd[4] : 0u,
					       (len >= 42) ? sd[5] : 0u, (len >= 43) ? sd[6] : 0u,
					       bcn_cnt, rx_frames, gWfBssCount);
					scan_done = true;
					break;
				} else if (evt_other_logged < 12u) {
					evt_other_logged++;
					printf("connsys: wf[5] RX2 evt eid=0x%02x seq=%u ext=0x%02x len=%d\n",
					       eid, eseq, pkt[32], len);
				}
			} else if (evt_other_logged < 12u) {
				evt_other_logged++;
				printf("connsys: wf[5] RX2 raw sw=0x%04x len=%d dw0=0x%08x\n",
				       sw_type, len, dw0);
			}
		}
		if (scan_done) {
			break;
		}
		delay_for_interval(10, NSEC_PER_MSEC);
	}
	rx_frames += connsys_wf_rx_data_drain(h, 0u);
	rx_frames += connsys_wf_rx_data_drain(h, 1u);

	lck_mtx_lock(&gWfLock);
	gWfScanning = false;
	lck_mtx_unlock(&gWfLock);

	printf("connsys: wf[5] scan finished: done=%d rx_frames=%u bss_count=%u rx0=%u/%u rx1=%u/%u rx2=%u/%u\n",
	       scan_done ? 1 : 0, rx_frames, gWfBssCount,
	       connsys_rd32(h->wfdma, 0x508u), connsys_rd32(h->wfdma, 0x50Cu),
	       connsys_rd32(h->wfdma, 0x518u), connsys_rd32(h->wfdma, 0x51Cu),
	       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu));
	return 0;
}

/* ---------------------------------------------------------------------------
 * Step 2.5C-2: MT6637 802.11 Association + WPA2-PSK 4-Way Handshake +
 * HW AES-CCMP Key Install + TX0 / RX0..RX3 Live 802.3 Ethernet Data Path.
 * ------------------------------------------------------------------------- */
static void
wf_put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)(v >> 8);
}

static void
wf_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)((v >> 8) & 0xFFu);
	p[2] = (uint8_t)((v >> 16) & 0xFFu);
	p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t
wf_get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t
wf_get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
wf_freq_to_ch_band(uint16_t freq, uint8_t *ch_out, uint8_t *band_out)
{
	if (freq >= 2412u && freq <= 2472u) {
		*ch_out = (uint8_t)((freq - 2407u) / 5u);
		*band_out = 1u; /* BAND_2G4 */
		return;
	}
	if (freq == 2484u) {
		*ch_out = 14u;
		*band_out = 1u;
		return;
	}
	if (freq >= 5180u && freq <= 5885u) {
		*ch_out = (uint8_t)((freq - 5000u) / 5u);
		*band_out = 2u; /* BAND_5G */
		return;
	}
	*ch_out = 1u;
	*band_out = 1u;
}

static void
connsys_wf_rx3_drain(struct connsys_wf_hif *h)
{
	for (unsigned iter = 0; iter < 32u; iter++) {
		const uint32_t next = (h->rx3_cidx + 1u) % WF_RING_CNT;
		const uint32_t desc_ofs = WF_RX3_RING_OFS + next * 16u;
		const uint32_t w1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
		if ((w1 & (1u << 31)) == 0u) {
			break;
		}
		const uint32_t buf_ofs = WF_RX3_BUF_BASE_OFS + next * WF_PKT_BUF_STRIDE;
		const uint32_t buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
		connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
		connsys_wr32(h->hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
		connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
		connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
		connsys_wf_dsb();
		h->rx3_cidx = next;
		connsys_wr32(h->wfdma, 0x538u, h->rx3_cidx);
		connsys_wf_dsb();
	}
}

/* Send an 802.11 Management frame (Auth / AssocReq / Deauth) on TX15 (MCU port).
 * Layout: [32B HW_MAC_CONNAC2X_TX_DESC][raw 802.11 frame] (no CONNAC_APPEND, nic_tx.c:4500).
 * Always sets FIXED_RATE (RATE_OFDM_6M on 5G, RATE_CCK_1M on 2.4G) + PID/TXS_TO_MCU
 * so MT6637 firmware reports EVENT_ID_TX_DONE (0x0F) on RX2. */
static bool
connsys_wf_send_mgmt_frame(struct connsys_wf_hif *h, const uint8_t *frm, uint32_t flen,
                           uint8_t wlan_idx, uint8_t band, uint32_t pkt_fmt,
                           uint32_t q_idx, uint8_t pid)
{
	const uint32_t tx_bytes = 32u + flen;
	const uint32_t dma_len  = (tx_bytes + 3u) & ~3u;
	const uint32_t bslot    = (h->tx_buf_slot++) & 0xFu;
	const uint32_t buf_ofs  = WF_TX_BUF_BASE_OFS + bslot * WF_PKT_BUF_STRIDE;
	const uint32_t buf_pa   = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	const uint32_t slot     = h->tx15_cidx;
	const uint32_t desc_ofs = WF_TX15_RING_OFS + slot * 16u;
	const uint16_t fc       = (flen >= 2u) ? wf_get_le16(frm) : 0u;
	const uint32_t ftype    = (uint32_t)((fc >> 2) & 0x3u);
	const uint32_t fsub     = (uint32_t)((fc >> 4) & 0xFu);
	const uint32_t rate_code = (band == 2u) ? 0x004Bu : 0x0000u; /* OFDM_6M / CCK_1M */
	const uint32_t dw0 = (tx_bytes & 0xFFFFu) | (((8u + 24u) >> 1) << 16) |
	                     ((pkt_fmt & 0x3u) << 23) | ((q_idx & 0x7Fu) << 25);
	const uint32_t dw1 = ((uint32_t)wlan_idx & 0x3FFu) | (1u << 10) /* VTA */ |
	                     ((24u >> 1) << 11) /* 802.11 hdr len in 2B words */ |
	                     (2u << 16) /* HEADER_FORMAT_802_11_NORMAL_MODE */ |
	                     (0u << 24) /* OwnMAC=0 */ | (1u << 31) /* LONG_FORMAT */;
	const uint32_t dw2 = fsub | (ftype << 4) | (32u << 16) /* max TX lifetime ~2s */ |
	                     (1u << 31) /* FIXED_RATE_ENABLE (mode=DESC) */;
	const uint32_t dw3 = (7u << 11) /* REMAINING_TX_COUNT = 7 */ |
	                     (1u << 28) /* BA_DISABLE */;
	const uint32_t dw5 = (pid != 0u) ? ((uint32_t)pid | (1u << 9) /* TXS_TO_MCU */) : 0u;
	const uint32_t dw6 = (rate_code & 0x3FFFu) << 16; /* SPE_IDX_SEL=0 (BY_TXD) */
	const uint32_t dw7 = (fsub << 16) | (ftype << 20);
	uint32_t didx = 0u, txd1 = 0u;

	if (dma_len > WF_PKT_BUF_STRIDE || flen < 24u) {
		return false;
	}
	/* HW_MAC_CONNAC2X_TX_DESC (32 B, nic_txd_v2_compose + nicTxSetPktLowestFixedRate) */
	connsys_wr32(h->hif_dram, buf_ofs + 0u,  dw0);
	connsys_wr32(h->hif_dram, buf_ofs + 4u,  dw1);
	connsys_wr32(h->hif_dram, buf_ofs + 8u,  dw2);
	connsys_wr32(h->hif_dram, buf_ofs + 12u, dw3);
	connsys_wr32(h->hif_dram, buf_ofs + 16u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 20u, dw5);
	connsys_wr32(h->hif_dram, buf_ofs + 24u, dw6);
	connsys_wr32(h->hif_dram, buf_ofs + 28u, dw7);

	for (uint32_t off = 0; off < flen; off += 4u) {
		uint32_t w = 0u;
		for (uint32_t b = 0; b < 4u && (off + b) < flen; b++) {
			w |= ((uint32_t)frm[off + b]) << (b * 8u);
		}
		connsys_wr32(h->hif_dram, buf_ofs + 32u + off, w);
	}
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, ((dma_len & 0x3FFFu) << 16) | (1u << 30));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();

	h->tx15_cidx = (slot + 1u) % WF_RING_CNT;
	connsys_wr32(h->wfdma, 0x3F8u, h->tx15_cidx);
	connsys_wf_dsb();

	for (unsigned i = 0; i < 200u; i++) {
		didx = connsys_rd32(h->wfdma, 0x3FCu) & 0xFFFu;
		txd1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
		if (didx == h->tx15_cidx) {
			break;
		}
		delay(500);
	}
	printf("connsys: wf[6] MGMT TX fc=0x%04x len=%u widx=%u fmt=%u q=%u pid=%u didx=%u/%u "
	       "dw=[%08x %08x %08x %08x %08x %08x]\n",
	       fc, flen, wlan_idx, pkt_fmt, q_idx, pid, didx, h->tx15_cidx,
	       dw0, dw1, dw2, dw3, dw5, dw6);
	(void)txd1;
	return (didx == h->tx15_cidx);
}

/* Send an 802.3 Ethernet II frame on TX_RING0 (0x300) using CONNAC2X cut-through TXP.
 * Layout: [32B HW_MAC_CONNAC2X_TX_DESC][32B CONNAC_APPEND][raw 802.3 frame].
 * Caller must hold gWfTx0Lock. */
static bool
connsys_wf_send_data_frame_locked(struct connsys_wf_hif *h, const uint8_t *eth, uint32_t eth_len,
                                  bool protect)
{
	static unsigned tx_logged;
	uint32_t bslot, buf_ofs, buf_pa, slot, desc_ofs, token;

	if (!h->fw_ready || !h->powered || eth_len < 14u || eth_len > (WF_TX0_BUF_STRIDE - 64u)) {
		return false;
	}

	connsys_wf_rx3_drain(h);
	bslot    = (h->tx0_buf_slot++) % WF_TX0_BUF_CNT;
	buf_ofs  = WF_TX0_BUF_BASE_OFS + bslot * WF_TX0_BUF_STRIDE;
	buf_pa   = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	slot     = h->tx0_cidx;
	desc_ofs = WF_TX0_RING_OFS + slot * 16u;
	token    = (uint32_t)(h->tx0_token++ & 0x3FFu);

	/* +0..+31: HW_MAC_CONNAC2X_TX_DESC
	 * In Infrastructure STA mode (ToDS=1), ALL outgoing frames (including Ethernet
	 * broadcast DHCP Discover / ARP) go unicast over the air to AP_BSSID via widx=5
	 * and MUST NOT set DW2 BIT(10) BMC (nic_txd_v2.c:369). */
	connsys_wr32(h->hif_dram, buf_ofs + 0u,
	             ((32u + eth_len) & 0xFFFFu) | (((12u + 8u) >> 1) << 16) |
	             (0u << 23) /* TXD_PKT_FORMAT_TXD (cut-through) */ |
	             (0u << 25) /* MAC_TXQ_AC0_INDEX */);
	connsys_wr32(h->hif_dram, buf_ofs + 4u,
	             (WF_AP_WLAN_IDX & 0x3FFu) | (1u << 10) /* VTA */ |
	             (1u << 15) /* ETHERNET_II */ |
	             (0u << 16) /* HEADER_FORMAT_NON_802_11 */ |
	             (0u << 24) /* OwnMAC=0 */ | (1u << 31) /* LONG_FORMAT */);
	connsys_wr32(h->hif_dram, buf_ofs + 8u, (32u << 16) /* max TX lifetime */);
	connsys_wr32(h->hif_dram, buf_ofs + 12u,
	             (protect ? (1u << 1) : 0u) /* PROTECTED_FRAME */ |
	             (7u << 11) /* REMAINING_TX_COUNT = 7 */);
	connsys_wr32(h->hif_dram, buf_ofs + 16u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 20u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 24u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 28u, 0u);

	/* +32..+63: 32B CONNAC_APPEND (fillTxDescAppendByHostV2, cmm_asic_common.c:141-164) */
	connsys_wr32(h->hif_dram, buf_ofs + 32u, (token | 0x8000u)); /* au2MsduId[0] | VLD */
	connsys_wr32(h->hif_dram, buf_ofs + 36u, 0u);                /* au2MsduId[2..3] */
	connsys_wr32(h->hif_dram, buf_ofs + 40u, buf_pa + 64u);      /* u4Ptr0 -> 802.3 frame */
	connsys_wr32(h->hif_dram, buf_ofs + 44u, (eth_len & 0x0FFFu) | 0x8000u); /* u2Len0 | ML_V2 */
	connsys_wr32(h->hif_dram, buf_ofs + 48u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 52u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 56u, 0u);
	connsys_wr32(h->hif_dram, buf_ofs + 60u, 0u);

	/* +64..: raw 802.3 Ethernet II payload */
	for (uint32_t off = 0; off < eth_len; off += 4u) {
		uint32_t w = 0u;
		for (uint32_t b = 0; b < 4u && (off + b) < eth_len; b++) {
			w |= ((uint32_t)eth[off + b]) << (b * 8u);
		}
		connsys_wr32(h->hif_dram, buf_ofs + 64u + off, w);
	}

	/* WFDMA TX_RING0 descriptor: SDLen0 = 64 (TXD + CONNAC_APPEND), LastSec0 = BIT(30) */
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, (64u << 16) | (1u << 30));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();

	h->tx0_cidx = (slot + 1u) % WF_RING_CNT;
	connsys_wr32(h->wfdma, 0x308u, h->tx0_cidx);
	connsys_wf_dsb();

	if (tx_logged < 16u) {
		tx_logged++;
		const uint16_t et = ((uint16_t)eth[12] << 8) | eth[13];
		printf("connsys: wf[6] DATA TX #%u et=0x%04x len=%u prot=%d tx0=%u/%u\n",
		       tx_logged, et, eth_len, protect ? 1 : 0,
		       connsys_rd32(h->wfdma, 0x308u), connsys_rd32(h->wfdma, 0x30Cu));
	}
	return true;
}

static bool
connsys_wf_send_data_frame(struct connsys_wf_hif *h, const uint8_t *eth, uint32_t eth_len,
                           bool protect)
{
	bool ok;
	lck_mtx_lock(&gWfTx0Lock);
	ok = connsys_wf_send_data_frame_locked(h, eth, eth_len, protect);
	lck_mtx_unlock(&gWfTx0Lock);
	return ok;
}

/* Compute payload offset inside a CONNAC2X RX buffer (Base 24 + Groups + hdr_pad) */
static uint32_t
connsys_wf_rxd_payload_ofs(const uint8_t *pkt, uint32_t rxlen, bool *hdr_tran_out)
{
	const uint32_t dw1 = wf_get_le32(pkt + 4u);
	const uint32_t dw2 = wf_get_le32(pkt + 8u);
	const uint32_t grp = (dw1 >> 11) & 0x1Fu;
	const uint32_t hdr_pad = ((dw2 >> 14) & 3u) << 1;
	uint32_t ofs = 24u;

	if (hdr_tran_out != NULL) {
		*hdr_tran_out = ((dw2 & (1u << 13)) != 0u); /* CONNAC2X_RX_STATUS_FLAG_HEADER_TRAN */
	}
	if (grp & (1u << 3)) { ofs += 16u; }
	if (grp & (1u << 0)) { ofs += 16u; }
	if (grp & (1u << 1)) { ofs += 8u;  }
	if (grp & (1u << 2)) { ofs += 8u;  }
	if (grp & (1u << 4)) { ofs += 64u; }
	ofs += hdr_pad;
	return (ofs <= rxlen) ? ofs : rxlen;
}

/* Extract an 802.3 Ethernet II frame from either a HDR_TRANS packet or an 802.11+LLC/SNAP Data frame */
static uint32_t
connsys_wf_extract_eth(const uint8_t *pkt, uint32_t rxlen, uint8_t *eth_out, uint32_t eth_cap)
{
	bool hdr_tran = false;
	uint32_t ofs, flen;
	const uint8_t *frm;

	if (rxlen < 24u) {
		return 0u;
	}
	ofs = connsys_wf_rxd_payload_ofs(pkt, rxlen, &hdr_tran);
	if (ofs >= rxlen) {
		return 0u;
	}
	frm  = pkt + ofs;
	flen = rxlen - ofs;

	if (hdr_tran) {
		if (flen < 14u || flen > eth_cap) {
			return 0u;
		}
		memcpy(eth_out, frm, flen);
		return flen;
	}

	/* Non-HDR_TRANS: check for 802.11 Data frame ((fc & 0x0C) == 0x08) + LLC/SNAP */
	if (flen < 24u + 8u || (frm[0] & 0x0Cu) != 0x08u) {
		return 0u;
	}
	{
		uint32_t hlen = 24u;
		if ((frm[0] & 0x80u) != 0u) {
			hlen += 2u; /* QoS Control */
		}
		if ((frm[1] & 0x80u) != 0u) {
			hlen += 4u; /* +HTC */
		}
		if ((frm[1] & 0x40u) != 0u) {
			hlen += 8u; /* CCMP IV/ExtIV if HW left it in place */
		}
		if (flen < hlen + 8u) {
			return 0u;
		}
		const uint8_t *llc = frm + hlen;
		/* CONNAC2X HW may leave 2-byte alignment padding after 26B QoS header */
		if ((llc[0] != 0xAAu || llc[1] != 0xAAu || llc[2] != 0x03u) &&
		    flen >= hlen + 2u + 8u &&
		    frm[hlen + 2u] == 0xAAu && frm[hlen + 3u] == 0xAAu && frm[hlen + 4u] == 0x03u) {
			hlen += 2u;
			llc = frm + hlen;
		}
		if (llc[0] != 0xAAu || llc[1] != 0xAAu || llc[2] != 0x03u) {
			return 0u;
		}
		const uint32_t pay_len = flen - (hlen + 8u);
		if (14u + pay_len > eth_cap) {
			return 0u;
		}
		/* From-DS (STA RX): Addr1 = DA (frm+4), Addr3 = SA (frm+16) */
		memcpy(eth_out + 0u, frm + 4u, 6u);
		memcpy(eth_out + 6u, frm + 16u, 6u);
		eth_out[12] = llc[6];
		eth_out[13] = llc[7];
		if (pay_len > 0u) {
			memcpy(eth_out + 14u, llc + 8u, pay_len);
		}
		return 14u + pay_len;
	}
}

static int
connsys_wf_rx_data_pop_raw(struct connsys_wf_hif *h, uint32_t ring_idx, uint8_t *out, uint32_t cap)
{
	uint32_t *cidx_ptr = (ring_idx == 0u) ? &h->rx0_cidx : &h->rx1_cidx;
	const uint32_t ring_ofs = (ring_idx == 0u) ? WF_RX0_RING_OFS : WF_RX1_RING_OFS;
	const uint32_t buf_base = (ring_idx == 0u) ? WF_RX0_BUF_BASE_OFS : WF_RX1_BUF_BASE_OFS;
	const uint32_t cidx_reg = (ring_idx == 0u) ? 0x508u : 0x518u;
	const uint32_t next = (*cidx_ptr + 1u) % WF_RING_CNT;
	const uint32_t desc_ofs = ring_ofs + next * 16u;
	const uint32_t w1 = connsys_rd32(h->hif_dram, desc_ofs + 4u);
	uint32_t rxlen, copy_len, buf_ofs, buf_pa;

	if ((w1 & (1u << 31)) == 0u) {
		return 0;
	}
	rxlen = (w1 >> 16) & 0x3FFFu;
	buf_ofs = buf_base + next * WF_PKT_BUF_STRIDE;
	buf_pa  = (uint32_t)WF_HIF_DRAM_PHYS + buf_ofs;
	copy_len = (rxlen < cap) ? rxlen : cap;
	for (uint32_t off = 0; off < copy_len; off += 4u) {
		const uint32_t w = connsys_rd32(h->hif_dram, buf_ofs + off);
		for (uint32_t b = 0; b < 4u && (off + b) < copy_len; b++) {
			out[off + b] = (uint8_t)((w >> (b * 8u)) & 0xFFu);
		}
	}
	connsys_wr32(h->hif_dram, desc_ofs + 0u, buf_pa);
	connsys_wr32(h->hif_dram, desc_ofs + 4u, (WF_PKT_BUF_STRIDE << 16));
	connsys_wr32(h->hif_dram, desc_ofs + 8u, 0u);
	connsys_wr32(h->hif_dram, desc_ofs + 12u, 0u);
	connsys_wf_dsb();
	*cidx_ptr = next;
	connsys_wr32(h->wfdma, cidx_reg, *cidx_ptr);
	connsys_wf_dsb();
	return (int)copy_len;
}

static bool
connsys_wf_cmd_ch_privilege(struct connsys_wf_hif *h, uint8_t action, uint8_t ch, uint8_t band,
                            uint8_t tok)
{
	uint8_t cmd[24];
	memset(cmd, 0, sizeof(cmd));
	cmd[0]  = 0u;      /* ucBssIndex */
	cmd[1]  = tok;     /* ucTokenID */
	cmd[2]  = action;  /* 0=REQ, 1=ABORT */
	cmd[3]  = ch;      /* ucPrimaryChannel */
	cmd[4]  = 0u;      /* ucRfSco = CHNL_EXT_SCN */
	cmd[5]  = band;    /* 1=2.4G, 2=5G */
	cmd[6]  = 0u;      /* ucRfChannelWidth = 20MHz */
	cmd[9]  = 0u;      /* ucReqType = CH_REQ_TYPE_JOIN */
	cmd[10] = 0xFFu;   /* ucDBDCBand = ENUM_BAND_AUTO */
	wf_put_le32(cmd + 12u, 4000u); /* u4MaxInterval = 4000ms */
	return connsys_wf_send_wifi_cmd(h, 0x1Cu /* CMD_ID_CH_PRIVILEGE */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_set_bss_info(struct connsys_wf_hif *h, const struct hakios_sta_bss *bss,
                            uint8_t conn_state, uint8_t auth_mode, uint8_t enc_status,
                            uint8_t ch, uint8_t band)
{
	/* struct CMD_SET_BSS_INFO (wsys_cmd_handler_fw.h:936, 116 bytes) */
	uint8_t cmd[116];
	const uint16_t op_rates  = (band == 2u) ? 0x0FF0u : 0x0FFFu;
	const uint16_t bas_rates = (band == 2u) ? 0x0150u : 0x000Fu;
	const uint8_t  phy_set   = (band == 2u) ? 0x18u   : 0x13u; /* OFDM|HT or HR_DSSS|ERP|HT */

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = 0u;              /* ucBssIndex = 0 */
	cmd[1] = conn_state;      /* 0=MEDIA_STATE_CONNECTED, 1=DISCONNECTED */
	cmd[2] = 0u;              /* OP_MODE_INFRASTRUCTURE */
	if (bss != NULL) {
		uint8_t slen = (bss->ssid_length <= 32u) ? bss->ssid_length : 32u;
		cmd[3] = slen;
		memcpy(cmd + 4u, bss->ssid, slen);
		memcpy(cmd + 36u, bss->bssid, 6u);
	}
	cmd[42] = 1u;             /* ucIsQBSS */
	cmd[43] = 0u;             /* ucVersion */
	wf_put_le16(cmd + 44u, op_rates);
	wf_put_le16(cmd + 46u, bas_rates);
	cmd[48] = (bss != NULL) ? 0u : 0xFFu;      /* ucStaRecIdxOfAP (0 during join & connected) */
	wf_put_le16(cmd + 50u, (band == 2u) ? 0x004Bu : 0x0000u); /* RATE_OFDM_6M / RATE_CCK_1M */
	cmd[52] = (band == 2u) ? 3u : 1u;          /* ucNonHTBasicPhyType (OFDM=3, ERP=1) */
	cmd[53] = auth_mode;                       /* AUTH_MODE_OPEN=0, AUTH_MODE_WPA2_PSK=7 */
	cmd[54] = enc_status;                      /* DISABLED=1, ENC3_ENABLED=6, ENC3_ABSENT=7 */
	cmd[55] = phy_set;
	cmd[58] = WF_BMC_WLAN_IDX;
	/* rBssRlmParam @ offset 68 (22 bytes) */
	cmd[68] = 0u;             /* ucBssIndex */
	cmd[69] = band;           /* ucRfBand */
	cmd[70] = ch;             /* ucPrimaryChannel */
	/* rBssRlmParam starts at 68 (CMD_SET_BSS_RLM_PARAM, 22 bytes):
	 *   +13 ucUseShortPreamble (81), +14 ucUseShortSlotTime (82),
	 *   +20 ucTxNss (88), +21 ucRxNss (89). The earlier code wrote 81/87/88,
	 *   which set the wrong fields (ucVhtChannelFrequencyS1 and ucTxNss's
	 *   neighbour ucVhtBasicMcsSet low byte). */
	cmd[81] = 1u;             /* ucUseShortPreamble = 1 */
	cmd[82] = 1u;             /* ucUseShortSlotTime = 1 */
	cmd[88] = 1u;             /* ucTxNss = 1 */
	cmd[89] = 1u;             /* ucRxNss = 1 */
	cmd[90] = 0xFFu;          /* ucDBDCBand = ENUM_BAND_AUTO */
	cmd[91] = 0u;             /* ucWmmSet = 0 */
	cmd[93] = 1u;             /* ucNss = 1 */
	return connsys_wf_send_wifi_cmd(h, 0x12u /* CMD_ID_SET_BSS_INFO */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_update_sta_record(struct connsys_wf_hif *h, const uint8_t bssid[6],
                                 uint8_t sta_state, uint16_t aid, uint8_t band)
{
	/* struct CMD_UPDATE_STA_RECORD (wsys_cmd_handler_fw.h:993, 208 bytes w/ 11ax tail) */
	uint8_t cmd[208];
	const uint16_t op_rates  = (band == 2u) ? 0x0FF0u : 0x0FFFu;
	const uint16_t bas_rates = (band == 2u) ? 0x0150u : 0x000Fu;
	const uint8_t  phy_set   = (band == 2u) ? 0x18u   : 0x13u;

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = 0u;              /* ucStaIndex = 0 */
	cmd[1] = 0x41u;           /* STA_TYPE_LEGACY_AP = BIT(0)|BIT(6) */
	memcpy(cmd + 2u, bssid, 6u);
	wf_put_le16(cmd + 8u, aid);
	wf_put_le16(cmd + 10u, 10u); /* u2ListenInterval */
	cmd[12] = 0u;             /* ucBssIndex */
	cmd[13] = phy_set;        /* ucDesiredPhyTypeSet */
	wf_put_le16(cmd + 14u, op_rates);
	wf_put_le16(cmd + 16u, bas_rates);
	cmd[18] = 1u;             /* ucIsQoS */
	cmd[20] = sta_state;      /* 0=STA_STATE_1, 2=STA_STATE_3 */
	cmd[21] = 0xFFu;          /* ucMcsSet (MCS 0..7) */
	cmd[24] = 0xFFu;          /* aucRxMcsBitmask[0] */
	cmd[54] = WF_AP_WLAN_IDX; /* ucWlanIndex = 5 */
	cmd[55] = 0xFFu;          /* ucBMCWlanIndex = WTBL_RESERVED_ENTRY (cnm_mem.c:1231) */
	wf_put_le16(cmd + 74u, (band == 2u) ? 0x004Bu : 0x0000u); /* u2HwDefaultFixedRateCode */
	wf_put_le16(cmd + 94u, 0xFFFFu); /* u2PfmuId = 0xFFFF (none) */
	return connsys_wf_send_wifi_cmd(h, 0x13u /* CMD_ID_UPDATE_STA_RECORD */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_remove_sta_record(struct connsys_wf_hif *h, uint8_t action,
                                 uint8_t sta_idx, uint8_t bss_idx)
{
	/* struct CMD_REMOVE_STA_RECORD (wsys_cmd_handler_fw.h:1145, 4 bytes)
	 * action: 0=STA_REC_CMD_ACTION_STA, 1=STA_REC_CMD_ACTION_BSS */
	uint8_t cmd[4];
	cmd[0] = action;
	cmd[1] = sta_idx;
	cmd[2] = bss_idx;
	cmd[3] = 0u;
	return connsys_wf_send_wifi_cmd(h, 0x14u /* CMD_ID_REMOVE_STA_RECORD */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_pm_bss_connected(struct connsys_wf_hif *h, uint16_t aid, uint16_t bcn_int)
{
	/* struct CMD_INDICATE_PM_BSS_CONNECTED (wsys_cmd_handler_fw.h:1160, 12 bytes) */
	uint8_t cmd[12];
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = 0u; /* ucBssIndex */
	cmd[1] = 1u; /* ucDtimPeriod */
	wf_put_le16(cmd + 2u, aid);
	wf_put_le16(cmd + 4u, (bcn_int != 0u) ? bcn_int : 100u);
	return connsys_wf_send_wifi_cmd(h, 0x16u /* CMD_ID_INDICATE_PM_BSS_CONNECTED */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_pm_bss_abort(struct connsys_wf_hif *h)
{
	/* struct CMD_INDICATE_PM_BSS_ABORT (wsys_cmd_handler_fw.h:1172, 4 bytes) */
	uint8_t cmd[4] = { 0u, 0u, 0u, 0u };
	return connsys_wf_send_wifi_cmd(h, 0x17u /* CMD_ID_INDICATE_PM_BSS_ABORT */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_bss_activate(struct connsys_wf_hif *h, bool active)
{
	/* struct CMD_BSS_ACTIVATE_CTRL (nic.c:2206, 2306, 12 bytes) */
	uint8_t cmd[12];
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = 0u;               /* ucBssIndex = 0 */
	cmd[1] = active ? 1u : 0u; /* ucActive */
	cmd[2] = 0u;               /* NETWORK_TYPE_AIS */
	cmd[3] = 0u;               /* ucOwnMacAddrIndex */
	if (active) {
		memcpy(cmd + 4u, h->mac_addr, 6u);
	}
	cmd[10] = WF_BMC_WLAN_IDX; /* ucBMCWlanIndex = 4 */
	cmd[11] = 0u;              /* ucMldLinkIdx = 0 */
	return connsys_wf_send_wifi_cmd(h, 0x11u /* CMD_ID_BSS_ACTIVATE_CTRL */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_power_save_mode(struct connsys_wf_hif *h, uint8_t ps_profile)
{
	/* struct CMD_SET_PS_PROFILE (ucBssIndex, ucPsProfile: 0=CAM/Active) */
	uint8_t cmd[8];
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = 0u;
	cmd[1] = ps_profile;
	return connsys_wf_send_wifi_cmd(h, 0x05u /* CMD_ID_POWER_SAVE_MODE */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static bool
connsys_wf_cmd_add_key(struct connsys_wf_hif *h, bool add, bool pairwise,
                       const uint8_t peer[6], uint8_t alg_id, uint8_t key_id,
                       uint8_t wlan_idx, const uint8_t *key, uint8_t key_len,
                       const uint8_t *rsc8)
{
	/* struct CMD_802_11_KEY (wsys_cmd_handler_fw.h:803, 64 bytes) */
	uint8_t cmd[64];
	memset(cmd, 0, sizeof(cmd));
	cmd[0]  = add ? 1u : 0u;      /* ucAddRemove */
	cmd[1]  = pairwise ? 1u : 0u; /* ucTxKey (1 for PTK, 0 for GTK on STA) */
	cmd[2]  = pairwise ? 1u : 0u; /* ucKeyType (1=Pairwise, 0=Group) */
	cmd[3]  = 0u;                 /* ucIsAuthenticator = 0 (STA) */
	if (peer != NULL) {
		memcpy(cmd + 4u, peer, 6u);
	}
	cmd[10] = 0u;                 /* ucBssIdx */
	cmd[11] = alg_id;             /* 4=CIPHER_SUITE_CCMP, 2=TKIP */
	cmd[12] = key_id;
	cmd[13] = key_len;
	cmd[14] = wlan_idx;
	cmd[15] = 0u;                 /* ucMgmtProtection */
	if (key != NULL && key_len > 0u && key_len <= 32u) {
		memcpy(cmd + 16u, key, key_len);
	}
	if (rsc8 != NULL) {
		memcpy(cmd + 48u, rsc8, 8u);
	}
	printf("connsys: wf[6] ADD_REMOVE_KEY add=%d pair=%d alg=%u kid=%u len=%u widx=%u\n",
	       add ? 1 : 0, pairwise ? 1 : 0, alg_id, key_id, key_len, wlan_idx);
	return connsys_wf_send_wifi_cmd(h, 0x07u /* CMD_ID_ADD_REMOVE_KEY */, 0u, true,
	                                cmd, (uint32_t)sizeof(cmd));
}

static void
connsys_wf_handle_rx_eth(struct connsys_wf_hif *h, const uint8_t *eth, uint32_t eth_len)
{
	static unsigned rx_logged;
	uint16_t et;

	if (eth_len < 14u) {
		return;
	}
	et = ((uint16_t)eth[12] << 8) | eth[13];
	if (rx_logged < 16u) {
		rx_logged++;
		printf("connsys: wf[6] DATA RX #%u et=0x%04x len=%u dst=%02x:%02x:%02x src=%02x:%02x:%02x\n",
		       rx_logged, et, eth_len, eth[0], eth[1], eth[2], eth[6], eth[7], eth[8]);
	}
	if (et == 0x888Eu && gWfWpaActive) {
		/* Group key rekey while connected */
		uint8_t reply[LX_WPA_REPLY_MOST];
		unsigned rlen = 0u;
		const char *why = NULL;
		int r = lx_wpa_message(&gWfWpa, eth + 14u, eth_len - 14u, reply, &rlen, &why);
		if (r == LX_WPA_GROUP && rlen > 0u) {
			uint8_t frame[14 + LX_WPA_REPLY_MOST];
			memcpy(frame + 0u, gWfJoinedBss.bssid, 6u);
			memcpy(frame + 6u, h->mac_addr, 6u);
			frame[12] = 0x88u; frame[13] = 0x8Eu;
			memcpy(frame + 14u, reply, rlen);
			(void)connsys_wf_send_data_frame(h, frame, 14u + rlen, gWfProtected);
			uint8_t galg = (gWfWpa.group_length == 32u) ? 2u : 4u;
			(void)connsys_wf_cmd_add_key(h, true, false, gWfJoinedBss.bssid, galg,
			                             (uint8_t)gWfWpa.group_index, WF_BMC_WLAN_IDX,
			                             gWfWpa.group, (uint8_t)gWfWpa.group_length,
			                             gWfWpa.group_counter);
		}
		return;
	}
	hakios_net_input_unit(1u, eth, eth_len);
}

static void
connsys_wf_dump_raw_rx(const char *tag, uint32_t ring, const uint8_t *pkt, uint32_t len,
                       uint32_t elen)
{
	bool ht = false;
	uint32_t ofs = (len >= 24u) ? connsys_wf_rxd_payload_ofs(pkt, len, &ht) : 0u;
	const uint8_t *p = (ofs < len) ? (pkt + ofs) : pkt;
	const uint32_t rem = (ofs < len) ? (len - ofs) : 0u;

	printf("connsys: wf[6] %s RX%u len=%u dw=[%08x %08x %08x] ofs=%u ht=%d elen=%u "
	       "p0..15=[%02x %02x %02x %02x %02x %02x %02x %02x | %02x %02x %02x %02x %02x %02x %02x %02x]\n",
	       tag, ring, len,
	       (len >= 4u) ? wf_get_le32(pkt) : 0u,
	       (len >= 8u) ? wf_get_le32(pkt + 4u) : 0u,
	       (len >= 12u) ? wf_get_le32(pkt + 8u) : 0u,
	       ofs, ht ? 1 : 0, elen,
	       (rem > 0u) ? p[0] : 0u, (rem > 1u) ? p[1] : 0u,
	       (rem > 2u) ? p[2] : 0u, (rem > 3u) ? p[3] : 0u,
	       (rem > 4u) ? p[4] : 0u, (rem > 5u) ? p[5] : 0u,
	       (rem > 6u) ? p[6] : 0u, (rem > 7u) ? p[7] : 0u,
	       (rem > 8u) ? p[8] : 0u, (rem > 9u) ? p[9] : 0u,
	       (rem > 10u) ? p[10] : 0u, (rem > 11u) ? p[11] : 0u,
	       (rem > 12u) ? p[12] : 0u, (rem > 13u) ? p[13] : 0u,
	       (rem > 14u) ? p[14] : 0u, (rem > 15u) ? p[15] : 0u);
}

static void
connsys_wf_rx_thread(__unused void *param, __unused wait_result_t wr)
{
	static uint8_t pkt[2048];
	static uint8_t eth[1600];
	static unsigned raw_logged;
	unsigned idle_ticks = 0u, hb_cnt = 0u;
	struct connsys_wf_hif *h = &gWfHif;

	for (;;) {
		if (!h->fw_ready || !gWfJoined || gWfScanning || gWfJoining) {
			idle_ticks = 0u;
			hb_cnt = 0u;
			delay_for_interval(10, NSEC_PER_MSEC);
			continue;
		}
		bool did_work = false;
		int len;

		/* Drain RX0 and RX1 (802.3 Data rings) */
		for (uint32_t r = 0u; r < 2u; r++) {
			for (unsigned k = 0; k < 16u; k++) {
				len = connsys_wf_rx_data_pop_raw(h, r, pkt, sizeof(pkt));
				if (len <= 0) {
					break;
				}
				did_work = true;
				uint32_t elen = connsys_wf_extract_eth(pkt, (uint32_t)len, eth, sizeof(eth));
				if (raw_logged < 16u) {
					raw_logged++;
					connsys_wf_dump_raw_rx("THR", r, pkt, (uint32_t)len, elen);
				}
				if (elen >= 14u) {
					connsys_wf_handle_rx_eth(h, eth, elen);
				}
			}
		}
		/* Drain RX2 (OFLD EAPOL/ARP + Deauth/Disassoc detection) */
		for (unsigned k = 0; k < 16u; k++) {
			len = connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt));
			if (len <= 0) {
				break;
			}
			did_work = true;
			if (len < 24) {
				continue;
			}
			const uint32_t dw0 = wf_get_le32(pkt);
			const uint16_t sw_type = (uint16_t)((dw0 >> 16) & 0xFFFFu);
			if ((sw_type & 0x380Fu) == 0x3801u) {
				bool hdr_tran = false;
				uint32_t ofs = connsys_wf_rxd_payload_ofs(pkt, (uint32_t)len, &hdr_tran);
				if (hdr_tran || (ofs + 32u <= (uint32_t)len && (pkt[ofs] & 0x0Cu) == 0x08u)) {
					uint32_t elen = connsys_wf_extract_eth(pkt, (uint32_t)len, eth, sizeof(eth));
					if (raw_logged < 16u) {
						raw_logged++;
						connsys_wf_dump_raw_rx("THR-OFLD", 2u, pkt, (uint32_t)len, elen);
					}
					if (elen >= 14u) {
						connsys_wf_handle_rx_eth(h, eth, elen);
					}
				} else if (ofs + 26u <= (uint32_t)len &&
				           (pkt[ofs] == 0xC0u || pkt[ofs] == 0xA0u) &&
				           memcmp(pkt + ofs + 16u, gWfJoinedBss.bssid, 6u) == 0) {
					const uint16_t reason = wf_get_le16(pkt + ofs + 24u);
					printf("connsys: wf[6] AP sent %s (reason=%u)\n",
					       (pkt[ofs] == 0xC0u) ? "Deauth" : "Disassoc", reason);
					lck_mtx_lock(&gWfLock);
					gWfJoined = false;
					gWfProtected = false;
					gWfWpaActive = false;
					lck_mtx_unlock(&gWfLock);
					hakios_net_link_state_unit(1u, false);
					hakios_sta_lost(ECONNRESET);
				}
			}
		}
		connsys_wf_rx3_drain(h);
		if (!did_work) {
			delay_for_interval(2, NSEC_PER_MSEC);
			if (++idle_ticks >= 2500u && hb_cnt < 6u) {
				idle_ticks = 0u;
				hb_cnt++;
				printf("connsys: wf[6] HB#%u rx0=%u/%u rx1=%u/%u rx2=%u/%u rx3=%u/%u "
				       "tx0=%u/%u int=0x%08x\n",
				       hb_cnt,
				       connsys_rd32(h->wfdma, 0x508u), connsys_rd32(h->wfdma, 0x50Cu),
				       connsys_rd32(h->wfdma, 0x518u), connsys_rd32(h->wfdma, 0x51Cu),
				       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu),
				       connsys_rd32(h->wfdma, 0x538u), connsys_rd32(h->wfdma, 0x53Cu),
				       connsys_rd32(h->wfdma, 0x308u), connsys_rd32(h->wfdma, 0x30Cu),
				       connsys_rd32(h->wfdma, 0x200u));
			}
		}
	}
}

static int
wf_sta_power(bool on)
{
	gWfHif.powered = on;
	printf("connsys: wf[5] sta power(%d)\n", on ? 1 : 0);
	if (!on && gWfJoined) {
		lck_mtx_lock(&gWfLock);
		gWfJoined = false;
		gWfProtected = false;
		gWfWpaActive = false;
		lck_mtx_unlock(&gWfLock);
		hakios_net_link_state_unit(1u, false);
	}
	return 0;
}

static int
wf_sta_scan(const struct hakios_sta_scan *what)
{
	return connsys_wf_do_scan(&gWfHif, what);
}

static void
wf_sta_heard(void (*each)(const struct hakios_sta_bss *bss, void *context), void *context)
{
	struct hakios_sta_bss snap;

	for (unsigned i = 0u; i < WF_BSS_MAX; i++) {
		bool ok = false;
		lck_mtx_lock(&gWfLock);
		if (i < gWfBssCount) {
			snap = gWfBss[i];
			ok = true;
		}
		lck_mtx_unlock(&gWfLock);
		if (!ok) {
			break;
		}
		each(&snap, context);
	}
}

static bool gWfNeedsBssReset;

/* Full MTK gen4m BSS teardown + reactivation (ais_fsm.c:6267 + nic.c:2261,2325 + cnm_mem.c:767,858).
 * Ensures HW Band (2.4G <-> 5G), PM state, and WTBL[4..5] are completely flushed before next JOIN. */
static void
connsys_wf_reset_bss(struct connsys_wf_hif *h, const uint8_t *old_bssid, bool had_wpa)
{
	(void)connsys_wf_cmd_pm_bss_abort(h);
	if (had_wpa && old_bssid != NULL) {
		(void)connsys_wf_cmd_add_key(h, false, true, old_bssid, 4u, 0u,
		                             WF_AP_WLAN_IDX, NULL, 0u, NULL);
		(void)connsys_wf_cmd_add_key(h, false, false, old_bssid, 4u,
		                             (uint8_t)gWfWpa.group_index, WF_BMC_WLAN_IDX,
		                             NULL, 0u, NULL);
	}
	(void)connsys_wf_cmd_set_bss_info(h, NULL, 1u /* DISCONNECTED */, 0u, 1u, 1u, 1u);
	(void)connsys_wf_cmd_bss_activate(h, false);
	(void)connsys_wf_cmd_remove_sta_record(h, 0u /* STA_REC_CMD_ACTION_STA */, 0u, 0u);
	(void)connsys_wf_cmd_remove_sta_record(h, 1u /* STA_REC_CMD_ACTION_BSS */, 0xFFu /* EXCLUDE_NONE */, 0u);
	delay_for_interval(20, NSEC_PER_MSEC);
	(void)connsys_wf_cmd_bss_activate(h, true);
	delay_for_interval(20, NSEC_PER_MSEC);
	gWfNeedsBssReset = false;
	printf("connsys: wf[6] BSS reset complete (PM_ABORT + DEACT + RM_STA + REACT)\n");
}

static int
wf_sta_leave(void)
{
	struct connsys_wf_hif *h = &gWfHif;
	uint8_t bssid[6];
	bool was_joined, was_wpa;

	lck_mtx_lock(&gWfLock);
	was_joined = gWfJoined;
	was_wpa = gWfWpaActive;
	memcpy(bssid, gWfJoinedBss.bssid, 6u);
	gWfJoined = false;
	gWfProtected = false;
	gWfWpaActive = false;
	lck_mtx_unlock(&gWfLock);

	if (was_joined) {
		uint8_t deauth[26];
		uint8_t lch = 1u, lband = 1u;
		wf_freq_to_ch_band(gWfJoinedBss.frequency, &lch, &lband);
		memset(deauth, 0, sizeof(deauth));
		deauth[0] = 0xC0u; /* Deauthentication */
		memcpy(deauth + 4u, bssid, 6u);
		memcpy(deauth + 10u, h->mac_addr, 6u);
		memcpy(deauth + 16u, bssid, 6u);
		wf_put_le16(deauth + 22u, (uint16_t)((h->mgmt_seq++ & 0x0FFFu) << 4));
		wf_put_le16(deauth + 24u, 3u); /* DEAUTH_LEAVING */
		(void)connsys_wf_send_mgmt_frame(h, deauth, sizeof(deauth), WF_AP_WLAN_IDX,
		                                 lband, 2u, 0u, 0u);
		delay_for_interval(10, NSEC_PER_MSEC);
		connsys_wf_reset_bss(h, bssid, was_wpa);
		hakios_net_link_state_unit(1u, false);
		printf("connsys: wf[6] left BSS %02x:%02x:%02x:%02x:%02x:%02x\n",
		       bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
	}
	return 0;
}

/* Build standard 22-byte WPA2-PSK RSN IE matching AP's group cipher (CCMP or TKIP) */
static uint32_t
wf_build_rsn_ie(const struct hakios_sta_bss *bss, uint8_t out[22])
{
	uint8_t grp_cipher = 4u; /* default CCMP */
	for (uint32_t p = 0; p + 2u <= bss->elements_length; ) {
		const uint8_t tag = bss->elements[p];
		const uint8_t tlen = bss->elements[p + 1u];
		if (p + 2u + tlen > bss->elements_length) {
			break;
		}
		if (tag == 48u && tlen >= 8u &&
		    bss->elements[p + 4u] == 0x00u && bss->elements[p + 5u] == 0x0Fu &&
		    bss->elements[p + 6u] == 0xACu) {
			if (bss->elements[p + 7u] == 2u) {
				grp_cipher = 2u; /* TKIP group cipher */
			}
			break;
		}
		p += 2u + tlen;
	}
	static const uint8_t tmpl[22] = {
		0x30, 0x14,             /* RSN IE, len=20 */
		0x01, 0x00,             /* version=1 */
		0x00, 0x0F, 0xAC, 0x04, /* group cipher */
		0x01, 0x00,             /* pairwise count=1 */
		0x00, 0x0F, 0xAC, 0x04, /* pairwise CCMP */
		0x01, 0x00,             /* AKM count=1 */
		0x00, 0x0F, 0xAC, 0x02, /* AKM PSK */
		0x00, 0x00,             /* RSN capabilities */
	};
	memcpy(out, tmpl, 22u);
	out[7] = grp_cipher;
	return 22u;
}

/* Decode and log RX2 0x3800 firmware events during join (especially EVENT_ID_TX_DONE = 0x0F) */
static void
connsys_wf_log_join_evt(const uint8_t *pkt, uint32_t len, unsigned t_ms)
{
	static const char *const tx_res[] = {
		"SUCCESS", "LIFE_TO", "RTS_ER", "MPDU_ER", "AGE_TO",
		"FLUSHED", "BIP_ER", "UNSPEC_ER", "DP_DRV", "DP_FW",
		"QUE_CLR", "INACT_BSS", "FLUSH_PEND"
	};
	if (len < 36u) {
		return;
	}
	const uint8_t eid = pkt[28];
	const uint8_t seq = pkt[29];
	if (eid == 0x0Fu /* EVENT_ID_TX_DONE */ && len >= 44u) {
		const uint8_t *td = pkt + 36u;
		const uint8_t pid = td[0];
		const uint8_t st  = td[1];
		const uint16_t sn = wf_get_le16(td + 2u);
		const uint8_t widx = td[4];
		const uint8_t cnt  = td[5];
		const uint8_t flg  = td[6];
		const uint8_t flsh = td[7];
		const char *sname = ((size_t)st < (sizeof(tx_res) / sizeof(tx_res[0]))) ? tx_res[st] : "?";
		printf("connsys: wf[6] EVENT_ID_TX_DONE pid=%u status=%u(%s) sn=%u widx=%u "
		       "cnt=%u flag=0x%02x flush=%u (t=%ums)\n",
		       pid, st, sname, sn, widx, cnt, flg, flsh, t_ms);
	} else {
		printf("connsys: wf[6] RX2 evt eid=0x%02x seq=%u ext=0x%02x len=%u (t=%ums)\n",
		       eid, seq, pkt[32], len, t_ms);
	}
}

static int
wf_sta_join(const struct hakios_sta_join *what)
{
	static uint8_t pkt[2048];
	static uint8_t eth[1600];
	struct connsys_wf_hif *h = &gWfHif;
	struct hakios_sta_bss bss;
	bool found = false;
	bool want_bssid = false;
	uint8_t ch = 1u, band = 1u;
	uint8_t ch_tok = 0u;
	uint8_t pmk[32];
	uint32_t rsn_len = 0u;
	bool auth_ok = false, assoc_ok = false;
	uint16_t aid = 1u;
	const bool is_wpa2 = (what->security == HAKIOS_STA_WPA2_PSK);
	int rc = ETIMEDOUT;

	if (!h->fw_ready || !h->powered) {
		return EIO;
	}
	for (unsigned i = 0; i < 6u; i++) {
		if (what->bssid[i] != 0u) {
			want_bssid = true;
		}
	}

	/* 1. Find target BSS from last scan results */
	lck_mtx_lock(&gWfLock);
	for (unsigned i = 0; i < gWfBssCount; i++) {
		bool match = false;
		if (want_bssid) {
			match = (memcmp(gWfBss[i].bssid, what->bssid, 6u) == 0);
		} else {
			match = (gWfBss[i].ssid_length == what->ssid_length &&
			         memcmp(gWfBss[i].ssid, what->ssid, what->ssid_length) == 0);
		}
		if (match && (!found || gWfBss[i].rssi > bss.rssi)) {
			bss = gWfBss[i];
			found = true;
		}
	}
	lck_mtx_unlock(&gWfLock);
	if (!found) {
		printf("connsys: wf[6] join: target SSID len=%u not found in %u scanned BSSes\n",
		       what->ssid_length, gWfBssCount);
		return ENOENT;
	}

	if (gWfJoined) {
		(void)wf_sta_leave();
	}

	wf_freq_to_ch_band(bss.frequency, &ch, &band);
	printf("connsys: wf[6] JOIN start: bssid=%02x:%02x:%02x:%02x:%02x:%02x "
	       "freq=%uMHz(ch=%u band=%u) sec=%d rssi=%d\n",
	       bss.bssid[0], bss.bssid[1], bss.bssid[2], bss.bssid[3], bss.bssid[4], bss.bssid[5],
	       bss.frequency, ch, band, what->security, (int)bss.rssi);

	/* 2. Derive PMK if WPA2-PSK */
	if (is_wpa2) {
		if (what->passphrase_length > 0u) {
			lx_wpa_pmk(what->passphrase, what->passphrase_length,
			           bss.ssid, bss.ssid_length, pmk);
		} else {
			memcpy(pmk, what->pmk, 32u);
		}
		rsn_len = wf_build_rsn_ie(&bss, gWfRsnIe);
	}

	lck_mtx_lock(&gWfLock);
	gWfJoining = true;
	gWfJoinedBss = bss;
	lck_mtx_unlock(&gWfLock);

	/* Drain any stale RX packets before channel grant */
	while (connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt)) > 0) {}
	while (connsys_wf_rx_data_pop_raw(h, 0u, pkt, sizeof(pkt)) > 0) {}
	while (connsys_wf_rx_data_pop_raw(h, 1u, pkt, sizeof(pkt)) > 0) {}

	/* 3. If a previous BSS/STA session existed without a clean reset, flush BSS+WTBL first. */
	if (gWfNeedsBssReset) {
		connsys_wf_reset_bss(h, NULL, false);
	}
	gWfNeedsBssReset = true;
	(void)connsys_wf_cmd_set_bss_info(h, &bss, 1u /* DISCONNECTED */,
	                                  is_wpa2 ? 7u : 0u, is_wpa2 ? 7u : 1u, ch, band);
	ch_tok = ++h->ch_token;
	(void)connsys_wf_cmd_ch_privilege(h, 0u /* REQ */, ch, band, ch_tok);
	{
		bool ch_granted = false;
		for (unsigned t = 0; t < 800u; t += 5u) {
			int len;
			while ((len = connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt))) > 0) {
				if (len >= 36 && ((wf_get_le32(pkt) >> 16) & 0x380Fu) == 0x3800u) {
					if (pkt[28] == 0x10u && len >= 52) {
						const uint8_t *ev = pkt + 36u;
						printf("connsys: wf[6] EVENT_ID_CH_PRIVILEGE bss=%u tok=%u st=%u "
						       "ch=%u band=%u bw=%u dbdc=%u grant=%ums (t=%ums)\n",
						       ev[0], ev[1], ev[2], ev[3], ev[5], ev[6], ev[10],
						       wf_get_le32(ev + 12u), t);
						ch_granted = true;
						break;
					}
					connsys_wf_log_join_evt(pkt, (uint32_t)len, t);
				}
			}
			if (ch_granted) {
				break;
			}
			delay_for_interval(5, NSEC_PER_MSEC);
		}
		if (!ch_granted) {
			printf("connsys: wf[6] CH_PRIVILEGE wait timeout (continuing)\n");
		}
	}

	/* 4. Create AP STA_RECORD (STA_STATE_1 = 0, WIDX=5, 208B) after channel grant */
	(void)connsys_wf_cmd_update_sta_record(h, bss.bssid, 0u /* STA_STATE_1 */, 0u, band);
	delay_for_interval(20, NSEC_PER_MSEC);

	/* 5. 802.11 Open Authentication (up to 4 attempts; probes ALTX / PKT_FMT=1 if standard TX gets no reply) */
	uint32_t mgmt_fmt = 2u; /* TXD_PKT_FORMAT_COMMAND */
	uint32_t mgmt_q   = 1u; /* MCU_Q1_INDEX: vendor MMPDU uses TC4 -> MCU_Q1 */
	uint8_t  tx_pid   = 1u;
	for (unsigned attempt = 0; attempt < 4u && !auth_ok; attempt++) {
		uint8_t auth[30];
		unsigned rx_3801 = 0u, rx_bssid_bcn = 0u;
		uint32_t cur_fmt = (attempt == 3u) ? 1u : 2u;
		uint32_t cur_q   = (attempt == 2u) ? 16u /* MAC_TXQ_ALTX_0_INDEX */ : mgmt_q;

		memset(auth, 0, sizeof(auth));
		auth[0] = 0xB0u; /* Authentication */
		memcpy(auth + 4u, bss.bssid, 6u);
		memcpy(auth + 10u, h->mac_addr, 6u);
		memcpy(auth + 16u, bss.bssid, 6u);
		wf_put_le16(auth + 22u, (uint16_t)((h->mgmt_seq++ & 0x0FFFu) << 4));
		wf_put_le16(auth + 24u, 0u); /* Open System */
		wf_put_le16(auth + 26u, 1u); /* Auth Seq 1 */
		wf_put_le16(auth + 28u, 0u); /* Status 0 */
		(void)connsys_wf_send_mgmt_frame(h, auth, sizeof(auth), WF_AP_WLAN_IDX,
		                                 band, cur_fmt, cur_q, tx_pid++);

		for (unsigned t = 0; t < 500u && !auth_ok; t += 5u) {
			int len;
			while ((len = connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt))) > 0) {
				if (len < 24) {
					continue;
				}
				const uint16_t sw = (uint16_t)((wf_get_le32(pkt) >> 16) & 0x380Fu);
				if (sw == 0x3800u) {
					connsys_wf_log_join_evt(pkt, (uint32_t)len, t);
					continue;
				}
				if (sw != 0x3801u) {
					continue;
				}
				rx_3801++;
				uint32_t ofs = connsys_wf_rxd_payload_ofs(pkt, (uint32_t)len, NULL);
				if (ofs + 24u <= (uint32_t)len &&
				    memcmp(pkt + ofs + 16u, bss.bssid, 6u) == 0) {
					if (pkt[ofs] == 0x80u) {
						rx_bssid_bcn++;
					} else if (ofs + 30u <= (uint32_t)len && pkt[ofs] == 0xB0u) {
						uint16_t aseq = wf_get_le16(pkt + ofs + 26u);
						uint16_t ast  = wf_get_le16(pkt + ofs + 28u);
						printf("connsys: wf[6] Auth Resp: seq=%u status=%u (fmt=%u q=%u t=%ums)\n",
						       aseq, ast, cur_fmt, cur_q, t);
						if (aseq == 2u && ast == 0u) {
							mgmt_fmt = cur_fmt;
							mgmt_q   = cur_q;
							auth_ok = true;
							break;
						}
						rc = EACCES;
						goto fail;
					} else {
						printf("connsys: wf[6] Auth wait RX from target fc=0x%04x len=%u (t=%ums)\n",
						       wf_get_le16(pkt + ofs), (uint32_t)len - ofs, t);
					}
				}
			}
			delay_for_interval(5, NSEC_PER_MSEC);
		}
		if (!auth_ok) {
			printf("connsys: wf[6] Auth #%u wait done: rx_3801=%u target_bcn=%u\n",
			       attempt + 1u, rx_3801, rx_bssid_bcn);
		}
	}
	if (!auth_ok) {
		printf("connsys: wf[6] Auth timeout!\n");
		rc = ETIMEDOUT;
		goto fail;
	}

	/* 6. 802.11 Association Request (up to 3 attempts) */
	for (unsigned attempt = 0; attempt < 3u && !assoc_ok; attempt++) {
		uint8_t assoc[128];
		uint32_t pos = 0u;
		uint16_t cap = (uint16_t)(0x0001u | (bss.capability & 0x0420u) | (is_wpa2 ? 0x0010u : 0u));

		memset(assoc, 0, sizeof(assoc));
		assoc[0] = 0x00u; /* Association Request */
		memcpy(assoc + 4u, bss.bssid, 6u);
		memcpy(assoc + 10u, h->mac_addr, 6u);
		memcpy(assoc + 16u, bss.bssid, 6u);
		wf_put_le16(assoc + 22u, (uint16_t)((h->mgmt_seq++ & 0x0FFFu) << 4));
		wf_put_le16(assoc + 24u, cap);
		wf_put_le16(assoc + 26u, 10u); /* Listen Interval */
		pos = 28u;
		/* IE 0: SSID */
		assoc[pos++] = 0u;
		assoc[pos++] = bss.ssid_length;
		if (bss.ssid_length > 0u) {
			memcpy(assoc + pos, bss.ssid, bss.ssid_length);
			pos += bss.ssid_length;
		}
		/* IE 1: Supported Rates (+ IE 50 Extended Rates on 2.4G) */
		if (band == 2u) {
			static const uint8_t r5[8] = { 0x8C, 0x12, 0x98, 0x24, 0xB0, 0x48, 0x60, 0x6C };
			assoc[pos++] = 1u; assoc[pos++] = 8u;
			memcpy(assoc + pos, r5, 8u); pos += 8u;
		} else {
			static const uint8_t r2[8] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };
			static const uint8_t e2[4] = { 0x30, 0x48, 0x60, 0x6C };
			assoc[pos++] = 1u; assoc[pos++] = 8u;
			memcpy(assoc + pos, r2, 8u); pos += 8u;
			assoc[pos++] = 50u; assoc[pos++] = 4u;
			memcpy(assoc + pos, e2, 4u); pos += 4u;
		}
		/* IE 48: RSN (WPA2-PSK) */
		if (is_wpa2 && rsn_len > 0u) {
			memcpy(assoc + pos, gWfRsnIe, rsn_len);
			pos += rsn_len;
		}
		(void)connsys_wf_send_mgmt_frame(h, assoc, pos, WF_AP_WLAN_IDX,
		                                 band, mgmt_fmt, mgmt_q, tx_pid++);

		for (unsigned t = 0; t < 500u && !assoc_ok; t += 5u) {
			int len;
			while ((len = connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt))) > 0) {
				if (len < 24) {
					continue;
				}
				const uint16_t sw = (uint16_t)((wf_get_le32(pkt) >> 16) & 0x380Fu);
				if (sw == 0x3800u) {
					connsys_wf_log_join_evt(pkt, (uint32_t)len, t);
					continue;
				}
				if (sw != 0x3801u) {
					continue;
				}
				uint32_t ofs = connsys_wf_rxd_payload_ofs(pkt, (uint32_t)len, NULL);
				if (ofs + 30u <= (uint32_t)len && pkt[ofs] == 0x10u &&
				    memcmp(pkt + ofs + 16u, bss.bssid, 6u) == 0) {
					uint16_t st = wf_get_le16(pkt + ofs + 26u);
					aid = wf_get_le16(pkt + ofs + 28u) & 0x3FFFu;
					printf("connsys: wf[6] Assoc Resp: status=%u aid=%u (t=%ums)\n", st, aid, t);
					if (st == 0u) {
						assoc_ok = true;
						break;
					}
					rc = EACCES;
					goto fail;
				}
			}
			delay_for_interval(5, NSEC_PER_MSEC);
		}
	}
	if (!assoc_ok) {
		printf("connsys: wf[6] Assoc timeout!\n");
		rc = ETIMEDOUT;
		goto fail;
	}

	/* 7. Commit STA_STATE_3 + MEDIA_STATE_CONNECTED + CAM (Active) power mode.
	 * Keep CH_PRIVILEGE held and defer PM_BSS_CONNECTED until AFTER 4-Way Handshake
	 * so MT6637 stays awake and locked on the AP's channel for EAPOL M1..M4! */
	(void)connsys_wf_cmd_update_sta_record(h, bss.bssid, 2u /* STA_STATE_3 */, aid, band);
	(void)connsys_wf_cmd_set_bss_info(h, &bss, 0u /* CONNECTED */,
	                                  is_wpa2 ? 7u : 0u, is_wpa2 ? 7u : 1u, ch, band);
	(void)connsys_wf_cmd_power_save_mode(h, 0u /* CAM Active */);
	delay_for_interval(15, NSEC_PER_MSEC);

	/* 8. WPA2-PSK 4-Way Handshake (if WPA2-PSK) */
	if (is_wpa2) {
		bool keys_ok = false;
		unsigned raw_eapol_dbg = 0u, rx2_bcn_cnt = 0u;
		memset(&gWfWpa, 0, sizeof(gWfWpa));
		memcpy(gWfWpa.pmk, pmk, 32u);
		memcpy(gWfWpa.own, h->mac_addr, 6u);
		memcpy(gWfWpa.peer, bss.bssid, 6u);
		read_random(gWfWpa.own_nonce, (u_int)sizeof(gWfWpa.own_nonce));
		gWfWpa.rsn = gWfRsnIe;
		gWfWpa.rsn_length = rsn_len;

		printf("connsys: wf[6] waiting for WPA2-PSK 4-Way EAPOL M1/M3...\n");
		for (unsigned t = 0; t < 5000u && !keys_ok; t += 5u) {
			/* Check RX0, RX1, and RX2 (OFLD EAPOL can arrive on RX2!) */
			for (uint32_t ring = 0u; ring < 3u && !keys_ok; ring++) {
				int len;
				for (unsigned k = 0; k < 8u && !keys_ok; k++) {
					len = (ring < 2u)
					      ? connsys_wf_rx_data_pop_raw(h, ring, pkt, sizeof(pkt))
					      : connsys_wf_rx2_pop_raw(h, pkt, sizeof(pkt));
					if (len <= 0) {
						break;
					}
					if (ring == 2u) {
						const uint16_t sw = (uint16_t)((wf_get_le32(pkt) >> 16) & 0x380Fu);
						if (sw == 0x3800u) {
							connsys_wf_log_join_evt(pkt, (uint32_t)len, t);
							continue;
						}
						if (sw != 0x3801u) {
							if (raw_eapol_dbg < 16u) {
								raw_eapol_dbg++;
								connsys_wf_dump_raw_rx("4W-SW", ring, pkt, (uint32_t)len, 0u);
							}
							continue;
						}
					}
					uint32_t elen = connsys_wf_extract_eth(pkt, (uint32_t)len, eth, sizeof(eth));
					if (ring < 2u || elen >= 14u) {
						if (raw_eapol_dbg < 16u) {
							raw_eapol_dbg++;
							connsys_wf_dump_raw_rx("4W-DATA", ring, pkt, (uint32_t)len, elen);
						}
					} else if (ring == 2u) {
						uint32_t ofs = connsys_wf_rxd_payload_ofs(pkt, (uint32_t)len, NULL);
						if (ofs < (uint32_t)len && pkt[ofs] == 0x80u) {
							rx2_bcn_cnt++;
						} else if (raw_eapol_dbg < 16u) {
							raw_eapol_dbg++;
							connsys_wf_dump_raw_rx("4W-RX2", ring, pkt, (uint32_t)len, 0u);
						}
					}
					if (elen < 14u) {
						continue;
					}
					const uint16_t et = ((uint16_t)eth[12] << 8) | eth[13];
					if (et != 0x888Eu) {
						continue;
					}
					uint8_t reply[LX_WPA_REPLY_MOST];
					unsigned rlen = 0u;
					const char *why = NULL;
					int r = lx_wpa_message(&gWfWpa, eth + 14u, elen - 14u,
					                       reply, &rlen, &why);
					printf("connsys: wf[6] EAPOL RX on RX%u len=%u -> lx_wpa=%d rlen=%u (%s)\n",
					       ring, elen - 14u, r, rlen, why ? why : "ok");
					if (r == LX_WPA_ANSWER || r == LX_WPA_KEYS) {
						uint8_t frame[14 + LX_WPA_REPLY_MOST];
						memcpy(frame + 0u, bss.bssid, 6u);
						memcpy(frame + 6u, h->mac_addr, 6u);
						frame[12] = 0x88u; frame[13] = 0x8Eu;
						memcpy(frame + 14u, reply, rlen);
						(void)connsys_wf_send_data_frame(h, frame, 14u + rlen, false);
						if (r == LX_WPA_KEYS) {
							keys_ok = true;
							break;
						}
					} else if (r == LX_WPA_BAD) {
						rc = EACCES;
						goto fail;
					}
				}
			}
			connsys_wf_rx3_drain(h);
			delay_for_interval(5, NSEC_PER_MSEC);
		}
		if (!keys_ok) {
			printf("connsys: wf[6] WPA2 4-way handshake timeout! "
			       "rx0=%u/%u rx1=%u/%u rx2=%u/%u rx3=%u/%u tx0=%u/%u bcn=%u int=0x%08x\n",
			       connsys_rd32(h->wfdma, 0x508u), connsys_rd32(h->wfdma, 0x50Cu),
			       connsys_rd32(h->wfdma, 0x518u), connsys_rd32(h->wfdma, 0x51Cu),
			       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu),
			       connsys_rd32(h->wfdma, 0x538u), connsys_rd32(h->wfdma, 0x53Cu),
			       connsys_rd32(h->wfdma, 0x308u), connsys_rd32(h->wfdma, 0x30Cu),
			       rx2_bcn_cnt, connsys_rd32(h->wfdma, 0x200u));
			rc = EACCES;
			goto fail;
		}
		/* Let M4 finish transmitting unencrypted before installing PTK/GTK! */
		delay_for_interval(30, NSEC_PER_MSEC);
		(void)connsys_wf_cmd_add_key(h, true, true, bss.bssid, 4u /* CCMP */, 0u,
		                             WF_AP_WLAN_IDX, gWfWpa.pairwise, 16u, NULL);
		if (gWfWpa.group_length > 0u) {
			uint8_t galg = (gWfWpa.group_length == 32u) ? 2u : 4u;
			(void)connsys_wf_cmd_add_key(h, true, false, gWfJoinedBss.bssid, galg,
			                             (uint8_t)gWfWpa.group_index, WF_BMC_WLAN_IDX,
			                             gWfWpa.group, (uint8_t)gWfWpa.group_length,
			                             gWfWpa.group_counter);
		}
		(void)connsys_wf_cmd_set_bss_info(h, &bss, 0u /* CONNECTED */,
		                                  7u /* WPA2_PSK */, 6u /* ENC3_ENABLED */, ch, band);
		gWfWpaActive = true;
	} else {
		gWfWpaActive = false;
	}

	/* Now commit PM_BSS_CONNECTED and release join CH_PRIVILEGE */
	(void)connsys_wf_cmd_pm_bss_connected(h, aid, bss.beacon_interval);
	(void)connsys_wf_cmd_ch_privilege(h, 1u /* ABORT */, ch, band, ch_tok);
	(void)connsys_wf_cmd_power_save_mode(h, 0u /* CAM Active */);

	/* 9. Mark link UP + start background RX data thread! */
	lck_mtx_lock(&gWfLock);
	gWfJoining = false;
	gWfJoined = true;
	gWfProtected = is_wpa2;
	gWfJoinedBss = bss;
	lck_mtx_unlock(&gWfLock);

	if (!gWfRxThreadStarted) {
		thread_t rx_thr;
		if (kernel_thread_start(connsys_wf_rx_thread, NULL, &rx_thr) == KERN_SUCCESS) {
			thread_deallocate(rx_thr);
			gWfRxThreadStarted = true;
			printf("connsys: wf[6] background RX data thread started!\n");
		}
	}
	hakios_net_link_state_unit(1u, true);
	printf("connsys: wf[6] JOIN COMPLETE! en1 LINK UP (aid=%u wpa2=%d)\n",
	       aid, is_wpa2 ? 1 : 0);

	/* TX0 data-path self-test: send 1 harmless broadcast ARP probe and check TX0/RX3 DMA */
	{
		uint8_t arp[42];
		memset(arp, 0, sizeof(arp));
		memset(arp + 0u, 0xFF, 6u);
		memcpy(arp + 6u, h->mac_addr, 6u);
		arp[12] = 0x08u; arp[13] = 0x06u; /* ARP */
		arp[15] = 1u; arp[16] = 0x08u; arp[18] = 6u; arp[19] = 4u; arp[21] = 1u;
		memcpy(arp + 22u, h->mac_addr, 6u);
		(void)connsys_wf_send_data_frame(h, arp, (uint32_t)sizeof(arp), is_wpa2);
		delay_for_interval(25, NSEC_PER_MSEC);
		printf("connsys: wf[6] TX0 probe: tx0=%u/%u rx3=%u/%u rx0=%u/%u rx1=%u/%u rx2=%u/%u\n",
		       connsys_rd32(h->wfdma, 0x308u), connsys_rd32(h->wfdma, 0x30Cu),
		       connsys_rd32(h->wfdma, 0x538u), connsys_rd32(h->wfdma, 0x53Cu),
		       connsys_rd32(h->wfdma, 0x508u), connsys_rd32(h->wfdma, 0x50Cu),
		       connsys_rd32(h->wfdma, 0x518u), connsys_rd32(h->wfdma, 0x51Cu),
		       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu));
	}
	return 0;

fail:
	(void)connsys_wf_cmd_ch_privilege(h, 1u /* ABORT */, ch, band, ch_tok);
	connsys_wf_reset_bss(h, bss.bssid, gWfWpaActive);
	lck_mtx_lock(&gWfLock);
	gWfJoining = false;
	gWfJoined = false;
	gWfProtected = false;
	gWfWpaActive = false;
	lck_mtx_unlock(&gWfLock);
	return rc;
}

static void
wf_sta_state(struct hakios_sta_state *state)
{
	memset(state, 0, sizeof(*state));
	lck_mtx_lock(&gWfLock);
	if (!gWfHif.fw_ready || !gWfHif.powered) {
		state->phase = HAKIOS_STA_OFF;
	} else if (gWfJoined) {
		state->phase = HAKIOS_STA_JOINED;
		state->bss = gWfJoinedBss;
	} else if (gWfJoining) {
		state->phase = HAKIOS_STA_JOINING;
		state->bss = gWfJoinedBss;
	} else if (gWfScanning) {
		state->phase = HAKIOS_STA_SCANNING;
	} else {
		state->phase = HAKIOS_STA_IDLE;
	}
	lck_mtx_unlock(&gWfLock);
}

static unsigned
wf_sta_channels(struct hakios_sta_channel *channels, unsigned most)
{
	static const uint16_t freqs[] = {
		2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,
		5180, 5200, 5220, 5240, 5745, 5765, 5785, 5805, 5825,
	};
	unsigned n = (unsigned)(sizeof(freqs) / sizeof(freqs[0]));
	if (n > most) {
		n = most;
	}
	for (unsigned i = 0u; i < n; i++) {
		channels[i].frequency = freqs[i];
		channels[i].flags = 0u;
	}
	return n;
}

static bool
wf_net_transmit(mbuf_t packet, size_t length)
{
	bool ok;

	if (!gWfJoined || gWfScanning || gWfJoining || length < 14u || length > sizeof(gWfNetTxBuf)) {
		return false;
	}
	lck_mtx_lock(&gWfTx0Lock);
	if (mbuf_copydata(packet, 0, length, gWfNetTxBuf) != 0) {
		lck_mtx_unlock(&gWfTx0Lock);
		return false;
	}
	ok = connsys_wf_send_data_frame_locked(&gWfHif, gWfNetTxBuf, (uint32_t)length, gWfProtected);
	lck_mtx_unlock(&gWfTx0Lock);
	return ok;
}

static struct hakios_net_link gWfNetLink = {
	.name     = "mt6637-wifi",
	.unit     = 1,    /* en1: keep en0 free for usb-ecm! */
	.wireless = true,
	.up       = false,
	.transmit = wf_net_transmit,
	.poll     = NULL,
};

static struct hakios_sta_ops gWfStaOps = {
	.power    = wf_sta_power,
	.scan     = wf_sta_scan,
	.heard    = wf_sta_heard,
	.join     = wf_sta_join,
	.leave    = wf_sta_leave,
	.state    = wf_sta_state,
	.channels = wf_sta_channels,
};

static void
connsys_wf_send_domain_info(struct connsys_wf_hif *h, bool single_sku)
{
	if (single_sku) {
		/* CMD_SET_DOMAIN_INFO_V2 (wsys_cmd_handler_fw.h:2219) */
		static const uint16_t ch2g[13] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
		static const uint16_t ch5g[9]  = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };
		uint8_t buf[12 + 22 * 8];
		uint32_t off = 12u;

		memset(buf, 0, sizeof(buf));
		/* Country "CN": rlmDomainAlpha2ToU32 packs alpha2[0] into the low byte
		 * (little-endian ASCII), so 'C' (0x43) goes first and 'N' (0x4E) next:
		 * 0x00004E43. The earlier code wrote 'N','C' = 0x0000434E = "NC",
		 * which is not a country and leaves the 5G subband outside the
		 * regulatory domain. */
		buf[0] = (uint8_t)'C';
		buf[1] = (uint8_t)'N';
		buf[4] = 1u;  /* uc2G4Bandwidth = CONFIG_BW_20_40M */
		buf[5] = 1u;  /* uc5GBandwidth  = CONFIG_BW_20_40M */
		buf[8] = 13u; /* u1ActiveChNum2g */
		buf[9] = 9u;  /* u1ActiveChNum5g */
		for (unsigned i = 0; i < 13u; i++, off += 8u) {
			buf[off + 0u] = (uint8_t)(ch2g[i] & 0xFFu);
			buf[off + 1u] = (uint8_t)(ch2g[i] >> 8);
		}
		for (unsigned i = 0; i < 9u; i++, off += 8u) {
			buf[off + 0u] = (uint8_t)(ch5g[i] & 0xFFu);
			buf[off + 1u] = (uint8_t)(ch5g[i] >> 8);
		}
		(void)connsys_wf_send_wifi_cmd(h, 0x0Fu /* CMD_ID_SET_DOMAIN_INFO */, 0u, true,
		                               buf, (uint32_t)sizeof(buf));
	} else {
		/* CMD_SET_DOMAIN_INFO V1 (nic_cmd_event.h:2078, MAX_SUBBAND_NUM=6) */
		uint8_t buf[4 + 6 * 8 + 4];
		memset(buf, 0, sizeof(buf));
		/* Country "CN": rlmDomainAlpha2ToU32 packs alpha2[0] into the low byte
		 * (little-endian ASCII), so 'C' (0x43) goes first and 'N' (0x4E) next:
		 * 0x00004E43. The earlier code wrote 'N','C' = 0x0000434E = "NC",
		 * which is not a country and leaves the 5G subband outside the
		 * regulatory domain. */
		buf[0] = (uint8_t)'C';
		buf[1] = (uint8_t)'N';
		/* Subband 0: 2.4G ch 1..13 */
		buf[4 + 0] = 81u; buf[4 + 1] = 1u; buf[4 + 2] = 1u; buf[4 + 3] = 1u;  buf[4 + 4] = 13u;
		/* Subband 1: 5G ch 36..48 */
		buf[12 + 0] = 115u; buf[12 + 1] = 2u; buf[12 + 2] = 4u; buf[12 + 3] = 36u; buf[12 + 4] = 4u;
		/* Subband 2: 5G ch 149..165 */
		buf[20 + 0] = 125u; buf[20 + 1] = 2u; buf[20 + 2] = 4u; buf[20 + 3] = 149u; buf[20 + 4] = 5u;
		buf[52] = 1u; /* uc2G4Bandwidth */
		buf[53] = 1u; /* uc5GBandwidth */
		(void)connsys_wf_send_wifi_cmd(h, 0x0Fu /* CMD_ID_SET_DOMAIN_INFO */, 0u, true,
		                               buf, (uint32_t)sizeof(buf));
	}
}

static void
connsys_wf_post_start_init(struct connsys_wf_hif *h)
{
	static uint8_t evt[2048];
	uint8_t basic_cfg[12];
	uint8_t bss_act[12];
	bool cap_ok = false;
	bool single_sku = false;

	/* Default fallback MAC (factory Xiaomi OUI derived from BD_ADDR bc:61:93:b5:10:93) */
	h->mac_addr[0] = 0xBCu; h->mac_addr[1] = 0x61u; h->mac_addr[2] = 0x93u;
	h->mac_addr[3] = 0xB5u; h->mac_addr[4] = 0x10u; h->mac_addr[5] = 0x92u;
	h->powered = true;

	/* Drain any leftover INIT/boot events from RX2 before sending post-start commands */
	for (unsigned i = 0; i < 8u; i++) {
		int len = connsys_wf_rx2_pop_raw(h, evt, sizeof(evt));
		if (len <= 0) {
			break;
		}
		printf("connsys: wf[5] drained boot RX2 len=%d eid=0x%02x seq=%u\n",
		       len, (len > 28) ? evt[28] : 0u, (len > 29) ? evt[29] : 0u);
	}

	/* wf[5.1]: CMD_ID_GET_NIC_CAPABILITY_V2 (0x8A, query -> EVENT_ID_NIC_CAPABILITY_V2 = 0xEC)
	 * soc7_0.c:686 sets .isNicCapV1 = FALSE; V2 returns TLV elements starting at evt + 36. */
	if (connsys_wf_send_wifi_cmd(h, 0x8Au, 0u, false, NULL, 0u)) {
		for (unsigned t = 0u; t < 1500u; t += 5u) {
			int len = connsys_wf_rx2_pop_raw(h, evt, sizeof(evt));
			if (len >= 36) {
				const uint8_t eid = evt[28];
				const uint8_t seq = evt[29];
				printf("connsys: wf[5] RX2 capv2-wait eid=0x%02x seq=%u len=%d\n", eid, seq, len);
				if (eid == 0xECu && len >= 40) {
					const uint8_t *p = evt + 36;
					const uint32_t plen = (uint32_t)(len - 36);
					const uint16_t n_elem = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
					uint32_t off = 4u;
					printf("connsys: wf[5] NIC_CAPABILITY_V2: elements=%u payload=%uB\n",
					       n_elem, plen);
					for (uint16_t e = 0; e < n_elem && off + 8u <= plen; e++) {
						const uint32_t tag = (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) |
						                     ((uint32_t)p[off + 2] << 16) | ((uint32_t)p[off + 3] << 24);
						const uint32_t blen = (uint32_t)p[off + 4] | ((uint32_t)p[off + 5] << 8) |
						                      ((uint32_t)p[off + 6] << 16) | ((uint32_t)p[off + 7] << 24);
						const uint8_t *b = p + off + 8u;
						if (off + 8u + blen > plen) {
							break;
						}
						if (tag == 0x03u) { /* TAG_CAP_SINGLE_SKU: presence enables V2 domain info */
							single_sku = true;
							printf("connsys: wf[5] CAP_V2 SINGLE_SKU present (len=%u b0=0x%02x)\n",
							       blen, (blen >= 1u) ? b[0] : 0u);
						} else if (tag == 0x05u && blen >= 16u) { /* TAG_CAP_HW_VERSION */
							const uint16_t prod = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
							const uint32_t top = (uint32_t)b[12] | ((uint32_t)b[13] << 8) |
							                     ((uint32_t)b[14] << 16) | ((uint32_t)b[15] << 24);
							printf("connsys: wf[5] CAP_V2 HW: prod=0x%04x eco=0x%02x top_ip=0x%08x\n",
							       prod, b[2], top);
						} else if (tag == 0x06u && blen >= 24u) { /* TAG_CAP_SW_VERSION */
							const uint16_t fwv = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
							const uint16_t bld = (uint16_t)b[2] | ((uint16_t)b[3] << 8);
							char dcode[17];
							memcpy(dcode, b + 8, 16);
							dcode[16] = '\0';
							printf("connsys: wf[5] CAP_V2 SW: fw=0x%04x build=%u branch=%.4s date=%.16s\n",
							       fwv, bld, (const char *)(b + 4), dcode);
						} else if (tag == 0x07u && blen >= 6u) { /* TAG_CAP_MAC_ADDR */
							printf("connsys: wf[5] CAP_V2 MAC: %02x:%02x:%02x:%02x:%02x:%02x\n",
							       b[0], b[1], b[2], b[3], b[4], b[5]);
							if ((b[0] & 1u) == 0u &&
							    (b[0] | b[1] | b[2] | b[3] | b[4] | b[5]) != 0u) {
								memcpy(h->mac_addr, b, 6u);
							}
						} else if (tag == 0x14u && blen >= 4u) { /* TAG_CAP_HW_ADIE_VERSION */
							const uint16_t aid = (uint16_t)b[0] | ((uint16_t)b[1] << 8);
							const uint16_t aeco = (uint16_t)b[2] | ((uint16_t)b[3] << 8);
							printf("connsys: wf[5] CAP_V2 ADIE: id=0x%04x eco=0x%04x\n", aid, aeco);
						}
						off += 8u + blen;
					}
					cap_ok = true;
					break;
				}
			}
			delay_for_interval(5, NSEC_PER_MSEC);
		}
	}
	if (!cap_ok) {
		printf("connsys: wf[5] GET_NIC_CAPABILITY_V2 timeout (using fallback MAC)\n");
	}

	/* wf[5.2]: CMD_ID_BASIC_CONFIG (0x02, set) */
	memset(basic_cfg, 0, sizeof(basic_cfg));
	(void)connsys_wf_send_wifi_cmd(h, 0x02u, 0u, true, basic_cfg, (uint32_t)sizeof(basic_cfg));
	delay_for_interval(20, NSEC_PER_MSEC);

	/* wf[5.3]: CMD_ID_SET_DOMAIN_INFO (0x0F, set) -> unlock 2.4G ch 1..13 + 5G non-DFS */
	connsys_wf_send_domain_info(h, single_sku);
	delay_for_interval(20, NSEC_PER_MSEC);

	/* wf[5.4]: CMD_ID_BSS_ACTIVATE_CTRL (0x11, set) -> activate AIS BSS 0 with our MAC */
	memset(bss_act, 0, sizeof(bss_act));
	bss_act[0] = 0u; /* ucBssIndex = 0 */
	bss_act[1] = 1u; /* ucActive = 1 */
	bss_act[2] = 0u; /* ucNetworkType = NETWORK_TYPE_AIS (0) */
	bss_act[3] = 0u; /* ucOwnMacAddrIndex = 0 */
	memcpy(bss_act + 4, h->mac_addr, 6u);
	bss_act[10] = WF_BMC_WLAN_IDX; /* ucBMCWlanIndex = 4 (WTBL BMC/GTK entry) */
	bss_act[11] = 0u;    /* ucMldLinkIdx = 0 */
	(void)connsys_wf_send_wifi_cmd(h, 0x11u, 0u, true, bss_act, (uint32_t)sizeof(bss_act));
	delay_for_interval(30, NSEC_PER_MSEC);

	/* wf[5.5]: Boot-time OTA 2.4G+5G scan self-test (draining RX2 SW_FRAME + RX0/RX1) */
	(void)connsys_wf_do_scan(h, NULL);

	/* wf[5.6]: Attach en1 (HakiosWLANStart + Apple80211) + hakios_sta_attach */
	memcpy(gWfNetLink.address, h->mac_addr, 6u);
	memcpy(gWfStaOps.address, h->mac_addr, 6u);
	if (hakios_net_attach(&gWfNetLink)) {
		printf("connsys: wf[5] en1 attached (MAC=%02x:%02x:%02x:%02x:%02x:%02x) + HakiosWLAN started!\n",
		       h->mac_addr[0], h->mac_addr[1], h->mac_addr[2],
		       h->mac_addr[3], h->mac_addr[4], h->mac_addr[5]);
	} else {
		printf("connsys: wf[5] hakios_net_attach(en1) FAILED\n");
	}
	hakios_sta_attach(&gWfStaOps);
	printf("connsys: wf[5] hakios_sta_attach() READY for iOS wifid!\n");
}
#endif /* !HAKIOS_HOST_TEST */

static int
connsys_wf_ram_download(struct hakios_connsys_state *st, vm_offset_t host_csr)
{
	struct connsys_wf_hif *h = &gWfHif;
	uint32_t cmd_ring = 15u;
	uint32_t acc_body[3];
	uint32_t sync_val = 0u;
	bool fw_ready = false;

	memset(h, 0, sizeof(*h));
	h->host_csr = host_csr;
	h->wfdma    = ml_io_map((vm_offset_t)WF_WFDMA_HOST_DMA0_PHYS, (vm_size_t)WF_WFDMA_HOST_DMA0_SIZE);
	h->dmashdl  = ml_io_map((vm_offset_t)WF_HIF_DMASHDL_PHYS,     (vm_size_t)WF_HIF_DMASHDL_SIZE);
	h->wf_bus   = ml_io_map((vm_offset_t)WF_MCU_BUS_CR_PHYS,      (vm_size_t)WF_MCU_BUS_CR_SIZE);
	h->wf_remap = ml_io_map((vm_offset_t)WF_AP2WF_REMAP1_WIN_PHYS,(vm_size_t)WF_AP2WF_REMAP1_WIN_SIZE);
	h->dbg_ctl  = ml_io_map((vm_offset_t)WF_CONN_DBG_CTL_PHYS,    (vm_size_t)WF_CONN_DBG_CTL_SIZE);
	h->hif_dram = ml_io_map((vm_offset_t)WF_HIF_DRAM_PHYS,        (vm_size_t)WF_HIF_DRAM_SIZE);
	if (!h->wfdma || !h->dmashdl || !h->wf_bus || !h->wf_remap || !h->dbg_ctl || !h->hif_dram || !st->wf_emi) {
		printf("connsys: wf[4] map failed\n");
		return -1;
	}

	/* Step wf[4.1]: Exact soc7_0 WFDMA + DMASHDL init (DRV_OWN already active!) */
	connsys_wf_wfdma_init(h);

	/* Step wf[4.2]: Probe INIT_CMD_ID_ACCESS_REG(0x03) on TX15 (auto fallback TX16) */
	acc_body[0] = 0u;          /* ucSetQuery = 0 (query) */
	acc_body[1] = 0x88000000u; /* CONNAC2X_TOP_HVR */
	acc_body[2] = 0u;
	if (!connsys_wf_send_init_cmd(h, 15u, 0x03u, acc_body, sizeof(acc_body))) {
		printf("connsys: wf[4] TX15 did not advance, probing TX16...\n");
		if (connsys_wf_send_init_cmd(h, 16u, 0x03u, acc_body, sizeof(acc_body))) {
			cmd_ring = 16u;
		}
	}
	(void)connsys_wf_poll_rx_evt(h, "TOP_HVR", 500u);

	acc_body[1] = 0x88000004u; /* CONNAC2X_TOP_FVR */
	(void)connsys_wf_send_init_cmd(h, cmd_ring, 0x03u, acc_body, sizeof(acc_body));
	(void)connsys_wf_poll_rx_evt(h, "TOP_FVR", 300u);

	/* Step wf[4.3]: Send real 444B xaga NVRAM+FEM+LAA PHY_ACTION TLV (cid=0x08) */
	(void)connsys_wf_send_init_cmd(h, cmd_ring, 0x08u, wf_fw_phy_tlv_words, WF_FW_PHY_TLV_LEN);
	(void)connsys_wf_poll_rx_evt(h, "PHY_TLV", 500u);

	/* Step wf[4.4]: Dynamic Memory Map download of WIFI_RAM_CODE_soc7_0_1b_t_1.bin */
	for (uint32_t r = 0; r < WF_FW_RAM_REGION_NUM; r++) {
		const uint32_t foff  = wf_fw_ram_regions[r].file_off;
		const uint32_t daddr = wf_fw_ram_regions[r].dest_addr;
		const uint32_t blen  = wf_fw_ram_regions[r].byte_len;
		const uint8_t  feat  = wf_fw_ram_regions[r].feature_set;
		const uint32_t wbase = foff / 4u;
		const uint32_t wcnt  = blen / 4u;

		if ((feat & 0x40u) != 0u) {
			printf("connsys: wf[4] RAM region[%u] feat=0x%02x len=0x%x -> skip (NOT_DL)\n",
			       r, feat, blen);
			continue;
		}
		if ((feat & 0x80u) != 0u) {
			const uint32_t emi_ofs = daddr & 0x00FFFFFFu;
			const uint32_t rel_ofs = emi_ofs - WF_FW_ROM_EMI_OFFSET;
			if (emi_ofs < WF_FW_ROM_EMI_OFFSET || rel_ofs + blen > WF_EMI_MAP_SIZE) {
				printf("connsys: wf[4] RAM region[%u] EMI out of range (0x%08x + 0x%x)\n",
				       r, daddr, blen);
				return -1;
			}
			for (uint32_t w = 0; w < wcnt; w++) {
				connsys_wr32(st->wf_emi, rel_ofs + w * 4u, wf_fw_ram_words[wbase + w]);
			}
			connsys_wf_dsb();
			printf("connsys: wf[4] RAM region[%u] EMI 0x%08x (%u B) w0=0x%08x(exp 0x%08x)\n",
			       r, (uint32_t)XAGA_LIVE_CONSYS_EMI_PA + emi_ofs, blen,
			       connsys_rd32(st->wf_emi, rel_ofs), wf_fw_ram_words[wbase]);
		} else {
			/* kalDevRegL2WriteRange: step in 64 KiB (BUS_REMAP_SIZE) chunks */
			uint32_t done = 0u;
			uint32_t rb0 = 0u;
			while (done < blen) {
				uint32_t chunk = blen - done;
				if (chunk > WF_AP2WF_REMAP1_WIN_SIZE) {
					chunk = WF_AP2WF_REMAP1_WIN_SIZE;
				}
				connsys_wr32(h->wf_bus, 0x120u, daddr + done);
				connsys_wf_dsb();
				for (uint32_t w = 0; w < (chunk / 4u); w++) {
					connsys_wr32(h->wf_remap, w * 4u,
					             wf_fw_ram_words[wbase + (done / 4u) + w]);
				}
				connsys_wf_dsb();
				if (done == 0u) {
					rb0 = connsys_rd32(h->wf_remap, 0u);
				}
				done += chunk;
			}
			printf("connsys: wf[4] RAM region[%u] DYN 0x%08x (%u B) w0=0x%08x(exp 0x%08x)\n",
			       r, daddr, blen, rb0, wf_fw_ram_words[wbase]);
		}
	}

	/* Step wf[4.5]: Send INIT_CMD_ID_DYN_MEM_MAP_FW_FINISH (0x41) + poll sw_sync0 (0x180600F0) */
	{
		uint32_t start_body[2] = { 0u, 0u }; /* u4Override=0, u4Address=0 */
		(void)connsys_wf_send_init_cmd(h, cmd_ring, 0x41u, start_body, sizeof(start_body));
	}
	(void)connsys_wf_poll_rx_evt(h, "FW_FINISH", 2500u);

	for (unsigned i = 0; i < 3000u; i++) {
		sync_val = connsys_rd32(h->host_csr, 0x0F0u); /* CONNAC2x_CONN_CFG_ON_CONN_ON_MISC */
		if ((sync_val & 0x3u) == 0x3u) {
			fw_ready = true;
			break;
		}
		delay(1000);
	}
	h->fw_ready = fw_ready;
	printf("connsys: wf[4] WIFI_START result: sw_sync0(0x180600f0)=0x%08x ready=%d "
	       "pc=0x%08x lpctl=0x%08x int_sta=0x%08x sw_int=0x%08x rx2=%u/%u\n",
	       sync_val, fw_ready ? 1 : 0,
	       connsys_rd32(h->dbg_ctl, 0x610u), connsys_rd32(h->host_csr, 0x010u),
	       connsys_rd32(h->wfdma, 0x200u), connsys_rd32(h->wfdma, 0x1F0u),
	       connsys_rd32(h->wfdma, 0x528u), connsys_rd32(h->wfdma, 0x52Cu));
#if !defined(HAKIOS_HOST_TEST)
	if (fw_ready) {
		connsys_wf_post_start_init(h);
	}
#endif
	return fw_ready ? 0 : -1;
}

static int
connsys_wf_bringup(struct hakios_connsys_state *st, uint32_t wf_level)
{
	vm_offset_t rgu_on, cfg_on, wt_slp, conn_cfg, rfspi, sysram, host_csr, sema;
	int rc;

	(void)wf_level;
	if (!st->conn_powered || !st->adie_ready) {
		printf("connsys: wf skipped (conn_powered=%d adie_ready=%d)\n",
		       st->conn_powered ? 1 : 0, st->adie_ready ? 1 : 0);
		return -1;
	}

	rgu_on   = ml_io_map((vm_offset_t)CONN_RGU_ON_PHYS,       (vm_size_t)CONN_RGU_ON_SIZE);
	cfg_on   = ml_io_map((vm_offset_t)CONN_CFG_ON_PHYS,       (vm_size_t)CONN_CFG_ON_SIZE);
	wt_slp   = ml_io_map((vm_offset_t)CONN_WT_SLP_CTL_PHYS,   (vm_size_t)CONN_WT_SLP_CTL_SIZE);
	conn_cfg = (st->conn_cfg != 0)
		   ? st->conn_cfg
		   : ml_io_map((vm_offset_t)CONN_CFG_PHYS,        (vm_size_t)CONN_CFG_SIZE);
	rfspi    = ml_io_map((vm_offset_t)CONN_RF_SPI_MST_PHYS,   (vm_size_t)CONN_RF_SPI_MST_SIZE);
	sysram   = ml_io_map((vm_offset_t)CONN_INFRA_SYSRAM_PHYS, (vm_size_t)CONN_INFRA_SYSRAM_SIZE);
	host_csr = ml_io_map((vm_offset_t)CONN_HOST_CSR_TOP_PHYS, (vm_size_t)CONN_HOST_CSR_TOP_SIZE);
	sema     = ml_io_map((vm_offset_t)CONN_SEMAPHORE_PHYS,    (vm_size_t)CONN_SEMAPHORE_SIZE);
	if (!rgu_on || !cfg_on || !wt_slp || !conn_cfg ||
	    !rfspi || !sysram || !host_csr || !sema) {
		printf("connsys: wf bringup map failed\n");
		return -1;
	}

	rc = connsys_wf_adie_and_pmic_prep(st, wt_slp, rfspi, sysram, sema);
	if (rc != 0) {
		return rc;
	}
	rc = connsys_wfsys_power_on(st, rgu_on, cfg_on, conn_cfg, host_csr);
	if (rc != 0) {
		return rc;
	}
	return connsys_wf_ram_download(st, host_csr);
}

static uint32_t gDeferredPowerLevel;
static uint32_t gDeferredReadId;
static uint32_t gDeferredDelayS;
static uint32_t gDeferredPos3;
static uint32_t gDeferredAdie;
static uint32_t gDeferredBt;
static uint32_t gDeferredWf;

static int
connsys_run_power_and_probe(struct hakios_connsys_state *st,
                            uint32_t power_level, uint32_t readid,
                            uint32_t pos3_level, uint32_t adie_level,
                            uint32_t bt_level, uint32_t wf_level)
{
	struct mtk_connsys_probe_ops ops;
	int rc = 0;

	/*
	 * Power before mapping: the 0x184x windows are inside the conn domain, and
	 * a read of a gated window aborts rather than returning zero.
	 */
	{
		struct hakios_connsys_power pw;

		memset(&pw, 0, sizeof(pw));
		(void)connsys_power_check(&pw, power_level, readid); /* reported, not fatal */
		st->conn_powered = pw.scpsys_on && pw.bus_prot_clear;
		st->conn_cfg = pw.conn_cfg;
	}

	if (pos3_level >= 1u) {
		if (st->conn_powered) {
			(void)connsys_pos3_d_die_init(st, pos3_level);
		} else {
			printf("connsys: pos3 skipped (CONN domain not powered)\n");
		}
		connsys_pmic_dump_status();
	}

	if (adie_level >= 1u) {
		if (st->conn_powered) {
			(void)connsys_adie_probe_mt6637(st);
		} else {
			printf("connsys: adie skipped (CONN domain not powered)\n");
		}
	}

	if (bt_level >= 1u) {
		(void)connsys_bt_bringup(st, bt_level);
	}

	if (wf_level >= 1u) {
		(void)connsys_wf_bringup(st, wf_level);
	}

	if (readid == 0u) {
		printf("connsys: 39-window MMIO probe skipped (connsys_readid=0, safe power-on mode)\n");
		st->mapped = true;
		return 0;
	}

	/*
	 * The four Wi-Fi windows, by name. Note that when only CONNINFRA (0x180x)
	 * is up and WFSYS (0x184x) is still powered down, the MT6895 bus bridge
	 * returns 0xdead0001 (host bus timeout sentinel, see kal_pdma.c:153).
	 */
	st->wf_top  = connsys_map_window(&win_wf_top);
	st->wf_cfg  = connsys_map_window(&win_wf_cfg);
	st->wf_mcu  = connsys_map_window(&win_wf_mcu);
	st->wf_misc = connsys_map_window(&win_wf_misc);

	if (!st->wf_top || !st->wf_cfg || !st->wf_mcu || !st->wf_misc) {
		return -1;
	}

	/*
	 * The probe table is generated from the header, one entry per window, so a
	 * rebuilt header cannot silently disagree with a hand-written list.
	 * XAGA_MMIO_WINDOWS is an X-macro taking (name, base, size); the
	 * designated initialisers keep C's field order out of the X-macro.
	 */
	{
		static const struct mtk_mmio_window wins[] = {
#define X(addr, wbase, wsize) \
			{ .name = #addr, .phys_base = (wbase), \
			  .size = (uint32_t)(wsize), .probe_ofs = 0 },
			XAGA_MMIO_WINDOWS(X)
#undef X
		};
		const size_t nwins = sizeof(wins) / sizeof(wins[0]);

		ops.ctx = st;
		ops.read32 = connsys_probe_read32;
		/*
		 * The walker prints each window's read-back only when a logger is set -- with none it
		 * counts and says nothing -- so leaving this NULL was why no line of the four 0x184x
		 * values ever reached the log. It is the whole point of the read: what each window
		 * answers is how the base, the power domain and the EMI guard are judged.
		 */
		ops.log = connsys_probe_log;

		rc = mtk_connsys_probe_windows(&ops, wins, nwins);
		/*
		 * The walker answers how many windows read back something (0 to 4), not whether it
		 * succeeded: a zero there means the base is mapped and answering nothing, which is
		 * what a powered-down conn domain looks like. Only a negative value is a failure.
		 * Returning the count instead made this function answer 1..4 on a healthy probe, and
		 * the caller takes any non-zero as "stop the chain" -- so BTIF and en1 were never
		 * started at all (boot-1020).
		 */
		printf("connsys: probed %zu windows, %d of them answering\n", nwins, rc);
	}

	st->mapped = true;
	return rc < 0 ? rc : 0;
}

static void
connsys_deferred_thread(__unused void *parameter, __unused wait_result_t result)
{
	int rc;

	for (uint32_t s = 0; s < gDeferredDelayS; s++) {
		delay_for_interval(1000, NSEC_PER_MSEC);
	}

	printf("connsys: deferred bringup firing after %us "
	       "(connsys_power=%u connsys_readid=%u connsys_pos3=%u connsys_adie=%u connsys_bt=%u connsys_wf=%u)\n",
	       gDeferredDelayS, gDeferredPowerLevel, gDeferredReadId,
	       gDeferredPos3, gDeferredAdie, gDeferredBt, gDeferredWf);
	rc = connsys_run_power_and_probe(&gConnsys, gDeferredPowerLevel,
					 gDeferredReadId, gDeferredPos3,
					 gDeferredAdie, gDeferredBt, gDeferredWf);
	printf("connsys: deferred bringup complete (rc=%d conn_powered=%d)\n",
	       rc, gConnsys.conn_powered ? 1 : 0);
	thread_terminate(current_thread());
}

int
hakios_mt6895_connsys_start(void)
{
	struct hakios_connsys_state *st = &gConnsys;
	uint32_t which = 0;
	uint32_t preset = 0;
	uint32_t power_level = 0;
	uint32_t readid = 0;
	uint32_t delay_s = 0;
	uint32_t pos3_level = 0;
	uint32_t adie_level = 0;
	uint32_t bt_level = 0;
	uint32_t wf_level = 0;
	int rc;

	if (!PE_parse_boot_argn(WIFI_ARG, &which, sizeof(which)) || which != 2) {
		return 0;   /* not asked for */
	}

	memset(st, 0, sizeof(*st));

	rc = connsys_lock_emi();
	if (rc != 0) {
		return rc;
	}

	/* Compact preset connsys=1|2|3 frees ~85B of LK boot-arg space:
	 *   1: CONN + POS3 + A-die + BT power-on (M1..M3)
	 *   2: + BT WMT/HCI + BD_ADDR + BLE scan
	 *   3: + Wi-Fi Step 2.5A (VCN33_2 + WF XO_BUF + WFSYS + ROM EMI 0x1D1E + WFDMA)
	 * Individual connsys_* flags below still override any field when explicitly passed. */
	if (PE_parse_boot_argn(CONNSYS_PRESET_ARG, &preset, sizeof(preset)) && preset >= 1u) {
		power_level = 1u;
		readid      = 1u;
		delay_s     = 20u;
		pos3_level  = 5u;
		adie_level  = 1u;
		bt_level    = (preset >= 2u) ? 2u : 1u;
		wf_level    = (preset >= 3u) ? (preset - 2u) : 0u;
	}
	(void)PE_parse_boot_argn(POWER_ARG, &power_level, sizeof(power_level));
	(void)PE_parse_boot_argn(READID_ARG, &readid, sizeof(readid));
	(void)PE_parse_boot_argn(DELAY_S_ARG, &delay_s, sizeof(delay_s));
	(void)PE_parse_boot_argn(POS3_ARG, &pos3_level, sizeof(pos3_level));
	(void)PE_parse_boot_argn(ADIE_ARG, &adie_level, sizeof(adie_level));
	(void)PE_parse_boot_argn(BT_BRINGUP_ARG, &bt_level, sizeof(bt_level));
	(void)PE_parse_boot_argn(WF_BRINGUP_ARG, &wf_level, sizeof(wf_level));

	printf("connsys: config preset=%u power=%u readid=%u delay_s=%u pos3=%u adie=%u bt=%u wf=%u\n",
	       preset, power_level, readid, delay_s, pos3_level, adie_level, bt_level, wf_level);

	if (delay_s > 0u) {
		thread_t thread;

		gDeferredPowerLevel = power_level;
		gDeferredReadId     = readid;
		gDeferredDelayS     = delay_s;
		gDeferredPos3       = pos3_level;
		gDeferredAdie       = adie_level;
		gDeferredBt         = bt_level;
		gDeferredWf         = wf_level;
		if (kernel_thread_start(connsys_deferred_thread, NULL, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
			printf("connsys: deferring CONN power/pos3/adie/bt/wf/probe by %us on kernel thread\n",
			       delay_s);
			return 0;
		}
		printf("connsys: failed to start deferred thread; running synchronously\n");
	}

	rc = connsys_run_power_and_probe(st, power_level, readid, pos3_level, adie_level, bt_level, wf_level);
	printf("connsys: base up. The radio is NOT started: firmware, the conn "
	       "power domain and wlan_drv_gen4m are the next steps, in that order.\n");
	return rc < 0 ? rc : 0;
}
