/*
 * The USB device port of the Redmi Note 11T Pro (xaga), on the MT6895's MTU3 controller.
 * Only with boot-arg usb=2: every address below belongs to this phone.
 *
 * Why this is written from scratch: nothing in this tree has a USB stack. `find xnu-src -ipath
 * "*usb*"` returns nothing, xnu/files has no usb header, and drivers/ has no usb directory -- so
 * unlike the touch screen, there is no file here to correct. The references that matter are
 *
 *  1. Linux drivers/usb/mtu3/ (6794 lines) -- the register map, the device-mode bring-up order
 *     and the EP0 state machine, all of which this file follows. mtu3_hw_regs.h is the authority
 *     for every offset and bit below.
 *  2. The phone's own LK (work-xaga/dump/lk_a.img): a *complete, working* MTU3 device-mode
 *     implementation -- U2 pullup, EP0 SETUP handling, the QMU ring -- and it is what fastboot
 *     runs. "[USB] U2 pullup D%s", "[USB] SETUP packet len %d != 8?", "[USB][QMU] %s Active
 *     Now!" are its strings. Same SoC, same registers, same QMU.
 *  3. The sweet port's XNU-side USB patches (/tmp/sweet/xnu/patches/0072..0081): not the
 *     registers (that is dwc3) but the shape of a gadget inside this kernel -- how it hands
 *     mbufs to ifnet, how it reports link state, how it copies the log out.
 *
 * Two stages, because getting the controller to answer at all is the part that can fail in ways
 * nothing else reports on. This file is stage one: it takes the port over far enough to exchange
 * control transfers, and it prints every SETUP packet it sees. A host that enumerates us proves
 * the clocking, the phy, the pullup and the EP0 FIFO path all work; the descriptor set is a plain
 * CDC-ECM function so that what the host asks for is the same in both stages. Stage two turns the
 * bulk endpoints the descriptor promises into a network link for sys/hakios.net.h.
 *
 * The starting position is deliberately the one the loader leaves, the way hakios.ufshc.c inherits
 * LK's UTP task list instead of building its own. On this phone the loader has *already* brought
 * the controller up for fastboot and never shut it down: usb_probe() reads
 *
 *   ip version 0x1006 (gen2 qmu); dev cap 0x101 (u3 ports 1)
 *   pw sts1 0x1003d0f [sys125 1 u2mac 0 ref 1 syspll 1 sleep 0]; sts2 0x1; pw2 0
 *   u2 ctrl 0x48 [pdn 0 dis 0 otg 0]; otg sts 0 [vbus valid 0]
 *   device conf 0x6000000 [speed 0 addr 6]; ep0 csr 0x40; misc 0x80000003
 *   phy acr0 0x1e1e1900 [intr en 0]
 *
 * -- clocks running, device domain powered, the port out of reset, and MISC_CTRL's VBUS_FRC_EN
 * set, which is the loader forcing VBUS present so that fastboot works on a charge-only cable
 * (the controller will not pull up D+ without it). Since the port is already live, this driver
 * does not reset it; it clears the stale address, arms EP0, and pulls up.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/hakios.input.h>
#include <sys/hakios.net.h>
#include <sys/kpi_mbuf.h>
#include <sys/lock.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
/* Trial902: what /dev/hlog needs to read the kernel's own message buffer */
#include <miscfs/devfs/devfs.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/msgbuf.h>
#include <sys/uio.h>
#include <sys/uio_internal.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

/* The three windows the device tree gives this controller (xaga_live.dts: usb0@11201000). */
#define USB_MAC_PHYS    0x11201000      /* reg-names "mac", 0x2e00 bytes */
#define USB_MAC_SIZE    0x2e00
#define USB_IPPC_PHYS   0x11203e00      /* reg-names "ippc", 0x100 bytes */
#define USB_IPPC_SIZE   0x100

/*
 * Two experiments that each look plausible and that the register dumps rule out. Both are kept
 * because the reasoning is what matters if this ever has to be revisited: a device reset and a
 * port power cycle both look like the responsible thing to do when taking a controller over, and
 * both destroy state this port needs -- including VBUS_VALID, which software cannot restore.
 */
#ifndef USB_DEVICE_RESET
#define USB_DEVICE_RESET 0
#endif
#ifndef USB_PORT_CYCLE
#define USB_PORT_CYCLE 0
#endif

/*
 * The vendor's own cold start: ssusb_ip_sw_reset() then mtu3_hw_init().
 *
 * Everything tried so far has been "configure the state the loader left behind", and the loader
 * leaves a device port that has been deliberately disconnected (power mgmt 0x60a1, softconn 0)
 * with the phy's DTM1 cleared. Android never inherits that state, because on a normal boot LK
 * hands over to a kernel that runs ssusb_ip_sw_reset() + mtu3_hw_init() from scratch. The switch
 * below does the same: reset the whole IP (xHCI and U3D), power the device domain back up, then
 * rebuild the controller the way mtu3_core.c does.
 */
#ifndef USB_IP_SW_RESET
#define USB_IP_SW_RESET 0
#endif
#ifndef USB_PHY_DTM0_RESET
#define USB_PHY_DTM0_RESET 0
#endif

/*
 * Switch the U2 PLL on. Nothing in phy-mtk-xsphy.c does, and the frequency meter has been
 * returning fm_out = 0 on every run since this driver first ran, which says the ring oscillator
 * it measures was never running.
 */
#ifndef USB_PHY_PLL
#define USB_PHY_PLL 0
#endif

#ifndef USB_PHY_BRING_UP
#define USB_PHY_BRING_UP 1
#endif

/* The USB2 phy of port 0 (xaga_live.dts: usb2-phy@11e40000, a mediatek,xsphy). */
/* the Type-C DP/USB selector: bit 11 chooses, per usb_dp_selector.ko's switch_set(1)/(2) */
#define USB_DP_SEL_PHYS		0x10005600u
#define USB_DP_SEL_SIZE		0x10u
#define USB_DP_SEL_USB		(1u << 11)

#define USB_PHY_PHYS    0x11e40000
#define USB_PHY_SIZE    0x400

/* ---- MAC registers, relative to mac_base. mtu3_hw_regs.h:14-18 ---- */
#define SSUSB_DEV_BASE          0x0000u
#define SSUSB_EPCTL_CSR_BASE    0x0800u
#define SSUSB_USB3_SYS_CSR_BASE 0x1400u
#define SSUSB_USB2_CSR_BASE     0x2400u

#define U3D_LV1ISR       (SSUSB_DEV_BASE + 0x0000u)
#define U3D_LV1IER       (SSUSB_DEV_BASE + 0x0004u)
#define U3D_LV1IESR      (SSUSB_DEV_BASE + 0x0008u)
#define U3D_LV1IECR      (SSUSB_DEV_BASE + 0x000cu)
#define U3D_EPISR        (SSUSB_DEV_BASE + 0x0080u)
#define U3D_EPIER        (SSUSB_DEV_BASE + 0x0084u)
#define U3D_EPIECR       (SSUSB_DEV_BASE + 0x008cu)
#define U3D_EPIESR       (SSUSB_DEV_BASE + 0x0088u)   /* enable-set; mtu3_hw_regs.h:32 */
#define U3D_EP0CSR       (SSUSB_DEV_BASE + 0x0100u)
#define U3D_RXCOUNT0     (SSUSB_DEV_BASE + 0x0108u)
#define U3D_FIFO0        (SSUSB_DEV_BASE + 0x0300u)
#define U3D_FIFO1        (SSUSB_DEV_BASE + 0x0310u)
#define U3D_FIFO2        (SSUSB_DEV_BASE + 0x0320u)
#define U3D_CAP_EP0FFSZ  (SSUSB_DEV_BASE + 0x0c04u)
/*
 * Trial801: the endpoint FIFO capacities and the endpoint count, read at bring-up.
 * mtu3_core.c decides the U3 IP layout from IPPC's device capability and then reads these; the
 * same numbers appear in Android's dmesg on this phone ("fifosz/... Tx=0x2000/8, Rx=0x2000/8").
 */
#define U3D_CAP_EPNTXFFSZ (SSUSB_DEV_BASE + 0x0c08u)
#define U3D_CAP_EPNRXFFSZ (SSUSB_DEV_BASE + 0x0c0cu)

/*
 * EP2, the ECM data endpoint. IN 0x82 lives in the TX2 set, OUT 0x02 in the RX2 set.
 * mtu3_hw_regs.h puts the per-endpoint sets at 0x0100 + 0x10 * n for TX and 0x0200 + 0x10 * n
 * for RX, which is why TX2 is 0x0120 and RX2 is 0x0220.
 */
#define U3D_TX2CSR0      (SSUSB_DEV_BASE + 0x0120u)
#define U3D_TX2CSR1      (SSUSB_DEV_BASE + 0x0124u)
#define U3D_TX2CSR2      (SSUSB_DEV_BASE + 0x0128u)
#define U3D_RX2CSR0      (SSUSB_DEV_BASE + 0x0220u)
#define U3D_RX2CSR1      (SSUSB_DEV_BASE + 0x0224u)
#define U3D_RX2CSR2      (SSUSB_DEV_BASE + 0x0228u)
#define U3D_RX2CSR3      (SSUSB_DEV_BASE + 0x022cu)

/* EP1, the ECM interrupt-IN endpoint that carries NETWORK_CONNECTION and SPEED_CHANGE. */
#define U3D_TX1CSR0      (SSUSB_DEV_BASE + 0x0110u)
#define U3D_TX1CSR1      (SSUSB_DEV_BASE + 0x0114u)
#define U3D_TX1CSR2      (SSUSB_DEV_BASE + 0x0118u)

/* The QMU queue control registers, checked at takeover for anything fastboot left active. */
#define U3D_TXQCSR2      (SSUSB_DEV_BASE + 0x0520u)
#define U3D_RXQCSR2      (SSUSB_DEV_BASE + 0x0620u)
#define U3D_CAP_EPINFO   (SSUSB_DEV_BASE + 0x0c10u)
#define U3D_MISC_CTRL    (SSUSB_DEV_BASE + 0x0c84u)

#define U3D_DEVICE_CONF          (SSUSB_EPCTL_CSR_BASE + 0x0000u)
#define U3D_EP_RST               (SSUSB_EPCTL_CSR_BASE + 0x0004u)
#define U3D_DEV_LINK_INTR_ENABLE (SSUSB_EPCTL_CSR_BASE + 0x0050u)
#define U3D_DEV_LINK_INTR        (SSUSB_EPCTL_CSR_BASE + 0x0054u)

#define U3D_LTSSM_CTRL           (SSUSB_USB3_SYS_CSR_BASE + 0x0010u)
#define U3D_USB3_CONFIG          (SSUSB_USB3_SYS_CSR_BASE + 0x001cu)
#define U3D_LINK_STATE_MACHINE   (SSUSB_USB3_SYS_CSR_BASE + 0x0134u)
#define U3D_LINK_POWER_CONTROL   (SSUSB_USB3_SYS_CSR_BASE + 0x0210u)
#define U3D_U3U2_SWITCH_CTRL     (SSUSB_USB3_SYS_CSR_BASE + 0x0170u)
#define U3D_POWER_MANAGEMENT     (SSUSB_USB2_CSR_BASE + 0x0004u)
#define U3D_DEVICE_CONTROL       (SSUSB_USB2_CSR_BASE + 0x000cu)
#define U3D_USB2_TEST_MODE       (SSUSB_USB2_CSR_BASE + 0x0014u)
#define U3D_COMMON_USB_INTR_ENABLE (SSUSB_USB2_CSR_BASE + 0x0018u)
#define U3D_COMMON_USB_INTR      (SSUSB_USB2_CSR_BASE + 0x001cu)
#define U3D_LINK_RESET_INFO      (SSUSB_USB2_CSR_BASE + 0x0024u)
#define U3D_USB20_LPM_PARAMETER  (SSUSB_USB2_CSR_BASE + 0x0044u)
#define U3D_QFCR                 (SSUSB_DEV_BASE + 0x0428u)
#define U3D_USB20_MISC_CONTROL   (SSUSB_USB2_CSR_BASE + 0x004cu)
#define U3D_USB20_OPSTATE        (SSUSB_USB2_CSR_BASE + 0x0060u)

/* ---- EP0CSR, mtu3_hw_regs.h:110-124 ---- */
#define EP0_SENDSTALL   (1u << 25)
#define EP0_FIFOFULL    (1u << 23)
#define EP0_SENTSTALL   (1u << 22)
#define EP0_DPHTX       (1u << 20)
#define EP0_DATAEND     (1u << 19)
#define EP0_TXPKTRDY    (1u << 18)
#define EP0_SETUPPKTRDY (1u << 17)
#define EP0_RXPKTRDY    (1u << 16)
#define EP0_TX_BUSY     (EP0_FIFOFULL | EP0_TXPKTRDY)
#define EP0_MAXPKTSZ_MSK 0x3ffu
#define EP0_MAXPKTSZ(x)  ((x) & EP0_MAXPKTSZ_MSK)
#define EP0_W1C_BITS    (~(EP0_RXPKTRDY | EP0_SETUPPKTRDY | EP0_SENTSTALL))
/*
 * Trial797: these three are write-1-to-clear, so clearing them means writing a 1 to them, not
 * masking them out. EP0_W1C_BITS above says which bits a read-modify-write may keep from the
 * register -- the opposite job -- and writing `csr & EP0_W1C_BITS` therefore writes a 0 into
 * SETUPPKTRDY and the flag never goes away. logbook-tsfw-0055.bin has lv1 stuck at 0x31 for
 * exactly this reason.
 */
#define EP0_CLEAR_SETUP (EP0_SETUPPKTRDY)
#define EP0_ACK_SETUP   (EP0_SETUPPKTRDY)
#define EP0ISR          (1u << 0)   /* mtu3_hw_regs.h:110 */
#define SETUPENDISR     (1u << 16)  /* mtu3_hw_regs.h:108 */
#define SSUSB_DEV_SPEED_CHG_INTR (1u << 0)  /* mtu3_hw_regs.h:286 */

/* ---- device conf, EP reset, power management ---- */
#define DEV_ADDR_MSK    (0x7fu << 24)
#define DEV_ADDR(x)     ((0x7fu & (x)) << 24)
#define SSUSB_DEV_SPEED(x) ((x) & 0x7u)
#define EP0_RST         (1u << 0)

/*
 * Trial801: the per-endpoint bits.
 *
 * EPISR carries both directions: TXn events in the low half (bit n) and RXn events in the high
 * half (bit 16 + n). EP_RST lays them out the other way round -- bit 16 + n is the IN reset and
 * bit n is the OUT reset -- which is the kind of detail that is worth writing down once.
 */
#define EP_ISR_TX(n)    (1u << (n))
#define EP_ISR_RX(n)    (1u << (16u + (n)))
#define EP_RST_IN(n)    (1u << (16u + (n)))
#define EP_RST_OUT(n)   (1u << (n))

/* EP2 both directions: IN 0x82 in the TX half, OUT 0x02 in the RX half. */
#define EP2_ISR_BOTH    (EP_ISR_TX(2) | EP_ISR_RX(2))
#define EP2_RST_BOTH    (EP_RST_IN(2) | EP_RST_OUT(2))

/* CSR fields shared by TX and RX. mtu3_hw_regs.h:74-99. */
#define EP_CSR_MAXPKT_MSK   (0x7ffu)
#define EP_CSR_MAXPKT(x)    ((x) & EP_CSR_MAXPKT_MSK)
#define EP_TXPKTRDY         (1u << 16)      /* TX: submit after the FIFO is loaded */
#define EP_RXPKTRDY         (1u << 16)      /* RX: a packet is waiting; W1C once it is taken */
#define EP_SENDSTALL        (1u << 21)
#define EP_SENTSTALL        (1u << 22)
#define EP_TX_FIFOEMPTY     (1u << 24)
#define EP_TX_FIFOFULL      (1u << 25)
#define EP_CSR_SENTSTALL_MSK    (~(EP_SENDSTALL | EP_SENTSTALL))
#define EP_TX_CSR_KEEP          (~(EP_SENDSTALL | EP_SENTSTALL))
#define EP_RX_CSR_KEEP          (~(EP_SENDSTALL | EP_SENTSTALL | EP_RXPKTRDY))

/* CSR1: TYPE[5:4], SLOT[13:8]. Bulk is 0. */
#define EP_CSR1_TYPE_MSK    (0x3u << 4)
#define EP_CSR1_SLOT_MSK    (0x3fu << 8)

/* CSR2: BINTERVAL[31:24], FIFOSEGSIZE[19:16], FIFOADDR[12:0]. */
#define EP_CSR2_BINTERVAL(x)    (((x) & 0xffu) << 24)
#define EP_CSR2_FIFOSEG(x)      (((x) & 0xfu) << 16)
#define EP_CSR2_FIFOADDR(x)     (((x) >> 4) & 0x1fffu)

/*
 * The FIFO RAM split, and why the segment size is 12 and not 9.
 *
 * Segsize 9 is 2^9 = 512 bytes -- exactly one high-speed bulk packet. That leaves the receive
 * side with no room at all: while the driver is draining one packet into memory, the next one
 * the host sends has nowhere to land and the controller drops it.
 *
 * The measurement that found this: ping at 0.05 s intervals loses nothing, ping at 0.002 s
 * intervals loses 60%, and a bulk transfer runs at 0.38 MB/s -- 512 bytes per 1.25 ms. TCP reads
 * those drops as congestion and backs off, which is the whole of the throughput problem.
 *
 * Segsize 12 is 2^12 = 4 KB, eight packets of headroom. TX and RX are separate FIFOs; TX2 sits
 * at 0x2000 and RX at 0x0000 so the two 4 KB windows do not overlap.
 *
 * The size field is four bits (EP_CSR2_FIFOSEG masks with 0xf), so 15 -- 32 KB -- is the ceiling.
 */
#define EP2_TX_FIFO_ADDR    0x2000u
#define EP2_RX_FIFO_ADDR    0x0000u
#define EP_FIFO_SEGSIZE     12u

/* The L1 / flow-control checks the vendor sets for a USB2 data endpoint. */
#define U3D_USB2_L1_CTRL        (SSUSB_EPCTL_CSR_BASE + 0x0028u)
#define U3D_USB2_L1_EP2_BITS    (EP2_ISR_BOTH)
#define U3D_OUT_FLOW_CTRL      (SSUSB_EPCTL_CSR_BASE + 0x0060u)
#define U3D_OUT_FLOW_EP2_BITS   (EP_ISR_RX(2))
#define QMU_ACTIVE          (1u << 15)
#define QMU_STOP            (1u << 2)
/*
 * Trial799b: EP0_FIFO_RST, bit 16 of the same register. Resetting the endpoint (bit 0) does not
 * empty its FIFO; this bit does.
 *
 * The log shows why it matters: after the first GET_DESCRIPTOR the endpoint read 0x800040 --
 * FIFOFULL set, TXPKTRDY clear, and DPHTX clear too. The 64-byte descriptor went into the FIFO
 * and never left, and the bit that said "this FIFO is for IN traffic" had been dropped, so the
 * controller was waiting for an OUT packet it would never get. Clearing EP0_RST alone leaves
 * that full FIFO standing.
 */
#define EP0_FIFO_RST    (1u << 16)

#define SUSPENDM_ENABLE (1u << 0)
#define HS_ENABLE       (1u << 5)
#define SOFT_CONN       (1u << 6)
#define LPM_HRWE        (1u << 10)
#define USB3_EN         (1u << 0)
#define LPM_U3_ACK_EN   (1u << 0)       /* U3D_USB20_MISC_CONTROL */

/* U3D_COMMON_USB_INTR / _ENABLE -- the cable-facing interrupts, mtu3_hw_regs.h:428-437 */
#define SUSPEND_INTR    (1u << 0)
#define RESUME_INTR     (1u << 1)
#define RESET_INTR      (1u << 2)
#define SOF_INTR        (1u << 3)
#define CONN_INTR       (1u << 4)
#define DISCONN_INTR    (1u << 5)

#define SW_U1_ACCEPT_ENABLE  (1u << 8)
#define SW_U2_ACCEPT_ENABLE  (1u << 9)
#define SW_U1_REQUEST_ENABLE (1u << 0)
#define SW_U2_REQUEST_ENABLE (1u << 1)
#define SOFT_U3_EXIT_EN      (1u << 2)
#define U2U3_AUTO_SWITCH     (1u << 10)
#define FORCE_FS             (1u << 5)
#define SOFTCON_CLR_AUTO_EN  (1u << 0)
#define WTCHRP_MSK           (0xfu << 16)

/*
 * The LPM fields. These were wrong here for a while -- every shift was off, which is why writing
 * them changed nothing: LPM_BESLDCK landed in LPM_BESLCK's bits and the stall bits were written
 * into the middle of LPM_MODE. mtu3_hw_regs.h:401-445 is the only authority:
 *
 *     LPM_BESL_STALL   BIT(14)          LPM_HRWE        BIT(10)
 *     LPM_BESLD_STALL  BIT(13)          LPM_MODE(x)     (x & 0x3) << 8
 *     LPM_RWP          BIT(11)          SOFT_CONN       BIT(6)
 *     HS_ENABLE        BIT(5)           ISO_UPDATE      BIT(7)
 *     SUSPENDM_ENABLE  BIT(0)           RESUME          BIT(2)
 *
 *     LPM_BESLCK_U3(x) (x & 0xf) << 12
 *     LPM_BESLCK(x)    (x & 0xf) << 8
 *     LPM_BESLDCK(x)   (x & 0xf) << 4
 */
#define LPM_BESLD_STALL   (1u << 13)
#define LPM_BESL_STALL    (1u << 14)
#define LPM_RWP           (1u << 11)
#define LPM_MODE(x)       (((x) & 0x3u) << 8)
#define ISO_UPDATE        (1u << 7)
#define RESUME            (1u << 2)
#define LPM_BESLCK_U3(x)  (((x) & 0xfu) << 12)
#define LPM_BESLCK(x)     (((x) & 0xfu) << 8)
#define LPM_BESLDCK(x)    (((x) & 0xfu) << 4)

/* U3D_DEVICE_CONTROL: the session bit the OTG switch sets. mtu3_dr.c:toggle_opstate() */
#define DC_HOSTREQ       (1u << 1)
#define DC_SESSION       (1u << 0)
#define U2_PORT_RG_IDDIG (1u << 12)
#define U2_PORT_FORCE_IDDIG (1u << 11)

#define SUSPEND_INTR     (1u << 0)
#define RESUME_INTR      (1u << 1)
#define RESET_INTR       (1u << 2)
#define SSUSB_DEV_SPEED_CHG_INTR (1u << 0)

#define MISC_VBUS_ON     (1u << 1)
#define MISC_VBUS_FRC_EN (1u << 0)

/* ---- IPPC registers, mtu3_hw_regs.h:478-541 ---- */
#define IP_PW_CTRL0     0x0000u
#define SSUSB_IP_SW_RST (1u << 0)
#define SSUSB_IP_DEV_PDN (1u << 0)
#define IP_PW_CTRL1     0x0004u
#define IP_PW_CTRL2     0x0008u

#define SSUSB_IP_HOST_PDN (1u << 0)
#define IP_PW_STS1      0x0010u
#define IP_PW_STS2      0x0014u
#define IP_DEV_CAP      0x0028u
#define DEV_RST_CTRL    0x0098u
#define DEV_SW_RST      (1u << 0)
#define U3_CTRL_0P      0x0030u
#define U2_CTRL_0P      0x0050u
#define IP_TRUNK_VERS_REG 0x00a4u      /* U3D_SSUSB_HW_SUB_ID; 0x1006 on this phone */
#define OTG_STS         0x0018u         /* U3D_SSUSB_OTG_STS -- 0x00a8 is the PRB area */

#define IP_SLEEP_STS        (1u << 30)
#define U3_MAC_RST_B_STS    (1u << 16)
#define REF_RST_B_STS       (1u << 8)
#define SYSPLL_STABLE       (1u << 0)
#define SYS125_RST_B_STS    (1u << 10)
#define U2_MAC_SYS_RST_B_STS (1u << 0)

#define U3_PORT_SSP_SPEED (1u << 9)
#define U3_PORT_DUAL_MODE (1u << 7)
#define U3_PORT_HOST_SEL  (1u << 2)
#define U3_PORT_PDN       (1u << 1)
#define U3_PORT_DIS       (1u << 0)

#define U2_PORT_VBUSVALID (1u << 9)
#define U2_PORT_OTG_SEL   (1u << 7)
#define U2_PORT_HOST      (1u << 2)
#define U2_PORT_PDN       (1u << 1)
#define U2_PORT_DIS       (1u << 0)
#define U2_PORT_HOST_SEL  (U2_PORT_VBUSVALID | U2_PORT_HOST)

#define IP_TRUNK_VERS(x)   (((x) >> 16) & 0xffffu)
#define DEV_U3_PORT_NUM(x) ((x) & 0xffu)
#define SSUSB_VBUS_VALID   (1u << 9)

/*
 * ---- USB2 phy registers, relative to phy_base. phy-mtk-xsphy.c:24-26,49-70 ----
 *
 * These are NOT at the offsets their names suggest. The phy has three banks and the registers that
 * matter sit in the third one:
 *
 *   SSUSB_SIFSLV_MISC      0x000
 *   SSUSB_SIFSLV_U2FREQ    0x100
 *   SSUSB_SIFSLV_U2PHY_COM 0x300   <- every ACRn and DTM1 is an offset inside this
 *
 * which is why the first version of this file wrote 0x018 and read back the same value: that is
 * the MISC bank, where nothing is there (ACR5 read 0xffffffff, the signature of an unimplemented
 * register). The device tree's usb2-phy0@11e40000 reg is <0x11e40000 0x400>, so port_base is
 * phy_base and these offsets apply directly.
 */
#define SSUSB_SIFSLV_U2PHY_COM 0x300u
#define XSP_USBPHYACR0  (SSUSB_SIFSLV_U2PHY_COM + 0x000u)
#define XSP_USBPHYACR1  (SSUSB_SIFSLV_U2PHY_COM + 0x004u)
#define XSP_USBPHYACR4  (SSUSB_SIFSLV_U2PHY_COM + 0x020u)
#define XSP_USBPHYACR5  (SSUSB_SIFSLV_U2PHY_COM + 0x014u)
#define XSP_USBPHYACR6  (SSUSB_SIFSLV_U2PHY_COM + 0x018u)
#define XSP_U2PHYDTM0   (SSUSB_SIFSLV_U2PHY_COM + 0x068u)
#define XSP_U2PHYDTM1   (SSUSB_SIFSLV_U2PHY_COM + 0x06cu)

/*
 * The three bits the vendor's power_on touches that phy-mtk-xsphy.c never mentions. Its
 * u2_phy_instance_power_on() is four lines upstream; in phy-mtk-xsphy.ko it is nine register
 * writes plus a 129 ms settle, and three of those writes are what connect the port.
 *
 *   ACR4 bits 8..9   cleared          the "usb20 gpio mode" pair, which parks the pads
 *   DTM0 bits 18, 26 cleared          and DTM0 masked down to 0xff41c30b
 *   ACR6 bit 30      set              upstream only ever writes bit 20 and bit 23 here
 *
 * Read from the module in the TWRP tree (recovery/root/lib/modules/phy-mtk-xsphy.ko), which is
 * the same silicon and therefore a better authority than a driver that has no MT6895 support.
 */
#define P2A4_RG_USB20_GPIO_MSK  0x300u

/* DTM0 fields, from phy-mtk-tphy.c:93-106 (the same registers, the same silicon) */
#define P2D0_FORCE_UART_EN  (1u << 26)
#define P2D0_FORCE_SUSPENDM (1u << 18)
#define P2D0_RG_DATAIN      (0xfu << 10)
#define P2D0_RG_XCVRSEL     (0x3u << 4)
/* P2C_DTM0_PART_MASK, phy-mtk-tphy.c:106-110: the force bits plus the pulldown and termsel bits */
#define P2D0_PART_MASK      ((1u << 23) | (1u << 21) | (1u << 20) | (1u << 19) | \
                             (1u << 17) | (1u << 7) | (1u << 6) | (1u << 2))
#define P2D0_CLR_MSK            0x00be3cf4u    /* bits 18..31 as the vendor leaves them */
#define P2A6_RG_BIT30            (1u << 30)
#define P2D_RG_UART_EN           (1u << 16)

/*
 * The frequency meter sits in its own bank (SSUSB_SIFSLV_U2FREQ 0x100). u2_phy_slew_rate_calibrate()
 * runs a ring oscillator against it to work out what the HS transmitter's slew rate should be. On a
 * freshly reset phy every one of these reads 0, which is how we know the vendor's power_on path has
 * never run here.
 */
#define SSUSB_SIFSLV_U2FREQ   0x100u
#define XSP_U2FREQ_FMCR0   (SSUSB_SIFSLV_U2FREQ + 0x00u)
#define XSP_U2FREQ_MMONR0  (SSUSB_SIFSLV_U2FREQ + 0x0cu)
#define XSP_U2FREQ_FMMONR1 (SSUSB_SIFSLV_U2FREQ + 0x10u)

#define P2F_RG_FREQDET_EN (1u << 24)
#define P2F_RG_CYCLECNT   (0xffffffu)
#define P2F_RG_FRCK_EN    (1u << 8)
#define P2F_USB_FM_VALID  (1u << 0)

#define XSP_REF_CLK          26u
#define XSP_SLEW_RATE_COEF   17u
#define XSP_SR_COEF_DIVISOR  1000u
#define XSP_FM_DET_CYCLE_CNT 1024u

#define P2A0_RG_INTR_EN        (1u << 5)
#define P2A0_RG_U2PLL_FORCE_ON (1u << 15)
#define P2A0_USB20_PLL_PREDIV  (0x3u << 6)

#define XSP_USBPHYACR2         (SSUSB_SIFSLV_U2PHY_COM + 0x008u)
#define P2A2_RG_U2PLL_BW       (0x7u << 19)
#define P2A2_RG_SIF_U2PLL_FORCE_EN (1u << 18)

/* U3P_U2PHYA_RESV and RESV1 hold the U2 PLL divider, phy-mtk-tphy.c:81-87 */
#define XSP_U2PHYA_RESV        (SSUSB_SIFSLV_U2PHY_COM + 0x030u)
#define XSP_U2PHYA_RESV1       (SSUSB_SIFSLV_U2PHY_COM + 0x044u)
#define P2R_RG_U2PLL_FBDIV_26M 0x1bb13bu
#define P2R_RG_U2PLL_REFCLK_SEL (1u << 5)
#define P2R_RG_U2PLL_FRA_EN    (1u << 3)

#define XSP_U2PHYDCR0          (SSUSB_SIFSLV_U2PHY_COM + 0x060u)
#define P2C_RG_SIF_U2PLL_FORCE_ON (1u << 24)
#define P2A1_RG_INTR_CAL       (0x1fu << 19)
#define P2A1_RG_VRT_SEL        (0x7u << 12)
#define P2A1_RG_TERM_SEL       (0x7u << 8)
#define P2A5_RG_HSTX_SRCAL_EN  (1u << 15)
#define P2A5_RG_HSTX_SRCTRL    (0x7u << 12)
#define P2A6_RG_BC11_SW_EN     (1u << 23)
#define P2A6_RG_OTG_VBUSCMP_EN (1u << 20)
#define P2D_RG_VBUSVALID       (1u << 5)
#define P2D_RG_SESSEND         (1u << 4)
#define P2D_RG_AVALID          (1u << 2)
#define P2D_FORCE_IDDIG        (1u << 9)
#define P2D_RG_IDDIG           (1u << 1)

/*
 * The tuning the phone's own device tree gives this phy (xaga_live.dts, usb2-phy0@11e40000):
 * mediatek,efuse-intr = <0x26>, eye-vrt = <0x02>, eye-vrt-host = <0x07>.
 * phy-mtk-xsphy.c:u2_phy_props_set() writes the ones that exist for a USB2 phy -- efuse_intr into
 * ACR1's INTR_CAL, eye_vrt into ACR1's VRT_SEL. (There is no discth property in xsphy; that one
 * belongs to the older mtk-musb phy, and eye-vrt-host only matters in host mode.)
 */
#define BOARD_EFUSE_INTR   0x26u
#define BOARD_EYE_VRT      0x02u

/* ---- the windows ---- */
static vm_offset_t usb_mac;
static vm_offset_t usb_ippc;
static vm_offset_t usb_phy;
static vm_offset_t usb_dp_sel;

static inline uint32_t
mac_rd(uint32_t at)
{
	return *(volatile uint32_t *)(usb_mac + at);
}

static inline void
mac_wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(usb_mac + at) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
mac_set(uint32_t at, uint32_t bits)
{
	mac_wr(at, mac_rd(at) | bits);
}

static void
mac_clear(uint32_t at, uint32_t bits)
{
	mac_wr(at, mac_rd(at) & ~bits);
}

static void
mac_update(uint32_t at, uint32_t mask, uint32_t value)
{
	mac_wr(at, (mac_rd(at) & ~mask) | (value & mask));
}

static inline uint32_t
ippc_rd(uint32_t at)
{
	return *(volatile uint32_t *)(usb_ippc + at);
}

static inline void
ippc_wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(usb_ippc + at) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static inline uint32_t
phy_rd(uint32_t at)
{
	return *(volatile uint32_t *)(usb_phy + at);
}

static inline void
phy_wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(usb_phy + at) = value;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
phy_set(uint32_t at, uint32_t bits)
{
	phy_wr(at, phy_rd(at) | bits);
}

static void
phy_clear(uint32_t at, uint32_t bits)
{
	phy_wr(at, phy_rd(at) & ~bits);
}

static void
phy_update(uint32_t at, uint32_t mask, uint32_t value)
{
	phy_wr(at, (phy_rd(at) & ~mask) | (value & mask));
}

/* ---- the EP0 FIFO: the one endpoint the CPU moves by hand ---- */

static void
ep0_read_fifo(void *dst, uint32_t length)
{
	volatile uint32_t *fifo = (volatile uint32_t *)(usb_mac + U3D_FIFO0);
	uint8_t *out = dst;
	uint32_t words = length >> 2;
	uint32_t index = 0;

	/* mtu3_gadget_ep0.c:ep0_read_fifo(), the same split, for the same reason */
	for (uint32_t i = 0; i < words; i++) {
		uint32_t value = fifo[0];
		out[index + 0] = (uint8_t)(value & 0xff);
		out[index + 1] = (uint8_t)((value >> 8) & 0xff);
		out[index + 2] = (uint8_t)((value >> 16) & 0xff);
		out[index + 3] = (uint8_t)((value >> 24) & 0xff);
		index += 4;
	}
	if ((length & 0x3u) != 0) {
		uint32_t value = fifo[0];
		for (uint32_t i = 0; i < (length & 0x3u); i++) {
			out[index + i] = (uint8_t)((value >> (8 * i)) & 0xff);
		}
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
ep0_write_fifo(const void *src, uint32_t length)
{
	vm_offset_t fifo = usb_mac + U3D_FIFO0;
	const uint8_t *in = src;

	while (length >= 4u) {
		uint32_t value = (uint32_t)in[0] |
		    ((uint32_t)in[1] << 8) |
		    ((uint32_t)in[2] << 16) |
		    ((uint32_t)in[3] << 24);
		*(volatile uint32_t *)fifo = value;
		in += 4;
		length -= 4;
	}
	/* FIFO0 counts the bytes written by each access. Match mtu3.ko's tail writes. */
	if ((length & 2u) != 0u) {
		*(volatile uint16_t *)fifo = (uint16_t)in[0] | ((uint16_t)in[1] << 8);
		in += 2;
	}
	if ((length & 1u) != 0u) {
		*(volatile uint8_t *)fifo = in[0];
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

/* ---- the descriptors ----
 *
 * A CDC-ECM function (USB CDC 1.2 section 5.4 / ECM 1.2 section 5.2), which is what a host binds
 * without a driver of its own: Linux cdc_ether, macOS AppleUSBCDCECMData, Windows usbnet. The
 * three interface numbers, the two endpoint addresses and the string indices are all fixed here,
 * so the same bytes answer the same questions in both stages.
 *
 *   ep0         control
 *   ep1 IN      the interrupt endpoint the CDC communications interface requires, 16 bytes
 *   ep2 OUT     bulk, the host's frames
 *   ep2 IN      bulk, ours
 */
#define USB_EP0_MAXPACKET_HS    64
#define EP0_TX_TIMEOUT_MS       100u

struct usb_device_descriptor_local {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bMaxPacketSize0;
	uint16_t idVendor;
	uint16_t idProduct;
	uint16_t bcdDevice;
	uint8_t iManufacturer;
	uint8_t iProduct;
	uint8_t iSerialNumber;
	uint8_t bNumConfigurations;
} __attribute__((packed));

/*
 * The fastboot identity, on purpose, for this round.
 *
 * The phone reaches this host through a VMware USB arbitrator, and the only two identities that
 * arbitrator has ever handed over are the loader's 18d1:d00d and Android's 2717:ff08. A brand new
 * 1209:0a10 is exactly the case where nothing arrives at the guest and the guest-side dmesg stays
 * silent, which is what has been happening. Borrowing fastboot's numbers makes the arbitrator's
 * known-good path the one under test; a real vendor id can go back in once enumeration is seen.
 */
/* Keep the VID:PID identity VMware previously auto-attached; changing it makes
 * an already-paired VM stop passing the device through to the guest. */
#define HAKIOS_USB_VID 0x18d1
#define HAKIOS_USB_PID 0xd00d

static const struct usb_device_descriptor_local usb_device_descriptor = {
	.bLength = 18,
	.bDescriptorType = 0x01,
	.bcdUSB = 0x0200,
	.bDeviceClass = 0x02,           /* CDC, at the device level */
	.bDeviceSubClass = 0x00,
	.bDeviceProtocol = 0x00,
	.bMaxPacketSize0 = USB_EP0_MAXPACKET_HS,
	.idVendor = HAKIOS_USB_VID,
	.idProduct = HAKIOS_USB_PID,
	.bcdDevice = 0x0100,
	.iManufacturer = 1,
	.iProduct = 2,
	.iSerialNumber = 3,
	.bNumConfigurations = 1,
};

/*
 * The whole configuration, in the order the host walks it: configuration, the communications
 * interface with its header and call-management descriptors, the data interface, then the three
 * endpoints. bmCapabilities = 0x00 on the call management descriptor says the device does not
 * multiplex: one ECM channel, which is the only thing a link needs.
 */
static const uint8_t usb_configuration[] = {
	/* configuration descriptor */
	0x09, 0x02,                     /* bLength, CONFIGURATION */
	0x50, 0x00,                     /* wTotalLength = 80 */
	0x02,                           /* bNumInterfaces = 2 */
	0x01,                           /* bConfigurationValue */
	0x00,                           /* iConfiguration */
	0x80,                           /* bmAttributes: bus powered */
	0x32,                           /* bMaxPower = 100 mA */

	/*
	 * Trial803: interface 0 is Ethernet Networking Control Model, not Abstract Control Model.
	 *
	 * The class triple 02/06/00 is what makes Linux's cdc_ether bind instead of cdc_acm; with
	 * 02/02/00 the host attaches a serial driver and never looks for a network interface.
	 * Call Management and ACM go away with it -- ECM does not multiplex and has no line
	 * coding -- and the Ethernet Networking descriptor takes their place.
	 */
	0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x06, 0x00, 0x00,
	/* CDC header functional descriptor */
	0x05, 0x24, 0x00, 0x10, 0x01,
	/*
	 * CDC Ethernet Networking functional descriptor, 13 bytes:
	 *   bmEthernetStatistics  0x00000000  no optional statistics
	 *   wMaxSegmentSize       1514        the largest Ethernet frame without FCS
	 *   wNumberMCFilters      0           no multicast filters to program
	 *   bNumberPowerFilters   0           no power management filters
	 *   iMACAddress           6           the string the host reads its own MAC from
	 */
	0x0d, 0x24, 0x0f, 0x06, 0x00, 0x00, 0x00, 0x00, 0xea, 0x05, 0x00, 0x00, 0x00,
	/* CDC union: interface 0 governs interface 1 */
	0x05, 0x24, 0x06, 0x00, 0x01,
	/* the interrupt endpoint, which now actually carries the link notifications */
	0x07, 0x05, 0x81, 0x03, 0x10, 0x00, 0x08,

	/* interface 1, alternate 0: the data interface with no endpoints, which is what a host
	 * selects first and what it falls back to when it stops the link */
	0x09, 0x04, 0x01, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00,
	/* interface 1, alternate 1: where the bulk pair lives, 512 bytes each (high speed) */
	0x09, 0x04, 0x01, 0x01, 0x02, 0x0a, 0x00, 0x00, 0x00,
	0x07, 0x05, 0x02, 0x02, 0x00, 0x02, 0x00,
	0x07, 0x05, 0x82, 0x02, 0x00, 0x02, 0x00,
};

/* The strings. 0x0409 is English (United States), which every host accepts. */
static const uint8_t usb_string_zero[] = {
	0x04, 0x03, 0x09, 0x04,
};

static const char *const usb_strings[] = {
	NULL,                           /* 0 is the language list */
	"HakiOS",                       /* 1, manufacturer */
	"HakiOS phone",                 /* 2, product */
	"HAKIOS0001",                   /* 3, serial */
	"HAKIOS CDC",                   /* 4, the communications interface */
	"HAKIOS data",                  /* 5, the data interface */
	/*
	 * 6: the MAC address the host gives its own end of the link. Exactly twelve hex digits
	 * with no separators, because usbnet.c:get_ethernet_addr() rejects anything else with
	 * EINVAL, and that EINVAL is what a failed cdc_ether probe reports.
	 *
	 * 02:00:00:00:68:01 -- locally administered, which is the correct kind for a synthetic
	 * interface, and distinct from the phone's own end (02:00:00:00:68:02).
	 */
	"020000006801",
};

/* ---- the control endpoint ---- */

struct usb_setup {
	uint8_t request_type;
	uint8_t request;
	uint16_t value;
	uint16_t index;
	uint16_t length;
} __attribute__((packed));

#define REQ_TYPE_MASK   0x60u
#define REQ_TYPE_STANDARD 0x00u
#define REQ_TYPE_CLASS    0x20u

/* Trial803: the ECM control requests. Linux's cdc_ether sends the filter one at probe time. */
#define REQ_SET_ETHERNET_PACKET_FILTER  0x43
#define REQ_GET_ETHERNET_STATISTIC      0x44
#define ECM_FILTER_PROMISCUOUS  0x0001u
#define ECM_FILTER_ALL_MULTICAST 0x0002u
#define ECM_FILTER_DIRECTED     0x0004u
#define ECM_FILTER_BROADCAST    0x0008u
#define ECM_FILTER_MULTICAST    0x0010u
#define REQ_RECIP_MASK  0x1fu

#define REQ_GET_STATUS        0x00
#define REQ_CLEAR_FEATURE     0x01
#define REQ_SET_FEATURE       0x03
#define REQ_SET_ADDRESS       0x05
#define REQ_GET_DESCRIPTOR    0x06
#define REQ_GET_CONFIGURATION 0x08
#define REQ_SET_CONFIGURATION 0x09
#define REQ_GET_INTERFACE     0x0a
#define REQ_SET_INTERFACE     0x0b

#define DESC_DEVICE        0x01
#define DESC_CONFIGURATION 0x02
#define DESC_STRING        0x03
#define DESC_DEVICE_QUALIFIER 0x06

/* what the host told us, kept for the log and for stage two */
static uint8_t usb_address;
static uint8_t usb_configuration_value;
static uint8_t usb_alternate;
static uint16_t usb_ecm_filter = ECM_FILTER_DIRECTED | ECM_FILTER_BROADCAST;

/* Trial801: the EP2 lifetime, defined below ep0's handlers but used by them. */
static void ep2_disable(void);
static bool ep2_enable(void);
static void ecm_attach(void);           /* Trial804: the ifnet side, defined further down */
static void ecm_set_link(bool up);
static void ep1_disable(void);
static bool ep1_enable(void);
static void ep1_report_link(bool up);
static void ep1_report_speed(uint32_t down, uint32_t up);
static unsigned usb_setups;
static unsigned usb_descriptors;
static bool usb_configured;
static volatile bool usb_quiesced;

/*
 * Hotplug / VBUS recovery state machine.
 *
 * The port has no VBUS interrupt wired up: detach is only visible through the
 * controller's DISCONN_INTR latch (or through the absence of the host after
 * boot).  A host also refuses to re-enumerate a device that never dropped its
 * D+ pullup.  Recovery therefore pulses SOFT_CONN with exponential backoff
 * while the link is down, and re-asserts the VBUS force bits that take-over
 * needs (clearing them makes the phy drop D+).  It never issues a device or
 * PHY reset: the bring-up log shows that path clears OTG_STS.VBUS_VALID,
 * which software cannot restore.
 *
 * Only usb_thread mutates this state; usb_quiesce() sets usb_quiesced and the
 * thread observes it at every step that touches the pullup.
 */
enum usb_hotplug_state {
	USB_HOTPLUG_WAITING = 0,        /* pullup asserted, no host activity yet */
	USB_HOTPLUG_CONNECTED,          /* host reset / SOF / configured; no probing */
	USB_HOTPLUG_DISCONNECTED,       /* detach seen; pullup pulses with backoff */
	USB_HOTPLUG_QUIESCED,           /* handed off; never touch the port again */
};

#define USB_HOTPLUG_PULLDOWN_US    20000u  /* >= 10 ms so the host sees the detach */
#define USB_HOTPLUG_BACKOFF_MIN_MS 250u
#define USB_HOTPLUG_BACKOFF_MAX_MS 2000u
#define USB_HOTPLUG_PROBE_GRACE_MS 500u    /* first retry only if host was silent */
#define USB_HOTPLUG_SILENT_MS      250u    /* CONNECTED with opstate 0 and no SOF this long -> detach */
#define USB_HOTPLUG_LOG_EVERY      8u      /* throttle retry logging */

static volatile uint8_t usb_hotplug_state = USB_HOTPLUG_WAITING;
static uint32_t usb_hotplug_attempts;
static uint32_t usb_hotplug_backoff_ms = USB_HOTPLUG_BACKOFF_MIN_MS;
static uint64_t usb_hotplug_next_at;
static uint64_t usb_hotplug_silent_since;  /* 0 = link activity seen recently */
static volatile bool usb_hotplug_sof_seen; /* set by usb_service_once on SOF_INTR */
/*
 * Serialises port access with hakios_mt6895_usb_quiesce().
 *
 * quiesce() sets usb_quiesced and then waits for usb_thread_busy to clear
 * before clearing the pullup; usb_service_once()/usb_hotplug_recover_tick()
 * mark themselves busy and re-check usb_quiesced with dsb sy barriers in
 * between.  Both sides order a store before the other side's load, so either
 * the worker sees usb_quiesced and leaves the port alone, or quiesce sees
 * usb_thread_busy and waits for the current pass to finish.  Without this a
 * worker preempted between its quiesce check and mac_set(SOFT_CONN) could
 * re-assert the pullup after handoff.
 */
static volatile bool usb_thread_busy;

/* Complete a control request with no data stage. */
static void
ep0_status(void)
{
	uint32_t csr = mac_rd(U3D_EP0CSR) & EP0_W1C_BITS;

	mac_wr(U3D_EP0CSR, csr | EP0_SETUPPKTRDY | EP0_DATAEND);
}

static void
ep0_stall(bool ack_setup)
{
	uint32_t csr = mac_rd(U3D_EP0CSR) & EP0_W1C_BITS;

	mac_wr(U3D_EP0CSR, csr | EP0_SENDSTALL | (ack_setup ? EP0_SETUPPKTRDY : 0u));
}

static bool
ep0_tx_aborted(uint32_t csr, uint32_t epi, uint32_t intr)
{
	return (intr & (RESET_INTR | DISCONN_INTR)) != 0u ||
	       (epi & SETUPENDISR) != 0u ||
	       (csr & (EP0_SETUPPKTRDY | EP0_RXPKTRDY | EP0_SENTSTALL)) != 0u;
}

/* Queue one packet, then poll the same endpoint completion that mtu3_ep0_isr handles. */
static bool
ep0_send_packet(const uint8_t *bytes, uint32_t sent, uint32_t chunk, uint32_t length, bool last)
{
	uint32_t intr = mac_rd(U3D_COMMON_USB_INTR);
	uint32_t epi = mac_rd(U3D_EPISR);
	uint32_t csr = mac_rd(U3D_EP0CSR);
	const uint32_t busy = last ? EP0_TXPKTRDY : EP0_TX_BUSY;
	uint64_t deadline;
	const char *result = "timeout";
	bool complete = false;

	if (ep0_tx_aborted(csr, epi, intr) || (csr & (EP0_DPHTX | EP0_TX_BUSY)) != EP0_DPHTX) {
		printf("usb: ep0 tx blocked offset %u chunk %u/%u csr %#x epi %#x intr %#x\n",
		    sent, chunk, length, csr, epi, intr);
		return false;
	}
	/* Discard a stale EP0 event before arming. SETUPEND belongs to ep0_poll(). */
	if ((epi & EP0ISR) != 0u) {
		mac_wr(U3D_EPISR, EP0ISR);
	}
	if (chunk != 0u) {
		ep0_write_fifo(bytes + sent, chunk);
	}

	intr = mac_rd(U3D_COMMON_USB_INTR);
	epi = mac_rd(U3D_EPISR);
	const uint32_t pre = mac_rd(U3D_EP0CSR);
	if (ep0_tx_aborted(pre, epi, intr) || (pre & EP0_DPHTX) == 0u) {
		printf("usb: ep0 tx aborted before arm offset %u chunk %u/%u csr %#x epi %#x intr %#x\n",
		    sent, chunk, length, pre, epi, intr);
		return false;
	}
	const uint32_t command = (pre & EP0_W1C_BITS) | EP0_TXPKTRDY;
	mac_wr(U3D_EP0CSR, command);
	const uint32_t post = mac_rd(U3D_EP0CSR);
	uint32_t seen = post;

	clock_interval_to_deadline(EP0_TX_TIMEOUT_MS, NSEC_PER_MSEC, &deadline);
	for (;;) {
		intr = mac_rd(U3D_COMMON_USB_INTR);
		epi = mac_rd(U3D_EPISR);
		csr = mac_rd(U3D_EP0CSR);
		seen |= csr;
		if (ep0_tx_aborted(csr, epi, intr)) {
			result = "aborted";
			break;
		}
		/*
		 * TXPKTRDY can clear between polls. Use the completion interrupt, as the
		 * vendor's TX_END branch does. Only another FIFO fill needs FIFOFULL clear.
		 */
		if ((epi & EP0ISR) != 0u && (csr & busy) == 0u) {
			mac_wr(U3D_EPISR, EP0ISR);
			if (last) {
				mac_wr(U3D_EP0CSR, (csr & EP0_W1C_BITS) | EP0_DATAEND);
			}
			complete = true;
			result = "done";
			break;
		}
		if (mach_absolute_time() >= deadline) {
			break;
		}
		delay_for_interval(1, NSEC_PER_MSEC);
	}

	printf("usb: ep0 tx %s offset %u chunk %u/%u pre %#x write %#x post %#x "
	    "csr %#x epi %#x intr %#x tx_seen %u dataend %u\n",
	    result, sent, chunk, length, pre, command, post, csr, epi, intr,
	    (seen & EP0_TXPKTRDY) != 0u ? 1u : 0u, complete && last ? 1u : 0u);
	return complete;
}

static bool
ep0_send(const void *data, uint32_t available, uint16_t wLength)
{
	if (wLength == 0u) {
		ep0_status();
		return true;
	}

	uint32_t length = available < wLength ? available : wLength;
	bool zlp = length < wLength && (length % USB_EP0_MAXPACKET_HS) == 0u;

	for (uint32_t sent = 0;;) {
		uint32_t remaining = length - sent;
		uint32_t chunk = remaining < USB_EP0_MAXPACKET_HS ? remaining : USB_EP0_MAXPACKET_HS;
		bool last = chunk == remaining && (chunk == 0u || !zlp);

		if (!ep0_send_packet(data, sent, chunk, length, last)) {
			return false;
		}
		if (last) {
			return true;
		}
		sent += chunk;
	}
}

static void
handle_get_descriptor(const struct usb_setup *setup)
{
	uint8_t kind = (uint8_t)(setup->value >> 8);
	uint8_t index = (uint8_t)(setup->value & 0xff);
	bool sent;

	switch (kind) {
	case DESC_DEVICE:
		sent = ep0_send(&usb_device_descriptor, sizeof(usb_device_descriptor), setup->length);
		break;

	case DESC_CONFIGURATION:
		sent = ep0_send(usb_configuration, sizeof(usb_configuration), setup->length);
		break;

	case DESC_STRING:
		if (index == 0) {
			sent = ep0_send(usb_string_zero, sizeof(usb_string_zero), setup->length);
		} else if (index < (sizeof(usb_strings) / sizeof(usb_strings[0]))) {
			const char *text = usb_strings[index];
			uint8_t buffer[64];
			uint32_t length = 0;

			while (text[length] != '\0' && (2 * length + 2) < sizeof(buffer)) {
				buffer[2 + 2 * length] = (uint8_t)text[length];
				buffer[3 + 2 * length] = 0;
				length++;
			}
			buffer[0] = (uint8_t)(2 + 2 * length);
			buffer[1] = DESC_STRING;
			sent = ep0_send(buffer, 2 + 2 * length, setup->length);
		} else {
			ep0_stall(setup->length == 0u);
			return;
		}
		break;

	case DESC_DEVICE_QUALIFIER:
		/*
		 * Only a high-speed capable device is asked this, and only when the host wants to
		 * know whether it also does full speed. A stall is the answer the specification
		 * prescribes for a device that has one speed; Linux's composite layer sends a
		 * qualifier that says so, which is friendlier, so this sends one.
		 */
		{
			static const uint8_t qualifier[] = {
				0x0a, 0x06, 0x00, 0x02, 0x00, 0x00, 0x00,
				0x40, 0x01, 0x00,
			};
			sent = ep0_send(qualifier, sizeof(qualifier), setup->length);
		}
		break;

	default:
		ep0_stall(setup->length == 0u);
		return;
	}
	if (sent) {
		usb_descriptors++;
	}
}

static void
handle_setup(const struct usb_setup *setup)
{
	uint8_t type = setup->request_type & REQ_TYPE_MASK;

	usb_setups++;

	/*
	 * Every packet is printed. There are about a dozen in a full enumeration, so the cost is
	 * nothing, and when the host stops half way the last line says exactly where.
	 */
	printf("usb: setup %u: type %02x req %02x value %04x index %04x length %u\n",
	    usb_setups, setup->request_type, setup->request, setup->value,
	    setup->index, setup->length);

	if (type == REQ_TYPE_STANDARD) {
		switch (setup->request) {
		case REQ_GET_DESCRIPTOR:
			handle_get_descriptor(setup);
			return;

		case REQ_SET_ADDRESS: {
			uint32_t conf;

			/* mtu3.ko programs DEV_ADDR before triggering the status stage. */
			usb_address = (uint8_t)(setup->value & 0x7fu);
			conf = mac_rd(U3D_DEVICE_CONF) & ~DEV_ADDR_MSK;
			conf |= DEV_ADDR(usb_address);
			mac_wr(U3D_DEVICE_CONF, conf);
			printf("usb: address %u\n", usb_address);
			ep0_status();
			return;
		}

		case REQ_SET_CONFIGURATION:
			/*
			 * Trial801: deconfiguring, or reconfiguring, tears the data endpoint down.
			 * The plan is specific about it -- config and alternate both return to their
			 * defaults, and the endpoint does not survive a configuration change.
			 */
			if (usb_configuration_value != 0u &&
			    usb_configuration_value != (uint8_t)(setup->value & 0xff)) {
				ep2_disable();
				usb_alternate = 0;
			}
			if ((setup->value & 0xff) == 0u) {
				ep2_disable();
				usb_alternate = 0;
			}
			usb_configuration_value = (uint8_t)(setup->value & 0xff);
			usb_configured = usb_configuration_value != 0;
			if (usb_configured) {
				/* Trial803: the notification endpoint lives with the configuration */
				ep1_enable();
			} else {
				ep1_disable();
			}
			printf("usb: configuration %u\n", usb_configuration_value);
			ep0_status();
			return;

		case REQ_GET_CONFIGURATION: {
			uint8_t value = usb_configuration_value;

			ep0_send(&value, sizeof(value), setup->length);
			return;
		}

		case REQ_SET_INTERFACE: {
			uint8_t iface = (uint8_t)(setup->index & 0xff);
			uint8_t alt = (uint8_t)(setup->value & 0xff);
			bool ok = true;

			/*
			 * Trial801: this used to record the number and answer. Now it drives the
			 * endpoint, which is what the host is actually asking for.
			 *
			 * Interface 0 is the communications interface and only has one setting.
			 * Interface 1 is the data interface: alt 0 carries no endpoints, alt 1 is
			 * where the bulk pair lives, so switching between them is what starts and
			 * stops the data path.
			 */
			if (iface == 0u) {
				ok = (alt == 0u);
			} else if (iface == 1u) {
				if (alt == 1u) {
					ok = ep2_enable();
				} else if (alt == 0u) {
					ep2_disable();
				} else {
					ok = false;
				}
				if (ok) {
					usb_alternate = alt;
				}
			} else {
				ok = false;
			}

			printf("usb: interface %u alternate %u%s\n", iface, alt,
			    ok ? "" : " (refused)");
			if (!ok) {
				ep0_stall(true);
				return;
			}
			ep0_status();
			return;
		}

		case REQ_GET_INTERFACE: {
			uint8_t value = usb_alternate;

			ep0_send(&value, sizeof(value), setup->length);
			return;
		}

		case REQ_GET_STATUS: {
			uint8_t value[2] = { 0, 0 };

			ep0_send(value, sizeof(value), setup->length);
			return;
		}

		case REQ_CLEAR_FEATURE:
		case REQ_SET_FEATURE:
			/*
			 * Only remote wakeup and endpoint halt exist here, and this first stage has
			 * no endpoints to halt yet. Acknowledging keeps the host's enumeration
			 * going, which is what this stage is for.
			 */
			ep0_status();
			return;

		default:
			break;
		}
	}

	/*
	 * A class request from the CDC host driver (SET_LINE_CODING, SET_CONTROL_LINE_STATE) is
	 * accepted without a payload: this link needs no line settings, and refusing them makes
	 * some hosts give up on the function. wLength of zero is a status stage; one with data
	 * still owes the device a read of the OUT packet before the handshake.
	 */
	if (type == REQ_TYPE_CLASS && setup->length == 0) {
		/*
		 * Trial803: SET_ETHERNET_PACKET_FILTER is the one the host actually waits on -- the
		 * driver programmes which frames it wants before bringing the interface up, and a
		 * stall here leaves the link down with no error to see. Directed and broadcast are
		 * accepted from the start so ARP works without the host having to ask.
		 */
		if (setup->request == REQ_SET_ETHERNET_PACKET_FILTER &&
		    (setup->index & 0xffu) == 0u) {
			usb_ecm_filter = setup->value;
			printf("usb: ecm packet filter %#x\n", usb_ecm_filter);
			ep0_status();
			return;
		}
		ep0_status();
		return;
	}

	printf("usb: stall on type %02x req %02x\n", setup->request_type, setup->request);
	ep0_stall(setup->length == 0u);
}

/*
 * One pass of the EP0 state machine. Polled rather than interrupt-driven: the interrupts this
 * controller raises need GIC lines programmed and an ISR in the kernel's exception path, and the
 * first question is whether the register path works at all. A poll of EP0CSR answers that with
 * no other moving parts, and 200 us is far below the time a host waits for a reply.
 */
static bool
ep0_poll(void)
{
	uint32_t csr;
	uint32_t ep_isr = mac_rd(U3D_EPISR) & (EP0ISR | SETUPENDISR);

	/*
	 * Trial799: acknowledge EP0's interrupt before looking at it.
	 *
	 * EP0ISR (bit 0) latched at 0x1 one fifth of a second after the port came up in Trial798
	 * and never went away, and SETUPENDISR sits beside it. The register is write-one-to-clear;
	 * nothing in this driver wrote it after usb_take_over() masked everything, so the endpoint
	 * stayed in "an event is still pending" and the poll below found SETUPPKTRDY clear every
	 * single time.
	 */
	if (ep_isr != 0u) {
		mac_wr(U3D_EPISR, ep_isr);
	}

	csr = mac_rd(U3D_EP0CSR);

	/* A stall the controller is still holding would keep the endpoint shut. */
	if ((csr & EP0_SENTSTALL) != 0u) {
		mac_wr(U3D_EP0CSR, (csr & (EP0_W1C_BITS & ~EP0_SENDSTALL)) | EP0_SENTSTALL);
		csr = mac_rd(U3D_EP0CSR);
	}

	if ((csr & EP0_SETUPPKTRDY) == 0) {
		return false;
	}

	{
		struct usb_setup setup;
		uint32_t count = mac_rd(U3D_RXCOUNT0);

		if (count != sizeof(setup)) {
			ep0_stall(true);
			printf("usb: ep0 invalid setup count %u csr %#x\n", count, csr);
			return true;
		}
		ep0_read_fifo(&setup, count);

		/*
		 * Acknowledge SETUP and select the data direction in one write, as mtu3.ko does.
		 * For no-data requests, the status or stall write acknowledges SETUP.
		 */
		if (setup.length != 0u) {
			uint32_t ack = (csr & (EP0_W1C_BITS & ~EP0_DPHTX)) | EP0_SETUPPKTRDY;

			if ((setup.request_type & 0x80u) != 0u) {
				ack |= EP0_DPHTX;
			}
			mac_wr(U3D_EP0CSR, ack);
		}

		handle_setup(&setup);
	}
	return true;
}

/* ---- bring-up ---- */

static void
usb_probe(void)
{
	uint32_t sts1 = ippc_rd(IP_PW_STS1);
	uint32_t sts2 = ippc_rd(IP_PW_STS2);
	uint32_t vers = ippc_rd(IP_TRUNK_VERS_REG);
	uint32_t dev_cap = ippc_rd(IP_DEV_CAP);
	uint32_t u2 = ippc_rd(U2_CTRL_0P);
	uint32_t otg = ippc_rd(OTG_STS);
	uint32_t conf = mac_rd(U3D_DEVICE_CONF);
	uint32_t ep0 = mac_rd(U3D_EP0CSR);
	uint32_t misc = mac_rd(U3D_MISC_CTRL);
	uint32_t pm = mac_rd(U3D_POWER_MANAGEMENT);

	printf("usb: ip version %#x (%s); dev cap %#x (u3 ports %u)\n",
	    IP_TRUNK_VERS(vers), IP_TRUNK_VERS(vers) >= 0x1003u ? "gen2 qmu" : "old qmu",
	    dev_cap, DEV_U3_PORT_NUM(dev_cap));
	printf("usb: pw sts1 %#x [sys125 %u ref %u syspll %u sleep %u]; sts2 %#x; u2 ctrl %#x [pdn %u dis %u]\n",
	    sts1, (sts1 & SYS125_RST_B_STS) ? 1u : 0u, (sts1 & REF_RST_B_STS) ? 1u : 0u,
	    (sts1 & SYSPLL_STABLE) ? 1u : 0u, (sts1 & IP_SLEEP_STS) ? 1u : 0u,
	    sts2, u2, (u2 & U2_PORT_PDN) ? 1u : 0u, (u2 & U2_PORT_DIS) ? 1u : 0u);
	if (usb_dp_sel != 0) {
		uint32_t v = *(volatile uint32_t *)(uintptr_t)usb_dp_sel;
		printf("usb: dp selector %#x [usb %u]\n", v, (v & USB_DP_SEL_USB) ? 1u : 0u);
	}
	printf("usb: at handover: opstate %#x ltssm %#x dev ctl %#x power %#x softconn %u\n",
	    mac_rd(U3D_USB20_OPSTATE), mac_rd(U3D_LINK_STATE_MACHINE),
	    mac_rd(U3D_DEVICE_CONTROL), mac_rd(U3D_POWER_MANAGEMENT),
	    (mac_rd(U3D_POWER_MANAGEMENT) & SOFT_CONN) ? 1u : 0u);
	printf("usb: otg sts %#x [vbus %u]; device conf %#x [speed %u addr %u]; ep0 csr %#x\n",
	    otg, (otg & SSUSB_VBUS_VALID) ? 1u : 0u, conf, SSUSB_DEV_SPEED(conf),
	    (conf & DEV_ADDR_MSK) >> 24, ep0);
	printf("usb: power mgmt %#x [softconn %u suspendm %u hs %u]; misc %#x [vbus frc %u on %u]\n",
	    pm, (pm & SOFT_CONN) ? 1u : 0u, (pm & SUSPENDM_ENABLE) ? 1u : 0u,
	    (pm & HS_ENABLE) ? 1u : 0u, misc,
	    (misc & MISC_VBUS_FRC_EN) ? 1u : 0u, (misc & MISC_VBUS_ON) ? 1u : 0u);
}

/*
 * Take the port over, keeping what the loader set up. Nothing here resets the controller: it is
 * live, its clocks are running, and a reset would put the phy through a power sequence this
 * driver has no business repeating (the three syscon resets did exactly that to the UFS
 * controller and it never came back). What is cleared is state that belonged to fastboot:
 *
 *   the device address (6, left from LK's own enumeration) -- a host would refuse to talk to a
 *   device that answers to an address it never assigned
 *   EP0's stale CSR bits
 *   the interrupts, which this stage does not use and which would otherwise sit pending
 *
 * and what is set is what makes the port answer a host at all: the high-speed function, the
 * automatic U2/U3 switch, and the D+ pullup.
 */
/*
 * u2_phy_slew_rate_calibrate(), the half of the vendor's power_on path that runs after the vbus
 * comparator is set. A ring oscillator is fed into the phy's frequency meter, the result is compared
 * against the 26 MHz reference, and the answer goes into the HS transmitter's slew control.
 *
 * Skipped when the device tree supplies mediatek,eye-src, which xaga's does not -- so on this board
 * it always runs, and the fact that every U2FREQ register reads 0 at handover says it never has.
 */
static void
usb_phy_slew_rate_calibrate(void)
{
	uint32_t fm_out, tmp, calib;

	/* enable USB ring oscillator */
	phy_set(XSP_USBPHYACR5, P2A5_RG_HSTX_SRCAL_EN);
	delay(1);

	/* enable free run clock */
	phy_set(XSP_U2FREQ_FMMONR1, P2F_RG_FRCK_EN);

	/* set cycle count as 1024 */
	phy_update(XSP_U2FREQ_FMCR0, P2F_RG_CYCLECNT, XSP_FM_DET_CYCLE_CNT);

	/* enable frequency meter */
	phy_set(XSP_U2FREQ_FMCR0, P2F_RG_FREQDET_EN);

	for (uint32_t spin = 0; spin < 200u; spin++) {
		if (phy_rd(XSP_U2FREQ_FMMONR1) & P2F_USB_FM_VALID) {
			break;
		}
		delay(10);
	}

	fm_out = phy_rd(XSP_U2FREQ_MMONR0);

	/* disable frequency meter */
	phy_clear(XSP_U2FREQ_FMCR0, P2F_RG_FREQDET_EN);

	/* disable free run clock */
	phy_clear(XSP_U2FREQ_FMMONR1, P2F_RG_FRCK_EN);

	if (fm_out != 0u) {
		/* (1024 / FM_OUT) x reference clock frequency x coefficient */
		tmp = XSP_REF_CLK * XSP_SLEW_RATE_COEF;
		tmp = (tmp * XSP_FM_DET_CYCLE_CNT) / fm_out;
		calib = (tmp + XSP_SR_COEF_DIVISOR / 2u) / XSP_SR_COEF_DIVISOR;
	} else {
		/* if FM detection fail, set default value */
		calib = 3u;
	}

	/* set HS slew rate */
	phy_update(XSP_USBPHYACR5, P2A5_RG_HSTX_SRCTRL, calib << 12);

	/* disable USB ring oscillator */
	phy_clear(XSP_USBPHYACR5, P2A5_RG_HSTX_SRCAL_EN);

	printf("usb: slew: fmcr0 %#x fmmonr1 %#x fm_out %u calib %u; acr5 %#x\n",
	    phy_rd(XSP_U2FREQ_FMCR0), phy_rd(XSP_U2FREQ_FMMONR1),
	    fm_out, calib, phy_rd(XSP_USBPHYACR5));
}

/*
 * The phy's reference clock. The device tree names it "ref" under usb2-phy0@11e40000 and Linux
 * enables it in mtk_phy_init() before touching any register. Its gate lives in the apmixed block,
 * which this loader has no driver for, so report where it stands instead of pretending to set it.
 */
static void
usb_phy_ref_clock_report(void)
{
	printf("usb: phy ref clk gate is in apmixed; dtm1 %#x acr0 %#x (live phy has bit5 set)\n",
	    phy_rd(XSP_U2PHYDTM1), phy_rd(XSP_USBPHYACR0));
}

/*
 * The phy, which the loader leaves in whatever state fastboot put it. phy-mtk-xsphy.c splits this
 * in two, and both halves matter:
 *
 *   mtk_phy_init()     u2_phy_instance_init(): turn the BC1.1 path off, turn the interrupt path on;
 *                      u2_phy_props_set(): the four tuning values the device tree carries
 *   mtk_phy_power_on() u2_phy_instance_power_on(): OTG_VBUSCMP_EN, then force VBUSVALID and AVALID
 *                      in the debug/test register
 *                      u2_phy_slew_rate_calibrate(): the ring oscillator measurement
 *
 * The second half is the one that decides whether the port connects at all. A USB phy that does not
 * see VBUS refuses to drive D+, no matter what the controller's soft-connect bit says -- the first
 * version of this file set SOFT_CONN and then read back "device conf 0 ... opstate 0", which is a
 * port whose phy still believes there is no cable. Android forces these two bits as well, which is
 * why its own driver works on the same board.
 */
static void
usb_phy_bring_up(void)
{
	printf("usb: phy before: acr0 %#x acr1 %#x acr4 %#x acr5 %#x acr6 %#x dtm0 %#x dtm1 %#x\n",
	    phy_rd(XSP_USBPHYACR0), phy_rd(XSP_USBPHYACR1), phy_rd(XSP_USBPHYACR4),
	    phy_rd(XSP_USBPHYACR5), phy_rd(XSP_USBPHYACR6),
	    phy_rd(XSP_U2PHYDTM0), phy_rd(XSP_U2PHYDTM1));

	/*
	 * DTM0, which phy-mtk-xsphy.c never touches and phy-mtk-tphy.c:829 opens with.
	 *
	 * The loader hands the phy over with dtm0 = 0x2be00d4, and bit 18 of that is
	 * P2C_FORCE_SUSPENDM: the phy is held in suspend. A phy in suspend does not drive D+, so the
	 * port can have every controller register matching Android's working dump -- soft connect
	 * set, vbus forced, dev ctl 0x99 -- and the host still sees nothing, which is exactly the
	 * wall this driver spent several rounds against.
	 *
	 * tphy clears FORCE_UART_EN (26) and FORCE_SUSPENDM (18) first, then the transceiver select,
	 * the data-in field and the DTM0 part mask. Same order here; xsphy simply omits the block
	 * because on MT6989-and-later the boot chain is expected to have done it.
	 */
	/*
	 * Leave DTM0 alone. The bit table above comes from phy-mtk-tphy.c, and this is an xsphy
	 * part: the two IP blocks do not lay DTM0 out the same way, and the vendor's xsphy module
	 * never writes this register at all. It matters -- the loader hands over dtm0 = 0x2be00d4
	 * and Android enumerates with exactly that value. Clearing the transceiver select, the
	 * data-in field and the part mask turned it into 0x2000000, which is a phy the vendor
	 * never runs, and the port stopped reporting to the host.
	 *
	 * The one clear the vendor module does perform is bit 26 inside power_on, kept below.
	 */
#if USB_PHY_DTM0_RESET == 2
	/*
	 * The narrow clear: bit 26 and bit 18 and nothing else.
	 *
	 * The wide clear below leaves dtm0 = 0x2000000. That is not a value the vendor's own driver
	 * ever produces -- phy-mtk-xsphy.ko, disassembled, never writes DTM0 at all, and the loader
	 * hands over 0x2be00d4. So both of the two states tried so far are states no working phone
	 * runs in: 0x2be00d4 holds the phy in suspend, and 0x2000000 throws away the transceiver
	 * select and the data-in field along with it.
	 *
	 * This variant keeps everything the loader set and lifts only the suspend, which is
	 * 0x2be00d4 & ~(bit18|bit26) = 0x2ba00d4. Worth one round because it is the smallest step
	 * that both lets the phy leave suspend and leaves the rest of the loader's configuration
	 * intact.
	 */
	phy_clear(XSP_U2PHYDTM0, P2D0_FORCE_UART_EN | P2D0_FORCE_SUSPENDM);
#elif USB_PHY_DTM0_RESET
	phy_clear(XSP_U2PHYDTM0, P2D0_FORCE_UART_EN | P2D0_FORCE_SUSPENDM);
	phy_clear(XSP_U2PHYDTM0, P2D0_RG_XCVRSEL | P2D0_RG_DATAIN | P2D0_PART_MASK);
	phy_clear(XSP_U2PHYDTM1, P2D_RG_UART_EN);
#endif

	/* mtk_phy_init(): the BC1.1 path off (it answers charger types, which this port does not
	 * want to be asked about), the interrupt path on */
	phy_clear(XSP_USBPHYACR6, P2A6_RG_BC11_SW_EN);
	phy_set(XSP_USBPHYACR0, P2A0_RG_INTR_EN);

	/* u2_phy_props_set(), the fields that exist for a USB2 phy */
	phy_update(XSP_USBPHYACR1, P2A1_RG_INTR_CAL, BOARD_EFUSE_INTR << 19);
	phy_update(XSP_USBPHYACR1, P2A1_RG_VRT_SEL, BOARD_EYE_VRT << 12);

	/*
	 * u2_phy_instance_power_on(), transcribed from phy-mtk-xsphy.ko rather than from the driver.
	 *
	 * Upstream that function is two writes. In the module -- same silicon, built by the people who
	 * make the part -- it is ten, and the eight extras are the difference between a port whose
	 * registers all match Android's working dump and a port that never reports a single event:
	 *
	 *   dtm0 &= ~(1 << 26)
	 *   dtm1 &= ~(1 << 16)          dtm1 &= ~(1 << 18)
	 *   acr4 &= ~0x300              the "usb20 gpio mode" pair, which parks the pads
	 *   dtm1 &= 0xff41c30b          masks it down to the vendor's notion of a clean DTM1
	 *   acr6 &= ~(1 << 23)
	 *   acr6 |=  (1 << 20)          the vbus comparator -- enabled, not disabled
	 *   dtm1 &= ~0x30 ; dtm1 |= 0x24
	 *   acr6 = (acr6 & 0x3fffffff) | (1 << 30)
	 *
	 * This file previously cleared bit 20 of acr6, reasoning that with no PMIC access the
	 * comparator would compare against a VBUS nobody had confirmed. The module enables it, and
	 * bit 30 appears nowhere in the driver at all.
	 */
	/*
	 * Trial798: the vendor's nine writes, in the vendor's order, on the vendor's registers.
	 *
	 * The version above was a transcription of phy-mtk-xsphy.ko that put two of the writes on
	 * DTM1 where the module puts them on DTM0 -- `dtm1 &= ~(1<<16)` and `dtm1 &= ~(1<<18)`, and
	 * then `dtm1 &= 0xff41c30b` where the mask belongs to DTM0. Neon read the module back and
	 * found it: bit 18 of DTM0 is P2D0_FORCE_SUSPENDM, so clearing bit 18 of DTM1 left the phy
	 * held in suspend the whole time, while bit 16 of DTM1 (RG_UART_EN) was being cleared twice
	 * and the DTM0 mask was being applied to the wrong register.
	 *
	 * That is what the earlier log shows: every controller register matched Android's working
	 * dump -- soft connect set, vbus forced, dev ctl 0x99 -- and no interrupt ever arrived,
	 * because the transceiver was still in suspend.
	 *
	 * Expected afterwards: dtm0 0x2000000, dtm1 0x226, acr4 0x1a, acr6 0x40100442.
	 */
	phy_clear(XSP_U2PHYDTM0, 1u << 26);                          /* FORCE_UART_EN */
	phy_clear(XSP_U2PHYDTM1, 1u << 16);                          /* RG_UART_EN */
	phy_clear(XSP_USBPHYACR4, P2A4_RG_USB20_GPIO_MSK);            /* bits 8..9 */
	phy_clear(XSP_U2PHYDTM0, 1u << 18);                          /* FORCE_SUSPENDM, on DTM0 */
	phy_wr(XSP_U2PHYDTM0, phy_rd(XSP_U2PHYDTM0) & 0xff41c30bu);  /* DTM0, not DTM1 */
	phy_clear(XSP_USBPHYACR6, P2A6_RG_BC11_SW_EN);               /* bit 23 */
	phy_set(XSP_USBPHYACR6, P2A6_RG_OTG_VBUSCMP_EN);             /* bit 20 */
	phy_wr(XSP_U2PHYDTM1, (phy_rd(XSP_U2PHYDTM1) & ~0x30u) | 0x24u); /* VBUSVALID | AVALID */
	phy_wr(XSP_USBPHYACR6, (phy_rd(XSP_USBPHYACR6) & 0x3fffffffu) | (1u << 30));

	/* the module waits ~3.4 s worth of counts here before it returns */
	delay(1000);

	/*
	 * This port is a device and only a device, so the phy is told so rather than left to read
	 * the ID pin: PHY_MODE_USB_DEVICE in phy-mtk-xsphy.c:u2_phy_instance_set_mode() is exactly
	 * FORCE_IDDIG | RG_IDDIG. Without it an OTG phy sits waiting for the ID pin to settle and
	 * never enters the device role on its own.
	 */
	phy_set(XSP_U2PHYDTM1, P2D_FORCE_IDDIG | P2D_RG_IDDIG);

	/*
	 * The U2 PLL, which nothing so far has switched on.
	 *
	 * The frequency meter inside usb_phy_slew_rate_calibrate() has read fm_out = 0 on every run,
	 * which is it failing to measure anything rather than measuring zero. It measures the phy's
	 * ring oscillator against the 26 MHz reference, and a ring oscillator that is not running
	 * produces no count. The oscillator lives behind the U2 PLL.
	 *
	 * phy-mtk-tphy.c switches that PLL on in two places, and phy-mtk-xsphy.c has neither:
	 *
	 *   u2_phy_instance_init()     ACR2 |= PA2_RG_SIF_U2PLL_FORCE_EN   (bit 18)
	 *   u2_phy_pll_26m_set()       ACR0 PREDIV = 0, ACR2 BW = 3,
	 *                              RESV = 0x1bb13b (the 26 MHz feedback divider),
	 *                              RESV1 |= FRA_EN | REFCLK_SEL
	 *
	 * u2_phy_pll_26m_set() is gated on tphy->pdata->sw_pll_48m_to_26m upstream, so it runs only
	 * on the parts whose PLL is fed 48 MHz and has to be told to divide down to 26. This board
	 * wires the phy's "ref" clock straight to clk26m -- see usb2-phy0@11e40000 in the device
	 * tree -- so the divider value is right for a 26 MHz input either way, and writing it is
	 * harmless if the boot chain already did.
	 *
	 * ACR0 bit 15, PA0_RG_U2PLL_FORCE_ON, is not in that list. It is the "run the PLL whether or
	 * not anything asked for it" bit, and it is the one adb-hosted board bring-up always sets on
	 * this IP. Without a PLL there is no transceiver, and a transceiver-less phy cannot present
	 * the 1.5 kOhm pull-up on D+ no matter what SOFT_CONN says -- which is the one explanation
	 * left that fits every reading so far.
	 */
#if USB_PHY_PLL
	phy_update(XSP_USBPHYACR0, P2A0_USB20_PLL_PREDIV, 0u);
	phy_set(XSP_USBPHYACR2, P2A2_RG_SIF_U2PLL_FORCE_EN);
	phy_update(XSP_USBPHYACR2, P2A2_RG_U2PLL_BW, 3u << 19);
	phy_wr(XSP_U2PHYA_RESV, P2R_RG_U2PLL_FBDIV_26M);
	phy_set(XSP_U2PHYA_RESV1, P2R_RG_U2PLL_REFCLK_SEL | P2R_RG_U2PLL_FRA_EN);
	phy_set(XSP_USBPHYACR0, P2A0_RG_U2PLL_FORCE_ON);
	delay(200);
	printf("usb: pll: acr0 %#x acr2 %#x resv %#x resv1 %#x dcr0 %#x\n",
	    phy_rd(XSP_USBPHYACR0), phy_rd(XSP_USBPHYACR2), phy_rd(XSP_U2PHYA_RESV),
	    phy_rd(XSP_U2PHYA_RESV1), phy_rd(XSP_U2PHYDCR0));
#endif

	/* the tail of mtk_phy_power_on() */
	usb_phy_slew_rate_calibrate();
	usb_phy_ref_clock_report();

	printf("usb: phy after:  acr0 %#x acr1 %#x acr4 %#x acr5 %#x acr6 %#x dtm0 %#x dtm1 %#x\n",
	    phy_rd(XSP_USBPHYACR0), phy_rd(XSP_USBPHYACR1), phy_rd(XSP_USBPHYACR4),
	    phy_rd(XSP_USBPHYACR5), phy_rd(XSP_USBPHYACR6),
	    phy_rd(XSP_U2PHYDTM0), phy_rd(XSP_U2PHYDTM1));
}

/* Program EP0's packet size and event enables, as mtu3_ep0_setup() does. */
static void
ep0_configure(void)
{
	uint32_t csr = (mac_rd(U3D_EP0CSR) & ~EP0_MAXPKTSZ_MSK) & EP0_W1C_BITS;

	mac_wr(U3D_EP0CSR, csr | EP0_MAXPKTSZ(USB_EP0_MAXPACKET_HS));
	mac_wr(U3D_EPIESR, EP0ISR | SETUPENDISR);
}

/*
 * ---- EP2, the ECM data endpoint ----
 *
 * Trial801 configures the endpoint and its lifetime only; the packets themselves arrive in
 * Trial802. Keeping the two apart means a failure here is unambiguously a register problem.
 *
 * The values are the ones in STAGE2-PLAN.md section 1, which came from mtu3.ko:mtu3_config_ep
 * (0x7c78 / 0x7d20), not from the Linux driver -- the vendor module enables DMAREQEN and this
 * path deliberately does not, because the plan is PIO until the endpoint is known to work.
 */
static bool ep2_ready;

/* Trial802: the data path's buffers and counters, declared here because ep2_disable() clears them. */
#define EP2_FRAME_MAX   1514u   /* the largest Ethernet frame, as in HAKIOS_NET_FRAME_MAX */
static uint8_t ep2_rx_frame[EP2_FRAME_MAX];
static uint32_t ep2_rx_len;
static bool ep2_rx_overflow;
static uint8_t ep2_tx_frame[EP2_FRAME_MAX];
static uint32_t ep2_tx_len;
static uint32_t ep2_tx_off;
static bool ep2_tx_active;
static bool ep2_tx_zlp;
static uint64_t gUsbPasses;
static uint64_t gUsbRxSeen;
static uint32_t ep2_rx_packets;
static uint32_t ep2_tx_packets;
static uint32_t ep2_zlp_count;

static bool
ep2_qmu_left_active(void)
{
	uint32_t tx = mac_rd(U3D_TXQCSR2);
	uint32_t rx = mac_rd(U3D_RXQCSR2);
	bool busy = false;

	/*
	 * fastboot leaves the QMU running if it was using the endpoint. A queue that is still
	 * active would fight PIO for the FIFO, so stop it and wait for the hardware to agree.
	 */
	if ((tx & QMU_ACTIVE) != 0u) {
		mac_wr(U3D_TXQCSR2, QMU_STOP);
		for (unsigned i = 0; i < 1000u; i++) {
			if ((mac_rd(U3D_TXQCSR2) & QMU_ACTIVE) == 0u) break;
			delay(1);
		}
		busy |= (mac_rd(U3D_TXQCSR2) & QMU_ACTIVE) != 0u;
	}
	if ((rx & QMU_ACTIVE) != 0u) {
		mac_wr(U3D_RXQCSR2, QMU_STOP);
		for (unsigned i = 0; i < 1000u; i++) {
			if ((mac_rd(U3D_RXQCSR2) & QMU_ACTIVE) == 0u) break;
			delay(1);
		}
		busy |= (mac_rd(U3D_RXQCSR2) & QMU_ACTIVE) != 0u;
	}
	return busy;
}

static void
ep2_reset_pulse(void)
{
	/*
	 * EP_RST is level-held, like EP0's: raise, wait, clear. Leaving it raised holds the
	 * endpoint in reset and nothing ever arrives, which is exactly the trap EP0 fell into.
	 */
	mac_set(U3D_EP_RST, EP2_RST_BOTH);
	delay(1);
	mac_clear(U3D_EP_RST, EP2_RST_BOTH);
}

static void
ep2_disable(void)
{
	if (!ep2_ready) {
		return;
	}
	ep2_ready = false;

	/* Trial804: tell the stack, then the host */
	ecm_set_link(false);

	/* Trial803: tell the host the carrier went away before tearing the endpoint down */
	ep1_report_link(false);

	/* Trial802: a half-received frame and an in-flight transmission do not survive */
	ep2_rx_len = 0;
	ep2_rx_overflow = false;
	ep2_tx_active = false;
	ep2_tx_zlp = false;
	ep2_tx_off = 0;

	/* close the event sources first, then stop the endpoint, then reset it */
	mac_wr(U3D_EPIECR, EP2_ISR_BOTH);
	mac_clear(U3D_DEV_LINK_INTR_ENABLE, 0u);        /* nothing extra; kept for symmetry */

	mac_wr(U3D_TX2CSR0, 0u);
	mac_wr(U3D_TX2CSR1, 0u);
	mac_wr(U3D_TX2CSR2, 0u);
	mac_wr(U3D_RX2CSR0, 0u);
	mac_wr(U3D_RX2CSR1, 0u);
	mac_wr(U3D_RX2CSR2, 0u);

	ep2_reset_pulse();
	mac_wr(U3D_EPISR, EP2_ISR_BOTH);                /* drop anything latched */

	printf("usb: ep2 disabled; tx2csr0 %#x rx2csr0 %#x episr %#x epier %#x\n",
	    mac_rd(U3D_TX2CSR0), mac_rd(U3D_RX2CSR0),
	    mac_rd(U3D_EPISR) & EP2_ISR_BOTH, mac_rd(U3D_EPIER) & EP2_ISR_BOTH);
}

/* ---- Trial902: /dev/hlog and /dev/hakios-return, folded in here so the build picks them up ---- */

/*
 * The log's own lock, which subr_log.c keeps to itself: it is declared there and nowhere in a
 * header. Reading the ring without it would race printf(), and printf() runs on every
 * processor, so the declaration is repeated here rather than the lock skipped.
 */
extern char *debug_buf_base, *debug_buf_ptr;
extern void bsd_log_lock_safe(void);
extern void bsd_log_unlock(void);

/* Trial902: the run's clean ending, the same one the time limit reaches. */
extern void loader_return(void);
extern bool hakios_vcp_can_return(void);

/*
 * Two small character devices for debugging a running kernel.
 *
 * /dev/hlog          a read-only view of the kernel's own message buffer, so the host can watch
 *                    the log while the phone runs instead of waiting for the run to end and
 *                    reading it off the flash. The buffer XNU already keeps is the one used --
 *                    struct msgbuf, exposed as msgbufp -- so nothing is duplicated and the
 *                    printf() path is untouched.
 *
 * /dev/hakios-return  written to, it ends the run and hands the phone back to the loader the
 *                    same way the run's time expiring does. That is what makes a long
 *                    loader_return_after comfortable: the run can last ten minutes, and be cut
 *                    short in a second once the work is done.
 *
 * The read side is a plain byte stream with a position, so the reader keeps an offset and asks
 * for what is new. Reading from offset 0 gives the log from the first line of boot, which is
 * exactly what the flash-based route could never show while the kernel was still alive.
 */


/* The same path the run's time expiring takes; it does not return. */
extern void hakios_request_return(const char *why);
extern bool hakios_mali610_stop(void);
extern void hakios_mt6895_headset_stop(void);
extern void hakios_mt6895_ovl_prepare_return(void);
extern void hakios_mt6895_ufs_twoblock_stop(void);

#define HLOG_NAME       "hlog"
#define HRETURN_NAME    "hakios-return"

static int hlog_major = -1;
static int hreturn_major = -1;

/*
 * Walk the message buffer and produce the byte at `position`, with position 0 being the oldest
 * character still held. The buffer is a ring: msg_bufx is where the next character goes and
 * msg_size is how big it is, so the logical order starts at msg_bufx and wraps.
 *
 * The text is copied out under the same lock printf() uses, one chunk at a time, rather than
 * taking a snapshot of the whole ring: the ring is up to a quarter of a megabyte and this runs
 * for every read the host asks for.
 */
static uint32_t
hlog_total(void)
{
	struct msgbuf *buffer = msgbufp;
	uint32_t total;

	if (buffer == NULL || buffer->msg_magic != MSG_MAGIC) {
		return 0;
	}
	bsd_log_lock_safe();
	total = (uint32_t)buffer->msg_size;
	bsd_log_unlock();
	return total;
}

/*
 * Produce the log as a linear byte stream, the way log_dmesg() does it: start at the write
 * pointer, walk the ring once, and keep only the bytes that are really there.
 *
 * Two things the first version got wrong. It started at msg_bufx and copied raw bytes, so the
 * region past the newest character -- which is zeroes, not text -- came back as the answer.
 * And it did not skip NULs, which is what the buffer holds in the parts that have never been
 * written. Both are handled here: NUL is skipped and the walk wraps once.
 *
 * The result is cached in a per-read scratch, because a reader that asks for offset 0 wants the
 * whole log and the host reads it in chunks; linearising it for every chunk would be quadratic.
 */
#define HLOG_LINEAR_MAX     (256u * 1024u)
static char hlog_linear[HLOG_LINEAR_MAX];
static uint32_t hlog_linear_len;
static uint64_t hlog_linear_tick;

static void
hlog_linearize(void)
{
	struct msgbuf *buffer = msgbufp;
	uint64_t now = mach_absolute_time();
	uint32_t produced = 0;
	uint32_t walked;

	if (buffer == NULL || buffer->msg_magic != MSG_MAGIC || buffer->msg_bufc == NULL) {
		hlog_linear_len = 0;
		return;
	}
	/* rebuilding costs a walk of up to a quarter megabyte; once a second is plenty */
	uint64_t refresh_ticks;
	nanoseconds_to_absolutetime(NSEC_PER_SEC, &refresh_ticks);
	if (hlog_linear_len != 0 && now - hlog_linear_tick < refresh_ticks) {
		return;
	}

	/*
	 * Trial903: a plain-ASCII header, always first in the stream.
	 *
	 * If the host receives this line, the kernel side produced bytes and uiomove() carried them;
	 * whatever follows then says what the message buffer itself looks like. With this in place
	 * an empty answer can only mean the read never reached here at all, which is a different
	 * problem from the buffer being empty.
	 */
	{
		char header[160];
		int written;

		written = snprintf(header, sizeof(header),
		    "HLOG magic=%#x size=%d bufx=%d bufr=%d bufc=%p dbg=%p..%p\n\n",
		    buffer->msg_magic, buffer->msg_size, buffer->msg_bufx, buffer->msg_bufr,
		    (void *)buffer->msg_bufc, (void *)debug_buf_base, (void *)debug_buf_ptr);
		for (int i = 0; i < written && produced < HLOG_LINEAR_MAX - 1; i++) {
			hlog_linear[produced++] = header[i];
		}
	}

	{
		uint32_t body_start = produced;
		uint32_t msg_size = buffer->msg_size > 0 ? (uint32_t)buffer->msg_size : 0u;
		uint32_t write_pos = (msg_size != 0u && buffer->msg_bufx >= 0 &&
		    (uint32_t)buffer->msg_bufx < msg_size) ? (uint32_t)buffer->msg_bufx : 0u;

		/*
		 * Keep the NEWEST tail of msgbuf (up to HLOG_LINEAR_MAX) rather than the oldest
		 * prefix, so logs past the first 256 KB are never truncated away.
		 */
		bsd_log_lock_safe();
		for (walked = 0; walked < msg_size && produced < HLOG_LINEAR_MAX - 1; walked++) {
			uint32_t index = write_pos + msg_size - 1u - walked;
			char c;

			if (index >= msg_size) {
				index -= msg_size;
			}
			c = buffer->msg_bufc[index];
			if (c == 0) {
				continue;               /* never written, not part of the log */
			}
			hlog_linear[produced++] = c;
		}
		bsd_log_unlock();

		for (uint32_t lo = body_start, hi = produced; lo + 1u < hi; lo++, hi--) {
			char tmp = hlog_linear[lo];

			hlog_linear[lo] = hlog_linear[hi - 1u];
			hlog_linear[hi - 1u] = tmp;
		}
	}

	hlog_linear[produced] = 0;
	hlog_linear_len = produced;
	hlog_linear_tick = now;



}

static int
hlog_read_locked(char *destination, uint32_t want, uint32_t at)
{
	uint32_t available;

	hlog_linearize();
	if (at >= hlog_linear_len) {
		return 0;
	}
	available = hlog_linear_len - at;
	if (want > available) {
		want = available;
	}
	memcpy(destination, hlog_linear + at, want);
	return (int)want;
}

static int
hlog_open(dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *process)
{
	(void)dev;
	return 0;
}

static int
hlog_close(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused struct proc *process)
{
	return 0;
}

static int
hlog_read(dev_t dev, struct uio *uio, __unused int flags)
{
	char chunk[1024];
	uint32_t size;
	int error = 0;

	(void)dev;

	/*
	 * Trial903: serve the linearised length, not msg_size.
	 *
	 * The first version took hlog_total() -- which returns msg_size, a full megabyte -- as the
	 * bound while hlog_read_locked() answers from the linearised copy, whose length is only what
	 * the walk actually produced. With the bound larger than the data, the loop asked for
	 * offsets past the end and got zero back each time, so a buffer holding thousands of lines
	 * answered every read with nothing. That is the whole reason /dev/hlog came back empty
	 * while the log on the flash was complete.
	 */
	hlog_linearize();
	size = hlog_linear_len;
	if (size == 0) {
		return 0;
	}

	/*
	 * Trial902f: one line saying what the buffer looks like, written through printf() so that
	 * it lands in the same buffer being read -- if this line shows up in the answer, the walk
	 * and the buffer agree about where the log is, and any remaining emptiness is elsewhere.
	 */
	{
		static bool said;

		if (!said) {
			said = true;
			printf("hlog: magic %#x size %d bufx %d bufr %d\n",
			    msgbufp->msg_magic, msgbufp->msg_size,
			    msgbufp->msg_bufx, msgbufp->msg_bufr);
		}
	}

	while (uio_resid(uio) > 0) {
		uint32_t at = (uint32_t)uio_offset(uio);
		uint32_t want;
		int got;

		if (at >= size) {
			break;                          /* nothing beyond the buffer */
		}
		want = MIN((uint32_t)sizeof(chunk), size - at);
		want = MIN(want, (uint32_t)uio_resid(uio));

		/*
		 * Trial902f: no lock here. hlog_read_locked() -> hlog_linearize() takes the log's own
		 * lock, and taking it twice on the same thread deadlocks -- which is what made every
		 * read come back empty: the ioctl returned before the first byte was produced.
		 */
		got = hlog_read_locked(chunk, want, at);

		if (got <= 0) {
			break;
		}
		error = uiomove(chunk, got, uio);
		if (error != 0) {
			break;
		}
	}
	return error;
}

static int
hlog_write(__unused dev_t dev, __unused struct uio *uio, __unused int flags)
{
	return EPERM;                           /* the log belongs to printf() alone */
}

static const struct cdevsw hlog_cdevsw = {
	.d_open = hlog_open, .d_close = hlog_close, .d_read = hlog_read, .d_write = hlog_write,
	.d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

/*
 * /dev/hakios-return: any write ends the run. The value written is not looked at -- the fact of
 * the write is the request -- which keeps the protocol on the other side to one line.
 */
static int
hreturn_open(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused struct proc *process)
{
	return 0;
}

static int
hreturn_close(__unused dev_t dev, __unused int flags, __unused int devtype,
    __unused struct proc *process)
{
	return 0;
}

static int
hreturn_read(__unused dev_t dev, __unused struct uio *uio, __unused int flags)
{
	return EPERM;
}

static int
hreturn_write(__unused dev_t dev, __unused struct uio *uio, __unused int flags)
{
	char command[64];
	uint32_t take = MIN((uint32_t)uio_resid(uio), (uint32_t)sizeof(command) - 1);
	int error;

	if (take == 0) {
		hakios_request_return("a bare write to /dev/hakios-return");
		return 0;
	}
	error = uiomove(command, take, uio);
	if (error != 0) {
		return error;
	}
	command[take] = 0;
	hakios_request_return(command);
	return 0;
}

static const struct cdevsw hreturn_cdevsw = {
	.d_open = hreturn_open, .d_close = hreturn_close, .d_read = hreturn_read,
	.d_write = hreturn_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop, .d_reset = eno_reset,
	.d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

void
hakios_hlog_start(void)
{
	/*
	 * Trial902b: cdevsw_add() only registers the switch table -- it does not make a node, which
	 * is why the first run found neither device in /dev. devfs_make_node() is what puts the
	 * entry there, the same pair hakios.audio.c uses.
	 */
	if (hlog_major < 0) {
		hlog_major = cdevsw_add(-1, &hlog_cdevsw);
		if (hlog_major < 0) {
			printf("hlog: cdevsw_add failed\n");
			return;
		}
		if (devfs_make_node(makedev(hlog_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
		    0444, HLOG_NAME) == NULL) {
			printf("hlog: cannot make /dev/%s (major %d)\n", HLOG_NAME, hlog_major);
			return;
		}
		printf("hlog: /dev/%s major %d, %u bytes of kernel log\n",
		    HLOG_NAME, hlog_major, hlog_total());
	}
	if (hreturn_major < 0) {
		hreturn_major = cdevsw_add(-1, &hreturn_cdevsw);
		if (hreturn_major < 0) {
			printf("hlog: cdevsw_add failed for the return knob\n");
			return;
		}
		if (devfs_make_node(makedev(hreturn_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
		    0222, HRETURN_NAME) == NULL) {
			printf("hlog: cannot make /dev/%s (major %d)\n", HRETURN_NAME, hreturn_major);
			return;
		}
		printf("hlog: /dev/%s major %d\n", HRETURN_NAME, hreturn_major);
	}
}

/*
 * Ending the run early.
 *
 * loader_return() is the same path the run's time expiring takes: it stops the other processors,
 * asks every driver to quiesce, linearises the log and hands it to the loader, and leaves the
 * storage lease in the restored state. Calling anything else -- a reset, a jump -- would skip
 * some of that and the loader would refuse to start Android the next time.
 *
 * It does not return, so the caller's answer to the host has to be sent before this is reached.
 * hakid writes the reply first and sleeps briefly for the same reason.
 */
void
hakios_request_return(const char *why)
{
	printf("hlog: return requested (%s); handing the phone back\n",
	    (why != NULL && why[0] != 0) ? why : "no reason given");
	/*
	 * Refuse *before* the teardown below: those stops (UFS twoblock, GPU,
	 * headset, OVL) are one-way, and doing them for a RETURN the VCP will
	 * refuse leaves the system running with its data volume dead.
	 */
	if (!hakios_vcp_can_return()) {
		printf("hlog: return refused before teardown; system stays up\n");
		return;
	}
	/*
	 * Trial927: stop the GPU here, where the machine is still a machine.
	 *
	 * hakios_mali610_quiesce() runs from loader_return(), which by then has stopped the other
	 * processors and masked every interrupt (psci_smp.c:297 does DAIFSet DAIFSC_ALL before the
	 * quiesce hooks are reached). The six-step stop needs a running clock to poll with and a bus
	 * that is not in the middle of a transition -- the manual version of the same steps, run
	 * from a system call with everything alive, finishes in twelve milliseconds and the phone
	 * comes back in thirty-two seconds. Run from the return path it does not finish at all.
	 *
	 * So it happens first, before loader_return() narrows the world. quiesce() still calls it,
	 * and the guard there makes that second call a no-op.
	 */
	hakios_mt6895_headset_stop();
	hakios_mali610_stop();
	hakios_mt6895_ovl_prepare_return();
	hakios_mt6895_ufs_twoblock_stop();

	loader_return();
	/* loader_return() only returns when the VCP refused the hand-back; the
	 * system is still whole, so answer the caller instead of spinning. */
	printf("hlog: return refused; system stays up\n");
}


/* ---- Trial804: the frames meet the network stack ---- */

/*
 * One ifnet on en0, backed by this endpoint. The contract in bsd/sys/hakios.net.h asks for
 * three things: a transmit hook that copies the frame and returns at once, an input call for
 * every frame that arrives, and a link-state call when the carrier changes.
 *
 * The USB thread is the only thing that touches the endpoint, so transmit() never talks to
 * hardware -- it queues the copy and lets the thread send it. That keeps the "one thread owns
 * the MMIO" rule the rest of this file follows.
 */
/*
 * Trial939: 8 slots is one millisecond of traffic at the rate this link should reach, and a TCP
 * sender in slow start bursts past that. 32 frames is ~48 KB, which covers the burst a receiver
 * sees before its first ack, at a memory cost this kernel can spare.
 */
#define ECM_TX_QUEUE_DEPTH      32
#define HAKIOS_ECM_UNIT         0
#define HAKIOS_ECM_MAC0         0x02
#define HAKIOS_ECM_MAC1         0x00
#define HAKIOS_ECM_MAC2         0x00
#define HAKIOS_ECM_MAC3         0x00
#define HAKIOS_ECM_MAC4         0x68
#define HAKIOS_ECM_MAC5         0x02

static struct {
	uint8_t data[ECM_TX_QUEUE_DEPTH][EP2_FRAME_MAX];
	uint32_t len[ECM_TX_QUEUE_DEPTH];
	unsigned head;
	unsigned tail;
	unsigned count;
	lck_mtx_t lock;
	bool up;
} ecm_tx;
static LCK_GRP_DECLARE(ecm_lck_grp, "hakios-usb-ecm");

static bool ecm_attached;
static bool ecm_loopback;        /* Trial802's echo, kept for testing without an ifnet */
static uint32_t ecm_in_count;
static uint32_t ecm_out_count;
static bool ecm_link_up;

static bool
ecm_transmit(mbuf_t packet, size_t length)
{
	bool queued = false;

	if (length < 14u || length > EP2_FRAME_MAX) {
		return false;
	}
	lck_mtx_lock(&ecm_tx.lock);
	if (ecm_tx.up && ecm_tx.count < ECM_TX_QUEUE_DEPTH) {
		unsigned slot = ecm_tx.head;

		if (mbuf_copydata(packet, 0, length, ecm_tx.data[slot]) == 0) {
			ecm_tx.len[slot] = (uint32_t)length;
			ecm_tx.head = (ecm_tx.head + 1u) % ECM_TX_QUEUE_DEPTH;
			ecm_tx.count++;
			queued = true;
		}
	}
	lck_mtx_unlock(&ecm_tx.lock);
	return queued;
}

/* Take the next frame the stack handed over. Called from the USB thread only. */
static bool
ecm_tx_pop(uint8_t *dst, uint32_t *length)
{
	bool got = false;

	lck_mtx_lock(&ecm_tx.lock);
	if (ecm_tx.count != 0u) {
		unsigned slot = ecm_tx.tail;

		for (uint32_t i = 0; i < ecm_tx.len[slot]; i++) {
			dst[i] = ecm_tx.data[slot][i];
		}
		*length = ecm_tx.len[slot];
		ecm_tx.tail = (ecm_tx.tail + 1u) % ECM_TX_QUEUE_DEPTH;
		ecm_tx.count--;
		got = true;
	}
	lck_mtx_unlock(&ecm_tx.lock);
	return got;
}

static void
ecm_set_link(bool up)
{
	if (ecm_link_up == up) {
		return;
	}
	ecm_link_up = up;
	lck_mtx_lock(&ecm_tx.lock);
	ecm_tx.up = up && ecm_attached;
	if (!up) {
		ecm_tx.head = ecm_tx.tail = ecm_tx.count = 0;
	}
	lck_mtx_unlock(&ecm_tx.lock);

	if (ecm_attached) {
		hakios_net_link_state_unit(HAKIOS_ECM_UNIT, up);
	}
	printf("usb: ecm link %s\n", up ? "up" : "down");
}

static const struct hakios_net_link ecm_link = {
	.name = "usb-ecm",
	.unit = HAKIOS_ECM_UNIT,
	.address = { HAKIOS_ECM_MAC0, HAKIOS_ECM_MAC1, HAKIOS_ECM_MAC2,
	    HAKIOS_ECM_MAC3, HAKIOS_ECM_MAC4, HAKIOS_ECM_MAC5 },
	.wireless = false,              /* a cable: the stack must not treat it as a radio */
	.up = false,                    /* wait for the carrier, which arrives with alt 1 */
	.transmit = ecm_transmit,
	.poll = NULL,                   /* the USB thread polls; the stack needs no poll hook */
};

/*
 * Attach once, on the first alt 1. Re-attaching on every enumeration would fail: the ifnet
 * already exists and hakios_net_attach() says so rather than making a second one.
 */
static void
ecm_attach(void)
{
	if (ecm_attached) {
		lck_mtx_lock(&ecm_tx.lock);
		ecm_tx.up = ecm_link_up;
		lck_mtx_unlock(&ecm_tx.lock);
		if (ecm_link_up) {
			hakios_net_link_state_unit(HAKIOS_ECM_UNIT, true);
		}
		return;
	}
	if (!hakios_net_attach(&ecm_link)) {
		printf("usb: ecm could not attach to en%u; the endpoint stays usable but the "
		    "stack will not see it\n", HAKIOS_ECM_UNIT);
		return;
	}
	ecm_attached = true;
	lck_mtx_lock(&ecm_tx.lock);
	ecm_tx.up = ecm_link_up;
	lck_mtx_unlock(&ecm_tx.lock);
	printf("usb: ecm attached to en%u, MAC 02:00:00:00:68:02\n", HAKIOS_ECM_UNIT);
}


/* ---- Trial802: the PIO data path ---- */

/*
 * Everything here runs on the USB thread and is the only thing that touches these registers.
 * The host side of the test is a bulk loopback: whatever it writes to 0x02 comes back on 0x82.
 */

#define EP2_MPS         512u

static void
ep2_fifo_write(const uint8_t *src, uint32_t length)
{
	vm_offset_t fifo = usb_mac + U3D_FIFO2;
	const uint8_t *in = src;

	/* same split as EP0: the FIFO counts bytes per access, so the tail uses narrower writes */
	while (length >= 4u) {
		uint32_t value = (uint32_t)in[0] | ((uint32_t)in[1] << 8) |
		    ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);

		*(volatile uint32_t *)fifo = value;
		in += 4;
		length -= 4;
	}
	if ((length & 2u) != 0u) {
		*(volatile uint16_t *)fifo = (uint16_t)in[0] | ((uint16_t)in[1] << 8);
		in += 2;
	}
	if ((length & 1u) != 0u) {
		*(volatile uint8_t *)fifo = in[0];
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
ep2_fifo_read(uint8_t *dst, uint32_t length)
{
	vm_offset_t fifo = usb_mac + U3D_FIFO2;
	uint8_t *out = dst;

	/*
	 * The plan's rule: read whole words while they are there, and for a tail of one to three
	 * bytes read one more word and keep only the bytes wanted. Reading a byte at a time would
	 * desynchronise the FIFO.
	 */
	while (length >= 4u) {
		uint32_t value = *(volatile uint32_t *)fifo;

		out[0] = (uint8_t)(value & 0xff);
		out[1] = (uint8_t)((value >> 8) & 0xff);
		out[2] = (uint8_t)((value >> 16) & 0xff);
		out[3] = (uint8_t)((value >> 24) & 0xff);
		out += 4;
		length -= 4;
	}
	if (length != 0u) {
		uint32_t value = *(volatile uint32_t *)fifo;

		for (uint32_t i = 0; i < length; i++) {
			out[i] = (uint8_t)((value >> (8 * i)) & 0xff);
		}
	}
	__asm__ volatile ("dsb sy" ::: "memory");
}

/*
 * Take every packet the endpoint has ready. A packet shorter than the maximum packet size ends
 * the frame; an exact multiple is ended by a zero-length packet, which is why the host sends one.
 */
static void
ep2_out_service(void)
{
	for (unsigned round = 0; round < 8u; round++) {
		uint32_t csr = mac_rd(U3D_RX2CSR0);
		uint32_t count;
		uint32_t take;

		if ((csr & EP_RXPKTRDY) == 0u) {
			break;
		}
		count = (mac_rd(U3D_RX2CSR3) >> 16) & 0xffffu;

		if (count > EP2_MPS) {
			printf("usb: ep2 out bad count %u csr %#x; resetting the endpoint\n", count, csr);
			ep2_reset_pulse();
			mac_wr(U3D_EPISR, EP2_ISR_BOTH);
			mac_wr(U3D_EPIESR, EP2_ISR_BOTH);
			ep2_rx_len = 0;
			ep2_rx_overflow = false;
			break;
		}

		take = count;
		if (ep2_rx_len + take > EP2_FRAME_MAX) {
			if (!ep2_rx_overflow) {
				printf("usb: ep2 out frame over %u bytes; dropping\n", EP2_FRAME_MAX);
			}
			ep2_rx_overflow = true;
			take = 0;
		} else if (take != 0u) {
			ep2_fifo_read(ep2_rx_frame + ep2_rx_len, take);
			ep2_rx_len += take;
		}
		ep2_rx_packets++;

		/* release the packet: acknowledge the FIFO and let the next slot open */
		mac_wr(U3D_RX2CSR0, (csr & EP_RX_CSR_KEEP) | EP_RXPKTRDY);
		mac_wr(U3D_EPISR, EP_ISR_RX(2));

		if (count < EP2_MPS) {
			if (ep2_rx_overflow) {
				ep2_rx_overflow = false;
			} else if (ep2_rx_len != 0u) {
				/*
				 * Trial804: a whole frame -- hand it to the network stack, which copies it.
				 * The loopback that Trial802 used lives on behind the ecm_loopback switch so
				 * the data path can still be checked without an ifnet in the way.
				 */
				if (ecm_loopback) {
					if (ep2_rx_len <= sizeof(ep2_tx_frame) && !ep2_tx_active) {
						for (uint32_t i = 0; i < ep2_rx_len; i++) {
							ep2_tx_frame[i] = ep2_rx_frame[i];
						}
						ep2_tx_len = ep2_rx_len;
						ep2_tx_off = 0;
						ep2_tx_active = true;
						ep2_tx_zlp = (ep2_rx_len % EP2_MPS) == 0u;
					}
				} else if (ep2_rx_len >= 14u && ecm_link_up) {
					hakios_net_input_unit(HAKIOS_ECM_UNIT, ep2_rx_frame, ep2_rx_len);
					ecm_in_count++;
				}
			}
			ep2_rx_len = 0;
		}
	}
}

/* Send at most one packet per call, so EP0 keeps getting served while a frame is in flight. */
static void
ep2_in_service(void)
{
	uint32_t csr;
	uint32_t chunk;
	uint32_t epi;

	if (!ep2_tx_active && !ecm_loopback && ecm_link_up) {
		/*
		 * Trial804: nothing in flight, so ask the stack whether it has a frame. The copy is
		 * taken under the queue lock and the lock is dropped before any register is touched.
		 */
		uint32_t queued = 0;

		if (ecm_tx_pop(ep2_tx_frame, &queued)) {
			ep2_tx_len = queued;
			ep2_tx_off = 0;
			ep2_tx_active = true;
			ep2_tx_zlp = (queued % EP2_MPS) == 0u;
		}
	}
	if (!ep2_tx_active) {
		return;
	}
	csr = mac_rd(U3D_TX2CSR0);
	if ((csr & (EP_TXPKTRDY | EP_TX_FIFOFULL)) != 0u) {
		return;         /* the previous packet has not gone yet */
	}

	/*
	 * Trial802b: one state machine, two kinds of packet.
	 *
	 * The 512-byte case stalled because the zero-length packet that ends an exact-multiple
	 * frame was never submitted: the old code cleared the "owe a ZLP" flag as soon as the
	 * last data packet went out, and the next call then saw nothing left to send and an
	 * empty flag, and finished the transfer. The host, still waiting for the packet that
	 * marks the end of the frame, timed out.
	 *
	 * Now the flag means "a zero-length packet is still owed", and it is only cleared when
	 * that packet has actually been submitted.
	 */
	chunk = ep2_tx_len - ep2_tx_off;
	if (chunk > EP2_MPS) {
		chunk = EP2_MPS;
	}

	if (chunk != 0u) {
		ep2_fifo_write(ep2_tx_frame + ep2_tx_off, chunk);
	} else if (ep2_tx_zlp) {
		ep2_tx_zlp = false;             /* this submission is the zero-length packet */
		ep2_zlp_count++;
	} else {
		ep2_tx_active = false;          /* everything, including any ZLP, has gone */
		return;
	}

	/* drop a stale completion before submitting, the same way the EP0 path does */
	epi = mac_rd(U3D_EPISR);
	if ((epi & EP_ISR_TX(2)) != 0u) {
		mac_wr(U3D_EPISR, EP_ISR_TX(2));
	}
	mac_wr(U3D_TX2CSR0, (csr & EP_TX_CSR_KEEP) | EP_TXPKTRDY);

	ep2_tx_off += chunk;
	ep2_tx_packets++;

	/*
	 * The transfer ends here only when the last data packet has gone and no zero-length
	 * packet is owed; otherwise it stays active so the next call can finish the job.
	 */
	if (chunk != 0u && ep2_tx_off >= ep2_tx_len && !ep2_tx_zlp) {
		ep2_tx_active = false;
	}
}

/* ---- Trial803: EP1, the notification endpoint ---- */

/*
 * EP1 IN carries NETWORK_CONNECTION and CONNECTION_SPEED_CHANGE. The plan puts its FIFO at the
 * bottom of the TX RAM, 16 bytes, with bInterval 8 (16 ms at high speed) -- the hardware field
 * takes bInterval - 1.
 */
#define EP1_MPS         16u
#define EP1_NOTIFY_MAX  16u

static bool ep1_ready;
static uint8_t ep1_msg[EP1_NOTIFY_MAX];
static uint32_t ep1_len;
static bool ep1_pending;

static void
ep1_disable(void)
{
	if (!ep1_ready) {
		return;
	}
	ep1_ready = false;
	ep1_pending = false;
	ep1_len = 0;

	mac_wr(U3D_EPIECR, EP_ISR_TX(1));
	mac_wr(U3D_TX1CSR0, 0u);
	mac_wr(U3D_TX1CSR1, 0u);
	mac_wr(U3D_TX1CSR2, 0u);
	mac_set(U3D_EP_RST, EP_RST_IN(1));
	delay(1);
	mac_clear(U3D_EP_RST, EP_RST_IN(1));
	mac_wr(U3D_EPISR, EP_ISR_TX(1));
}

static bool
ep1_enable(void)
{
	if (ep1_ready) {
		return true;
	}
	mac_wr(U3D_EPIECR, EP_ISR_TX(1));
	mac_wr(U3D_EPISR, EP_ISR_TX(1));
	mac_set(U3D_EP_RST, EP_RST_IN(1));
	delay(1);
	mac_clear(U3D_EP_RST, EP_RST_IN(1));

	/* FIFO at 0x000 in the TX RAM, 16 bytes; bInterval 8 means the field gets 7 */
	mac_wr(U3D_TX1CSR2, EP_CSR2_BINTERVAL(7u) | EP_CSR2_FIFOSEG(4u) |
	    EP_CSR2_FIFOADDR(0x000u));
	mac_wr(U3D_TX1CSR1, 0u);
	mac_wr(U3D_TX1CSR0, EP_CSR_MAXPKT(EP1_MPS));

	mac_wr(U3D_EPIESR, EP_ISR_TX(1));
	mac_wr(U3D_EPISR, EP_ISR_TX(1));

	ep1_ready = true;
	printf("usb: ep1 enabled; tx1 %#x/%#x/%#x epier %#x\n",
	    mac_rd(U3D_TX1CSR0), mac_rd(U3D_TX1CSR1), mac_rd(U3D_TX1CSR2),
	    mac_rd(U3D_EPIER) & EP_ISR_TX(1));
	return true;
}

/*
 * Reset all of the gadget-side protocol state on a bus reset or cable detach.
 * A bus reset clears the hardware address, configuration and endpoints; keeping
 * usb_configuration_value/ep1_ready across it made re-enumeration fail.
 */
static void
usb_full_reset_state(void)
{
	ep2_disable();
	ep1_disable();

	usb_configuration_value = 0;
	usb_alternate = 0;
	usb_configured = false;
	usb_address = 0;
	usb_ecm_filter = ECM_FILTER_DIRECTED | ECM_FILTER_BROADCAST;
	ep1_pending = false;
	ep1_len = 0;

	{
		uint32_t conf = mac_rd(U3D_DEVICE_CONF) & ~DEV_ADDR_MSK;
		mac_wr(U3D_DEVICE_CONF, conf);
	}

	mac_wr(U3D_EPIECR, EP0ISR | SETUPENDISR | EP2_ISR_BOTH | EP_ISR_TX(1));
	mac_set(U3D_EP_RST, EP0_RST);
	delay(1);
	mac_clear(U3D_EP_RST, EP0_RST);
	mac_set(U3D_EP_RST, EP0_FIFO_RST);
	delay(1);
	mac_clear(U3D_EP_RST, EP0_FIFO_RST);

	{
		uint32_t csr = mac_rd(U3D_EP0CSR) & EP0_W1C_BITS;
		mac_wr(U3D_EP0CSR, csr | EP0_SENTSTALL);
	}
	mac_wr(U3D_EPISR, mac_rd(U3D_EPISR));
	ep0_configure();
}

/* Queue one notification. The message stays until the hardware has taken it. */
static void
ep1_notify(const uint8_t *data, uint32_t length)
{
	if (!ep1_ready || length > EP1_MPS) {
		return;
	}
	for (uint32_t i = 0; i < length; i++) {
		ep1_msg[i] = data[i];
	}
	ep1_len = length;
	ep1_pending = true;
}

static void
ep1_service(void)
{
	uint32_t csr;
	uint32_t epi;

	if (!ep1_ready) {
		return;
	}

	/*
	 * Trial804b: acknowledge EP1's completion whether or not a message is waiting.
	 *
	 * The log shows EPISR bit 1 standing from 20.5 s to the end of the run and never being
	 * written back, because the acknowledge lived after the "is anything pending" test and
	 * only one notification was ever queued. A completion nobody clears is exactly the state
	 * that kept EP0 from working in Trial799.
	 */
	epi = mac_rd(U3D_EPISR);
	if ((epi & EP_ISR_TX(1)) != 0u) {
		mac_wr(U3D_EPISR, EP_ISR_TX(1));
	}

	if (!ep1_pending) {
		return;
	}
	csr = mac_rd(U3D_TX1CSR0);
	if ((csr & EP_TXPKTRDY) != 0u) {
		return;         /* the previous notification has not gone yet */
	}

	/* the standard CDC notifications: 8-byte header with the bitmap or the two rates */
	{
		vm_offset_t fifo = usb_mac + U3D_FIFO1;

		for (uint32_t i = 0; i < ep1_len; i += 4u) {
			uint32_t word = 0;

			for (uint32_t b = 0; b < 4u && i + b < ep1_len; b++) {
				word |= (uint32_t)ep1_msg[i + b] << (8 * b);
			}
			*(volatile uint32_t *)fifo = word;
		}
	}
	__asm__ volatile ("dsb sy" ::: "memory");

	mac_wr(U3D_EPISR, EP_ISR_TX(1));
	mac_wr(U3D_TX1CSR0, (csr & EP_TX_CSR_KEEP) | EP_TXPKTRDY);
	ep1_pending = false;
}

/* NETWORK_CONNECTION: a1 00 <connected> 00 00 00 00 00 */
static void
ep1_report_link(bool up)
{
	uint8_t msg[8] = { 0xa1, 0x00, up ? 0x01 : 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

	ep1_notify(msg, sizeof(msg));
}

/* CONNECTION_SPEED_CHANGE: a1 2a 00 00 00 00 08 00, then two little-endian rates */
static void
ep1_report_speed(uint32_t down, uint32_t up)
{
	uint8_t msg[16] = {
		0xa1, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00,
		(uint8_t)(down & 0xff), (uint8_t)((down >> 8) & 0xff),
		(uint8_t)((down >> 16) & 0xff), (uint8_t)((down >> 24) & 0xff),
		(uint8_t)(up & 0xff), (uint8_t)((up >> 8) & 0xff),
		(uint8_t)((up >> 16) & 0xff), (uint8_t)((up >> 24) & 0xff),
	};

	ep1_notify(msg, sizeof(msg));
}

static void
ep2_service(void)
{
	/*
	 * Trial803: the notification endpoint is served here too. EP1 is independent of whether
	 * the data path is up -- the plan has it reporting link down while alt 0 is selected --
	 * so it is serviced regardless of ep2_ready.
	 */
	ep1_service();

	if (!ep2_ready) {
		return;
	}
	ep2_out_service();
	ep2_in_service();
}

static bool
ep2_enable(void)
{
	uint32_t tx0, rx0, tx1, rx1, tx2, rx2;

	if (ep2_qmu_left_active()) {
		printf("usb: ep2 enable refused, a QMU queue is still active "
		    "(txqcsr2 %#x rxqcsr2 %#x)\n",
		    mac_rd(U3D_TXQCSR2), mac_rd(U3D_RXQCSR2));
		return false;
	}

	/* Start from a known state: no events, endpoint held in reset, then released. */
	mac_wr(U3D_EPIECR, EP2_ISR_BOTH);
	mac_wr(U3D_EPISR, EP2_ISR_BOTH);
	ep2_reset_pulse();

	/*
	 * CSR0: max packet 512, and DMAREQEN (bit 29) left clear so the endpoint works from the
	 * CPU through the FIFO. CSR1: type 0 is bulk, slot 0. CSR2: segsize 9 is 512 bytes, and the
	 * FIFO address is a byte address shifted right four bits.
	 */
	mac_wr(U3D_TX2CSR2, EP_CSR2_FIFOSEG(EP_FIFO_SEGSIZE) | EP_CSR2_FIFOADDR(EP2_TX_FIFO_ADDR));
	mac_wr(U3D_TX2CSR1, 0u);
	mac_wr(U3D_TX2CSR0, EP_CSR_MAXPKT(USB_EP0_MAXPACKET_HS * 8u));   /* 512 */

	mac_wr(U3D_RX2CSR2, EP_CSR2_FIFOSEG(EP_FIFO_SEGSIZE) | EP_CSR2_FIFOADDR(EP2_RX_FIFO_ADDR));
	mac_wr(U3D_RX2CSR1, 0u);
	mac_wr(U3D_RX2CSR0, EP_CSR_MAXPKT(USB_EP0_MAXPACKET_HS * 8u));

	/* the vendor's USB2 L1 exit and OUT flow-control checks for this endpoint */
	mac_set(U3D_USB2_L1_CTRL, U3D_USB2_L1_EP2_BITS);
	mac_set(U3D_OUT_FLOW_CTRL, U3D_OUT_FLOW_EP2_BITS);

	/* enable the endpoint's own events, then verify what the hardware took */
	mac_wr(U3D_EPIESR, EP2_ISR_BOTH);
	mac_wr(U3D_EPISR, EP2_ISR_BOTH);

	tx0 = mac_rd(U3D_TX2CSR0); rx0 = mac_rd(U3D_RX2CSR0);
	tx1 = mac_rd(U3D_TX2CSR1); rx1 = mac_rd(U3D_RX2CSR1);
	tx2 = mac_rd(U3D_TX2CSR2); rx2 = mac_rd(U3D_RX2CSR2);

	ep2_ready = true;

	/* Trial804: the stack gets its interface on the first alt 1, then the carrier comes up */
	ecm_attach();
	ecm_set_link(true);

	/* Trial803: the host learns the link is up from EP1, not from the bulk endpoints */
	ep1_report_link(true);
	ep1_report_speed(480000000u, 480000000u);

	printf("usb: ep2 enabled; "
	    "tx2 %#x/%#x/%#x rx2 %#x/%#x/%#x epier %#x ep_rst %#x\n",
	    tx0, tx1, tx2, rx0, rx1, rx2,
	    mac_rd(U3D_EPIER) & EP2_ISR_BOTH, mac_rd(U3D_EP_RST) & EP2_RST_BOTH);

	/* the fields the plan asks to confirm, not the volatile status bits */
	printf("usb: ep2 fields; maxpkt tx %u rx %u, type tx %u rx %u, segsize tx %u rx %u, "
	    "dmareq tx %u rx %u, reset released %u\n",
	    tx0 & EP_CSR_MAXPKT_MSK, rx0 & EP_CSR_MAXPKT_MSK,
	    (tx1 & EP_CSR1_TYPE_MSK) >> 4, (rx1 & EP_CSR1_TYPE_MSK) >> 4,
	    (tx2 & 0xfu << 16) >> 16, (rx2 & 0xfu << 16) >> 16,
	    (tx0 >> 29) & 1u, (rx0 >> 29) & 1u,
	    (mac_rd(U3D_EP_RST) & EP2_RST_BOTH) == 0u);

	return true;
}

static void
usb_take_over(void)
{
	/* Trial804: the frame queue's lock, made before anything can reach the endpoint */
	lck_mtx_init(&ecm_tx.lock, &ecm_lck_grp, LCK_ATTR_NULL);

	uint32_t csr;

	/*
	 * HyperOS 2 LK hands over SSUSB powered down (IP_PW_STS1==0, U2_CTRL_0P==0x4f).
	 * Run the IP reset + device-domain enable whenever clocks are down or U2 is PDN/DIS.
	 */
	if (USB_IP_SW_RESET ||
	    (ippc_rd(IP_PW_STS1) & (SYS125_RST_B_STS | REF_RST_B_STS)) != (SYS125_RST_B_STS | REF_RST_B_STS) ||
	    (ippc_rd(U2_CTRL_0P) & (U2_PORT_PDN | U2_PORT_DIS)) != 0u) {
	/*
	 * ssusb_ip_sw_reset() (mtu3_plat.c:180) and then the enable half of mtu3_hw_init().
	 *
	 * The reset pulse clears the whole IP, including the device domain's power bit, so the
	 * sequence has to be reset -> power device domain back on -> rebuild. MISC_CTRL's VBUS force
	 * bits do not survive it either, so they are re-asserted right after, which is the order the
	 * register dumps demand: the force bits are what the working port has, and everything that
	 * clears them has to come before them.
	 */
	ippc_wr(IP_PW_CTRL0, ippc_rd(IP_PW_CTRL0) | SSUSB_IP_SW_RST);
	delay(1);
	ippc_wr(IP_PW_CTRL0, ippc_rd(IP_PW_CTRL0) & ~SSUSB_IP_SW_RST);
	delay(10);
	printf("usb: ip sw reset; pw0 %#x pw1 %#x pw2 %#x sts1 %#x\n",
	    ippc_rd(IP_PW_CTRL0), ippc_rd(IP_PW_CTRL1), ippc_rd(IP_PW_CTRL2),
	    ippc_rd(IP_PW_STS1));

	/* mtu3_device_enable(): the device domain comes back up, the host domain stays down */
	ippc_wr(IP_PW_CTRL2, ippc_rd(IP_PW_CTRL2) & ~SSUSB_IP_DEV_PDN);
	ippc_wr(IP_PW_CTRL1, ippc_rd(IP_PW_CTRL1) | SSUSB_IP_HOST_PDN);
	delay(10);

	/* u3: clear DIS|PDN|HOST_SEL and mark the port dual-mode; u2: clear DIS|PDN|HOST_SEL */
	{
		uint32_t u3 = ippc_rd(U3_CTRL_0P);
		u3 &= ~(U3_PORT_DIS | U3_PORT_PDN | U3_PORT_HOST_SEL);
		u3 |= U3_PORT_DUAL_MODE;
		ippc_wr(U3_CTRL_0P, u3);
	}
	{
		uint32_t u2 = ippc_rd(U2_CTRL_0P);
		u2 &= ~(U2_PORT_DIS | U2_PORT_PDN | U2_PORT_HOST_SEL);
		ippc_wr(U2_CTRL_0P, u2);
	}
	/* ssusb_check_clocks() */
	{
		uint32_t check = SYS125_RST_B_STS | REF_RST_B_STS | SYSPLL_STABLE;
		uint32_t sts1 = 0;
		for (unsigned i = 0; i < 200u; i++) {
			sts1 = ippc_rd(IP_PW_STS1);
			if ((sts1 & check) == check) {
				break;
			}
			delay(1000);
		}
		printf("usb: after reset: sts1 %#x [sys125 %u ref %u syspll %u u3mac %u]; u2 %#x u3 %#x\n",
		    sts1, (sts1 & SYS125_RST_B_STS) ? 1u : 0u, (sts1 & REF_RST_B_STS) ? 1u : 0u,
		    (sts1 & SYSPLL_STABLE) ? 1u : 0u, (sts1 & U3_MAC_RST_B_STS) ? 1u : 0u,
		    ippc_rd(U2_CTRL_0P), ippc_rd(U3_CTRL_0P));
	}

	/* mtu3_device_reset(): the device half's own reset, before anything is configured in it */
	ippc_wr(DEV_RST_CTRL, ippc_rd(DEV_RST_CTRL) | DEV_SW_RST);
	delay(1);
	ippc_wr(DEV_RST_CTRL, ippc_rd(DEV_RST_CTRL) & ~DEV_SW_RST);
	delay(10);
	printf("usb: device part reset; otg sts %#x [vbus %u]\n",
	    ippc_rd(OTG_STS), (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u);
	}

	/* fastboot's address is not ours */
	/*
	 * The device reset, and it has to come first. The previous version of this file put it
	 * after the configuration, and the register dump shows what that costs: the reset undid
	 * everything --
	 *
	 *     power mgmt 0x60a1      (0x64e1 before the reset)
	 *     dev ctl 0x81           (0x99 before the reset)
	 *     otg sts ... [vbus 0]   (vbus 1 before the reset)
	 *
	 * mtu3_hw_init() runs mtu3_device_reset() before mtu3_device_enable() and before
	 * mtu3_regs_init(), which is the only order that makes sense: a reset is the thing that
	 * puts the controller into a known state, so nothing configured before it survives.
	 */
#if USB_DEVICE_RESET
	ippc_wr(DEV_RST_CTRL, ippc_rd(DEV_RST_CTRL) | DEV_SW_RST);
	delay(1);
	ippc_wr(DEV_RST_CTRL, ippc_rd(DEV_RST_CTRL) & ~DEV_SW_RST);
	delay(10);
	printf("usb: dev rst done; otg sts %#x [vbus %u]\n",
	    ippc_rd(OTG_STS), (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u);
#else
	/*
	 * No reset, on purpose, and this is the whole point of the switch.
	 *
	 * OTG_STS bit 9 is VBUS_VALID, and it is not something software can write: it is what the
	 * phy's comparator reports, and the loader hands the port over with it set --
	 *
	 *     otg sts 0x16c016c0 [vbus 1]      the value the loader leaves
	 *     otg sts 0x4c004c0  [vbus 0]      the value after SSUSB_DEV_SW_RST
	 *
	 * A device reset drops it and it does not come back, MISC_CTRL's VBUS force bits
	 * notwithstanding. A port whose VBUS_VALID is clear will never pull D+ up no matter what
	 * SOFT_CONN says, which is exactly the symptom: every register matches Android's working
	 * dump and opstate stays 0.
	 *
	 * Android's own dump has VBUS_VALID set, and Android never resets the controller from a
	 * running state either -- it configures what the bootloader handed it. So this build
	 * configures what the bootloader handed us.
	 */
	printf("usb: no dev rst; otg sts %#x [vbus %u]\n",
	    ippc_rd(OTG_STS), (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u);
#endif

	/*
	 * The reset takes MISC_CTRL's VBUS force bits with it, and they have to come back: the
	 * register dump from the phone while Android is running its own adb port reads
	 *
	 *     MISC_CTRL = 0x80000003      (DMA_ADDR_36BIT | VBUS_ON | VBUS_FRC_EN)
	 *
	 * which is bit for bit what the loader leaves there. So the working state on this board
	 * keeps VBUS forced on -- there is no VBUS detect to wait for on a board that is powered
	 * from the same cable -- and the vendor's clrbits() for these two is what its own hardware
	 * does not need. Written straight after the reset, because the reset is what clears them.
	 */
	mac_set(U3D_MISC_CTRL, MISC_VBUS_FRC_EN | MISC_VBUS_ON);
	printf("usb: misc ctrl %#x [vbus frc %u on %u]; otg sts %#x [vbus %u]\n",
	    mac_rd(U3D_MISC_CTRL),
	    (mac_rd(U3D_MISC_CTRL) & MISC_VBUS_FRC_EN) ? 1u : 0u,
	    (mac_rd(U3D_MISC_CTRL) & MISC_VBUS_ON) ? 1u : 0u,
	    ippc_rd(OTG_STS), (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u);

	mac_wr(U3D_DEVICE_CONF, 0);
	/*
	 * mtu3_regs_init()'s last line, and it is not a tuning knob: this IP reads IP_TRUNK_VERS
	 * 0x1006, and 0x1003 is where the second generation QMU appeared, so the QMU has to be told
	 * to use the new descriptor format. Left unwritten it keeps whatever format the loader's
	 * generation set up.
	 */
	mac_wr(U3D_QFCR, 0xffffffffu);
	printf("usb: qfcr %#x (gen2 qmu); vbus frc bits now %#x\n",
	    mac_rd(U3D_QFCR), mac_rd(U3D_MISC_CTRL) & 0x3u);

	/*
	 * Trial801: the FIFO RM and endpoint count the plan asks to confirm before trusting the
	 * fixed addresses. CAP_EPINFO packs the TX count in the low five bits and the RX count at
	 * bit 8; the two FIFO size registers are in bytes.
	 */
	{
		uint32_t txsz = mac_rd(U3D_CAP_EPNTXFFSZ);
		uint32_t rxsz = mac_rd(U3D_CAP_EPNRXFFSZ);
		uint32_t info = mac_rd(U3D_CAP_EPINFO);

		printf("usb: fifo cap tx %#x (%u) rx %#x (%u); epinfo %#x eps tx %u rx %u\n",
		    txsz, txsz, rxsz, rxsz, info, info & 0x1fu, (info >> 8) & 0x1fu);
	}

	/* no interrupts: this stage polls, and pending ones would only confuse the readings */
	mac_wr(U3D_LV1IECR, 0xffffffffu);
	mac_wr(U3D_EPIECR, 0xffffffffu);
	mac_wr(U3D_COMMON_USB_INTR_ENABLE, 0);
	mac_wr(U3D_DEV_LINK_INTR_ENABLE, 0);
	mac_wr(U3D_LV1ISR, mac_rd(U3D_LV1ISR));
	mac_wr(U3D_EPISR, mac_rd(U3D_EPISR));
	/*
	 * Link and EP1 interrupts are the only path by which mtu3 ever re-arms EP0 after a bus
	 * reset -- mtu3_core.c:mtu3_ep0_setup() lives at the tail of mtu3_link_isr(), and the
	 * reset that clears EP0's max packet field is delivered through that same interrupt.
	 * Leaving both masked, as this stage did, means the field stays at whatever the reset
	 * left it and the host's first GET_DESCRIPTOR gets no answer.
	 */
	mac_wr(U3D_DEV_LINK_INTR_ENABLE, SSUSB_DEV_SPEED_CHG_INTR);

	/*
	 * EP0 out of whatever state fastboot left it in.
	 *
	 * Trial799: U3D_EP_RST (0x804) is level-held, not a self-clearing pulse. Writing EP0_RST
	 * and waiting for the hardware to take it back is a wait that never ends -- the old code
	 * spun ten thousand times, gave up, and left EP0_RST asserted for the whole run.
	 *
	 * That is why no SETUP packet ever arrived. With EP0 held in reset the endpoint still
	 * reports its configuration through EP0CSR (0x40, max packet 64) but never latches
	 * SETUPPKTRDY, so ep0_poll() saw bit 17 clear on every call and returned at its first line.
	 * The four bus resets the host sent, five seconds apart, were it waiting for a GET_DESCRIPTOR
	 * answer that could not come; the port then suspended.
	 *
	 * mtu3_core.c:mtu3_ep_reset() raises the bit, delays, and clears it again:
	 *
	 *     6940: add  x8, x8, #0x804
	 *     6964: orr  w11, w11, w9      ; set EP0_RST
	 *     696c: str  w11, [x8]
	 *     6998: bic  w9, w10, w9       ; clear it again
	 *     69a0: str  w9, [x8]
	 *
	 * The 4.75 ms gap between "qfcr" and "u2 ctrl" in the Trial798 log is those ten thousand
	 * reads timing out. It should disappear.
	 */
	mac_set(U3D_EP_RST, EP0_RST);
	delay(1);
	mac_clear(U3D_EP_RST, EP0_RST);

	/* and the FIFO, which the endpoint reset above does not touch */
	mac_set(U3D_EP_RST, EP0_FIFO_RST);
	delay(1);
	mac_clear(U3D_EP_RST, EP0_FIFO_RST);

	printf("usb: ep0 rst released; ep_rst %#x\n", mac_rd(U3D_EP_RST));
	csr = mac_rd(U3D_EP0CSR) & EP0_W1C_BITS;
	mac_wr(U3D_EP0CSR, csr | EP0_SENTSTALL);

	ep0_configure();

	/*
	 * Port 0 is left exactly as the loader left it, and that is not laziness: the register dump
	 * the phone gives from debugfs while Android is running its own adb device port says
	 *
	 *     SSUSB_U2_CTRL_0P = 0x00000048
	 *
	 * which is what the first probe of this driver read too -- the loader's value. Android needs
	 * no OTG_SEL, no FORCE_IDDIG and no RG_IDDIG in it, and setting them is what the previous
	 * version of this file did; that version also read back opstate 0, exactly as the untouched
	 * one had. The port is already in device mode: HOST_SEL (VBUSVALID | HOST) is clear, PDN and
	 * DIS are clear, so there is nothing to switch and every forced bit was a change for the
	 * worse.
	 *
	 * What was actually missing is below: the phy, and the LPM settings the link reads once it
	 * starts training.
	 */
	printf("usb: u2 ctrl %#x [pdn %u dis %u hostsel %u otg %u]; u3 ctrl %#x [dis %u pdn %u hostsel %u dual %u]\n",
	    ippc_rd(U2_CTRL_0P),
	    (ippc_rd(U2_CTRL_0P) & U2_PORT_PDN) ? 1u : 0u,
	    (ippc_rd(U2_CTRL_0P) & U2_PORT_DIS) ? 1u : 0u,
	    (ippc_rd(U2_CTRL_0P) & U2_PORT_HOST_SEL) ? 1u : 0u,
	    (ippc_rd(U2_CTRL_0P) & U2_PORT_OTG_SEL) ? 1u : 0u,
	    ippc_rd(U3_CTRL_0P),
	    (ippc_rd(U3_CTRL_0P) & U3_PORT_DIS) ? 1u : 0u,
	    (ippc_rd(U3_CTRL_0P) & U3_PORT_PDN) ? 1u : 0u,
	    (ippc_rd(U3_CTRL_0P) & U3_PORT_HOST_SEL) ? 1u : 0u,
	    (ippc_rd(U3_CTRL_0P) & U3_PORT_DUAL_MODE) ? 1u : 0u);

	/*
	 * The U3 half of mtu3_device_enable(). This is the difference that matters, and it is the
	 * one thing in this file that was reading back visibly wrong: the loader leaves
	 *
	 *     SSUSB_U3_CTRL_0P = 0x0000000f      DIS | PDN | HOST_SEL all set, bit 3 set
	 *
	 * while Android's own working device port reads back 0x00000088, which is the same register
	 * with those three bits clear and DUAL_MODE set. A U3 domain that is powered down and
	 * disabled holds down the whole SSUSB block: the U2 half can look configured -- and ours
	 * did, DEVICE_CONTROL 0x99 and POWER_MANAGEMENT 0x64e1 matching Android exactly -- while
	 * USB20_OPSTATE never leaves 0.
	 *
	 * mtu3_core.c:mtu3_device_enable() does exactly this, then sets DUAL_MODE for OTG.
	 */
	{
		uint32_t u3 = ippc_rd(U3_CTRL_0P);
		u3 &= ~(U3_PORT_DIS | U3_PORT_PDN | U3_PORT_HOST_SEL);
		u3 |= U3_PORT_DUAL_MODE;
		ippc_wr(U3_CTRL_0P, u3);
		delay(10);
		printf("usb: u3 ctrl now %#x [dis %u pdn %u dual %u]\n",
		    ippc_rd(U3_CTRL_0P),
		    (ippc_rd(U3_CTRL_0P) & U3_PORT_DIS) ? 1u : 0u,
		    (ippc_rd(U3_CTRL_0P) & U3_PORT_PDN) ? 1u : 0u,
		    (ippc_rd(U3_CTRL_0P) & U3_PORT_DUAL_MODE) ? 1u : 0u);
	}


	/*
	 * Everything below this point is the second half of mtu3_csr_init() and mtu3_set_speed(),
	 * replayed because the power cycle above reset them.
	 */
	mac_wr(U3D_USB3_CONFIG, mac_rd(U3D_USB3_CONFIG) & ~USB3_EN);
	mac_set(U3D_POWER_MANAGEMENT, HS_ENABLE);
	mac_clear(U3D_LINK_POWER_CONTROL, SW_U1_REQUEST_ENABLE | SW_U2_REQUEST_ENABLE);
	mac_set(U3D_LINK_POWER_CONTROL, SW_U1_ACCEPT_ENABLE | SW_U2_ACCEPT_ENABLE);
	printf("usb: ltssm ctrl before %#x\n", mac_rd(U3D_LTSSM_CTRL));
	mac_clear(U3D_LTSSM_CTRL, SOFT_U3_EXIT_EN);
	printf("usb: ltssm ctrl after  %#x (Android, working, reads 0x223)\n",
	    mac_rd(U3D_LTSSM_CTRL));
	mac_set(U3D_USB2_TEST_MODE, U2U3_AUTO_SWITCH);
	mac_set(U3D_U3U2_SWITCH_CTRL, SOFTCON_CLR_AUTO_EN);
	mac_clear(U3D_LINK_RESET_INFO, WTCHRP_MSK);
	mac_set(U3D_POWER_MANAGEMENT, LPM_HRWE);

	/*
	 * The two LPM fields that are in Android's register dump and were missing here. link_isr()
	 * writes LPM_BESLDCK(0xf) | LPM_BESLCK(4) | LPM_BESLCK_U3(0xa) and then sets the stall bits
	 * once it knows the speed; USB20_MISC_CONTROL's LPM_U3_ACK_EN is the other half. Android
	 * reads back POWER_MANAGEMENT 0x64f1 and USB20_MISC_CONTROL 0x01, so both are part of a
	 * link that works.
	 */
	mac_update(U3D_USB20_LPM_PARAMETER, 0xfff0u,
	    LPM_BESLDCK(0xf) | LPM_BESLCK(4) | LPM_BESLCK_U3(0xa));
	mac_set(U3D_POWER_MANAGEMENT, LPM_BESL_STALL | LPM_BESLD_STALL);

	/*
	 * Bit 4, which no Linux header names.
	 *
	 * Android's working dump reads POWER_MANAGEMENT 0x64f1 and this build reads 0x64e1 from the
	 * same SOFT_CONN | SUSPENDM_ENABLE | HS_ENABLE | LPM_HRWE | LPM stall bits -- the single
	 * difference is bit 4. Whatever the vendor calls it, it is part of a port that enumerates
	 * and not part of one that does not.
	 */
	mac_set(U3D_POWER_MANAGEMENT, 1u << 4);

	/*
	 * Power the host controller controller down.
	 *
	 * Android's working dump has SSUSB_IP_PW_CTRL1 == 1, i.e. SSUSB_IP_HOST_PDN set: the xHCI half
	 * of this IP is off while the device half runs. Ours was left as the loader had it, which is
	 * the state fastboot needs, and a live host controller on the same port pair is at least one
	 * plausible reason the port never leaves opstate 0.
	 */
	ippc_wr(IP_PW_CTRL1, ippc_rd(IP_PW_CTRL1) | SSUSB_IP_HOST_PDN);
	printf("usb: host pdn %#x; pw sts1 %#x\n", ippc_rd(IP_PW_CTRL1), ippc_rd(IP_PW_STS1));
	mac_set(U3D_USB20_MISC_CONTROL, LPM_U3_ACK_EN);

	/*
	 * Port 0 power cycle, the way mtu3_dr.c:ssusb_port0_switch(..., tohost = false) does it:
	 * PDN and DIS on, PDN and DIS off, HOST_SEL clear. Same two writes the earlier version of
	 * this file made, but placed here -- after the device reset and after the U3 domain came
	 * up, before the phy -- and without the OTG_SEL/FORCE_IDDIG bits, which Android's working
	 * dump does not carry and which only forced the port into the wrong role.
	 *
	 * What follows is the part that was missing: ssusb_check_clocks(). Toggling PDN clears the
	 * reset trees it feeds, and a port whose clocks have not returned yet reads as disconnected
	 * however the rest of the registers look.
	 */
#if USB_PORT_CYCLE
	{
		uint32_t u2 = ippc_rd(U2_CTRL_0P);

		ippc_wr(U2_CTRL_0P, u2 | U2_PORT_PDN | U2_PORT_DIS);
		delay(10);
		u2 = ippc_rd(U2_CTRL_0P);
		u2 &= ~(U2_PORT_PDN | U2_PORT_DIS);
		u2 &= ~U2_PORT_HOST_SEL;
		ippc_wr(U2_CTRL_0P, u2);
	}
#else
	/*
	 * Not cycling the port either. The cycle does come back clean -- clocks 0x13d0f, sys125,
	 * ref, u3mac and syspll all up -- but it also resets the U2 domain's configuration, and the
	 * dump shows it taking three things with it:
	 *
	 *     power mgmt 0x60e1   (LPM_HRWE and the LPM stall bits gone)
	 *     dev ctl    0x81     (DC_SESSION gone)
	 *     otg sts    [vbus 0] (VBUS_VALID gone)
	 *
	 * The last one is fatal and unrecoverable, so the port is left alone.
	 */
	printf("usb: no port cycle; u2 ctrl %#x; clocks %#x\n",
	    ippc_rd(U2_CTRL_0P), ippc_rd(IP_PW_STS1));
#endif

	{
		uint32_t sts = 0;

		for (uint32_t i = 0; i < 200u; i++) {
			sts = ippc_rd(IP_PW_STS1);
			if ((sts & SYS125_RST_B_STS) && (sts & REF_RST_B_STS) &&
			    (sts & U3_MAC_RST_B_STS)) {
				break;
			}
			delay(1);
		}
		printf("usb: clocks after cycle %#x [sys125 %u ref %u u3mac %u syspll %u]; u2 ctrl %#x\n",
		    sts,
		    (sts & SYS125_RST_B_STS) ? 1u : 0u,
		    (sts & REF_RST_B_STS) ? 1u : 0u,
		    (sts & U3_MAC_RST_B_STS) ? 1u : 0u,
		    (sts & SYSPLL_STABLE) ? 1u : 0u,
		    ippc_rd(U2_CTRL_0P));
	}

	/*
	 * The Type-C switch, before anything else.
	 *
	 * usb_dp_selector.ko is 16 KB and its whole job is a single bit: switch_set(1) sets bit 11 of
	 * 0x10005600 and switch_set(2) clears it. A port left on the other side of that bit has its
	 * D+/D- going somewhere other than the phy, which looks exactly like a dead pullup.
	 */
	if (usb_dp_sel != 0) {
		uint32_t before = *(volatile uint32_t *)(uintptr_t)usb_dp_sel;
		*(volatile uint32_t *)(uintptr_t)usb_dp_sel = before | USB_DP_SEL_USB;
		__asm__ volatile("dsb sy" ::: "memory");
		printf("usb: dp selector %#x -> %#x (usb %u)\n", before,
		    *(volatile uint32_t *)(uintptr_t)usb_dp_sel,
		    (*(volatile uint32_t *)(uintptr_t)usb_dp_sel & USB_DP_SEL_USB) ? 1u : 0u);
	}

	/*
	 * The phy is left exactly as the loader handed it over, and this is the correction that
	 * matters most in this file.
	 *
	 * The reading taken before any write, on a port that fastboot was enumerating with seconds
	 * earlier, is
	 *
	 *     phy before: acr0 0x46002a acr1 0x844400 acr5 0x40801000 acr6 0x442 dtm1 0
	 *
	 * acr6 is 0x442 -- BC11_SW_EN and two calibration fields -- with no OTG_VBUSCMP_EN in it at
	 * all, and dtm1 is zero. That is a phy in the state phy_init() leaves it: the vendor driver
	 * only sets OTG_VBUSCMP_EN and forces VBUSVALID/AVALID later, in power_on(). fastboot never
	 * runs power_on and enumerates fine anyway, which says the pullup on this board does not
	 * depend on either bit.
	 *
	 * The earlier version of this file ran the full bring-up (acr6 0x100442, dtm1 0x226) on the
	 * theory that a forced VBUSVALID is what makes the controller see a cable. It is the reading
	 * closest to the vendor's power_on path and it is also the one state that was never
	 * demonstrated to work here, so it is behind USB_PHY_BRING_UP instead of being the default.
	 */
#if USB_PHY_BRING_UP
	usb_phy_bring_up();
#else
	printf("usb: phy left as the loader had it\n");
	for (uint32_t off = 0x300u; off <= 0x380u; off += 4u) {
		printf("usb: phy %#x = %#x\n", off, phy_rd(off));
	}
	for (uint32_t off = 0x100u; off <= 0x120u; off += 4u) {
		printf("usb: freq %#x = %#x\n", off, phy_rd(off));
	}
#endif

	/*
	 * Announce a session. mtu3_dr.c:toggle_opstate() is these two bits and nothing else:
	 *
	 *     setbits(U3D_DEVICE_CONTROL, DC_SESSION);
	 *     setbits(U3D_POWER_MANAGEMENT, SOFT_CONN);
	 */
	mac_set(U3D_DEVICE_CONTROL, DC_SESSION);

	/*
	 * Soft disconnect and reconnect, and this is the one experiment that tells the two possible
	 * failures apart.
	 *
	 * The device has been reporting opstate 0x12 and a detected speed of 3 (high speed) while the
	 * host logs nothing for the whole window and not a single SOF arrives. Both cannot be true of
	 * a bus that is actually connected, so one of the two is being reported by a MAC that is not
	 * talking to anything.
	 *
	 * Dropping SOFT_CONN removes the D+ pullup, and putting it back a tenth of a second later
	 * re-announces the device. If the pullup really reaches the cable the host has to log a
	 * disconnect followed by a new device. If the host stays silent, the pullup is being swallowed
	 * somewhere before the connector -- the Type-C side, where mt6375-tcpc owns the cc lines and
	 * the D+/D- mux, and where nothing in this kernel has ever spoken i2c.
	 */
	printf("usb: soft disconnect (power mgmt %#x)\n", mac_rd(U3D_POWER_MANAGEMENT));
	mac_clear(U3D_POWER_MANAGEMENT, SOFT_CONN);
	delay(100000);
	mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);
	delay(100000);
	printf("usb: soft connect again (power mgmt %#x)\n", mac_rd(U3D_POWER_MANAGEMENT));

	printf("usb: dev ctl %#x; otg sts %#x [vbus %u]; power mgmt %#x\n",
	    mac_rd(U3D_DEVICE_CONTROL), ippc_rd(OTG_STS),
	    (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u,
	    mac_rd(U3D_POWER_MANAGEMENT));

	/*
	 * The pullup. This is the moment a host notices a device was plugged in, so everything above
	 * has to be in place first. mtu3_hs_softconn_set(): SOFT_CONN and SUSPENDM_ENABLE together,
	 * because the controller will not hold the line up while it thinks it may suspend.
	 */
	mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);

	printf("usb: powered up; power mgmt %#x [softconn %u suspendm %u hs %u lpm %u], waiting for the host\n",
	    mac_rd(U3D_POWER_MANAGEMENT),
	    (mac_rd(U3D_POWER_MANAGEMENT) & SOFT_CONN) ? 1u : 0u,
	    (mac_rd(U3D_POWER_MANAGEMENT) & SUSPENDM_ENABLE) ? 1u : 0u,
	    (mac_rd(U3D_POWER_MANAGEMENT) & HS_ENABLE) ? 1u : 0u,
	    (mac_rd(U3D_POWER_MANAGEMENT) & LPM_HRWE) ? 1u : 0u);
}

/*
 * What the port does after take-over, printed as it happens.
 *
 * The host half of this is unambiguous and was the thing worth learning: right after the loader
 * hands over, the PC logs
 *
 *     usb 3-2: USB disconnect, device number 66
 *
 * and then nothing at all for the rest of the window. So the host is waiting for a device to
 * appear, and the port never pulls D+ up again. Which of the many bits above is responsible is
 * not something to guess at -- COMMON_USB_INTR has CONN, DISCONN, RESET, SUSPEND and RESUME, and
 * if the phy ever sees a cable at all one of them will fire. Turning them on and reporting is
 * what separates "the phy sees nothing" from "the phy sees it and the controller ignores it".
 */
/*
 * Trial798: the interrupt service, callable at any time.
 *
 * usb_watch_events() runs it in a tight loop for three seconds at startup; the thread's main
 * loop runs it once a millisecond for the rest of the run. That means a cable plugged in at
 * second 300 is seen and logged, which the earlier versions could not do -- they stopped
 * watching after 2.5 seconds and the host-side result was indistinguishable from "the port
 * never came up".
 */
static uint64_t
usb_hotplug_delay_ticks(uint32_t ms)
{
	uint64_t ticks = 0;

	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &ticks);
	return ticks;
}

static void
usb_hotplug_arm_retry(uint64_t now, uint32_t delay_ms)
{
	usb_hotplug_next_at = now + usb_hotplug_delay_ticks(delay_ms);
}

static void
usb_hotplug_set_state(uint8_t state, uint64_t now, uint32_t delay_ms)
{
	usb_hotplug_state = state;
	usb_hotplug_attempts = 0;
	usb_hotplug_backoff_ms = USB_HOTPLUG_BACKOFF_MIN_MS;
	if (delay_ms != 0u) {
		usb_hotplug_arm_retry(now, delay_ms);
	}
}

/*
 * Return false when the caller must not touch the port: either quiesce has
 * started, or it raced with usb_port_enter() and won.  Every successful
 * usb_port_enter() must be paired with usb_port_leave().
 */
static bool
usb_port_enter(void)
{
	usb_thread_busy = true;
	__asm__ volatile ("dsb sy" ::: "memory");
	if (usb_quiesced) {
		usb_thread_busy = false;
		__asm__ volatile ("dsb sy" ::: "memory");
		return false;
	}
	return true;
}

static void
usb_port_leave(void)
{
	__asm__ volatile ("dsb sy" ::: "memory");
	usb_thread_busy = false;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
usb_hotplug_init(void)
{
	uint64_t now = mach_absolute_time();

	/*
	 * Idempotent: if the watch window already saw a reset/SOF and moved the
	 * state machine to CONNECTED (or armed a retry), preserve that instead
	 * of resetting to WAITING and forgetting the live host.  usb_thread
	 * calls this before usb_watch_events(), so normally this sets the
	 * initial grace timer once.
	 */
	if (usb_quiesced || usb_hotplug_state == USB_HOTPLUG_QUIESCED) {
		return;
	}
	if (usb_hotplug_state != USB_HOTPLUG_WAITING || usb_hotplug_next_at != 0u) {
		return;
	}
	usb_hotplug_silent_since = 0u;
	usb_hotplug_set_state(USB_HOTPLUG_WAITING, now, USB_HOTPLUG_PROBE_GRACE_MS);
}

static void
usb_hotplug_enter_disconnected(void)
{
	uint64_t now = mach_absolute_time();

	/*
	 * Once quiesce has started the port belongs to the next loader; do not
	 * let an in-flight worker pass overwrite USB_HOTPLUG_QUIESCED.
	 */
	if (usb_quiesced || usb_hotplug_state == USB_HOTPLUG_QUIESCED) {
		return;
	}
	/* Probe immediately: the cable may already be plugged back in. */
	usb_hotplug_silent_since = 0u;
	usb_hotplug_sof_seen = false;
	usb_hotplug_set_state(USB_HOTPLUG_DISCONNECTED, now, 0u);
	usb_hotplug_next_at = now;
}

static void
usb_hotplug_note_connected(const char *why)
{
	uint8_t prev = usb_hotplug_state;
	uint32_t attempts = usb_hotplug_attempts;

	if (prev == USB_HOTPLUG_QUIESCED || usb_quiesced) {
		return;
	}
	usb_hotplug_silent_since = 0u;
	usb_hotplug_sof_seen = false;
	usb_hotplug_set_state(USB_HOTPLUG_CONNECTED, 0u, 0u);
	usb_hotplug_next_at = 0u;
	if (prev != USB_HOTPLUG_CONNECTED) {
		printf("usb: hotplug connected (%s), attempts %u\n", why, attempts);
	}
}

static void
usb_hotplug_note_vbus_attach(void)
{
	uint64_t now = mach_absolute_time();

	/* VBUS appeared but the host has not reset us yet: give it a grace period. */
	if (usb_quiesced || usb_hotplug_state == USB_HOTPLUG_CONNECTED ||
	    usb_hotplug_state == USB_HOTPLUG_QUIESCED) {
		return;
	}
	usb_hotplug_silent_since = 0u;
	usb_hotplug_sof_seen = false;
	usb_hotplug_state = USB_HOTPLUG_WAITING;
	usb_hotplug_attempts = 0;
	usb_hotplug_backoff_ms = USB_HOTPLUG_BACKOFF_MIN_MS;
	usb_hotplug_arm_retry(now, USB_HOTPLUG_PROBE_GRACE_MS);
}

/*
 * Periodic recovery step, called from usb_thread with a fresh timestamp.
 * Safe against quiesce: usb_quiesced is checked before and after the pullup
 * low phase, and quiesce waits longer than the low phase before clearing the
 * pullup itself, so a pulse can never re-assert SOFT_CONN after handoff.
 */
static void
usb_hotplug_recover_tick(uint64_t now)
{
	uint32_t pm, misc;
	uint32_t backoff;
	uint32_t opstate, intr;

	if (!usb_port_enter()) {
		if (usb_quiesced && usb_hotplug_state != USB_HOTPLUG_QUIESCED) {
			usb_hotplug_state = USB_HOTPLUG_QUIESCED;
			usb_hotplug_next_at = 0u;
			usb_hotplug_silent_since = 0u;
		}
		return;
	}
	if (usb_hotplug_state == USB_HOTPLUG_QUIESCED) {
		goto out;
	}
	if (usb_configured && usb_hotplug_state != USB_HOTPLUG_CONNECTED) {
		usb_hotplug_note_connected("configured");
	}
	if (usb_hotplug_state == USB_HOTPLUG_CONNECTED) {
		/*
		 * Silent-disconnect detector for CONNECTED.
		 *
		 * Some host controllers/PHYs drop D+ without ever latching
		 * DISCONN_INTR (the reason this state machine exists).  Poll two
		 * read-only status registers that are already read elsewhere in
		 * this driver: U3D_USB20_OPSTATE and the COMMON_USB_INTR latch
		 * (SOF_INTR is cleared only by usb_service_once; reading here
		 * has no side effect).  Require BOTH opstate == 0 AND no SOF for
		 * USB_HOTPLUG_SILENT_MS before arming recovery, so a merely
		 * idle/suspended bus with a live PHY state cannot be mistaken
		 * for an unplug.  On trigger we only change state; the existing
		 * backoff pulse path does the actual SOFT_CONN pulse.
		 *
		 * Rollback boundary: set USB_HOTPLUG_SILENT_MS to 0 (or remove
		 * this branch) to restore pure interrupt/configured-driven
		 * recovery; no other state depends on it.  No register write or
		 * reset is performed here.
		 */
		opstate = mac_rd(U3D_USB20_OPSTATE);
		intr = mac_rd(U3D_COMMON_USB_INTR);
		if (opstate != 0u || usb_hotplug_sof_seen || (intr & SOF_INTR) != 0u) {
			usb_hotplug_sof_seen = false;
			usb_hotplug_silent_since = 0u;
		} else if (usb_hotplug_silent_since == 0u) {
			usb_hotplug_silent_since = now;
		} else if (now >= usb_hotplug_silent_since &&
		    (now - usb_hotplug_silent_since) >=
		    usb_hotplug_delay_ticks(USB_HOTPLUG_SILENT_MS)) {
			/*
			 * Clear usb_configured as well: otherwise the
			 * configured override above revives the link on the
			 * very next tick, hiding the pulse path and leaving
			 * DISCONNECTED <-> CONNECTED oscillating every
			 * silent timeout.  SET_CONFIGURATION will set it
			 * again after the host re-enumerates.
			 */
			usb_configured = false;
			printf("usb: hotplug silent disconnect (opstate 0, no sof %u ms)\n",
			    (unsigned)USB_HOTPLUG_SILENT_MS);
			usb_hotplug_enter_disconnected();
		}
		goto out;
	}
	usb_hotplug_silent_since = 0u;
	if (now < usb_hotplug_next_at) {
		goto out;
	}
	if (usb_mac == 0) {
		goto out;
	}

	/*
	 * Re-assert the VBUS force bits take-over depends on.  They are never
	 * cleared here; losing them is what makes the phy drop D+ with no way
	 * to recover VBUS_VALID through software.
	 */
	misc = mac_rd(U3D_MISC_CTRL);
	if ((misc & (MISC_VBUS_FRC_EN | MISC_VBUS_ON)) !=
	    (MISC_VBUS_FRC_EN | MISC_VBUS_ON)) {
		mac_set(U3D_MISC_CTRL, MISC_VBUS_FRC_EN | MISC_VBUS_ON);
	}

	/* Drop the D+ pullup long enough for the host to register a detach. */
	mac_clear(U3D_POWER_MANAGEMENT, SOFT_CONN);
	delay(USB_HOTPLUG_PULLDOWN_US);
	/*
	 * Re-check quiesced with a barrier immediately before restoring SOFT_CONN.
	 * quiesce waits for usb_thread_busy (which we still hold) before it
	 * clears the pullup itself, so even if quiesce lands right after this
	 * check, it clears the pullup only after usb_port_leave() below.
	 */
	__asm__ volatile ("dsb sy" ::: "memory");
	if (!usb_quiesced) {
		mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);
	}

	usb_hotplug_attempts++;
	backoff = usb_hotplug_backoff_ms;
	/* Measure the next interval from the end of the low phase, not its start. */
	usb_hotplug_arm_retry(mach_absolute_time(), backoff);
	if (backoff < USB_HOTPLUG_BACKOFF_MAX_MS) {
		backoff *= 2u;
		if (backoff > USB_HOTPLUG_BACKOFF_MAX_MS) {
			backoff = USB_HOTPLUG_BACKOFF_MAX_MS;
		}
	}
	usb_hotplug_backoff_ms = backoff;

	if (usb_hotplug_attempts <= 3u ||
	    (usb_hotplug_attempts % USB_HOTPLUG_LOG_EVERY) == 0u) {
		pm = mac_rd(U3D_POWER_MANAGEMENT);
		printf("usb: hotplug retry %u state %u; power %#x softconn %u; "
		    "otg sts %#x [vbus %u]; misc %#x [vbus frc %u on %u]\n",
		    usb_hotplug_attempts, (unsigned)usb_hotplug_state, pm,
		    (pm & SOFT_CONN) ? 1u : 0u,
		    ippc_rd(OTG_STS),
		    (ippc_rd(OTG_STS) & SSUSB_VBUS_VALID) ? 1u : 0u,
		    mac_rd(U3D_MISC_CTRL),
		    (mac_rd(U3D_MISC_CTRL) & MISC_VBUS_FRC_EN) ? 1u : 0u,
		    (mac_rd(U3D_MISC_CTRL) & MISC_VBUS_ON) ? 1u : 0u);
	}
out:
	usb_port_leave();
}

static bool
usb_service_once(uint32_t intr, uint32_t *seenp)
{
	bool worked;
	uint32_t tx_before, rx_before;

	if (!usb_port_enter()) {
		return false;
	}
	/*
	 * Trial802: serve the control endpoint and the data endpoint together. EP0 first, so a
	 * fresh SETUP is answered before a bulk frame is moved; then EP2, which is what the
	 * loopback test exercises.
	 */
	worked = ep0_poll();
	tx_before = ep2_tx_off;
	rx_before = ep2_rx_packets;
	ep2_service();
	if (ep2_tx_off != tx_before || ep2_rx_packets != rx_before) {
		worked = true;
	}

	if (intr != 0u) {
		mac_wr(U3D_COMMON_USB_INTR, intr);      /* W1C, every time */
		worked = true;
	}
	if ((intr & SOF_INTR) != 0u) {
		usb_hotplug_sof_seen = true;
	}

	if (intr & ~(*seenp)) {
		printf("usb: intr %#x%s%s%s%s%s%s\n", intr,
		    (intr & DISCONN_INTR) ? " disconn" : "",
		    (intr & CONN_INTR) ? " conn" : "",
		    (intr & SOF_INTR) ? " sof" : "",
		    (intr & RESET_INTR) ? " reset" : "",
		    (intr & RESUME_INTR) ? " resume" : "",
		    (intr & SUSPEND_INTR) ? " suspend" : "");
		*seenp |= intr;
	}

	if (intr & DISCONN_INTR) {
		usb_full_reset_state();
		usb_hotplug_enter_disconnected();
		printf("usb: disconnected; cleaned state, hotplug recovery armed\n");
	}

	if (intr & RESET_INTR) {
		/*
		 * A bus reset takes endpoints and configuration with it. Reset every
		 * piece of host-visible state so a replug re-enumerates from scratch.
		 */
		usb_full_reset_state();
		usb_hotplug_note_connected("bus reset");
		mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);
		printf("usb: reset; ep0 csr %#x maxpacket %u opstate %#x speed %u\n",
		    mac_rd(U3D_EP0CSR), mac_rd(U3D_EP0CSR) & EP0_MAXPKTSZ_MSK,
		    mac_rd(U3D_USB20_OPSTATE),
		    SSUSB_DEV_SPEED(mac_rd(U3D_DEVICE_CONF)));
	}

	if (intr & CONN_INTR) {
		/* VBUS came back; let the host reset us before probing again. */
		usb_hotplug_note_vbus_attach();
	}
	if ((intr & SOF_INTR) != 0u &&
	    (intr & (DISCONN_INTR | RESET_INTR)) == 0u &&
	    usb_hotplug_state != USB_HOTPLUG_CONNECTED) {
		usb_hotplug_note_connected("sof");
	}

	/*
	 * Trial799: the speed-change interrupt, which is a separate latch.
	 *
	 * mtu3 reaches its own mtu3_ep0_setup() twice: once at init, and again from
	 * mtu3_link_isr() when SSUSB_DEV_SPEED_CHG_INTR arrives -- that is the moment the reset is
	 * over and the chirp has settled on high speed. Trial798 never cleared this latch, so it
	 * was still standing from the first moment (lv1 read 0x20 from the start) and EP0 was never
	 * re-armed after the reset.
	 */
	{
		uint32_t link = mac_rd(U3D_DEV_LINK_INTR);

		if (link != 0u) {
			mac_wr(U3D_DEV_LINK_INTR, link);
			if (link & SSUSB_DEV_SPEED_CHG_INTR) {
				ep0_configure();
				printf("usb: speed change; ep0 re-armed, speed %u opstate %#x\n",
				    SSUSB_DEV_SPEED(mac_rd(U3D_DEVICE_CONF)),
				    mac_rd(U3D_USB20_OPSTATE));
			}
		}
	}
	usb_port_leave();
	return worked;
}

static void
usb_watch_events(void)
{
	uint32_t seen = 0;

	/*
	 * The initial register writes are part of the port-access serialisation:
	 * if quiesce already started (or races with us), usb_port_enter() keeps
	 * them out, and quiesce waits for usb_thread_busy before clearing the
	 * pullup.  The watch loop below only does register writes through
	 * usb_service_once() (guarded the same way) and stops as soon as
	 * usb_quiesced is observed; its remaining direct accesses are reads.
	 */
	if (!usb_port_enter()) {
		return;
	}
	mac_wr(U3D_COMMON_USB_INTR_ENABLE, DISCONN_INTR | CONN_INTR | SOF_INTR |
	    RESET_INTR | RESUME_INTR | SUSPEND_INTR);

	/* re-assert the pullup every round: the U2 MAC may not latch it out of the loader's state */
	mac_set(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);

	printf("usb: test mode %#x misc %#x opstate %#x host pdn %#x\n",
	    mac_rd(U3D_USB2_TEST_MODE), mac_rd(U3D_USB20_MISC_CONTROL), mac_rd(U3D_USB20_OPSTATE),
	    ippc_rd(IP_PW_CTRL1));
	usb_port_leave();

	/*
	 * FORCE_FS stays off.
	 *
	 * It was added to answer "is the pullup reaching the cable at all", and it did answer that:
	 * with it set the device reported a bus reset it could not have received, because the host
	 * logged nothing for the whole window. A phy held in a test mode drives its own SE0, which
	 * the U2 MAC reads back as RESET_INTR -- a reset nobody sent. So the test was measuring
	 * itself. HS_ENABLE in POWER_MANAGEMENT already asks for a high speed chirp; let the phy
	 * run that instead of pinning it.
	 */
	printf("usb: test mode %#x, letting the phy chirp\n", mac_rd(U3D_USB2_TEST_MODE));

	printf("usb: watching; intr now %#x enable %#x\n",
	    mac_rd(U3D_COMMON_USB_INTR), mac_rd(U3D_COMMON_USB_INTR_ENABLE));

	uint32_t live_at = 0xffffffffu;
	uint32_t sofs = 0;

	for (uint32_t round = 0; round < 3000u; round++) {
		uint32_t intr, opstate;

		if (usb_quiesced) {
			break;
		}
		intr = mac_rd(U3D_COMMON_USB_INTR);
		opstate = mac_rd(U3D_USB20_OPSTATE);

		(void)usb_service_once(intr, &seen);

		if (live_at == 0xffffffffu && (round < 800u ? (round % 50u) == 0u : (round % 500u) == 0u)) {
			printf("usb: [%u us] opstate %#x ltssm %#x dev conf %#x power %#x ep0 %#x lv1 %#x\n",
			    round * 1000u, opstate, mac_rd(U3D_LINK_STATE_MACHINE),
			    mac_rd(U3D_DEVICE_CONF), mac_rd(U3D_POWER_MANAGEMENT),
			    mac_rd(U3D_EP0CSR), mac_rd(U3D_LV1ISR));
		}
		/*
		 * Do not leave once the port reports a speed.
		 *
		 * A speed of 3 is high speed, and that is not something a phy can produce on its own: it
		 * takes a host reset followed by a chirp K/J handshake. So the host is talking to us. What
		 * comes next is the host asking for the device descriptor over EP0, and that is where the
		 * run has been stopping with ep0 csr still 0x40 -- SETUPPKTRDY never set, so no SETUP ever
		 * arrived.
		 *
		 * SOF counts tell the two possible reasons apart. A host that is still running the bus
		 * sends a start of frame every millisecond and SOF_INTR keeps coming back; a host that
		 * gave up stops and the bus goes to suspend instead.
		 */
		if (intr & SOF_INTR) {
			sofs++;
		}

		if (opstate != 0u && live_at == 0xffffffffu) {
			live_at = round * 1000u;
			printf("usb: the port is live at %u us\n", live_at);
		}

		if (live_at != 0xffffffffu && (round % 200u) == 0u) {
			printf("usb: [%u us] live %u sofs %u ep0 %#x epi %#x lv1 %#x opstate %#x\n",
			    round * 1000u, live_at, sofs, mac_rd(U3D_EP0CSR),
			    mac_rd(U3D_EPISR), mac_rd(U3D_LV1ISR), opstate);
		}
		/*
		 * One millisecond per round, and this number matters.
		 *
		 * The rounds used to be 250 ms apart. The host asks for the device descriptor within a
		 * millisecond or two of the bus reset and gives up after a few tens of milliseconds, so a
		 * poll every 250 ms can miss the only SETUP that is ever sent -- which is exactly the
		 * reading that kept coming back: ep0 csr 0x40, SETUPPKTRDY never set. delay() takes
		 * microseconds here, so 1000 is one millisecond.
		 */
		delay(1000);
	}
}

/*
 * Trial940: wait a short, exact number of microseconds.
 *
 * The kernel's delay() cannot do that here. It asks ml_delay_should_spin() whether to spin, and
 * that answer comes from cpu_idle_latency -- which is zero on this platform, because cpu.c:807
 * clears it and machine_routines.c:1501 is the only writer, reading a field no ARM64 platform
 * here fills in. So every delay() call takes the blocking path through the timer wheel.
 *
 * Counting on the timebase is what is left.
 */
static void
usb_spin_us(uint32_t usec)
{
	uint64_t deadline;

	clock_interval_to_deadline(usec, NSEC_PER_USEC, &deadline);
	while (mach_absolute_time() < deadline) {
		;
	}
}

static void
usb_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint32_t last_conf = 0xffffffffu;
	uint32_t last_intr = 0;

	usb_probe();
	usb_take_over();
	/*
	 * Initialise the hotplug state machine before the watch window: a reset
	 * or SOF handled inside usb_watch_events() moves it to CONNECTED, and
	 * calling usb_hotplug_init() afterwards used to reset that back to
	 * WAITING and lose the live host.  usb_hotplug_init() is also
	 * idempotent and preserves any non-WAITING state.
	 */
	usb_hotplug_init();
	usb_watch_events();

	for (;;) {
		uint32_t conf;

		/*
		 * After quiesce the port belongs to the next loader. Stop touching
		 * it: the old recovery loop used to re-assert SOFT_CONN here and
		 * fight the handoff.
		 */
		if (usb_quiesced) {
			delay_for_interval(100, NSEC_PER_MSEC);
			continue;
		}

		/*
		 * MTP/ECM cable hotplug recovery: host controllers rarely reset a port
		 * that already sees a stale pullup, and this driver has no VBUS IRQ.
		 * While disconnected (or while the host has not answered the initial
		 * pullup), pulse SOFT_CONN with bounded exponential backoff so any
		 * replug gets a fresh attach/reset even if the controller missed DISCONN.
		 */
		usb_hotplug_recover_tick(mach_absolute_time());

		/*
		 * Trial798: keep servicing the port for the whole run, not just the first three
		 * seconds. A cable plugged in later produces a reset; the host will start enumerating;
		 * and with this loop the kernel answers it. delay_for_interval sleeps rather than
		 * spins, so a millisecond of idle costs a millisecond of CPU and not a core.
		 */
		/*
		 * Trial944: how long the link may be quiet before the loop is allowed to sleep.
		 *
		 * 250 us is the gap between a host's packets when its TCP window is open; anything
		 * shorter than that is not idleness, it is a pause in a conversation that is still
		 * going. Sleeping a millisecond there throws away about fifteen kilobytes of the
		 * bandwidth this link has.
		 */
		uint64_t grace_ticks = 0;
		uint64_t last_busy = 0;

		nanoseconds_to_absolutetime(250u * NSEC_PER_USEC, &grace_ticks);

		for (unsigned i = 0; i < 50u; i++) {
			if (usb_quiesced) {
				break;
			}
			/*
			 * Trial804e history: the Trial802 rewrite left usb_service_once() declared
			 * void while an earlier caller tested its bool result, so the compiler
			 * emitted a trap (_usb_thread+0x30, brk #0x1).  It is declared bool again
			 * and now returns a defined value on every path (falling off a non-void
			 * function is undefined behaviour even when callers ignore the result).
			 * The endpoint work happens unconditionally and the interrupt is
			 * acknowledged inside the call, so the threaded loop ignores the result;
			 * the busy/idle decision below uses the endpoint counters directly.
			 */
			uint32_t before = ep2_tx_off;
			uint32_t before_rx = ep2_rx_packets;

			(void)usb_service_once(mac_rd(U3D_COMMON_USB_INTR), &last_intr);
			gUsbPasses++;

			/*
			 * Trial905: sleep only when there is nothing to move.
			 *
			 * The loop used to sleep a millisecond after every pass regardless, and one pass
			 * moves at most one 512-byte packet, so the link could never carry more than
			 * 512 bytes per millisecond -- 500 KB/s, and it measured 399 to 406, which is
			 * that ceiling seen from the other side. Sleeping only while the transmit
			 * endpoint has nothing pending lets a busy link run at the rate the hardware
			 * allows, while an idle link still gives the processor back.
			 *
			 * ep2_tx_off advancing is the signal that a packet went out this pass: it is the
			 * one piece of state the data path already keeps, so no new bookkeeping is needed.
			 */
			/*
			 * Trial940: a busy link spins and an idle one sleeps.
			 *
			 * See usb_spin_us() above for why delay_for_interval(50, NSEC_PER_USEC) is not 50
			 * microseconds on this platform.
			 */
			/*
			 * Trial942: receive activity counts as busy too.
			 *
			 * The condition only looked at the transmit side, so a download -- where the
			 * transmit endpoint has nothing queued -- took the sleep branch after every pass.
			 * A pass moves at most one frame, and one frame per millisecond is 1.4 MB/s at
			 * best; a TCP segment is three packets, so it came out at 0.4 MB/s and every
			 * measurement agreed.
			 *
			 * ep2_rx_packets is the receive side's own counter. It only moves when a packet
			 * arrived, so an idle link still falls through to the sleep and still gives the
			 * processor back.
			 */
			/*
			 * Trial944: three states, not two.
			 *
			 * Busy means a packet moved this pass, and a busy link gets no wait at all --
			 * the next packet may already be in the FIFO, and charging 50 us for the
			 * privilege of looking again is what capped this link at 6 MB/s. A 512-byte
			 * packet plus a 50 us pause is 6.4 MB/s, which is what was measured.
			 *
			 * Recently busy means the link went quiet a moment ago. That is the gap between
			 * two packets of a conversation, not the end of one, so the loop waits 2 us and
			 * looks again rather than a millisecond.
			 *
			 * Otherwise nothing has happened for 250 us and the link really is idle: sleep,
			 * and give the processor back.
			 */
			if (ep2_tx_active || ep2_tx_off != before || ep2_rx_packets != before_rx) {
				/*
				 * A packet moved. Wait a few microseconds before looking again.
				 *
				 * Zero wait was measured too, and it is better for transmitting -- that side
				 * has a packet ready as soon as the last one left -- but worse for receiving:
				 * a host sends a burst and then waits for an ack, and a loop that never pauses
				 * spends those microseconds reading an empty FIFO, which is bus traffic that
				 * competes with the packets that are coming. 8 us covers the refill and costs
				 * well under a percent of a 512-byte packet's time.
				 */
				usb_spin_us(8);
				last_busy = mach_absolute_time();
			} else if (last_busy != 0ull &&
			    (mach_absolute_time() - last_busy) < grace_ticks) {
				usb_spin_us(8);
			} else {
				delay_for_interval(1, NSEC_PER_MSEC);    /* nothing to do: give the core back */
			}
		}

		/*
		 * The speed the controller reports changes when the host resets the bus, which is
		 * the first thing it does after seeing the pullup. Printing it once per change is
		 * the cheapest way to tell "the host saw us" from "the cable is not connected".
		 */
		conf = mac_rd(U3D_DEVICE_CONF);
		if (conf != last_conf) {
			printf("usb: device conf %#x [speed %u addr %u]; opstate %#x\n",
			    conf, SSUSB_DEV_SPEED(conf), (conf & DEV_ADDR_MSK) >> 24,
			    mac_rd(U3D_USB20_OPSTATE));
			last_conf = conf;
		}
	}
}

/*
 * Leave the port in a clean disconnected state before handing control to
 * another boot loader (vcpctl reboot-bootloader) or back to the stock loader.
 * Without this LK fastboot inherits a live device session and its USB fails
 * to enumerate until a full power cycle.
 */
void
hakios_mt6895_usb_quiesce(void)
{
	usb_quiesced = true;
	__asm__ volatile ("dsb sy" ::: "memory");
	/*
	 * Handshake with the worker instead of relying on a fixed sleep alone:
	 * usb_service_once(), usb_hotplug_recover_tick() and the initial writes
	 * in usb_watch_events() set usb_thread_busy with a barrier before
	 * re-checking usb_quiesced, so once this loop sees usb_thread_busy clear
	 * no pass can still be writing the port.  Wait without a deadline: a
	 * worker preempted between its quiesce re-check and mac_set(SOFT_CONN)
	 * still holds usb_thread_busy, so releasing early could re-assert the
	 * pullup after handoff.  The busy sections are all bounded (one service
	 * pass or one <=20 ms pullup-low delay).
	 */
	while (usb_thread_busy) {
		delay(1000);
		__asm__ volatile ("dsb sy" ::: "memory");
	}
	/*
	 * Only after the worker has left the port publish QUIESCED, so an
	 * in-flight pass cannot overwrite the final state (sysctl telemetry).
	 */
	usb_hotplug_state = USB_HOTPLUG_QUIESCED;
	usb_hotplug_next_at = 0u;
	usb_hotplug_silent_since = 0u;
	__asm__ volatile ("dsb sy" ::: "memory");
	/*
	 * Wait out the longest in-flight recovery pulse (pullup low + restore)
	 * and a service pass before clearing the pullup ourselves, so the pulse
	 * cannot re-assert SOFT_CONN after handoff.
	 */
	delay(USB_HOTPLUG_PULLDOWN_US + 5000u);

	if (usb_mac != 0) {
		mac_clear(U3D_DEVICE_CONTROL, DC_SESSION);
		mac_clear(U3D_POWER_MANAGEMENT, SOFT_CONN | SUSPENDM_ENABLE);
		mac_wr(U3D_COMMON_USB_INTR_ENABLE, 0u);
		mac_wr(U3D_DEV_LINK_INTR_ENABLE, 0u);
		mac_wr(U3D_COMMON_USB_INTR, mac_rd(U3D_COMMON_USB_INTR));
		mac_wr(U3D_EPIECR, EP0ISR | SETUPENDISR | EP2_ISR_BOTH | EP_ISR_TX(1));
		mac_wr(U3D_EPISR, mac_rd(U3D_EPISR));
		printf("usb: quiesced (dev ctl %#x power %#x)\n",
		    mac_rd(U3D_DEVICE_CONTROL), mac_rd(U3D_POWER_MANAGEMENT));
	}
	delay(20000);                   /* host must see the disconnect before reset */
}

void
hakios_mt6895_usb_init(void)
{
	int which = 0;
	thread_t thread = THREAD_NULL;

	if (!PE_parse_boot_argn("usb", &which, sizeof(which)) || which != 2) {
		return;
	}

	usb_mac = ml_io_map(USB_MAC_PHYS, USB_MAC_SIZE);
	usb_ippc = ml_io_map(USB_IPPC_PHYS, USB_IPPC_SIZE);
	usb_phy = ml_io_map(USB_PHY_PHYS, USB_PHY_SIZE);
	usb_dp_sel = ml_io_map(USB_DP_SEL_PHYS, USB_DP_SEL_SIZE);
	if (usb_mac == 0 || usb_ippc == 0 || usb_phy == 0 || usb_dp_sel == 0) {
		printf("usb: cannot map the controller (mac %#lx ippc %#lx phy %#lx)\n",
		    (unsigned long)usb_mac, (unsigned long)usb_ippc, (unsigned long)usb_phy);
		return;
	}

	if (kernel_thread_start(usb_thread, NULL, &thread) != KERN_SUCCESS) {
		printf("usb: cannot start the thread that runs the port\n");
		return;
	}
	thread_deallocate(thread);
}

static int
cdc_ctrl_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	uint32_t dev_conf = 0u, opstate = 0u, otg_sts = 0u;
	bool hw_mapped = (usb_mac != 0 && usb_ippc != 0);
	if (hw_mapped) {
		dev_conf = mac_rd(U3D_DEVICE_CONF);
		opstate  = mac_rd(U3D_USB20_OPSTATE);
		otg_sts  = ippc_rd(OTG_STS);
	}
	char buf[384];
	snprintf(buf, sizeof(buf),
	    "cdc_ctrl: mode=CDC-ECM cfg=%d setups=%u desc=%u "
	    "ep2(rx=%u tx=%u zlp=%u passes=%llu rx_seen=%llu) "
	    "usb_ro(mapped=%d speed=%u addr=%u opstate=0x%x vbus=%u) "
	    "hotplug(state=%u retries=%u) ro=1",
	    (int)usb_configured, usb_setups, usb_descriptors,
	    ep2_rx_packets, ep2_tx_packets, ep2_zlp_count,
	    (unsigned long long)gUsbPasses, (unsigned long long)gUsbRxSeen,
	    (int)hw_mapped, (unsigned)SSUSB_DEV_SPEED(dev_conf),
	    (unsigned)((dev_conf & DEV_ADDR_MSK) >> 24), opstate,
	    (unsigned)((otg_sts & SSUSB_VBUS_VALID) != 0u),
	    (unsigned)usb_hotplug_state, usb_hotplug_attempts);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, cdc_ctrl, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cdc_ctrl_sysctl, "A",
    "MT6895 USB CDC-ECM control & transport read-only telemetry");
