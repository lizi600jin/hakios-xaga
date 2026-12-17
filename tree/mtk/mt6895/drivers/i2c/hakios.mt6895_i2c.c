/*
 * MT6895 I2C controllers: what is there, before anything is asked of them.
 *
 * This phone has two clusters of I2C controllers and three things worth reading behind them --
 * the fuel gauge on i2c-7, the backlight and the amplifiers on i2c-6. Reaching any of them needs
 * a controller driver, and a controller driver needs to know that the block is clocked before it
 * touches a register.
 *
 * That last part is not a formality. A write to an MMIO block whose clock is gated does not fail
 * politely on this interconnect: it can hang the bus, which takes the whole machine with it. The
 * disp_pwm0 attempt earlier in this project did exactly that.
 *
 * So this first version reads only:
 *
 *   1. the clock gate status of both I2C wrappers, and
 *   2. if -- and only if -- a bus's clock is reported on, the first 0x100 bytes of that bus's
 *      controller registers.
 *
 * Nothing is written. The gate registers are read, not set: a bus whose clock is off stays off
 * and is not touched further.
 *
 *   boot-arg i2c=1  read the gates and dump whatever is clocked
 *   boot-arg i2c=2  the same, plus every word of the dumped page including the zeros
 *
 * The gate layout, from the vendor's clk-mt6895-peri.c and clkchk-mt6895.c:
 *
 *   IMP_IIC_WRAP_C at 0x11282000, gates i2c-5 and i2c-6
 *   IMP_IIC_WRAP_S at 0x11d07000, gates i2c-1..4 and i2c-7..9
 *
 *   +0xe00  CG_STA   a set bit means the clock is OFF
 *   +0xe04  CG_CLR   writing 1 turns one on
 *   +0xe08  CG_SET   writing 1 turns one off
 *
 * The polarity is the part worth stating twice: in CG_STA, zero is on.
 */

#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/hakios.audio.h>
#include <sys/hakios.input.h>
#include <sys/hakios.power.h>
#include <vm/vm_kern.h>

SYSCTL_DECL(_kern_hakios);

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern uint64_t kvtophys(vm_offset_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, unsigned length);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
extern processor_t processor_array[];
extern uint32_t processor_avail_count;
extern processor_t thread_bind(processor_t processor);
extern int cpu_number(void);
extern void hakios_fb_set_even_split(int even);

#define IIC_WRAP_C_BASE     0x11282000ull       /* gates i2c-5 (bit 0) and i2c-6 (bit 1)  */
#define IIC_WRAP_S_BASE     0x11d07000ull       /* gates i2c-1..4 and i2c-7..9            */
#define IIC_WRAP_SIZE       0x1000u
#define I2C5_BASE           0x11280000ull

#define IIC_CG_STA          0x0e00u
#define IIC_CG_CLR          0x0e04u
#define IIC_CG_SET          0x0e08u

/* The controllers themselves, as the device tree gives them. */
struct i2c_bus {
	const char      *name;
	uint64_t         phys;
	unsigned         wrap_bit;              /* bit in its wrapper's gate register */
	unsigned         wrap;                  /* 0 = C, 1 = S */
};

static const struct i2c_bus i2c_buses[] = {
	{ "i2c-1", 0x11d01000ull,  8u, 1u },
	{ "i2c-2", 0x11d02000ull,  9u, 1u },
	{ "i2c-3", 0x11d03000ull, 10u, 1u },
	{ "i2c-4", 0x11d00000ull, 11u, 1u },
	{ "i2c-5", I2C5_BASE,     0u, 0u },     /* MT6375 PMU */
	{ "i2c-6", 0x11281000ull,  1u, 0u },     /* backlight IC and both amplifiers */
	{ "i2c-7", 0x11d04000ull,  4u, 1u },     /* fuel gauge at 0x55, including NFG1000B */
	{ "i2c-8", 0x11d05000ull,  5u, 1u },
	{ "i2c-9", 0x11d06000ull,  6u, 1u },
};

#define I2C_BUS_COUNT       (sizeof(i2c_buses) / sizeof(i2c_buses[0]))

static vm_offset_t i2c_wrap_c, i2c_wrap_s;
/*
 * i2c-7 and the wrapper it hangs off, mapped once.
 *
 * Mapping per reading would leak a page of kernel virtual address space every ten seconds:
 * ml_io_map has no matching unmap anywhere in this driver. Mapped here, the two pages last
 * as long as the kernel does.
 */
static vm_offset_t i2c7_base;
static vm_offset_t i2c9_base;
static LCK_GRP_DECLARE(i2c_bus_lck_grp, "hakios-i2c-bus");
static LCK_MTX_DECLARE(i2c5_lock, &i2c_bus_lck_grp);
static LCK_MTX_DECLARE(i2c7_lock, &i2c_bus_lck_grp);
static LCK_MTX_DECLARE(i2c9_lock, &i2c_bus_lck_grp);
#if HAKIOS_MT6895_POWER
static vm_offset_t i2c5_base;
#endif
static vm_offset_t i2c6_base;                   /* the backlight IC and both amplifiers */
static vm_offset_t i2c_wrap_c_cached;
static vm_offset_t i2c_wrap_s_cached;
static vm_offset_t i2c_gpio_cached;             /* 0x10005000, read-only pin inspection */
static vm_offset_t i2c_spm_cached;              /* 0x1c001000, read-only audio PD check */
static vm_offset_t i2c_topckgen_cached;         /* 0x10000000, read-only audio clk check */
static vm_offset_t i2c_apmixed_cached;          /* 0x1000c000, read-only APLL1/2 check */
static vm_offset_t i2c_infra_cached;            /* 0x10001000, read-only bus-prot check */
static vm_offset_t i2c_afe_cached;              /* 0x1e100000..0x1e102000, gated AFE MMIO */
static vm_offset_t i2c_afe_sram_va;             /* 0x1e102000..0x1e10a000, 32KiB Audio SRAM */
static vm_offset_t i2c_afe_dram_va;             /* fallback 32KiB contig DRAM ring for DL1 */
static uint64_t    i2c_afe_dram_pa;
static bool        i2c_afe_smc_inited;
static volatile uint32_t i2c_gpio_sample_sink;  /* prevents DCE of tight DIN edge-sampling loop */
static void hakios_mt6895_i2c_probe_tfa(void);
static void hakios_mt6895_cpufreq_probe_ro(int level);
static void hakios_mt6895_cpufreq_boost(unsigned target_mhz, uint32_t en_val, uint32_t dom_mask);
static void hakios_mt6895_cpu_dcm_apply(int mode);
static int cpu_dcm_mode;
static uint32_t mt6895_fmeter_abist_khz(uint32_t id);
static void cpu_measure_current_core(int *out_cpu, uint32_t *out_mpidr, uint32_t *out_part,
    uint32_t *out_add_mhz, uint32_t *out_pmu_mhz, uint32_t *out_pmcr);
static void hakios_mt6895_dvfsrc_setup(int mode, unsigned target_dram, unsigned target_hrt);
static void hakios_mt6895_dvfsrc_quiesce(void);
static void hakios_mt6895_smi_qos_setup(int mode);
static void hakios_mt6895_smi_qos_quiesce(void);
static void hakios_mt6895_mmsys_sodi_setup(int mode);
static void hakios_mt6895_mmsys_sodi_quiesce(void);
static void hakios_mt6895_larb_ostd_setup(int mode);
static void hakios_mt6895_larb_ostd_quiesce(void);
static void hakios_mt6895_disp_clk_quiesce(void);
static unsigned smi_qos_saved_cnt;
static unsigned larb_ostd_saved_cnt;
static void hakios_mt6895_ovl_208_setup(int mode);
static void hakios_mt6895_ovl_208_quiesce(void);
static void hakios_mt6895_ovl_l1_off_setup(int mode);
static void hakios_mt6895_ovl_l1_off_quiesce(void);
extern void hakios_mt6895_ovl_prepare_return(void);
extern void hakios_mt6895_cpufreq_quiesce(void);
static bool i2c_battery_started;
static uint64_t i2c_battery_reads, i2c_battery_failures;
static unsigned i2c_gates_c, i2c_gates_s;
static unsigned i2c_live;               /* buses whose clock was reported on */
static unsigned i2c_dumps;              /* buses actually dumped */

SYSCTL_INT(_kern_hakios, OID_AUTO, i2c_gates_c, CTLFLAG_RD | CTLFLAG_LOCKED,
    &i2c_gates_c, 0, "IMP_IIC_WRAP_C clock gate status (a set bit means that clock is off)");
SYSCTL_INT(_kern_hakios, OID_AUTO, i2c_gates_s, CTLFLAG_RD | CTLFLAG_LOCKED,
    &i2c_gates_s, 0, "IMP_IIC_WRAP_S clock gate status (a set bit means that clock is off)");
SYSCTL_INT(_kern_hakios, OID_AUTO, i2c_live, CTLFLAG_RD | CTLFLAG_LOCKED,
    &i2c_live, 0, "how many I2C clocks were reported on");
SYSCTL_INT(_kern_hakios, OID_AUTO, i2c_dumps, CTLFLAG_RD | CTLFLAG_LOCKED,
    &i2c_dumps, 0, "how many I2C controllers were dumped");

static uint32_t
i2c_rd(vm_offset_t base, uint32_t at)
{
	uint32_t v = *(volatile uint32_t *)(base + at);

	__asm__ volatile ("dsb sy" ::: "memory");
	return v;
}

static void
i2c_wr(vm_offset_t base, uint32_t at, uint32_t v)
{
	*(volatile uint32_t *)(base + at) = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/*
 * The data port is a byte wide, and that is not a detail.
 *
 * The loader's own I2C code -- the one that reads this gauge every time the phone charges --
 * moves bytes with `ldrb`/`strb`, eight bits at a time. Writing a 32-bit word to it pushes
 * four bytes into a sixteen-byte FIFO, so four commands fill it and the fifth transfer hangs;
 * reading 32 bits drains four, so the second byte of a two-byte answer is gone and the next
 * read returns 0xff. Both of the failures this driver has been chasing come from that.
 */
static uint8_t
i2c_rd8(vm_offset_t base, uint32_t at)
{
	uint8_t v = *(volatile uint8_t *)(base + at);

	__asm__ volatile ("dsb sy" ::: "memory");
	return v;
}

static void
i2c_wr8(vm_offset_t base, uint32_t at, uint8_t v)
{
	*(volatile uint8_t *)(base + at) = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

/*
 * One controller's registers.
 *
 * Only called for a bus whose gate says the clock is on. The offsets are the ones the vendor's
 * driver and mainline's i2c-mt65xx.c share; which of +0x04 and +0x94 holds a slave address is
 * exactly what this dump is meant to answer, so both are printed.
 */
static void
i2c_dump_bus(const struct i2c_bus *bus, bool all)
{
	vm_offset_t base;
	uint32_t at;
	unsigned found = 0;

	base = ml_io_map(bus->phys, 0x1000u);
	if (base == 0) {
		printf("i2c: %s: cannot map %#llx\n", bus->name,
		    (unsigned long long)bus->phys);
		return;
	}

	printf("i2c: %s at %#llx\n", bus->name, (unsigned long long)bus->phys);
	for (at = 0; at < 0x100u; at += 4u) {
		uint32_t v = i2c_rd(base, at);

		if (v != 0u) {
			found++;
		}
		if (v != 0u || all) {
			printf("i2c: %s  +%02x %08x %u\n", bus->name, at, v, v);
		}
	}
	printf("i2c: %s: %u of 64 words are not zero\n", bus->name, found);
	i2c_dumps++;
}

void
hakios_mt6895_i2c_start(void)
{
	int arg = 0;
	bool has_arg;
	unsigned i;
	bool all;

	/*
	 * Default-on (boot-arg i2c= omitted):
	 *   - check both wrapper clock gates (read-only, no noisy 9-bus register dump)
	 *   - start 10-second bq28z610 battery reporting on i2c-7
	 *   - run read-only ktz8863a probe and register /dev/hakios-backlight + sysctls on i2c-6
	 *
	 * Explicit boot-args:
	 *   i2c=0  opt-out (safe mode: touch nothing)
	 *   i2c=1  read-only gate + non-zero register dump of clocked buses
	 *   i2c=2  same, including zero words
	 *   i2c=3  dump + one-shot bq28z610 probe
	 *   i2c=4  dump + bq28z610 probe + 10s battery thread
	 *   i2c=5  dump + bq28z610 probe + 10s battery thread + ktz8863a backlight
	 */
	has_arg = PE_parse_boot_argn("i2c", &arg, sizeof(arg));
	if (has_arg && arg == 0) {
		printf("i2c: disabled by boot-arg i2c=0\n");
		return;
	}

	/*
	 * The gates first. Reading them is safe whatever state they are in -- they are part of the
	 * always-on peripheral wrapper, not of a gated bus.
	 */
	i2c_wrap_c = ml_io_map(IIC_WRAP_C_BASE, IIC_WRAP_SIZE);
	i2c_wrap_s = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	if (i2c_wrap_c == 0 || i2c_wrap_s == 0) {
		printf("i2c: cannot map the wrapper registers; nothing read\n");
		return;
	}
	i2c_wrap_c_cached = i2c_wrap_c;
	i2c_wrap_s_cached = i2c_wrap_s;
	i2c_gates_c = i2c_rd(i2c_wrap_c, IIC_CG_STA);
	i2c_gates_s = i2c_rd(i2c_wrap_s, IIC_CG_STA);

	printf("i2c: IMP_IIC_WRAP_C at %#llx CG_STA %08x (a set bit means that clock is off)\n",
	    (unsigned long long)IIC_WRAP_C_BASE, i2c_gates_c);
	printf("i2c: IMP_IIC_WRAP_S at %#llx CG_STA %08x\n",
	    (unsigned long long)IIC_WRAP_S_BASE, i2c_gates_s);

	if (!has_arg) {
		extern void hakios_mt6895_i2c_battery_start(void);
		extern void hakios_mt6895_i2c_peek_c6(void);

		for (i = 0; i < I2C_BUS_COUNT; i++) {
			const struct i2c_bus *bus = &i2c_buses[i];
			unsigned gates = (bus->wrap == 0u) ? i2c_gates_c : i2c_gates_s;

			if ((gates & (1u << bus->wrap_bit)) == 0u) {
				i2c_live++;
			}
		}
		printf("i2c: default-on (%u buses clocked): starting battery (i2c-7) and backlight (i2c-6)\n",
		    i2c_live);
		hakios_mt6895_i2c_battery_start();
		hakios_mt6895_i2c_peek_c6();
		return;
	}

	all = (arg >= 2);

	/*
	 * Then each bus, but only the ones whose clock is on. A bus with its clock gated is left
	 * alone: touching its registers is the thing that hung this machine once already.
	 */
	for (i = 0; i < I2C_BUS_COUNT; i++) {
		const struct i2c_bus *bus = &i2c_buses[i];
		unsigned gates = (bus->wrap == 0u) ? i2c_gates_c : i2c_gates_s;
		bool clocked = (gates & (1u << bus->wrap_bit)) == 0u;

		if (!clocked) {
			printf("i2c: %s: clock is off (bit %u set); not touching it\n",
			    bus->name, bus->wrap_bit);
			continue;
		}
		i2c_live++;
		i2c_dump_bus(bus, all);
	}
	printf("i2c: %u buses clocked, %u dumped; nothing was written\n", i2c_live, i2c_dumps);

	/*
	 * i2c=3 also reads the fuel gauge, word by word, and prints what came back. Kept behind its
	 * own number so that the ordinary read-only dump never becomes a thing that touches a bus.
	 */
	if (arg >= 3) {
		extern void hakios_mt6895_i2c_probe_gauge(void);

		hakios_mt6895_i2c_probe_gauge();
	}

	/*
	 * i2c=4 also starts the thread that hands the readings to the power source Darwin reads,
	 * once every ten seconds.
	 */
	if (arg >= 4) {
		extern void hakios_mt6895_i2c_battery_start(void);

		hakios_mt6895_i2c_battery_start();
	}

	/*
	 * i2c=5 looks at the other bus: the backlight IC on i2c-6 (read only).
	 */
	if (arg >= 5) {
		extern void hakios_mt6895_i2c_peek_c6(void);

		hakios_mt6895_i2c_peek_c6();
	}
}

/* ------------------------------------------------------------------ a transaction */

/*
 * The registers a transfer needs, from mainline i2c-mt65xx.c and confirmed against both the
 * compiled vendor module's debug strings and a dump of a bus Android had just used.
 *
 * The one that took a dump to settle: on this SoC SLAVE_ADDR is at +0x94, not at +0x04. The
 * first dump of i2c-7 read 0xaa there -- and 0xaa is (0x55 << 1), the fuel gauge's eight-bit
 * address, left behind by Android's last transfer. That is also the first bug this file had:
 * the address written must be the eight-bit form, not the seven-bit one.
 */
#define I2C_DATA_PORT         0x00u
#define I2C_INTR_MASK         0x08u
#define I2C_INTR_STAT         0x0cu
#define I2C_CONTROL           0x10u
#define I2C_TRANSFER_LEN      0x14u
#define I2C_TRANSAC_LEN       0x18u
#define I2C_DELAY_LEN         0x1cu
#define I2C_TIMING            0x20u
#define I2C_START             0x24u
#define I2C_EXT_CONF          0x28u
#define I2C_LTIMING           0x2cu
#define I2C_HS                0x30u
#define I2C_IO_CONFIG         0x34u
#define I2C_FIFO_ADDR_CLR     0x38u
#define I2C_TRANSFER_LEN_AUX  0x44u
#define I2C_CLOCK_DIV         0x48u
#define I2C_SOFTRESET         0x50u
#define I2C_SLAVE_ADDR        0x94u
#define I2C_DEBUGSTAT         0xe4u
#define I2C_FIFO_STAT         0xf4u

/* CONTROL, from i2c-mt65xx.c:77-86. */
#define I2C_CONTROL_RS              (1u << 1)   /* repeated start between the two halves     */
#define I2C_CONTROL_DMA_EN          (1u << 2)   /* zero: programmed I/O, which is what we do */
#define I2C_CONTROL_CLK_EXT_EN      (1u << 3)   /* clock stretching: the gauge uses it       */
#define I2C_CONTROL_DIR_CHANGE      (1u << 4)   /* write then read in one transaction        */
#define I2C_CONTROL_ACKERR_DET_EN   (1u << 5)   /* notice a NACK instead of ignoring it      */

/*
 * START, from i2c-mt65xx.c:1188-1195. Writing 1 alone starts a transfer, but the SoCs whose
 * compatible says auto_restart -- and mt8188's does, which is the closest thing mainline has to
 * this SoC -- set I2C_RS_MUL_TRIG as well. Without it the controller does not drive the repeated
 * start that a write-then-read needs, and a transaction can report completion having moved no
 * data at all: seven words read, every one of them zero.
 */
#define I2C_TRANSAC_START   (1u << 0)
#define I2C_RS_TRANSFER     (1u << 4)
#define I2C_RS_MUL_CNFG     (1u << 15)
#define I2C_RS_MUL_TRIG     (1u << 14)

/* INTR_STAT, from i2c-mt65xx.c:30-34. A NACK sets both COMP and ACKERR. */
#define I2C_INTR_COMP       (1u << 0)
#define I2C_INTR_ACKERR     (1u << 1)
#define I2C_INTR_HS_NACKERR (1u << 2)
#define I2C_INTR_ARB_LOST   (1u << 3)
#define I2C_INTR_ERRORS     (I2C_INTR_ACKERR | I2C_INTR_HS_NACKERR | I2C_INTR_ARB_LOST)

#define I2C_WRRD_TRANSAC    2u                  /* the two halves of a write-then-read */

/*
 * The timeout is a real 20 ms rather than a spin count: a spin count is a guess about how fast
 * the core is, and the gauge stretches the clock, so the guess would be wrong in the direction
 * that reports a failure that did not happen.
 */
#define I2C_TIMEOUT_MS      20u

static bool
i2c_wait_done(vm_offset_t base, uint32_t *statp, uint32_t *fifop)
{
	uint64_t deadline;

	clock_interval_to_deadline(I2C_TIMEOUT_MS, NSEC_PER_MSEC, &deadline);
	for (;;) {
		uint32_t stat = i2c_rd(base, I2C_INTR_STAT);

		if ((stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) != 0u) {
			if (statp != NULL) {
				*statp = stat;
			}
			if (fifop != NULL) {
				*fifop = i2c_rd(base, I2C_FIFO_STAT);
			}
			return true;
		}
		if (mach_absolute_time() >= deadline) {
			if (statp != NULL) {
				*statp = stat;
			}
			if (fifop != NULL) {
				*fifop = i2c_rd(base, I2C_FIFO_STAT);
			}
			return false;
		}
		__asm__ volatile ("yield" ::: "memory");
	}
}

static void
i2c_spin_us(uint32_t usec)
{
	uint64_t deadline;

	clock_interval_to_deadline(usec, NSEC_PER_USEC, &deadline);
	while (mach_absolute_time() < deadline) {
		;
	}
}

/*
 * One SMBus word, as one hardware transaction.
 *
 * This is the loader's sequence, read off its own machine code: one write of the command byte,
 * a repeated start, two bytes back -- TRANSFER_LEN 1, TRANSFER_LEN_AUX 2, TRANSAC_LEN 2,
 * CONTROL 0x3a (ACKERR | CLK_EXT | DIR_CHANGE | RS), and the data port written and read eight
 * bits at a time.
 *
 * Two separate transfers was tried first and does not work here: the read half asks for two
 * bytes, receives one, and the second read finds the FIFO empty and returns 0xff. The gauge
 * wants the repeated start, which is what DIR_CHANGE and RS together set up.
 */
#define I2C_CONTROL_WRRD    (I2C_CONTROL_ACKERR_DET_EN | I2C_CONTROL_CLK_EXT_EN | \
	                     I2C_CONTROL_DIR_CHANGE | I2C_CONTROL_RS)   /* 0x3a */
#define I2C_CONTROL_WRITE   (I2C_CONTROL_ACKERR_DET_EN | I2C_CONTROL_CLK_EXT_EN) /* 0x28 */

static bool
i2c_smbus_word(vm_offset_t base, uint8_t slave7, uint8_t command, uint16_t *value,
    uint32_t *statp, uint32_t *fifop, uint32_t *rawp)
{
	uint32_t local_stat = 0, local_fifo = 0;
	uint32_t *st = (statp != NULL) ? statp : &local_stat;
	uint32_t *fp = (fifop != NULL) ? fifop : &local_fifo;
	uint8_t lo, hi;

	i2c_wr(base, I2C_EXT_CONF, 0x1801u);
	i2c_wr(base, I2C_DELAY_LEN, 2u);
	i2c_wr(base, I2C_IO_CONFIG, 3u);                /* open drain */
	i2c_wr(base, I2C_CONTROL, I2C_CONTROL_WRRD);
	i2c_wr(base, I2C_SLAVE_ADDR, (uint32_t)slave7 << 1);
	i2c_wr(base, I2C_INTR_STAT, 0x1ffu);            /* write one to clear */
	i2c_wr(base, I2C_FIFO_ADDR_CLR, 5u);            /* five, as the loader writes */
	i2c_wr(base, I2C_INTR_MASK, i2c_rd(base, I2C_INTR_MASK) & ~0x7u);
	i2c_wr(base, I2C_TRANSFER_LEN, 1u);             /* one byte out */
	i2c_wr(base, I2C_TRANSFER_LEN_AUX, 2u);         /* two bytes in */
	i2c_wr(base, I2C_TRANSAC_LEN, 2u);              /* two halves */
	i2c_wr8(base, I2C_DATA_PORT, command);          /* eight bits at a time */
	i2c_wr(base, I2C_START, 1u);

	if (!i2c_wait_done(base, st, fp)) {
		return false;
	}
	if ((*st & I2C_INTR_COMP) == 0u || (*st & I2C_INTR_ERRORS) != 0u) {
		return false;
	}
	lo = i2c_rd8(base, I2C_DATA_PORT);
	hi = i2c_rd8(base, I2C_DATA_PORT);
	if (rawp != NULL) {
		*rawp = ((uint32_t)hi << 8) | lo;
	}
	*value = (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
	return true;
}

/*
 * One single-byte register read: command out, one byte back.
 *
 * The gauge answers in words, and that is what `i2c_smbus_word` does. The backlight chip answers
 * in bytes, so this is the same transaction with both lengths at one.
 */
static bool
i2c_smbus_byte(vm_offset_t base, uint8_t slave7, uint8_t command, uint8_t *value,
    uint32_t *statp, uint32_t *fifop, uint32_t *rawp)
{
	i2c_wr(base, I2C_EXT_CONF, 0x1801u);
	i2c_wr(base, I2C_DELAY_LEN, 2u);
	i2c_wr(base, I2C_IO_CONFIG, 3u);
	i2c_wr(base, I2C_CONTROL, I2C_CONTROL_WRRD);
	i2c_wr(base, I2C_SLAVE_ADDR, (uint32_t)slave7 << 1);
	i2c_wr(base, I2C_INTR_STAT, 0x1ffu);
	i2c_wr(base, I2C_FIFO_ADDR_CLR, 5u);
	i2c_wr(base, I2C_INTR_MASK, i2c_rd(base, I2C_INTR_MASK) & ~0x7u);
	i2c_wr(base, I2C_TRANSFER_LEN, 1u);
	i2c_wr(base, I2C_TRANSFER_LEN_AUX, 1u);
	i2c_wr(base, I2C_TRANSAC_LEN, 2u);
	i2c_wr8(base, I2C_DATA_PORT, command);
	i2c_wr(base, I2C_START, 1u);

	{
		uint32_t local_stat = 0, local_fifo = 0;
		uint32_t *st = (statp != NULL) ? statp : &local_stat;
		uint32_t *fp = (fifop != NULL) ? fifop : &local_fifo;

		if (!i2c_wait_done(base, st, fp)) {
			return false;
		}
		if ((*st & I2C_INTR_COMP) == 0u || (*st & I2C_INTR_ERRORS) != 0u) {
			return false;
		}
	}
	*value = i2c_rd8(base, I2C_DATA_PORT);
	if (rawp != NULL) {
		*rawp = *value;
	}
	return true;
}

#if HAKIOS_MT6895_POWER
/*
 * MT6375 bank reads from the battery work loop, after the startup I2C dump.
 * I2C-5 has its own clock gate and controller, including its FIFO.
 */
static int
i2c5_mt6375_ready(void)
{
	if (i2c_wrap_c == 0 || (i2c_rd(i2c_wrap_c, IIC_CG_STA) & 1u) != 0) {
		return EAGAIN;
	}
	if (i2c5_base == 0) {
		i2c5_base = ml_io_map(I2C5_BASE, 0x1000u);
		if (i2c5_base == 0) {
			return ENOMEM;
		}
		if ((i2c_rd(i2c_wrap_c, IIC_CG_STA) & 1u) != 0) {
			return EAGAIN;
		}
	}
	return 0;
}

static bool i2c_write_reg8(vm_offset_t base, uint8_t slave7, uint8_t reg, uint8_t val,
    uint32_t *statp, uint32_t *fifop);

int
hakios_mt6895_i2c_mt6375_read8(uint8_t slave, uint8_t command, uint8_t *value)
{
	uint32_t stat = 0;
	int error;

	lck_mtx_lock(&i2c5_lock);
	error = i2c5_mt6375_ready();
	if (error == 0 && !i2c_smbus_byte(i2c5_base, slave, command, value, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	lck_mtx_unlock(&i2c5_lock);
	return error;
}

int
hakios_mt6895_i2c_mt6375_read16(uint8_t slave, uint8_t command, uint16_t *value)
{
	uint32_t stat = 0;
	int error;

	lck_mtx_lock(&i2c5_lock);
	error = i2c5_mt6375_ready();
	if (error == 0 && !i2c_smbus_word(i2c5_base, slave, command, value, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	lck_mtx_unlock(&i2c5_lock);
	return error;
}

/*
 * The one write this driver makes to the TCPC: a read-modify-write of POWER_CTRL's
 * VBUS monitor bit, so that 0x70 answers with a voltage instead of zero. Nothing else
 * is written, and the caller keeps the monitor on until it is done looking.
 */
int
hakios_mt6895_i2c_mt6375_write8(uint8_t slave, uint8_t command, uint8_t value)
{
	uint32_t stat = 0;
	int error;

	lck_mtx_lock(&i2c5_lock);
	error = i2c5_mt6375_ready();
	if (error == 0 && !i2c_write_reg8(i2c5_base, slave, command, value, &stat, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	lck_mtx_unlock(&i2c5_lock);
	return error;
}

/*
 * Strictly read-only 8-bit register probe on i2c-7 (0x11d04000, shared with BQ28Z610).
 * Serialized by i2c7_lock so it never races with AppleSmartBattery's gauge loop.
 */
int
hakios_mt6895_i2c7_read8(uint8_t slave, uint8_t command, uint8_t *value)
{
	uint32_t stat = 0;
	uint32_t gates;
	int error = 0;

	if (value == NULL) {
		return EINVAL;
	}
	lck_mtx_lock(&i2c7_lock);
	if (i2c_wrap_s_cached == 0) {
		i2c_wrap_s_cached = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_s_cached == 0) {
		lck_mtx_unlock(&i2c7_lock);
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_s_cached, IIC_CG_STA);
	if ((gates & (1u << 4)) != 0u) {
		lck_mtx_unlock(&i2c7_lock);
		return EAGAIN;
	}
	if (i2c7_base == 0) {
		i2c7_base = ml_io_map(0x11d04000ull, 0x1000u);
	}
	if (i2c7_base == 0) {
		lck_mtx_unlock(&i2c7_lock);
		return ENOMEM;
	}
	if (!i2c_smbus_byte(i2c7_base, slave, command, value, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	lck_mtx_unlock(&i2c7_lock);
	return error;
}

/*
 * Strictly read-only 8-bit register probe on i2c-9 (0x11d06000, SC8551 master @ 0x66).
 * Checks IMP_IIC_WRAP_S bit 6 (0 = ON) and GPIO131/132 SCL9/SDA9 pinmux before any transfer.
 * If the bootloader left i2c-9 TIMING=0 while SCL9/SDA9 are already muxed (mode 1),
 * copies only the proven 400kHz timing divider from i2c-7 without writing any byte to slaves.
 */
int
hakios_mt6895_i2c9_read8(uint8_t slave, uint8_t command, uint8_t *value, uint32_t *diag_out)
{
	uint32_t stat = 0;
	uint32_t gates, timing, start_reg, m131 = 0xfu, m132 = 0xfu;
	int error = 0;

	if (value == NULL) {
		return EINVAL;
	}
	lck_mtx_lock(&i2c9_lock);
	if (i2c_wrap_s_cached == 0) {
		i2c_wrap_s_cached = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_s_cached == 0) {
		lck_mtx_unlock(&i2c9_lock);
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_s_cached, IIC_CG_STA);
	if ((gates & (1u << 6)) != 0u) {
		if (diag_out) {
			*diag_out = gates;
		}
		lck_mtx_unlock(&i2c9_lock);
		return EAGAIN;
	}
	if (i2c9_base == 0) {
		i2c9_base = ml_io_map(0x11d06000ull, 0x1000u);
	}
	if (i2c9_base == 0) {
		lck_mtx_unlock(&i2c9_lock);
		return ENOMEM;
	}
	if (i2c_gpio_cached == 0) {
		i2c_gpio_cached = ml_io_map(0x10005000ull, 0x1000u);
	}
	if (i2c_gpio_cached != 0) {
		uint32_t gword = i2c_rd(i2c_gpio_cached, 0x300u + (131u / 8u) * 16u);
		m131 = (gword >> ((131u % 8u) * 4u)) & 0xfu;
		m132 = (gword >> ((132u % 8u) * 4u)) & 0xfu;
	}
	timing = i2c_rd(i2c9_base, I2C_TIMING) & 0xffffu;
	start_reg = i2c_rd(i2c9_base, I2C_START) & 0xffffu;
	if (diag_out) {
		*diag_out = ((m131 & 0xfu) << 28) | ((m132 & 0xfu) << 24) |
		    ((timing & 0xffffu) << 8) | (gates & 0xffu);
	}
	if (timing == 0xffffu || (start_reg & 1u) != 0u) {
		lck_mtx_unlock(&i2c9_lock);
		return EBUSY;
	}
	if (timing == 0u) {
		if (m131 != 1u || m132 != 1u) {
			lck_mtx_unlock(&i2c9_lock);
			return ENXIO;
		}
		uint32_t ref_timing = 0x0206u, ref_ltiming = 0x0206u, ref_clkdiv = 0u;
		if (i2c7_base != 0) {
			uint32_t t7 = i2c_rd(i2c7_base, I2C_TIMING) & 0xffffu;
			if (t7 != 0u && t7 != 0xffffu) {
				ref_timing  = t7;
				ref_ltiming = i2c_rd(i2c7_base, I2C_LTIMING) & 0xffffu;
				ref_clkdiv  = i2c_rd(i2c7_base, I2C_CLOCK_DIV) & 0xffffu;
			}
		}
		i2c_wr(i2c9_base, I2C_CLOCK_DIV, ref_clkdiv);
		i2c_wr(i2c9_base, I2C_LTIMING, ref_ltiming);
		i2c_wr(i2c9_base, I2C_TIMING, ref_timing);
		timing = i2c_rd(i2c9_base, I2C_TIMING) & 0xffffu;
		if (diag_out) {
			*diag_out = ((m131 & 0xfu) << 28) | ((m132 & 0xfu) << 24) |
			    ((timing & 0xffffu) << 8) | (gates & 0xffu);
		}
		if (timing == 0u || timing == 0xffffu) {
			lck_mtx_unlock(&i2c9_lock);
			return ENXIO;
		}
	}
	if (!i2c_smbus_byte(i2c9_base, slave, command, value, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	lck_mtx_unlock(&i2c9_lock);
	return error;
}
#endif

/*
 * Single-direction 2-byte PIO write: {reg, val} to an 8-bit register device.
 *
 * Matches lk_a.img i2c_transfer (0x20c18..0x20efc): CONTROL = 0x28 (ACKERR | CLK_EXT,
 * no DIR_CHANGE, no RS), TRANSFER_LEN = 2, TRANSFER_LEN_AUX = 0, TRANSAC_LEN = 1,
 * FIFO_ADDR_CLR = 5, two 8-bit STRB writes to DATA_PORT, START = 1.
 */
static bool
i2c_write_reg8(vm_offset_t base, uint8_t slave7, uint8_t reg, uint8_t val,
    uint32_t *statp, uint32_t *fifop)
{
	uint32_t local_stat = 0, local_fifo = 0;
	uint32_t *st = (statp != NULL) ? statp : &local_stat;
	uint32_t *fp = (fifop != NULL) ? fifop : &local_fifo;

	i2c_wr(base, I2C_EXT_CONF, 0x1801u);
	i2c_wr(base, I2C_DELAY_LEN, 2u);
	i2c_wr(base, I2C_IO_CONFIG, 3u);
	i2c_wr(base, I2C_CONTROL, I2C_CONTROL_WRITE);
	i2c_wr(base, I2C_SLAVE_ADDR, (uint32_t)slave7 << 1);
	i2c_wr(base, I2C_INTR_STAT, 0x1ffu);
	i2c_wr(base, I2C_FIFO_ADDR_CLR, 5u);
	i2c_wr(base, I2C_INTR_MASK, i2c_rd(base, I2C_INTR_MASK) & ~0x7u);
	i2c_wr(base, I2C_TRANSFER_LEN, 2u);
	i2c_wr(base, I2C_TRANSFER_LEN_AUX, 0u);
	i2c_wr(base, I2C_TRANSAC_LEN, 1u);
	i2c_wr8(base, I2C_DATA_PORT, reg);
	i2c_wr8(base, I2C_DATA_PORT, val);
	i2c_wr(base, I2C_START, 1u);

	if (!i2c_wait_done(base, st, fp)) {
		return false;
	}
	if ((*st & I2C_INTR_COMP) == 0u || (*st & I2C_INTR_ERRORS) != 0u) {
		return false;
	}
	return true;
}

/*
 * Single-direction 3-byte PIO write: {reg, val_hi, val_lo} to a 16-bit big-endian register
 * device (Goodix/NXP TFA9873N1B on i2c-6 at 0x34 Left / 0x35 Right).
 */
static bool
i2c_write_reg16_be(vm_offset_t base, uint8_t slave7, uint8_t reg, uint16_t val_be,
    uint32_t *statp, uint32_t *fifop)
{
	uint32_t local_stat = 0, local_fifo = 0;
	uint32_t *st = (statp != NULL) ? statp : &local_stat;
	uint32_t *fp = (fifop != NULL) ? fifop : &local_fifo;

	i2c_wr(base, I2C_EXT_CONF, 0x1801u);
	i2c_wr(base, I2C_DELAY_LEN, 2u);
	i2c_wr(base, I2C_IO_CONFIG, 3u);
	i2c_wr(base, I2C_CONTROL, I2C_CONTROL_WRITE);
	i2c_wr(base, I2C_SLAVE_ADDR, (uint32_t)slave7 << 1);
	i2c_wr(base, I2C_INTR_STAT, 0x1ffu);
	i2c_wr(base, I2C_FIFO_ADDR_CLR, 5u);
	i2c_wr(base, I2C_INTR_MASK, i2c_rd(base, I2C_INTR_MASK) & ~0x7u);
	i2c_wr(base, I2C_TRANSFER_LEN, 3u);
	i2c_wr(base, I2C_TRANSFER_LEN_AUX, 0u);
	i2c_wr(base, I2C_TRANSAC_LEN, 1u);
	i2c_wr8(base, I2C_DATA_PORT, reg);
	i2c_wr8(base, I2C_DATA_PORT, (uint8_t)((val_be >> 8) & 0xffu));
	i2c_wr8(base, I2C_DATA_PORT, (uint8_t)(val_be & 0xffu));
	i2c_wr(base, I2C_START, 1u);

	if (!i2c_wait_done(base, st, fp)) {
		return false;
	}
	if ((*st & I2C_INTR_COMP) == 0u || (*st & I2C_INTR_ERRORS) != 0u) {
		return false;
	}
	return true;
}

/*
 * The fuel gauge, read once and printed.
 *
 * Every one of these words has a value Android reported a moment ago, so the print is its own
 * verification: 0x08 is millivolts and should be about 4400, 0x2c is a percentage and should be
 * near 100, 0x3c is a design capacity in mAh and should be 5080.
 */
#define BQ28Z610_ADDR       0x55u

void
hakios_mt6895_i2c_probe_gauge(void)
{
	static const struct {
		uint8_t     command;
		const char *what;
		const char *unit;
	} regs[] = {
		{ 0x08u, "voltage",         "mV"   },
		{ 0x0cu, "current",         "mA"   },
		{ 0x06u, "temperature",     "0.1K" },
		{ 0x2cu, "state of charge", "%"    },
		{ 0x2au, "cycle count",     ""     },
		{ 0x12u, "full charge",     "mAh"  },
		{ 0x3cu, "design capacity", "mAh"  },
	};
	vm_offset_t base;
	vm_offset_t wrap;
	uint32_t gates;
	unsigned i;
	unsigned ok = 0;

	wrap = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	if (wrap == 0) {
		printf("i2c: gauge: cannot map the wrapper\n");
		return;
	}

	/*
	 * The clock gate first. A transfer on a gated bus is the mistake that hung this machine
	 * once; the gate is a warning, not a formality.
	 */
	gates = i2c_rd(wrap, IIC_CG_STA);
	if ((gates & (1u << 4)) != 0u) {
		printf("i2c: gauge: i2c-7's clock is off (CG_STA %08x bit 4); not touching the bus\n",
		    gates);
		return;
	}
	printf("i2c: gauge: i2c-7's clock is on (CG_STA %08x); reading address %#x\n",
	    gates, BQ28Z610_ADDR);

	base = ml_io_map(0x11d04000ull, 0x1000u);
	if (base == 0) {
		printf("i2c: gauge: cannot map i2c-7\n");
		return;
	}

	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		uint16_t value = 0;
		uint32_t stat = 0, fifo = 0, raw = 0;

		if (i2c_smbus_word(base, BQ28Z610_ADDR, regs[i].command, &value,
		    &stat, &fifo, &raw)) {
			printf("i2c: gauge: %-18s (0x%02x) = %u %s  [raw %08x stat %08x fifo %08x]\n",
			    regs[i].what, regs[i].command, value, regs[i].unit, raw, stat, fifo);
			ok++;
		} else {
			printf("i2c: gauge: %-18s (0x%02x) failed  [raw %08x stat %08x fifo %08x dbg %08x]\n",
			    regs[i].what, regs[i].command, raw, stat, fifo,
			    i2c_rd(base, I2C_DEBUGSTAT));
		}
	}
	printf("i2c: gauge: %u of %u words read\n", ok, (unsigned)(sizeof(regs) / sizeof(regs[0])));
}

/* ------------------------------------------------------------------ telling someone */

/* ------------------------------------------------------------------ telling someone */

/*
 * The same readings, handed to the power source Darwin reads.
 *
 * Three things the gauge and IOKit disagree about, all of them sources of nonsense if left
 * alone:
 *
 *   units     millivolts, milliamps and tenths of a kelvin become microvolts, microamps and
 *             hundredths of a degree Celsius.
 *   sign      current is signed. Read as unsigned, 0xffd3 is 65491 mA -- a 65-amp battery.
 *   fullness  the gauge has a flag for it. Guessing from the sign of the current says
 *             "charging" for a battery that is full and taking a trickle.
 */
static int
i2c7_read_battery(struct hakios_power_sample *sample)
{
	struct hakios_battery_state state;
	uint32_t stat = 0, fifo = 0, raw = 0;
	uint16_t mv = 0, ma = 0, dk = 0, soc = 0, cycles = 0, full = 0, design = 0;
	uint16_t remaining = 0, status_word = 0;
	bool ok_mv, ok_ma, ok_dk, ok_soc, ok_cycles, ok_full, ok_design, ok_rem, ok_status;
	uint32_t gates;

	lck_mtx_lock(&i2c7_lock);
	if (i2c_wrap_s_cached == 0) {
		i2c_wrap_s_cached = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_s_cached == 0) {
		lck_mtx_unlock(&i2c7_lock);
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_s_cached, IIC_CG_STA);
	if ((gates & (1u << 4)) != 0u) {
		lck_mtx_unlock(&i2c7_lock);
		return EAGAIN;
	}
	if (i2c7_base == 0) {
		i2c7_base = ml_io_map(0x11d04000ull, 0x1000u);
	}
	if (i2c7_base == 0) {
		lck_mtx_unlock(&i2c7_lock);
		return ENOMEM;
	}

	ok_mv      = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x08u, &mv,         &stat, &fifo, &raw);
	ok_ma      = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x0cu, &ma,         &stat, &fifo, &raw);
	ok_dk      = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x06u, &dk,         &stat, &fifo, &raw);
	ok_soc     = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x2cu, &soc,        &stat, &fifo, &raw);
	ok_cycles  = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x2au, &cycles,     &stat, &fifo, &raw);
	ok_full    = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x12u, &full,       &stat, &fifo, &raw);
	ok_design  = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x3cu, &design,     &stat, &fifo, &raw);
	ok_rem     = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x10u, &remaining,  &stat, &fifo, &raw);
	ok_status  = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x0au, &status_word,&stat, &fifo, &raw);

	if (sample != NULL) {
		uint16_t average, soh;

		if (!ok_mv || !ok_soc || !ok_dk || !ok_ma) {
			lck_mtx_unlock(&i2c7_lock);
			return EIO;
		}
		sample->soc = soc;
		sample->temperature_dk = dk;
		sample->voltage_mv = mv;
		sample->current_ma = (int16_t)ma;
		sample->average_valid = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x14u,
		    &average, NULL, NULL, NULL);
		sample->average_ma = sample->average_valid ? (int16_t)average : 0;
		sample->remaining_mah = ok_rem && remaining <= 10000 ? remaining : -1;
		sample->full_mah = ok_full && full > 0 && full <= 10000 ? full : -1;
		sample->design_mah = ok_design && design > 0 && design <= 10000 ? design : -1;
		sample->cycles = ok_cycles && cycles != UINT16_MAX ? cycles : -1;
		sample->soh_percent = i2c_smbus_word(i2c7_base, BQ28Z610_ADDR, 0x2eu,
		    &soh, NULL, NULL, NULL) && soh > 0 && soh <= 100 ? soh : -1;
		sample->gauge_full = ok_status && (status_word & (1u << 5)) != 0;
		lck_mtx_unlock(&i2c7_lock);
		return 0;
	}
	lck_mtx_unlock(&i2c7_lock);

	if (!ok_mv || !ok_soc) {
		i2c_battery_failures++;
		printf("i2c: battery: the gauge did not answer; nothing reported\n");
		return EIO;
	}
	memset(&state, 0, sizeof(state));
	state.size = sizeof(state);
	state.percent_hundredths = (int32_t)soc * 100;
	state.voltage_uv = (int32_t)mv * 1000;
	state.current_ua = ok_ma ? (int32_t)(int16_t)ma * 1000 : 0;
	state.temperature_hundredths = ok_dk ? (int32_t)dk * 10 - 27315 : 0;
	state.present = 1;

	/*
	 * BatteryStatus (0x0a), TI BQ28Z610 TRM (SLUUB20/SLUUC81):
	 *   bits[3:0] EC3:EC0 (error code, 0=OK; NOT bq27xxx Flags bit0!)
	 *   bit 5     FC      (1 = fully charged)
	 *   bit 6     DSG     (1 = discharging, 0 = charging)
	 */
	if (ok_status) {
		bool dsg = (status_word & (1u << 6)) != 0u;
		bool fc = (status_word & (1u << 5)) != 0u;

		state.external = dsg ? 0 : 1;
		if (dsg) {
			state.status = 2;                    /* discharging */
		} else if (fc) {
			state.status = 4;                    /* full, charger attached */
		} else {
			state.status = 1;                    /* charging */
		}
	} else {
		state.external = (state.current_ua > 0) ? 1 : 0;
		state.status = (state.current_ua > 0) ? 1 : 2;
	}

	state.cycles = ok_cycles ? (int32_t)cycles : 0;
	state.full_uah = ok_full ? (int32_t)full * 1000 : 0;
	state.design_uah = ok_design ? (int32_t)design * 1000 : 0;
	/*
	 * RemainingCapacity is what the gauge has counted out, in mAh. It is a better answer than
	 * full times the percentage, which is the same number rounded twice.
	 */
	state.charge_uah = ok_rem ? (int32_t)remaining * 1000
	                          : ((ok_full && ok_soc) ? (int32_t)((uint32_t)full * soc * 10u) : 0);

	i2c_battery_reads++;
	printf("i2c: battery: %d.%02d%% %d mV %d mA %d.%02d C  cycles %d  full %d mAh  design %d mAh"
	    "  rem %d mAh  status %#x\n",
	    state.percent_hundredths / 100, state.percent_hundredths % 100,
	    state.voltage_uv / 1000, state.current_ua / 1000,
	    state.temperature_hundredths / 100, state.temperature_hundredths % 100,
	    state.cycles, state.full_uah / 1000, state.design_uah / 1000,
	    state.charge_uah / 1000, ok_status ? status_word : 0u);

	hakios_battery_report(&state);
	return 0;
}

#if HAKIOS_MT6895_POWER
int
hakios_mt6895_i2c_gauge_sample(struct hakios_power_sample *sample)
{
	return i2c7_read_battery(sample);
}
#endif

/*
 * Once every ten seconds, from a thread of its own.
 *
 * Ten, not one: a battery's charge moves slowly, and every reading is nine I2C transactions
 * competing with whatever else wants that bus. Once every ten seconds is steady enough to watch
 * a charge climb and quiet enough to forget about.
 */
static void
battery_thread(__unused void *parameter, __unused wait_result_t result)
{
	for (;;) {
		i2c7_read_battery(NULL);
		delay_for_interval(10, NSEC_PER_SEC);
	}
}

void
hakios_mt6895_i2c_battery_start(void)
{
	thread_t thread;

	if (i2c_battery_started) {
		return;
	}
#if HAKIOS_MT6895_POWER
	if (hakios_mt6895_power_init()) {
		i2c_battery_started = true;
		return;
	}
#endif
	if (kernel_thread_start(battery_thread, NULL, &thread) == KERN_SUCCESS) {
		i2c_battery_started = true;
		thread_deallocate(thread);
		printf("i2c: battery: reading the gauge every 10 seconds\n");
	} else {
		printf("i2c: battery: cannot start the reading thread\n");
	}
}

/* ------------------------------------------------------------------ i2c-6: the screen's side */

/*
 * i2c-6 carries the backlight IC (ktz8863a) at 0x11 and both amplifiers at 0x34 and 0x35.
 * Its clock is on (`IMP_IIC_WRAP_C` CG_STA bit 1 clear), so it can be read the same way
 * the gauge is.
 */
void
hakios_mt6895_i2c_peek(uint8_t addr7, uint8_t command)
{
	uint32_t stat = 0, fifo = 0, raw = 0;
	uint16_t value = 0;

	if (i2c_wrap_c_cached == 0) {
		i2c_wrap_c_cached = (i2c_wrap_c != 0) ? i2c_wrap_c
		                                      : ml_io_map(IIC_WRAP_C_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_c_cached == 0) {
		printf("i2c: peek: cannot map IMP_IIC_WRAP_C\n");
		return;
	}
	if ((i2c_rd(i2c_wrap_c_cached, IIC_CG_STA) & (1u << 1)) != 0u) {
		printf("i2c: peek: i2c-6's clock is off; not touching the bus\n");
		return;
	}
	if (i2c6_base == 0) {
		i2c6_base = ml_io_map(0x11281000ull, 0x1000u);
	}
	if (i2c6_base == 0) {
		printf("i2c: peek: cannot map i2c-6\n");
		return;
	}
	if (i2c_smbus_word(i2c6_base, addr7, command, &value, &stat, &fifo, &raw)) {
		printf("i2c: peek: %#04x reg %#04x = %u (%#06x)  [raw %08x stat %08x]\n",
		    addr7, command, value, value, raw, stat);
	} else {
		printf("i2c: peek: %#04x reg %#04x failed  [raw %08x stat %08x fifo %08x]\n",
		    addr7, command, raw, stat, fifo);
	}
}

#define KTZ8863A_ADDR       0x11u
#define KTZ8863A_REG_ID     0x01u
#define KTZ8863A_REG_CFG1   0x02u
#define KTZ8863A_REG_CFG2   0x03u
#define KTZ8863A_REG_LSB    0x04u
#define KTZ8863A_REG_MSB    0x05u
#define KTZ8863A_REG_EN     0x08u

#define KTZ8863A_RAW_MIN    200u                /* hard floor: never black out the panel */
#define KTZ8863A_RAW_MAX    1967u               /* 0x7af: loader gamma table ceiling */
#define KTZ8863A_LEVEL_MAX  4095u               /* Android/sysfs brightness scale */
#define KTZ8863A_DEV_NAME   "hakios-backlight"

static LCK_GRP_DECLARE(i2c6_lck_grp, "hakios-i2c6");
static LCK_MTX_DECLARE(i2c6_lock, &i2c6_lck_grp);

static bool i2c_bl_ready;
static unsigned i2c_bl_orig_raw;
static unsigned i2c_bl_cur_raw;
static int i2c_bl_major = -1;
static bool i2c_bl_read_done;

SYSCTL_UINT(_kern_hakios, OID_AUTO, backlight_orig, CTLFLAG_RD | CTLFLAG_LOCKED,
    &i2c_bl_orig_raw, 0, "initial ktz8863a 11-bit raw brightness saved before any write");

static bool
i2c6_clock_is_on(void)
{
	if (i2c_wrap_c_cached == 0 || i2c6_base == 0) {
		return false;
	}
	return (i2c_rd(i2c_wrap_c_cached, IIC_CG_STA) & (1u << 1)) == 0u;
}

/*
 * Strictly read-only 16-bit big-endian and 8-bit probes on i2c-6 (0x11281000).
 * Serialized by i2c6_lock so TFA98xx speaker probes never race with KTZ8863A backlight.
 */
int
hakios_mt6895_i2c6_read16_be(uint8_t slave, uint8_t command, uint16_t *val_be, uint32_t *diag_out)
{
	uint16_t val_le = 0;
	uint32_t stat = 0, gates = 0;
	int error = 0;

	if (val_be == NULL) {
		return EINVAL;
	}
	lck_mtx_lock(&i2c6_lock);
	if (i2c_wrap_c_cached == 0) {
		i2c_wrap_c_cached = (i2c_wrap_c != 0) ? i2c_wrap_c
		                                      : ml_io_map(IIC_WRAP_C_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_c_cached == 0) {
		lck_mtx_unlock(&i2c6_lock);
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_c_cached, IIC_CG_STA);
	if (diag_out != NULL) {
		*diag_out = gates;
	}
	if ((gates & (1u << 1)) != 0u) {
		lck_mtx_unlock(&i2c6_lock);
		return EAGAIN;
	}
	if (i2c6_base == 0) {
		i2c6_base = ml_io_map(0x11281000ull, 0x1000u);
	}
	if (i2c6_base == 0) {
		lck_mtx_unlock(&i2c6_lock);
		return ENOMEM;
	}
	if (!i2c_smbus_word(i2c6_base, slave, command, &val_le, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	} else {
		*val_be = (uint16_t)(((val_le & 0xffu) << 8) | ((val_le >> 8) & 0xffu));
	}
	i2c_spin_us(120);
	lck_mtx_unlock(&i2c6_lock);
	return error;
}

int
hakios_mt6895_i2c6_read8(uint8_t slave, uint8_t command, uint8_t *value, uint32_t *diag_out)
{
	uint32_t stat = 0, gates = 0;
	int error = 0;

	if (value == NULL) {
		return EINVAL;
	}
	lck_mtx_lock(&i2c6_lock);
	if (i2c_wrap_c_cached == 0) {
		i2c_wrap_c_cached = (i2c_wrap_c != 0) ? i2c_wrap_c
		                                      : ml_io_map(IIC_WRAP_C_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_c_cached == 0) {
		lck_mtx_unlock(&i2c6_lock);
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_c_cached, IIC_CG_STA);
	if (diag_out != NULL) {
		*diag_out = gates;
	}
	if ((gates & (1u << 1)) != 0u) {
		lck_mtx_unlock(&i2c6_lock);
		return EAGAIN;
	}
	if (i2c6_base == 0) {
		i2c6_base = ml_io_map(0x11281000ull, 0x1000u);
	}
	if (i2c6_base == 0) {
		lck_mtx_unlock(&i2c6_lock);
		return ENOMEM;
	}
	if (!i2c_smbus_byte(i2c6_base, slave, command, value, &stat, NULL, NULL)) {
		error = (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	i2c_spin_us(120);
	lck_mtx_unlock(&i2c6_lock);
	return error;
}

static bool
ktz8863a_read_raw_locked(unsigned *raw_out, uint8_t *lo_out, uint8_t *hi_out)
{
	uint32_t stat = 0, fifo = 0, raw = 0;
	uint8_t lo = 0, hi = 0;

	if (!i2c6_clock_is_on()) {
		return false;
	}
	if (!i2c_smbus_byte(i2c6_base, KTZ8863A_ADDR, KTZ8863A_REG_LSB, &lo, &stat, &fifo, &raw)) {
		return false;
	}
	i2c_spin_us(200);
	if (!i2c_smbus_byte(i2c6_base, KTZ8863A_ADDR, KTZ8863A_REG_MSB, &hi, &stat, &fifo, &raw)) {
		return false;
	}
	i2c_bl_cur_raw = ((unsigned)hi << 3) | ((unsigned)lo & 0x7u);
	if (raw_out != NULL) {
		*raw_out = i2c_bl_cur_raw;
	}
	if (lo_out != NULL) {
		*lo_out = lo;
	}
	if (hi_out != NULL) {
		*hi_out = hi;
	}
	return true;
}

/*
 * Stage 2 controlled brightness write for ktz8863a on i2c-6 (0x11).
 *
 * Clamps to [200..1967], writes 0x04 (LSB, bits[2:0]) first and 0x05 (MSB, bits[10:3],
 * latching) second -- matching lk_a.img 0x5258c..0x525fc -- without touching BL_CFG2 (0x03)
 * or BL_EN (0x08), then immediately reads back 0x04/0x05 to confirm.
 */
static int
ktz8863a_set_raw_locked(unsigned req_raw, unsigned *readback_out)
{
	unsigned clamped = req_raw;
	uint8_t lo, hi;
	uint8_t rb_lo = 0, rb_hi = 0;
	unsigned rb_raw = 0;
	uint32_t stat = 0, fifo = 0;
	bool rb_ok;

	if (!i2c_bl_ready || !i2c6_clock_is_on()) {
		return ENXIO;
	}
	if (clamped < KTZ8863A_RAW_MIN) {
		clamped = KTZ8863A_RAW_MIN;
	} else if (clamped > KTZ8863A_RAW_MAX) {
		clamped = KTZ8863A_RAW_MAX;
	}

	lo = (uint8_t)(clamped & 0x7u);
	hi = (uint8_t)((clamped >> 3) & 0xffu);

	if (!i2c_write_reg8(i2c6_base, KTZ8863A_ADDR, KTZ8863A_REG_LSB, lo, &stat, &fifo)) {
		printf("i2c: bl: write 0x04=0x%02x failed  [stat %08x fifo %08x dbg %08x]\n",
		    lo, stat, fifo, i2c_rd(i2c6_base, I2C_DEBUGSTAT));
		return EIO;
	}
	i2c_spin_us(200);
	if (!i2c_write_reg8(i2c6_base, KTZ8863A_ADDR, KTZ8863A_REG_MSB, hi, &stat, &fifo)) {
		printf("i2c: bl: write 0x05=0x%02x failed  [stat %08x fifo %08x dbg %08x]\n",
		    hi, stat, fifo, i2c_rd(i2c6_base, I2C_DEBUGSTAT));
		return EIO;
	}
	i2c_spin_us(200);

	rb_ok = ktz8863a_read_raw_locked(&rb_raw, &rb_lo, &rb_hi);
	printf("i2c: bl: set %u%s -> wrote (0x04=0x%02x 0x05=0x%02x), readback raw11 = %u"
	    " (0x04=0x%02x 0x05=0x%02x) [%s]\n",
	    clamped, (clamped != req_raw) ? " (clamped)" : "",
	    lo, hi, rb_raw, rb_lo, rb_hi,
	    (rb_ok && rb_raw == clamped) ? "MATCH" : (rb_ok ? "MISMATCH" : "READBACK_FAIL"));
	if (!rb_ok) {
		return EIO;
	}
	if (readback_out != NULL) {
		*readback_out = rb_raw;
	}
	return 0;
}

/*
 * Kernel-internal backlight entry points used by IOKit AppleARMBacklight
 * (iokit/Kernel/MiniIOMobileFramebuffer.cpp) so iOS CoreBrightness / Control Center
 * can drive ktz8863a directly through the same lock, clock gate check, and [200..1967] clamp.
 */
int hakios_mt6895_backlight_set_raw(unsigned req_raw);
int hakios_mt6895_backlight_get_raw(unsigned *raw_out, unsigned *min_out, unsigned *max_out);

int
hakios_mt6895_backlight_set_raw(unsigned req_raw)
{
	unsigned clamped = req_raw;
	int rc;

	if (clamped < KTZ8863A_RAW_MIN) {
		clamped = KTZ8863A_RAW_MIN;
	} else if (clamped > KTZ8863A_RAW_MAX) {
		clamped = KTZ8863A_RAW_MAX;
	}

	lck_mtx_lock(&i2c6_lock);
	if (!i2c_bl_ready) {
		lck_mtx_unlock(&i2c6_lock);
		return ENXIO;
	}
	if (clamped == i2c_bl_cur_raw) {
		lck_mtx_unlock(&i2c6_lock);
		return 0;
	}
	rc = ktz8863a_set_raw_locked(req_raw, NULL);
	lck_mtx_unlock(&i2c6_lock);
	return rc;
}

int
hakios_mt6895_backlight_get_raw(unsigned *raw_out, unsigned *min_out, unsigned *max_out)
{
	lck_mtx_lock(&i2c6_lock);
	if (!i2c_bl_ready) {
		lck_mtx_unlock(&i2c6_lock);
		return ENXIO;
	}
	if (raw_out != NULL) {
		*raw_out = i2c_bl_cur_raw;
	}
	if (min_out != NULL) {
		*min_out = KTZ8863A_RAW_MIN;
	}
	if (max_out != NULL) {
		*max_out = KTZ8863A_RAW_MAX;
	}
	lck_mtx_unlock(&i2c6_lock);
	return 0;
}

static int
i2c_bl_sysctl_raw(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int value = -1;
	int error;

	lck_mtx_lock(&i2c6_lock);
	if (i2c_bl_ready) {
		unsigned raw = i2c_bl_cur_raw;

		(void)ktz8863a_read_raw_locked(&raw, NULL, NULL);
		value = (int)raw;
	}
	lck_mtx_unlock(&i2c6_lock);

	error = sysctl_io_number(req, value, sizeof(value), &value, NULL);
	if (error != 0 || req->newptr == 0) {
		return error;
	}

	lck_mtx_lock(&i2c6_lock);
	if (!i2c_bl_ready) {
		error = ENXIO;
	} else if (value == -1) {
		error = ktz8863a_set_raw_locked(i2c_bl_orig_raw, NULL);
	} else {
		unsigned req_raw = (value < 0) ? 0u : (unsigned)value;

		error = ktz8863a_set_raw_locked(req_raw, NULL);
	}
	lck_mtx_unlock(&i2c6_lock);
	return error;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, backlight_raw, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, i2c_bl_sysctl_raw, "I",
    "ktz8863a 11-bit raw brightness (200..1967; write -1 to restore loader value)");

static int
i2c_bl_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	lck_mtx_lock(&i2c6_lock);
	i2c_bl_read_done = false;
	lck_mtx_unlock(&i2c6_lock);
	return 0;
}

static int
i2c_bl_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
i2c_bl_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char line[128];
	unsigned raw = 0;
	uint8_t lo = 0, hi = 0;
	int n;

	lck_mtx_lock(&i2c6_lock);
	if (!i2c_bl_ready) {
		lck_mtx_unlock(&i2c6_lock);
		return ENXIO;
	}
	if (i2c_bl_read_done) {
		lck_mtx_unlock(&i2c6_lock);
		return 0;
	}
	if (!ktz8863a_read_raw_locked(&raw, &lo, &hi)) {
		lck_mtx_unlock(&i2c6_lock);
		return EIO;
	}
	n = snprintf(line, sizeof(line),
	    "ktz8863a raw11=%u orig=%u min=%u max=%u (0x04=0x%02x 0x05=0x%02x)\n",
	    raw, i2c_bl_orig_raw, KTZ8863A_RAW_MIN, KTZ8863A_RAW_MAX, lo, hi);
	i2c_bl_read_done = true;
	lck_mtx_unlock(&i2c6_lock);

	return uiomove(line, (size_t)n, uio);
}

static int
i2c_bl_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char cmd[64];
	size_t want;
	int sval = 0;
	int rc;

	want = MIN((size_t)uio_resid(uio), sizeof(cmd) - 1u);
	if (want == 0u) {
		return 0;
	}
	rc = uiomove(cmd, want, uio);
	if (rc != 0) {
		return rc;
	}
	cmd[want] = '\0';

	lck_mtx_lock(&i2c6_lock);
	i2c_bl_read_done = false;
	if (!i2c_bl_ready) {
		lck_mtx_unlock(&i2c6_lock);
		return ENXIO;
	}

	if (strncmp(cmd, "status", 6) == 0 || strncmp(cmd, "dump", 4) == 0) {
		unsigned raw = 0;
		uint8_t lo = 0, hi = 0;

		if (!ktz8863a_read_raw_locked(&raw, &lo, &hi)) {
			rc = EIO;
		} else {
			printf("i2c: bl: status raw11 = %u / 2047  orig = %u  (0x04=0x%02x 0x05=0x%02x)\n",
			    raw, i2c_bl_orig_raw, lo, hi);
			rc = 0;
		}
	} else if (strncmp(cmd, "restore", 7) == 0) {
		printf("i2c: bl: restoring original raw11 = %u\n", i2c_bl_orig_raw);
		rc = ktz8863a_set_raw_locked(i2c_bl_orig_raw, NULL);
	} else if (sscanf(cmd, "raw %d", &sval) == 1 || sscanf(cmd, "set %d", &sval) == 1) {
		unsigned req_raw = (sval < 0) ? 0u : (unsigned)sval;

		rc = ktz8863a_set_raw_locked(req_raw, NULL);
	} else if (sscanf(cmd, "level %d", &sval) == 1) {
		unsigned val = (sval < 0) ? 0u : (unsigned)sval;
		unsigned mapped;

		if (val > KTZ8863A_LEVEL_MAX) {
			val = KTZ8863A_LEVEL_MAX;
		}
		mapped = KTZ8863A_RAW_MIN +
		    (val * (KTZ8863A_RAW_MAX - KTZ8863A_RAW_MIN)) / KTZ8863A_LEVEL_MAX;
		rc = ktz8863a_set_raw_locked(mapped, NULL);
	} else {
		printf("i2c: bl: commands: status | raw <%u..%u> | level <0..%u> | restore\n",
		    KTZ8863A_RAW_MIN, KTZ8863A_RAW_MAX, KTZ8863A_LEVEL_MAX);
		rc = EINVAL;
	}
	lck_mtx_unlock(&i2c6_lock);
	return rc;
}

static const struct cdevsw i2c_bl_cdevsw = {
	.d_open = i2c_bl_open, .d_close = i2c_bl_close, .d_read = i2c_bl_read,
	.d_write = i2c_bl_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap,
	.d_strategy = eno_strat, .d_type = 0
};

static void
ktz8863a_register_dev(void)
{
	int legacy_bl = 0;

	if (i2c_bl_major >= 0) {
		return;
	}
	if ((PE_parse_boot_argn("bl", &legacy_bl, sizeof(legacy_bl)) ||
	     PE_parse_boot_argn("backlight", &legacy_bl, sizeof(legacy_bl))) &&
	    legacy_bl != 0) {
		printf("i2c: bl: legacy bl=%d active; skipping /dev/%s (sysctl still works)\n",
		    legacy_bl, KTZ8863A_DEV_NAME);
		return;
	}
	i2c_bl_major = cdevsw_add(-1, &i2c_bl_cdevsw);
	if (i2c_bl_major < 0) {
		printf("i2c: bl: cdevsw_add failed\n");
		return;
	}
	if (devfs_make_node(makedev(i2c_bl_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0600, KTZ8863A_DEV_NAME) == NULL) {
		printf("i2c: bl: cannot make /dev/%s (major %d)\n", KTZ8863A_DEV_NAME, i2c_bl_major);
		return;
	}
	printf("i2c: bl: /dev/%s ready (orig=%u, safe range [%u..%u]; cmds: status|raw|level|restore)\n",
	    KTZ8863A_DEV_NAME, i2c_bl_orig_raw, KTZ8863A_RAW_MIN, KTZ8863A_RAW_MAX);
}

void
hakios_mt6895_i2c_peek_c6(void)
{
	/*
	 * Stage 1 read-only probe of ktz8863a at 0x11 on i2c-6 (8-bit register addresses,
	 * confirmed from lk_a.img ktz8863a_brightness_set 0x5258c..0x526e0).
	 *
	 * Restricted to the 6 known side-effect-free backlight registers (avoiding reserved
	 * 0x00 and clear-on-read fault flags at 0x0f):
	 *   0x01  DEVICE_ID     (0x12 on ktz8863a)
	 *   0x02  BL_CFG1
	 *   0x03  BL_CFG2       (loader wrote 0xcd)
	 *   0x04  BL_BRT_LSB    (low 3 bits of 11-bit brightness)
	 *   0x05  BL_BRT_MSB    (high 8 bits of 11-bit brightness)
	 *   0x08  BL_EN         (loader wrote 0x17)
	 */
	static const struct {
		uint8_t     reg;
		const char *name;
		uint8_t     expect;
	} ktz_regs[] = {
		{ KTZ8863A_REG_ID,   "DEVICE_ID",  0x12u },
		{ KTZ8863A_REG_CFG1, "BL_CFG1",    0x00u },
		{ KTZ8863A_REG_CFG2, "BL_CFG2",    0xcdu },
		{ KTZ8863A_REG_LSB,  "BL_BRT_LSB", 0x00u },
		{ KTZ8863A_REG_MSB,  "BL_BRT_MSB", 0x00u },
		{ KTZ8863A_REG_EN,   "BL_EN",      0x17u },
	};
	uint32_t gates;
	unsigned i;
	uint8_t lo = 0, hi = 0;
	bool ok_id = false, ok_cfg2 = false, ok_en = false;
	bool ok_lo = false, ok_hi = false;

	if (i2c_wrap_c_cached == 0) {
		i2c_wrap_c_cached = (i2c_wrap_c != 0) ? i2c_wrap_c
		                                      : ml_io_map(IIC_WRAP_C_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_c_cached == 0) {
		printf("i2c: c6: cannot map IMP_IIC_WRAP_C\n");
		return;
	}
	gates = i2c_rd(i2c_wrap_c_cached, IIC_CG_STA);
	if ((gates & (1u << 1)) != 0u) {
		printf("i2c: c6: i2c-6's clock is off (CG_STA %08x bit 1); not touching the bus\n", gates);
		return;
	}
	printf("i2c: c6: i2c-6's clock is on (CG_STA %08x); reading ktz8863a at 0x11\n", gates);

	if (i2c6_base == 0) {
		i2c6_base = ml_io_map(0x11281000ull, 0x1000u);
	}
	if (i2c6_base == 0) {
		printf("i2c: c6: cannot map i2c-6\n");
		return;
	}

	lck_mtx_lock(&i2c6_lock);
	for (i = 0; i < sizeof(ktz_regs) / sizeof(ktz_regs[0]); i++) {
		uint32_t stat = 0, fifo = 0, raw = 0;
		uint8_t value = 0;

		if (i2c_smbus_byte(i2c6_base, KTZ8863A_ADDR, ktz_regs[i].reg, &value, &stat, &fifo, &raw)) {
			const char *note = "";

			if (ktz_regs[i].expect != 0u) {
				note = (value == ktz_regs[i].expect)
				    ? "  (matches loader)"
				    : "  (differs from loader)";
			}
			printf("i2c: c6: %-10s (0x%02x) = 0x%02x (%3u)%s  [stat %08x fifo %08x]\n",
			    ktz_regs[i].name, ktz_regs[i].reg, value, value, note, stat, fifo);
			if (ktz_regs[i].reg == KTZ8863A_REG_ID && value == 0x12u) {
				ok_id = true;
			} else if (ktz_regs[i].reg == KTZ8863A_REG_CFG2 && value == 0xcdu) {
				ok_cfg2 = true;
			} else if (ktz_regs[i].reg == KTZ8863A_REG_EN && value == 0x17u) {
				ok_en = true;
			} else if (ktz_regs[i].reg == KTZ8863A_REG_LSB) {
				lo = value;
				ok_lo = true;
			} else if (ktz_regs[i].reg == KTZ8863A_REG_MSB) {
				hi = value;
				ok_hi = true;
			}
		} else {
			printf("i2c: c6: %-10s (0x%02x) failed  [stat %08x fifo %08x dbg %08x]\n",
			    ktz_regs[i].name, ktz_regs[i].reg, stat, fifo,
			    i2c_rd(i2c6_base, I2C_DEBUGSTAT));
		}
		i2c_spin_us(200);
	}

	if (ok_lo && ok_hi) {
		unsigned raw11 = ((unsigned)hi << 3) | ((unsigned)lo & 0x7u);

		printf("i2c: c6: brightness raw11 = %u / 2047  (0x04=0x%02x 0x05=0x%02x)\n",
		    raw11, lo, hi);
		if (ok_id && ok_cfg2 && ok_en) {
			if (!i2c_bl_ready) {
				i2c_bl_orig_raw = raw11;
			}
			i2c_bl_cur_raw = raw11;
			i2c_bl_ready = true;
		}
	}
	lck_mtx_unlock(&i2c6_lock);

	if (i2c_bl_ready) {
		/*
		 * There used to be a call here to HakiosBacklightSyncInitial, declared extern. Nothing
		 * in this tree ever defined it, so the reference was only ever satisfied by a stale
		 * object file; rebuilding this file turned it into an undefined symbol. Whoever rings
		 * the backlight server should bring the definition with them.
		 */
		int bl_raw_arg = 0;

		ktz8863a_register_dev();

		/* Optional one-shot boot-arg bl_raw=<200..1967> for headless testing; 0/absent = read-only boot. */
		if (PE_parse_boot_argn("bl_raw", &bl_raw_arg, sizeof(bl_raw_arg)) && bl_raw_arg > 0) {
			lck_mtx_lock(&i2c6_lock);
			(void)ktz8863a_set_raw_locked((unsigned)bl_raw_arg, NULL);
			lck_mtx_unlock(&i2c6_lock);
		}
	}

	/* Optional read-only probe of tfa9874 amps on i2c-6 (0x34/0x35) + reset GPIO 213 state. */
	{
		int tfa_arg = 0;

		if (PE_parse_boot_argn("tfa_probe", &tfa_arg, sizeof(tfa_arg)) && tfa_arg != 0) {
			hakios_mt6895_i2c_probe_tfa();
		}
	}

	/* Optional pure read-only MT6895 CPU DVFS (mediatek,cpufreq-hw + ARMPLL + MCUSYS) probe. */
	{
		int cpufreq_arg = 0;
		int cpufreq_mhz_arg = 0;
		int cpufreq_en_arg = 1;
		int cpufreq_dom_arg = 7; /* bit0=dom0(A55 0..3), bit1=dom1(A78 4..6), bit2=dom2(A78 7) */

		if (PE_parse_boot_argn("cpufreq_probe", &cpufreq_arg, sizeof(cpufreq_arg)) && cpufreq_arg != 0) {
			hakios_mt6895_cpufreq_probe_ro(cpufreq_arg);
		}
		if (PE_parse_boot_argn("cpufreq_mhz", &cpufreq_mhz_arg, sizeof(cpufreq_mhz_arg)) && cpufreq_mhz_arg > 0) {
			(void)PE_parse_boot_argn("cpufreq_en", &cpufreq_en_arg, sizeof(cpufreq_en_arg));
			(void)PE_parse_boot_argn("cpufreq_dom", &cpufreq_dom_arg, sizeof(cpufreq_dom_arg));
			hakios_mt6895_cpufreq_boost((unsigned)cpufreq_mhz_arg,
			    (cpufreq_en_arg > 0) ? (uint32_t)cpufreq_en_arg : 1u,
			    (cpufreq_dom_arg > 0) ? (uint32_t)cpufreq_dom_arg : 7u);
		}
		{
			int dcm_off_arg = 0;
			if (PE_parse_boot_argn("cpu_dcm_off", &dcm_off_arg, sizeof(dcm_off_arg)) && dcm_off_arg > 0) {
				hakios_mt6895_cpu_dcm_apply(dcm_off_arg);
				printf("cpufreq: cpu_dcm_off=%d applied at boot\n", cpu_dcm_mode);
			}
		}
	}

	/* Optional MT6895 DVFSRC probe (dvfsrc=1) or DRAM floor + optional HRT BW (dvfsrc=2, dvfsrc_dram=N, dvfsrc_hrt=M). */
	{
		int dvfsrc_arg = 0;
		int dvfsrc_dram_arg = 6; /* default gear 6 = 5500 MHz */
		int dvfsrc_hrt_arg = 0;  /* optional SW_HRT_BW (0x20c) in 30 MB/s units; 0 = untouched */

		if (PE_parse_boot_argn("dvfsrc", &dvfsrc_arg, sizeof(dvfsrc_arg)) && dvfsrc_arg > 0) {
			(void)PE_parse_boot_argn("dvfsrc_dram", &dvfsrc_dram_arg, sizeof(dvfsrc_dram_arg));
			(void)PE_parse_boot_argn("dvfsrc_hrt", &dvfsrc_hrt_arg, sizeof(dvfsrc_hrt_arg));
			if (dvfsrc_dram_arg < 0) {
				dvfsrc_dram_arg = 0;
			}
			if (dvfsrc_hrt_arg < 0) {
				dvfsrc_hrt_arg = 0;
			}
			hakios_mt6895_dvfsrc_setup(dvfsrc_arg, (unsigned)dvfsrc_dram_arg,
			    (unsigned)dvfsrc_hrt_arg);
		}
	}

	/* Optional MT6895 display SMI QoS init (respect boot-arg smi_qos=1 R16 baseline; no silent mode=2 promotion). */
	{
		int smi_qos_arg = 0;

		if (PE_parse_boot_argn("smi_qos", &smi_qos_arg, sizeof(smi_qos_arg)) && smi_qos_arg > 0) {
			hakios_mt6895_smi_qos_setup(smi_qos_arg);
		}
	}

	/* Optional MT6895 MMSYS0/1 stock SODI policy (opt-in mmsys_sodi=1, default 0 = untouched). */
	{
		int mmsys_sodi_arg = 0;

		if (PE_parse_boot_argn("mmsys_sodi", &mmsys_sodi_arg, sizeof(mmsys_sodi_arg)) && mmsys_sodi_arg > 0) {
			hakios_mt6895_mmsys_sodi_setup(mmsys_sodi_arg);
		}
	}

	/* Optional MT6895 LARB0/20 stock OSTDL init (opt-in larb_ostd=1/2; default 0 per R16 baseline). */
	{
		int larb_ostd_arg = 0;

		if (PE_parse_boot_argn("larb_ostd", &larb_ostd_arg, sizeof(larb_ostd_arg)) && larb_ostd_arg > 0) {
			hakios_mt6895_larb_ostd_setup(larb_ostd_arg);
		}
	}

	/*
	 * Optional MT6895 display final bisect prototypes per Sol R16 Audit #6 (mutually exclusive, default 0):
	 *   - ovl_208=1 (short-pulse verify only) / 2 (short-pulse verify then hold)
	 *   - ovl_l1_off=1 (short-pulse verify only) / 2 (short-pulse verify then hold)
	 */
	{
		int ovl_208_arg = 0;
		int ovl_l1_arg = 0;

		(void)PE_parse_boot_argn("ovl_208", &ovl_208_arg, sizeof(ovl_208_arg));
		(void)PE_parse_boot_argn("ovl_l1_off", &ovl_l1_arg, sizeof(ovl_l1_arg));
		if (ovl_208_arg > 0 && ovl_l1_arg > 0) {
			printf("ovl_proto: refusing simultaneous ovl_208=%d and ovl_l1_off=%d\n",
			    ovl_208_arg, ovl_l1_arg);
		} else if (ovl_208_arg > 0) {
			hakios_mt6895_ovl_208_setup(ovl_208_arg);
		} else if (ovl_l1_arg > 0) {
			hakios_mt6895_ovl_l1_off_setup(ovl_l1_arg);
		}
	}

	/* Sync physical CSOT DSI0 + kern.hakios.display_hz to boot-arg fb_hz right after DVFSRC + OVL L1 init. */
	{
		extern void hakios_disp_hz_boot_sync(void);
		extern void hakios_tearguard_apply_stock_rdma_golden(void);
		hakios_disp_hz_boot_sync();
		/* Align RDMA0/RDMA2 golden thresholds & FIFO_CON (bit31=0, GMC_SET2=0x100) to Stock HyperOS 2 144Hz. */
		hakios_tearguard_apply_stock_rdma_golden();
	}
}

#define MT6895_GPIO_PHYS        0x10005000ull
#define MT6895_GPIO_SIZE        0x1000u
#define MT6895_SPM_PHYS         0x1c001000ull
#define MT6895_TOPCKGEN_PHYS    0x10000000ull
#define MT6895_APMIXED_PHYS     0x1000c000ull
#define MT6895_INFRA_AO_PHYS    0x10001000ull
#define MT6895_AFE_PHYS         0x1e100000ull

/* Verified from xaga DT + pinctrl-mt6895.ko */
#define TFA_RESET_PIN           213u            /* shared reset-gpio (active-high, internal pull-down) */
#define TFA_SW_PIN              160u            /* spk-sw-gpio (Left 0x34 handset/spk switch) */
#define I2S3_BCK_PIN            21u             /* mode 1 = I2S3_BCK */
#define I2S3_LRCK_PIN           22u             /* mode 1 = I2S3_LRCK */
#define I2S0_DI_PIN             23u             /* mode 1 = I2S0_DI */
#define I2S3_DO_PIN             24u             /* mode 1 = I2S3_DO */

/* Verified from mtk-scpsys-mt6895.ko (domain 4 "audio") & clk-mt6895.ko */
#define SPM_AUDIO_PWR_CON       0x0e14u         /* bits[31:30]=PWR_ACK, bit8=SRAM_PDN, bit12=SRAM_ACK */
#define SPM_ADSP_INFRA_PWR_CON  0x0e1cu
#define SPM_PWR_STATUS          0x0f34u
#define SPM_PWR_STATUS_2ND      0x0f38u
#define INFRA_TOPAXI_PROT_STA   0x0220u         /* audio bus protect mask 0x00500000 */
#define AUDIO_BUS_PROT_MASK     0x00500000u

static void
i2c_log_gpio_pin_ro(const char *label, unsigned pin)
{
	unsigned group = pin / 32u;
	unsigned bit = pin % 32u;
	unsigned mode_off = 0x300u + (pin / 8u) * 0x10u;
	unsigned mode_shift = (pin % 8u) * 4u;
	uint32_t dir, dout, din, mode;

	if (i2c_gpio_cached == 0) {
		i2c_gpio_cached = ml_io_map(MT6895_GPIO_PHYS, MT6895_GPIO_SIZE);
	}
	if (i2c_gpio_cached == 0) {
		printf("i2c: tfa: cannot map GPIO 0x%llx\n", (unsigned long long)MT6895_GPIO_PHYS);
		return;
	}
	dir  = (i2c_rd(i2c_gpio_cached, 0x000u + group * 0x10u) >> bit) & 1u;
	dout = (i2c_rd(i2c_gpio_cached, 0x100u + group * 0x10u) >> bit) & 1u;
	din  = (i2c_rd(i2c_gpio_cached, 0x200u + group * 0x10u) >> bit) & 1u;
	mode = (i2c_rd(i2c_gpio_cached, mode_off) >> mode_shift) & 0xfu;
	printf("i2c: tfa: gpio%u (%s): mode=%u dir=%u(%s) dout=%u din=%u  [read-only]\n",
	    pin, label, mode, dir, dir ? "out" : "in", dout, din);
}

static void
i2c_probe_audio_platform_ro(void)
{
	uint32_t aud_pwr, adsp_pwr, pwr_sta, pwr_sta2, infra_sta;
	uint32_t cfg_aud, cfg_intbus, cfg_aud1, cfg_aud2, cfg_audh, auddiv0, auddiv2;
	uint32_t apll1_c0, apll1_pwr, apll2_c0, apll2_pwr;
	bool pd_on, prot_clear, clk_on;

	if (i2c_spm_cached == 0) {
		i2c_spm_cached = ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	}
	if (i2c_topckgen_cached == 0) {
		i2c_topckgen_cached = ml_io_map(MT6895_TOPCKGEN_PHYS, 0x1000u);
	}
	if (i2c_apmixed_cached == 0) {
		i2c_apmixed_cached = ml_io_map(MT6895_APMIXED_PHYS, 0x1000u);
	}
	if (i2c_infra_cached == 0) {
		i2c_infra_cached = ml_io_map(MT6895_INFRA_AO_PHYS, 0x1000u);
	}
	if (i2c_spm_cached == 0 || i2c_topckgen_cached == 0 ||
	    i2c_apmixed_cached == 0 || i2c_infra_cached == 0) {
		printf("i2c: tfa: failed to map SPM/TOPCKGEN/APMIXED/INFRA\n");
		return;
	}

	aud_pwr   = i2c_rd(i2c_spm_cached, SPM_AUDIO_PWR_CON);
	adsp_pwr  = i2c_rd(i2c_spm_cached, SPM_ADSP_INFRA_PWR_CON);
	pwr_sta   = i2c_rd(i2c_spm_cached, SPM_PWR_STATUS);
	pwr_sta2  = i2c_rd(i2c_spm_cached, SPM_PWR_STATUS_2ND);
	infra_sta = i2c_rd(i2c_infra_cached, INFRA_TOPAXI_PROT_STA);

	printf("i2c: tfa: spm: AUDIO_PWR_CON(0xe14)=%08x ADSP_INFRA(0xe1c)=%08x PWR_STA=%08x/%08x INFRA_PROT(0x220)=%08x\n",
	    aud_pwr, adsp_pwr, pwr_sta, pwr_sta2, infra_sta);

	cfg_aud    = i2c_rd(i2c_topckgen_cached, 0x090u);
	cfg_intbus = i2c_rd(i2c_topckgen_cached, 0x0a0u);
	cfg_aud1   = i2c_rd(i2c_topckgen_cached, 0x0f0u);
	cfg_aud2   = i2c_rd(i2c_topckgen_cached, 0x100u);
	cfg_audh   = i2c_rd(i2c_topckgen_cached, 0x110u);
	auddiv0    = i2c_rd(i2c_topckgen_cached, 0x320u);
	auddiv2    = i2c_rd(i2c_topckgen_cached, 0x328u);

	printf("i2c: tfa: topckgen: aud(0x90)=%08x intbus(0xa0)=%08x aud1(0xf0)=%08x aud2(0x100)=%08x audh(0x110)=%08x div0(0x320)=%08x div2(0x328)=%08x\n",
	    cfg_aud, cfg_intbus, cfg_aud1, cfg_aud2, cfg_audh, auddiv0, auddiv2);

	apll1_c0  = i2c_rd(i2c_apmixed_cached, 0x328u);
	apll1_pwr = i2c_rd(i2c_apmixed_cached, 0x338u);
	apll2_c0  = i2c_rd(i2c_apmixed_cached, 0x33cu);
	apll2_pwr = i2c_rd(i2c_apmixed_cached, 0x34cu);

	printf("i2c: tfa: apmixed: APLL1(0x328/338)=%08x/%08x APLL2(0x33c/34c)=%08x/%08x\n",
	    apll1_c0, apll1_pwr, apll2_c0, apll2_pwr);

	/*
	 * Touch AFE (0x1e100000) ONLY if Audio PD ack bits[31:30]==3, SRAM PDN ack bit12==0,
	 * infra audio bus-protect bits (0x00500000) are clear, and audio_sel/intbus PDN bits are 0.
	 */
	pd_on      = ((aud_pwr & 0xc0000000u) == 0xc0000000u) && ((aud_pwr & (1u << 12)) == 0u);
	prot_clear = (infra_sta & AUDIO_BUS_PROT_MASK) == 0u;
	clk_on     = ((cfg_aud & (1u << 15)) == 0u) && ((cfg_intbus & (1u << 15)) == 0u);

	if (!pd_on || !prot_clear || !clk_on) {
		printf("i2c: tfa: afe(0x1e100000) gated (pd_on=%u prot_clear=%u clk_on=%u); skipping AFE MMIO read [safe]\n",
		    pd_on ? 1u : 0u, prot_clear ? 1u : 0u, clk_on ? 1u : 0u);
		return;
	}

	if (i2c_afe_cached == 0) {
		i2c_afe_cached = ml_io_map(MT6895_AFE_PHYS, 0x2000u);
	}
	if (i2c_afe_cached == 0) {
		printf("i2c: tfa: cannot map AFE 0x%llx\n", (unsigned long long)MT6895_AFE_PHYS);
		return;
	}
	printf("i2c: tfa: afe: TOP_CON0..3=%08x %08x %08x %08x DAC_CON0=%08x I2S_CON3=%08x SGEN0/2=%08x/%08x\n",
	    i2c_rd(i2c_afe_cached, 0x000u), i2c_rd(i2c_afe_cached, 0x004u),
	    i2c_rd(i2c_afe_cached, 0x008u), i2c_rd(i2c_afe_cached, 0x00cu),
	    i2c_rd(i2c_afe_cached, 0x010u), i2c_rd(i2c_afe_cached, 0x040u),
	    i2c_rd(i2c_afe_cached, 0x1f0u), i2c_rd(i2c_afe_cached, 0x1dcu));
}

static uint32_t
i2c_sample_i2s3_edges_1ms(const char *tag)
{
	uint64_t deadline, start_t, end_t;
	uint32_t samples = 0, prev, cur;
	uint32_t bck_hi = 0, bck_edges = 0;
	uint32_t lrck_hi = 0, lrck_edges = 0;
	uint32_t do_hi = 0, do_edges = 0;
	uint32_t sink = 0;
	uint64_t ns = 0;

	if (i2c_gpio_cached == 0) {
		return 0u;
	}
	prev = *(volatile uint32_t *)(i2c_gpio_cached + 0x200u);
	__asm__ volatile ("" ::: "memory");
	start_t = mach_absolute_time();
	clock_interval_to_deadline(1u, NSEC_PER_MSEC, &deadline);
	while (mach_absolute_time() < deadline && samples < 65536u) {
		uint32_t diff;

		cur = *(volatile uint32_t *)(i2c_gpio_cached + 0x200u);
		__asm__ volatile ("" ::: "memory");
		sink ^= cur;
		diff = cur ^ prev;
		if ((cur & (1u << I2S3_BCK_PIN)) != 0u) {
			bck_hi++;
		}
		if ((diff & (1u << I2S3_BCK_PIN)) != 0u) {
			bck_edges++;
		}
		if ((cur & (1u << I2S3_LRCK_PIN)) != 0u) {
			lrck_hi++;
		}
		if ((diff & (1u << I2S3_LRCK_PIN)) != 0u) {
			lrck_edges++;
		}
		if ((cur & (1u << I2S3_DO_PIN)) != 0u) {
			do_hi++;
		}
		if ((diff & (1u << I2S3_DO_PIN)) != 0u) {
			do_edges++;
		}
		prev = cur;
		samples++;
	}
	end_t = mach_absolute_time();
	i2c_gpio_sample_sink = sink;
	absolutetime_to_nanoseconds(end_t - start_t, &ns);
	printf("i2c: tfa: i2s3_din[%s] %u samples in %llu us: BCK(21) hi=%u edges=%u | LRCK(22) hi=%u edges=%u | DO(24) hi=%u edges=%u\n",
	    tag, samples, (unsigned long long)(ns / 1000ull),
	    bck_hi, bck_edges, lrck_hi, lrck_edges, do_hi, do_edges);
	return do_edges;
}

static void
i2c_log_tfa_sta_ro(const char *tag)
{
	static const struct {
		uint8_t     addr7;
		const char *side;
	} amps[] = {
		{ 0x34u, "Left(RCV)"  },
		{ 0x35u, "Right(SPK)" },
	};
	unsigned i, r;

	lck_mtx_lock(&i2c6_lock);
	if (!i2c6_clock_is_on()) {
		lck_mtx_unlock(&i2c6_lock);
		return;
	}
	for (i = 0; i < sizeof(amps) / sizeof(amps[0]); i++) {
		uint16_t sta[4];
		uint32_t stat = 0, fifo = 0, raw = 0;

		for (r = 0; r < 4u; r++) {
			uint16_t val_le = 0;

			if (i2c_smbus_word(i2c6_base, amps[i].addr7, (uint8_t)(0x10u + r),
			    &val_le, &stat, &fifo, &raw)) {
				sta[r] = (uint16_t)(((val_le & 0xffu) << 8) | ((val_le >> 8) & 0xffu));
			} else {
				sta[r] = 0xffffu;
			}
			i2c_spin_us(150);
		}
		printf("i2c: tfa: %s (0x%02x) STA[%s](10..13): %04x %04x %04x %04x\n",
		    amps[i].side, amps[i].addr7, tag, sta[0], sta[1], sta[2], sta[3]);
	}
	lck_mtx_unlock(&i2c6_lock);
}

/*
 * Helper: bring up APLL2 (196.608 MHz) + TOPCKGEN audio muxes/I2S3 divider + AFE core clocks.
 * Shared by both SGEN test tone and DL1 DMA PCM playback.
 */
static bool
afe_i2s3_clocks_on(void)
{
	uint32_t con0, con1, con2, pwr, eng2, auddiv0, auddiv2, top0, top2;

	if (i2c_afe_cached == 0 || i2c_topckgen_cached == 0 || i2c_apmixed_cached == 0) {
		printf("i2c: spk: AFE/TOPCKGEN/APMIXED not mapped or audio PD off\n");
		return false;
	}

	con0 = i2c_rd(i2c_apmixed_cached, 0x33cu);
	con1 = i2c_rd(i2c_apmixed_cached, 0x340u);
	con2 = i2c_rd(i2c_apmixed_cached, 0x344u);
	pwr  = i2c_rd(i2c_apmixed_cached, 0x34cu);
	eng2 = i2c_rd(i2c_topckgen_cached, 0x0e0u);
	printf("i2c: tfa: clk: pre APLL2 CON0..2/PWR=%08x %08x %08x %08x TOP_0e0=%08x\n",
	    con0, con1, con2, pwr, eng2);

	/* 1. Power on APLL2 (196.608 MHz = 48 kHz family): PWR_ON(bit0)=1, ISO(bit1)=0, EN(bit0) */
	i2c_wr(i2c_apmixed_cached, 0x34cu, pwr | 0x1u);
	i2c_spin_us(20);
	i2c_wr(i2c_apmixed_cached, 0x34cu, (pwr | 0x1u) & ~0x2u);
	i2c_spin_us(20);
	if (con1 == 0u) {
		i2c_wr(i2c_apmixed_cached, 0x340u, 0x3c7ea932u);
	}
	i2c_wr(i2c_apmixed_cached, 0x33cu, con0 & ~0x1u);
	i2c_spin_us(10);
	i2c_wr(i2c_apmixed_cached, 0x33cu, con0 | 0x1u);
	i2c_spin_us(100);

	/* 2. TOPCKGEN audio muxes & I2S3 divider (verified from clk-mt6895.ko) */
	i2c_wr(i2c_topckgen_cached, 0x108u, (1u << 0) | (1u << 7));
	i2c_wr(i2c_topckgen_cached, 0x104u, (1u << 0));
	i2c_wr(i2c_topckgen_cached, 0x008u, (1u << 29));

	i2c_wr(i2c_topckgen_cached, 0x0e8u, (3u << 16) | (1u << 23));
	i2c_wr(i2c_topckgen_cached, 0x0e4u, (2u << 16));
	i2c_wr(i2c_topckgen_cached, 0x008u, (1u << 23));

	i2c_wr(i2c_topckgen_cached, 0x118u, (3u << 16) | (1u << 23));
	i2c_wr(i2c_topckgen_cached, 0x114u, (3u << 16));
	i2c_wr(i2c_topckgen_cached, 0x00cu, (1u << 4));

	auddiv0 = i2c_rd(i2c_topckgen_cached, 0x320u);
	auddiv0 = (auddiv0 | (1u << 19)) & ~(1u << 3);
	i2c_wr(i2c_topckgen_cached, 0x320u, auddiv0);

	auddiv2 = i2c_rd(i2c_topckgen_cached, 0x328u);
	auddiv2 = (auddiv2 & 0x00ffffffu) | (0x0fu << 24);
	i2c_wr(i2c_topckgen_cached, 0x328u, auddiv2);
	i2c_spin_us(50);

	/* 3. AFE clocks + APLL2 tuner + 24M engine */
	top0 = i2c_rd(i2c_afe_cached, 0x000u);
	top0 &= ~((1u << 2) | (1u << 9) | (1u << 18));  /* ungate afe_afe, afe_24m, afe_apll2_tuner */
	i2c_wr(i2c_afe_cached, 0x000u, top0);

	top2 = i2c_rd(i2c_afe_cached, 0x008u);
	top2 &= ~(1u << 9);                             /* ungate afe_i2s3_bclk */
	i2c_wr(i2c_afe_cached, 0x008u, top2);

	i2c_wr(i2c_afe_cached, 0x3f4u, (i2c_rd(i2c_afe_cached, 0x3f4u) & ~0x0000fff7u) | 0x00000374u);
	i2c_wr(i2c_afe_cached, 0x3f4u, i2c_rd(i2c_afe_cached, 0x3f4u) | 0x1u);
	i2c_wr(i2c_afe_cached, 0xdd0u, i2c_rd(i2c_afe_cached, 0xdd0u) | (1u << 1)); /* AFE_24M_ON */
	return true;
}

/*
 * Helper: bring up APLL2 (196.608 MHz) + TOPCKGEN + AFE clocks + I2S3 (48 kHz 32-bit master)
 * + AFE SGEN -> O0O1 (0x40). amp_div in [0..5]: 0=1/128, 1=1/64, 2=1/32, 3=1/16(-24dB), 4=1/8, 5=1/4.
 */
static bool
afe_i2s3_sgen_start(unsigned amp_div)
{
	uint32_t sgen0;

	if (!afe_i2s3_clocks_on()) {
		return false;
	}
	if (amp_div > 5u) {
		amp_div = 5u;                   /* safety cap: max 1/4 (-12 dB) */
	}

	i2c_wr(i2c_afe_cached, 0x010u, i2c_rd(i2c_afe_cached, 0x010u) | 0x1u);      /* AFE_ON */
	i2c_wr(i2c_afe_cached, 0x040u, 0x00001a0bu);    /* I2S3: HD_EN|48k|I2S|32-bit|EN */

	/* SGEN -> O0O1 (0x40), CH1=48k freq_div=1 (~750 Hz), CH2=48k freq_div=2 (~1500 Hz) */
	sgen0 = (1u << 26) |
	    (0xau << 20) | ((amp_div & 0x7u) << 17) | (2u << 12) |
	    (0xau << 8)  | ((amp_div & 0x7u) << 5)  | 1u;
	i2c_wr(i2c_afe_cached, 0x1dcu, 0x00000040u);
	i2c_wr(i2c_afe_cached, 0x1f0u, sgen0);

	i2c_spin_us(5000);                              /* 5 ms settle */

	printf("i2c: tfa: sgen: active APLL2=%08x/%08x TOP_0e0=%08x div0/2=%08x/%08x AFE TOP0=%08x DAC=%08x I2S3=%08x SGEN=%08x/%08x ENGEN=%08x TUNER2=%08x\n",
	    i2c_rd(i2c_apmixed_cached, 0x33cu), i2c_rd(i2c_apmixed_cached, 0x34cu),
	    i2c_rd(i2c_topckgen_cached, 0x0e0u),
	    i2c_rd(i2c_topckgen_cached, 0x320u), i2c_rd(i2c_topckgen_cached, 0x328u),
	    i2c_rd(i2c_afe_cached, 0x000u), i2c_rd(i2c_afe_cached, 0x010u),
	    i2c_rd(i2c_afe_cached, 0x040u), i2c_rd(i2c_afe_cached, 0x1f0u),
	    i2c_rd(i2c_afe_cached, 0x1dcu), i2c_rd(i2c_afe_cached, 0xdd0u),
	    i2c_rd(i2c_afe_cached, 0x3f4u));
	return true;
}

/*
 * MT6895 AFE DL1 DMA -> O00/O01 -> I2S3 (48 kHz 16-bit signed stereo PCM).
 * All offsets verified directly from xaga's vendor_lib_modules__snd-soc-mt6895-afe.ko:
 *   - SMC 0xC2000517(op=0) = MTK_SIP_KERNEL_AUDIO_CONTROL init (mt6895_afe_pcm_dev_probe+0x420)
 *   - Audio SRAM @ 0x1e102000 (72 KiB normal mode, 96 KiB compact mode); 32 KiB ring [0x1e102000..0x1e109fff]
 *   - AFE_CONN0 (+0x20) bit5 = DL1_CH1(I05)->O00; AFE_CONN1 (+0x24) bit6 = DL1_CH2(I06)->O01
 *   - AFE_CONN_24BIT (+0x48) = 0xffffffff, AFE_CONN_24BIT_1 (+0x994) = 0xffffffff
 *   - AFE_DL1_CON0 (+0x4c): fs=0xa<<24 (48kHz), sram_mode=1<<5, hd=0 (16-bit), mono=0 (stereo)
 *   - AFE_DL1_BASE_MSB/BASE/CUR/END_MSB/END (+0x50/+0x54/+0x5c/+0x60/+0x64)
 *   - AFE_AGENT_ON (+0x1b00) / SET (+0x1b04) / CLR (+0x1b08): bit 4 = DL1_ON
 *   - AFE_DL1_RCH_MON (+0xbc4) / AFE_DL1_LCH_MON (+0xbc8): live sample monitors
 */
#define MT6895_AUDIO_SRAM_PHYS          0x1e102000ull
#define AFE_DL1_RING_BYTES              0x8000u         /* 32 KiB = 8192 stereo 16-bit frames = 170.67 ms */
#define AFE_DL1_MAX_FRAMES              (48000u * 5u)   /* hard 5.0 s duration cap */
#define MTK_SIP_KERNEL_AUDIO_CONTROL    0xc2000517ull

static void
afe_audio_smc_call(uint64_t op, uint64_t *r0_out, uint64_t *r1_out)
{
	register uint64_t x0 __asm__("x0") = MTK_SIP_KERNEL_AUDIO_CONTROL;
	register uint64_t x1 __asm__("x1") = op;
	register uint64_t x2 __asm__("x2") = 0;
	register uint64_t x3 __asm__("x3") = 0;
	register uint64_t x4 __asm__("x4") = 0;
	register uint64_t x5 __asm__("x5") = 0;
	register uint64_t x6 __asm__("x6") = 0;
	register uint64_t x7 __asm__("x7") = 0;

	__asm__ volatile ("smc #0"
	    : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3),
	      "+r" (x4), "+r" (x5), "+r" (x6), "+r" (x7)
	    :
	    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
	if (r0_out) *r0_out = x0;
	if (r1_out) *r1_out = x1;
}

static void
afe_audio_smc_init_once(void)
{
	uint64_t r0 = 0, r1 = 0, r0_7 = 0, r1_7 = 0;
	if (!i2c_afe_smc_inited) {
		afe_audio_smc_call(0ull, &r0, &r1);
		afe_audio_smc_call(7ull, &r0_7, &r1_7); /* MTK_AUDIO_SMC_OP_DOMAIN_SIDEBANDS */
		i2c_afe_smc_inited = true;
		printf("i2c: spk: dl1: SMC 0xc2000517 op0=(0x%llx,0x%llx) op7=(0x%llx,0x%llx)\n",
		    (unsigned long long)r0, (unsigned long long)r1,
		    (unsigned long long)r0_7, (unsigned long long)r1_7);
	}
}

static bool
afe_dl1_acquire_ring(uint8_t **va_out, uint64_t *pa_out, bool *is_sram_out)
{
	/* Ensure AFE clocks & TF-A audio domain are enabled BEFORE touching Audio SRAM */
	if (!afe_i2s3_clocks_on()) {
		return false;
	}
	afe_audio_smc_init_once();

	/* Clear CPU/SRAM compact mode bits [2:1] in AFE_MEMIF_CON0 (+0x8cc) first */
	i2c_wr(i2c_afe_cached, 0x8ccu, i2c_rd(i2c_afe_cached, 0x8ccu) & ~0x6u);
	/* Ensure DL1 normal SRAM mode (bit 5 = 1) */
	i2c_wr(i2c_afe_cached, 0x04cu, (i2c_rd(i2c_afe_cached, 0x04cu) | (1u << 5)));
	__asm__ volatile ("dsb sy" ::: "memory");

	if (i2c_afe_sram_va == 0) {
		i2c_afe_sram_va = ml_io_map_unmappable((vm_offset_t)MT6895_AUDIO_SRAM_PHYS,
		    AFE_DL1_RING_BYTES, 0x6u /* WCOMB */);
	}
	if (i2c_afe_sram_va != 0) {
		volatile uint32_t *p = (volatile uint32_t *)i2c_afe_sram_va;
		p[0] = 0x5a5a1234u;
		p[1] = 0xa5a58765u;
		__asm__ volatile ("dsb sy" ::: "memory");
		uint32_t rb0 = p[0], rb1 = p[1];
		if (rb0 == 0x5a5a1234u && rb1 == 0xa5a58765u) {
			bzero((void *)i2c_afe_sram_va, AFE_DL1_RING_BYTES);
			__asm__ volatile ("dsb sy" ::: "memory");
			*va_out = (uint8_t *)i2c_afe_sram_va;
			*pa_out = MT6895_AUDIO_SRAM_PHYS;
			*is_sram_out = true;
			return true;
		}
		printf("i2c: spk: dl1: audio_sram@0x1e102000 readback mismatch (%08x/%08x); falling back to DRAM\n",
		    rb0, rb1);
	}

	if (i2c_afe_dram_va == 0) {
		vm_offset_t mem = 0;
		if (kmem_alloc_contig(kernel_map, &mem, AFE_DL1_RING_BYTES, PAGE_MASK, 0, 0,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			printf("i2c: spk: dl1: DRAM ring alloc failed\n");
			return false;
		}
		i2c_afe_dram_va = mem;
		i2c_afe_dram_pa = kvtophys(mem);
	}
	bzero((void *)i2c_afe_dram_va, AFE_DL1_RING_BYTES);
	FlushPoC_DcacheRegion(i2c_afe_dram_va, AFE_DL1_RING_BYTES);
	*va_out = (uint8_t *)i2c_afe_dram_va;
	*pa_out = i2c_afe_dram_pa;
	*is_sram_out = false;
	return true;
}

static bool
afe_i2s3_dl1_prepare_i2s3(uint64_t ring_pa, bool is_sram)
{
	uint64_t end_pa = ring_pa + (uint64_t)AFE_DL1_RING_BYTES - 1ull;
	uint32_t dl1_con0;

	if (!afe_i2s3_clocks_on()) {
		return false;
	}
	afe_audio_smc_init_once();

	/* Ensure SGEN is completely off: exact mt6895_sgen_set OFF = 0x3f (NOT 0x7f!) */
	i2c_wr(i2c_afe_cached, 0x1f0u, 0x00000000u);
	i2c_wr(i2c_afe_cached, 0x1dcu, 0x0000003fu);

	/* Match mt6895_afe_runtime_resume: PDN_TML=1, non-compact SRAM, 24-bit interconnect outputs */
	i2c_wr(i2c_afe_cached, 0x000u, i2c_rd(i2c_afe_cached, 0x000u) | (1u << 29));
	i2c_wr(i2c_afe_cached, 0x8ccu, i2c_rd(i2c_afe_cached, 0x8ccu) & ~0x6u);
	i2c_wr(i2c_afe_cached, 0x048u, 0xffffffffu);    /* AFE_CONN_24BIT */
	i2c_wr(i2c_afe_cached, 0x994u, 0xffffffffu);    /* AFE_CONN_24BIT_1 */

	/* Connect DL1_CH1 (I05, bit5) -> O00 (I2S3 L) and DL1_CH2 (I06, bit6) -> O01 (I2S3 R) */
	i2c_wr(i2c_afe_cached, 0x020u, i2c_rd(i2c_afe_cached, 0x020u) | (1u << 5));
	i2c_wr(i2c_afe_cached, 0x024u, i2c_rd(i2c_afe_cached, 0x024u) | (1u << 6));

	/* Also program AFE_TINY_CONN5 (+0x52c) ch1=DL1_CH1(0)@[21:16], ch2=DL1_CH2(1)@[29:24] ready if needed */
	{
		uint32_t tc5 = i2c_rd(i2c_afe_cached, 0x52cu);
		tc5 = (tc5 & ~((0x3fu << 16) | (0x3fu << 24))) | (0x00u << 16) | (0x01u << 24);
		i2c_wr(i2c_afe_cached, 0x52cu, tc5);
	}

	/* Keep DL1 stopped while programming ring registers & powering on TFA9873 amps */
	i2c_wr(i2c_afe_cached, 0x1b08u, (1u << 4));
	i2c_wr(i2c_afe_cached, 0x1b00u, i2c_rd(i2c_afe_cached, 0x1b00u) & ~(1u << 4));

	/* DL1_CON0: fs=0xa (48kHz)@[27:24], minlen=0@[23:20], pbuf=0@[13:12], mono=0@8, sram_mode@5, hd=0@0 (16-bit) */
	dl1_con0 = (0xau << 24) | (is_sram ? (1u << 5) : 0u);
	i2c_wr(i2c_afe_cached, 0x04cu, dl1_con0);

	/* Program 36-bit ring buffer physical addresses */
	i2c_wr(i2c_afe_cached, 0x050u, (uint32_t)((ring_pa >> 32) & 0xfu));
	i2c_wr(i2c_afe_cached, 0x054u, (uint32_t)(ring_pa & 0xffffffffu));
	i2c_wr(i2c_afe_cached, 0x060u, (uint32_t)((end_pa >> 32) & 0xfu));
	i2c_wr(i2c_afe_cached, 0x064u, (uint32_t)(end_pa & 0xffffffffu));
	__asm__ volatile ("dsb sy" ::: "memory");

	/* Enable AFE_ON and I2S3 (48kHz 32-bit master) so BCK/LRCK lock BEFORE TFA9873 power-on */
	i2c_wr(i2c_afe_cached, 0x010u, i2c_rd(i2c_afe_cached, 0x010u) | 0x1u);
	i2c_wr(i2c_afe_cached, 0x040u, 0x00001a0bu);
	i2c_spin_us(3000);
	return true;
}

static void
afe_i2s3_dl1_enable_dma(uint64_t ring_pa, bool is_sram)
{
	uint64_t end_pa = ring_pa + (uint64_t)AFE_DL1_RING_BYTES - 1ull;
	uint32_t agent_on;

	/* Assert DL1_ON (bit 4 in AFE_AGENT_ON 0x1b00) AFTER both TFA9873 amps are ready */
	i2c_wr(i2c_afe_cached, 0x1b00u, i2c_rd(i2c_afe_cached, 0x1b00u) | (1u << 4));
	agent_on = i2c_rd(i2c_afe_cached, 0x1b00u);
	if ((agent_on & (1u << 4)) == 0u) {
		i2c_wr(i2c_afe_cached, 0x1b04u, (1u << 4));
		agent_on = i2c_rd(i2c_afe_cached, 0x1b00u);
	}
	i2c_spin_us(2000);

	printf("i2c: spk: dl1: active backend=%s pa=0x%llx..0x%llx CON0=%08x AGENT=%08x CUR=%08x BOUND=%08x CONN=%08x/%08x SECM=%08x/%08x TC5=%08x RS=%08x SGEN2=%08x MON=%08x/%08x I2S3=%08x TOP0=%08x\n",
	    is_sram ? "sram" : "dram",
	    (unsigned long long)ring_pa, (unsigned long long)end_pa,
	    i2c_rd(i2c_afe_cached, 0x04cu), agent_on,
	    i2c_rd(i2c_afe_cached, 0x05cu), i2c_rd(i2c_afe_cached, 0x154u),
	    i2c_rd(i2c_afe_cached, 0x020u), i2c_rd(i2c_afe_cached, 0x024u),
	    i2c_rd(i2c_afe_cached, 0x1020u), i2c_rd(i2c_afe_cached, 0x1024u),
	    i2c_rd(i2c_afe_cached, 0x52cu), i2c_rd(i2c_afe_cached, 0x494u),
	    i2c_rd(i2c_afe_cached, 0x1dcu),
	    i2c_rd(i2c_afe_cached, 0xbc8u), i2c_rd(i2c_afe_cached, 0xbc4u),
	    i2c_rd(i2c_afe_cached, 0x040u), i2c_rd(i2c_afe_cached, 0x000u));
}

static void
afe_i2s3_dl1_stop(void)
{
	if (i2c_afe_cached == 0) {
		return;
	}
	i2c_wr(i2c_afe_cached, 0x1b08u, (1u << 4));
	i2c_wr(i2c_afe_cached, 0x1b00u, i2c_rd(i2c_afe_cached, 0x1b00u) & ~(1u << 4));
	i2c_wr(i2c_afe_cached, 0x020u, i2c_rd(i2c_afe_cached, 0x020u) & ~(1u << 5));
	i2c_wr(i2c_afe_cached, 0x024u, i2c_rd(i2c_afe_cached, 0x024u) & ~(1u << 6));
	i2c_wr(i2c_afe_cached, 0x040u, 0x00000000u);
	i2c_wr(i2c_afe_cached, 0x010u, i2c_rd(i2c_afe_cached, 0x010u) & ~0x1u);
	i2c_spin_us(1000);
}

static void
afe_i2s3_sgen_stop(void)
{
	if (i2c_afe_cached == 0) {
		return;
	}
	i2c_wr(i2c_afe_cached, 0x1f0u, 0x00000000u);
	i2c_wr(i2c_afe_cached, 0x1dcu, 0x0000003fu);
	i2c_wr(i2c_afe_cached, 0x040u, 0x00000000u);
	i2c_wr(i2c_afe_cached, 0x010u, i2c_rd(i2c_afe_cached, 0x010u) & ~0x1u);
	i2c_spin_us(1000);
}

/*
 * Optional boot-time AFE-only SGEN edge test (only runs if afe_sgen=1 or afe_sgen=2 is passed).
 * Writes NOTHING to TFA9873.
 */
static void
i2c_run_afe_i2s3_sgen_test(void)
{
	int sgen_arg = 0;

	if (!PE_parse_boot_argn("afe_sgen", &sgen_arg, sizeof(sgen_arg)) || sgen_arg == 0) {
		return;
	}
	i2c_sample_i2s3_edges_1ms("before");
	if (!afe_i2s3_sgen_start(3u)) {
		return;
	}
	i2c_sample_i2s3_edges_1ms("active");
	i2c_log_tfa_sta_ro("active");
	if (sgen_arg != 2) {
		afe_i2s3_sgen_stop();
		i2c_sample_i2s3_edges_1ms("after_stop");
	}
}

/*
 * Stage 2b-2: Controlled TFA9873N1B (0x0b73) driver + /dev/hakios-speaker interface.
 *
 * All register & bitfield values verified directly from xaga's own:
 *   - dlkm_lib_modules__snd-soc-tfa98xx.ko (tfa9873_specific, tfa98xx_key2, tfa_dev_set_state, tfa98xx_set_mute)
 *   - vendor_firmware__tfa98xx.cnt (9873N1B, 0x34 RCV/Left & 0x35 SPK/Right, stereo profile)
 *
 * Safety invariants:
 *   - Zero writes to TFA9873 at boot; user explicitly runs 'init' (verifies registers while PWDN=1)
 *     before 'tone'/'left'/'right' is permitted.
 *   - SGEN amplitude default 1/16 (-24 dB), hard-capped at 1/4 (-12 dB); tone auto-stops after
 *     bounded duration [100..5000] ms (default 1500 ms) and forces AMPE=0, PWDN=1.
 */
#define TFA9873_LEFT_ADDR       0x34u
#define TFA9873_RIGHT_ADDR      0x35u
#define TFA9873_REV_EXPECT      0x0b73u
#define HAKIOS_SPK_DEV_NAME     "hakios-speaker"
#define HAKIOS_SPK_PCM_DEV_NAME "hakios-speaker-pcm"

static int  i2c_spk_major = -1;
static int  i2c_spk_pcm_major = -1;
static bool i2c_spk_read_done;
static bool i2c_spk_inited;
static bool i2c_spk_busy;
static LCK_MTX_DECLARE(i2c_spk_ctl_lock, &i2c_bus_lck_grp);
static volatile uint32_t i2c_ca_yield_req;
static volatile uint32_t i2c_ca_quiesce_req;

static bool
i2c_spk_take_exclusive(void)
{
	unsigned waited = 0u;

	__atomic_store_n(&i2c_ca_yield_req, 1u, __ATOMIC_RELEASE);
	while (waited <= 600u) {
		lck_mtx_lock(&i2c_spk_ctl_lock);
		if (!i2c_spk_busy) {
			i2c_spk_busy = true;
			lck_mtx_unlock(&i2c_spk_ctl_lock);
			return true;
		}
		lck_mtx_unlock(&i2c_spk_ctl_lock);
		delay_for_interval(5u, NSEC_PER_MSEC);
		waited += 5u;
	}
	__atomic_store_n(&i2c_ca_yield_req, 0u, __ATOMIC_RELEASE);
	return false;
}

static void
i2c_spk_release_exclusive(void)
{
	lck_mtx_lock(&i2c_spk_ctl_lock);
	i2c_spk_busy = false;
	lck_mtx_unlock(&i2c_spk_ctl_lock);
	__atomic_store_n(&i2c_ca_yield_req, 0u, __ATOMIC_RELEASE);
}

/* Active /dev/hakios-speaker-pcm streaming session state */
static struct {
	bool     open;
	bool     started;
	bool     is_sram;
	bool     dma_stuck;
	bool     mid_checked;
	uint8_t *ring_va;
	uint64_t ring_pa;
	uint32_t wr_pos;
	uint32_t last_hw_pos;
	uint32_t cur_advances;
	uint32_t total_frames;
	uint32_t peak_in;
	uint32_t peak_out;
	uint32_t last_lmon;
	uint32_t last_rmon;
} i2c_pcm_st;

static bool
tfa_read16_locked(uint8_t addr7, uint8_t reg, uint16_t *val_be)
{
	uint16_t val_le = 0;
	uint32_t stat = 0, fifo = 0, raw = 0;

	if (!i2c_smbus_word(i2c6_base, addr7, reg, &val_le, &stat, &fifo, &raw)) {
		printf("i2c: spk: 0x%02x rd 0x%02x failed [stat %08x fifo %08x dbg %08x]\n",
		    addr7, reg, stat, fifo, i2c_rd(i2c6_base, I2C_DEBUGSTAT));
		return false;
	}
	*val_be = (uint16_t)(((val_le & 0xffu) << 8) | ((val_le >> 8) & 0xffu));
	i2c_spin_us(120);
	return true;
}

static bool
tfa_write16_locked(uint8_t addr7, uint8_t reg, uint16_t val_be)
{
	uint32_t stat = 0, fifo = 0;

	if (!i2c_write_reg16_be(i2c6_base, addr7, reg, val_be, &stat, &fifo)) {
		printf("i2c: spk: 0x%02x wr 0x%02x=%04x failed [stat %08x fifo %08x dbg %08x]\n",
		    addr7, reg, val_be, stat, fifo, i2c_rd(i2c6_base, I2C_DEBUGSTAT));
		return false;
	}
	i2c_spin_us(120);
	return true;
}

static bool
tfa_set_bf_locked(uint8_t addr7, uint16_t bf, uint16_t val)
{
	uint8_t reg = (uint8_t)((bf >> 8) & 0xffu);
	unsigned pos = (bf >> 4) & 0xfu;
	unsigned width = (bf & 0xfu) + 1u;
	uint16_t mask = (uint16_t)(((1u << width) - 1u) << pos);
	uint16_t cur = 0, nxt;

	if (!tfa_read16_locked(addr7, reg, &cur)) {
		return false;
	}
	nxt = (uint16_t)((cur & (uint16_t)~mask) | (((uint16_t)val << pos) & mask));
	return tfa_write16_locked(addr7, reg, nxt);
}

static bool
tfa_key2_locked(uint8_t addr7, bool lock)
{
	if (!tfa_write16_locked(addr7, 0x0fu, 0x5a6bu)) {
		return false;
	}
	if (!tfa_write16_locked(addr7, 0xa1u, lock ? 0x0000u : 0x005au)) {
		return false;
	}
	if (lock) {
		if (!tfa_write16_locked(addr7, 0x0fu, 0x0000u)) {
			return false;
		}
	}
	return true;
}

static int
tfa_init_one_locked(uint8_t addr7, const char *side, bool is_right)
{
	/* 9 registers from dlkm_lib_modules__snd-soc-tfa98xx.ko tfa9873_specific (0x0b73 branch) */
	static const struct { uint8_t reg; uint16_t val; } spec_regs[] = {
		{ 0x02u, 0x0628u }, { 0x61u, 0x0183u }, { 0x63u, 0x005au },
		{ 0x6fu, 0x0083u }, { 0x70u, 0xa3fbu }, { 0x73u, 0x0187u },
		{ 0x83u, 0x009au }, { 0x85u, 0x0380u }, { 0xd5u, 0x004du },
	};
	/* Common bitfields from vendor_firmware__tfa98xx.cnt (9873N1B) before TDM slots */
	static const struct { uint16_t bf; uint16_t val; } cnt_pre[] = {
		{ 0x20c3u, 0x02u }, { 0x2144u, 0x1fu }, { 0x2224u, 0x1fu },
		{ 0x2013u, 0x01u }, { 0x2330u, 0x01u }, { 0x2340u, 0x00u },
	};
	/* Common bitfields from vendor_firmware__tfa98xx.cnt after TDM slots + stereo profile */
	static const struct { uint16_t bf; uint16_t val; } cnt_post[] = {
		{ 0x6802u, 0x03u }, { 0x0401u, 0x01u }, { 0x6831u, 0x01u },
		{ 0x6851u, 0x02u }, { 0x0203u, 0x08u }, { 0x74e0u, 0x01u },
		{ 0x6f50u, 0x00u }, { 0x8510u, 0x00u }, { 0x54a1u, 0x03u },
		{ 0x7371u, 0x03u }, { 0xf910u, 0x01u }, { 0x0240u, 0x00u },
		{ 0x5f63u, 0x06u }, { 0x7444u, 0x0au }, { 0x7584u, 0x0du },
		{ 0x7695u, 0x2eu }, { 0x7003u, 0x09u }, { 0x70f0u, 0x00u },
		{ 0x0255u, 0x31u }, { 0x71c1u, 0x01u },
		/* stereo profile */
		{ 0x0203u, 0x08u }, { 0x0040u, 0x01u }, { 0x64e1u, 0x00u },
		{ 0x62e1u, 0x00u },
	};
	uint16_t rev = 0, fb = 0;
	uint16_t r00 = 0, r02 = 0, r20 = 0, r21 = 0, r22 = 0, r26 = 0, r27 = 0, r61 = 0, r70 = 0, r73 = 0;
	unsigned i;
	bool match;

	if (!tfa_read16_locked(addr7, 0x03u, &rev)) {
		return EIO;
	}
	if (rev != TFA9873_REV_EXPECT) {
		printf("i2c: spk: %s (0x%02x) unexpected REV=0x%04x (expect 0x%04x)\n",
		    side, addr7, rev, TFA9873_REV_EXPECT);
		return ENODEV;
	}

	/* Keep PWDN=1, AMPE=0 while programming */
	if (!tfa_set_bf_locked(addr7, 0x0030u, 0u) || !tfa_set_bf_locked(addr7, 0x0000u, 1u)) {
		return EIO;
	}

	/* Unlock key2 exactly as tfa9873_specific */
	if (!tfa_write16_locked(addr7, 0x0fu, 0x5a6bu) ||
	    !tfa_read16_locked(addr7, 0xfbu, &fb) ||
	    !tfa_write16_locked(addr7, 0xa0u, (uint16_t)(fb ^ 0x5au)) ||
	    !tfa_key2_locked(addr7, false)) {
		return EIO;
	}

	/* 9 specific regs + bf 0x0480=0 */
	for (i = 0; i < sizeof(spec_regs) / sizeof(spec_regs[0]); i++) {
		if (!tfa_write16_locked(addr7, spec_regs[i].reg, spec_regs[i].val)) {
			(void)tfa_key2_locked(addr7, true);
			return EIO;
		}
	}
	if (!tfa_set_bf_locked(addr7, 0x0480u, 0u)) {
		(void)tfa_key2_locked(addr7, true);
		return EIO;
	}

	/* Container pre-slot bitfields */
	for (i = 0; i < sizeof(cnt_pre) / sizeof(cnt_pre[0]); i++) {
		if (!tfa_set_bf_locked(addr7, cnt_pre[i].bf, cnt_pre[i].val)) {
			(void)tfa_key2_locked(addr7, true);
			return EIO;
		}
	}
	/* Per-side TDM slot bitfields (Left=0,1,0,1; Right=1,0,1,0) */
	if (!tfa_set_bf_locked(addr7, 0x2603u, is_right ? 1u : 0u) ||
	    !tfa_set_bf_locked(addr7, 0x2643u, is_right ? 0u : 1u) ||
	    !tfa_set_bf_locked(addr7, 0x26c3u, is_right ? 1u : 0u) ||
	    !tfa_set_bf_locked(addr7, 0x2703u, is_right ? 0u : 1u)) {
		(void)tfa_key2_locked(addr7, true);
		return EIO;
	}
	/* Container post-slot + stereo profile bitfields */
	for (i = 0; i < sizeof(cnt_post) / sizeof(cnt_post[0]); i++) {
		if (!tfa_set_bf_locked(addr7, cnt_post[i].bf, cnt_post[i].val)) {
			(void)tfa_key2_locked(addr7, true);
			return EIO;
		}
	}

	/* Lock key2 and keep PWDN=1, AMPE=0 */
	if (!tfa_key2_locked(addr7, true) ||
	    !tfa_set_bf_locked(addr7, 0x0030u, 0u) ||
	    !tfa_set_bf_locked(addr7, 0x0000u, 1u)) {
		return EIO;
	}

	/* Readback verification */
	if (!tfa_read16_locked(addr7, 0x00u, &r00) ||
	    !tfa_read16_locked(addr7, 0x02u, &r02) ||
	    !tfa_read16_locked(addr7, 0x20u, &r20) ||
	    !tfa_read16_locked(addr7, 0x21u, &r21) ||
	    !tfa_read16_locked(addr7, 0x22u, &r22) ||
	    !tfa_read16_locked(addr7, 0x26u, &r26) ||
	    !tfa_read16_locked(addr7, 0x27u, &r27) ||
	    !tfa_read16_locked(addr7, 0x61u, &r61) ||
	    !tfa_read16_locked(addr7, 0x70u, &r70) ||
	    !tfa_read16_locked(addr7, 0x73u, &r73)) {
		return EIO;
	}

	match = ((r00 & 0x0019u) == 0x0011u) &&                /* PWDN=1, AMPE=0, DCA=1 */
	    ((r02 & 0x000fu) == 0x0008u) &&                    /* 48 kHz */
	    (((r20 >> 12) & 0xfu) == 2u) &&
	    (((r20 >> 1) & 0xfu) == 1u) &&                     /* 2 TDM slots */
	    (((r21 >> 4) & 0x1fu) == 31u) &&                   /* 32-bit slot */
	    (((r22 >> 2) & 0x1fu) == 31u) &&                   /* 32-bit sample */
	    ((r26 & 0x000fu) == (is_right ? 1u : 0u)) &&
	    (((r26 >> 4) & 0x000fu) == (is_right ? 0u : 1u)) &&
	    (((r26 >> 12) & 0x000fu) == (is_right ? 1u : 0u)) &&
	    ((r27 & 0x000fu) == (is_right ? 0u : 1u)) &&
	    (r61 == 0x0183u);

	printf("i2c: spk: init %s (0x%02x): 00=%04x 02=%04x 20=%04x 21=%04x 22=%04x 26=%04x 27=%04x 61=%04x 70=%04x 73=%04x [%s]\n",
	    side, addr7, r00, r02, r20, r21, r22, r26, r27, r61, r70, r73,
	    match ? "MATCH" : "DIFF");
	return match ? 0 : EIO;
}

static void
tfa_power_on_one_locked(uint8_t addr7, const char *side)
{
	uint16_t sta = 0, sys0 = 0;
	unsigned tries;

	/* Exact tfa_dev_set_state + tfa98xx_set_mute(0) sequence for family==2 */
	(void)tfa_set_bf_locked(addr7, 0x0050u, 0u);    /* SBSL=0 */
	(void)tfa_set_bf_locked(addr7, 0x0120u, 1u);    /* MANSCONF=1 */
	(void)tfa_set_bf_locked(addr7, 0x0000u, 0u);    /* PWDN=0 (power up PLL/clocks) */
	(void)tfa_set_bf_locked(addr7, 0x0030u, 1u);    /* AMPE=1 (unmute / enable Class-D) */

	for (tries = 0; tries < 20u; tries++) {
		i2c_spin_us(1500);
		if (tfa_read16_locked(addr7, 0x10u, &sta) && ((sta & (1u << 6)) != 0u) && ((sta & (1u << 9)) != 0u)) {
			break;
		}
	}
	(void)tfa_read16_locked(addr7, 0x00u, &sys0);
	printf("i2c: spk: ON  %s (0x%02x) after %u polls: SYS0=%04x STA0=%04x (CLKS=%u SWS=%u)\n",
	    side, addr7, tries, sys0, sta, (sta >> 6) & 1u, (sta >> 9) & 1u);
}

static void
tfa_power_off_one_locked(uint8_t addr7, const char *side)
{
	uint16_t sta = 0, sys0 = 0;

	/* Exact tfa_dev_stop / tfa98xx_powerdown sequence for family==2 */
	(void)tfa_set_bf_locked(addr7, 0x0030u, 0u);    /* AMPE=0 */
	(void)tfa_set_bf_locked(addr7, 0x0000u, 1u);    /* PWDN=1 */
	i2c_spin_us(2000);
	(void)tfa_read16_locked(addr7, 0x00u, &sys0);
	(void)tfa_read16_locked(addr7, 0x10u, &sta);
	printf("i2c: spk: OFF %s (0x%02x): SYS0=%04x STA0=%04x\n", side, addr7, sys0, sta);
}

static int
i2c_spk_play_tone(bool use_left, bool use_right, unsigned dur_ms, unsigned amp_div)
{
	unsigned bl_after = 0;

	if (!i2c_spk_inited) {
		printf("i2c: spk: refusing tone before 'init' (run: echo init > /dev/%s)\n", HAKIOS_SPK_DEV_NAME);
		return EAGAIN;
	}
	if (dur_ms < 100u) {
		dur_ms = 100u;
	} else if (dur_ms > 5000u) {
		dur_ms = 5000u;
	}
	if (amp_div > 5u) {
		amp_div = 5u;
	}

	printf("i2c: spk: tone start (%s%s, dur=%u ms, sgen amp_div=%u)\n",
	    use_left ? "L" : "", use_right ? "R" : "", dur_ms, amp_div);

	/* 1. Start AFE I2S3 + SGEN FIRST so BCK/LRCK are stable before un-PWDN */
	if (!afe_i2s3_sgen_start(amp_div)) {
		return ENXIO;
	}

	/* 2. Power on selected TFA9873 amp(s) under i2c6_lock */
	lck_mtx_lock(&i2c6_lock);
	if (!i2c6_clock_is_on()) {
		lck_mtx_unlock(&i2c6_lock);
		afe_i2s3_sgen_stop();
		return ENXIO;
	}
	if (use_left) {
		tfa_power_on_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
	} else {
		tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
	}
	if (use_right) {
		tfa_power_on_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
	} else {
		tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
	}
	lck_mtx_unlock(&i2c6_lock);

	/* Sample 1 ms of live I2S3 edges while amps are active */
	i2c_sample_i2s3_edges_1ms("spk_active");

	/* 3. Hold tone cleanly with i2c6_lock unlocked so backlight stays responsive */
	delay_for_interval(dur_ms, NSEC_PER_MSEC);

	/* 4. Power off BOTH amps cleanly BEFORE stopping I2S3 clock */
	lck_mtx_lock(&i2c6_lock);
	if (i2c6_clock_is_on()) {
		tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
		tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
		if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
			printf("i2c: spk: ktz8863a post-tone sanity raw11 = %u [OK]\n", bl_after);
		}
	}
	lck_mtx_unlock(&i2c6_lock);

	/* 5. Stop AFE SGEN + I2S3 */
	afe_i2s3_sgen_stop();
	printf("i2c: spk: tone done\n");
	return 0;
}

static int
i2c_spk_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	i2c_spk_read_done = false;
	return 0;
}

static int
i2c_spk_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
i2c_spk_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char buf[160];
	int len;

	if (i2c_spk_read_done) {
		return 0;
	}
	i2c_spk_read_done = true;
	len = snprintf(buf, sizeof(buf),
	    "inited=%u busy=%u cmds: status|init|tone [ms] [amp0..5]|left [ms] [amp]|right [ms] [amp]|stop|sgen\n",
	    i2c_spk_inited ? 1u : 0u, i2c_spk_busy ? 1u : 0u);
	if (len <= 0) {
		return 0;
	}
	return uiomove(buf, len, uio);
}

static int
i2c_spk_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char cmd[96];
	user_ssize_t resid;
	size_t n;
	int rc;
	int arg1 = 1500, arg2 = 3;

	resid = uio_resid(uio);
	if (resid <= 0) {
		return 0;
	}
	n = (size_t)resid;
	if (n >= sizeof(cmd)) {
		n = sizeof(cmd) - 1u;
	}
	rc = uiomove(cmd, (int)n, uio);
	if (rc != 0) {
		return rc;
	}
	cmd[n] = '\0';
	while (n > 0u && (cmd[n - 1u] == '\n' || cmd[n - 1u] == '\r' || cmd[n - 1u] == ' ')) {
		cmd[--n] = '\0';
	}
	i2c_spk_read_done = false;

	if (!i2c_spk_take_exclusive()) {
		return EBUSY;
	}

	if (strncmp(cmd, "status", 6) == 0) {
		i2c_log_tfa_sta_ro("status");
		if (i2c_afe_cached != 0) {
			printf("i2c: spk: AFE DAC=%08x I2S3=%08x SGEN=%08x/%08x\n",
			    i2c_rd(i2c_afe_cached, 0x010u), i2c_rd(i2c_afe_cached, 0x040u),
			    i2c_rd(i2c_afe_cached, 0x1f0u), i2c_rd(i2c_afe_cached, 0x1dcu));
		}
		rc = 0;
	} else if (strncmp(cmd, "init", 4) == 0) {
		int rc_l, rc_r;
		unsigned bl_after = 0;

		lck_mtx_lock(&i2c6_lock);
		if (!i2c6_clock_is_on()) {
			lck_mtx_unlock(&i2c6_lock);
			rc = ENXIO;
		} else {
			rc_l = tfa_init_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)", false);
			rc_r = tfa_init_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)", true);
			if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
				printf("i2c: spk: ktz8863a post-init sanity raw11 = %u [OK]\n", bl_after);
			}
			lck_mtx_unlock(&i2c6_lock);
			if (rc_l == 0 && rc_r == 0) {
				i2c_spk_inited = true;
				rc = 0;
			} else {
				rc = (rc_l != 0) ? rc_l : rc_r;
			}
		}
	} else if (strncmp(cmd, "tone", 4) == 0) {
		(void)sscanf(cmd, "tone %d %d", &arg1, &arg2);
		rc = i2c_spk_play_tone(true, true,
		    (arg1 < 0) ? 1500u : (unsigned)arg1,
		    (arg2 < 0) ? 3u : (unsigned)arg2);
	} else if (strncmp(cmd, "left", 4) == 0) {
		(void)sscanf(cmd, "left %d %d", &arg1, &arg2);
		rc = i2c_spk_play_tone(true, false,
		    (arg1 < 0) ? 1500u : (unsigned)arg1,
		    (arg2 < 0) ? 3u : (unsigned)arg2);
	} else if (strncmp(cmd, "right", 5) == 0) {
		(void)sscanf(cmd, "right %d %d", &arg1, &arg2);
		rc = i2c_spk_play_tone(false, true,
		    (arg1 < 0) ? 1500u : (unsigned)arg1,
		    (arg2 < 0) ? 3u : (unsigned)arg2);
	} else if (strncmp(cmd, "stop", 4) == 0) {
		lck_mtx_lock(&i2c6_lock);
		if (i2c6_clock_is_on()) {
			tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
			tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
		}
		lck_mtx_unlock(&i2c6_lock);
		afe_i2s3_sgen_stop();
		rc = 0;
	} else if (strncmp(cmd, "sgen", 4) == 0) {
		i2c_sample_i2s3_edges_1ms("before");
		if (afe_i2s3_sgen_start(3u)) {
			i2c_sample_i2s3_edges_1ms("active");
			i2c_log_tfa_sta_ro("active");
			afe_i2s3_sgen_stop();
			i2c_sample_i2s3_edges_1ms("after_stop");
			rc = 0;
		} else {
			rc = ENXIO;
		}
	} else {
		printf("i2c: spk: cmds: status | init | tone [ms] [amp0..5] | left | right | stop | sgen\n");
		rc = EINVAL;
	}

	i2c_spk_release_exclusive();
	return rc;
}

static const struct cdevsw i2c_spk_cdevsw = {
	.d_open = i2c_spk_open, .d_close = i2c_spk_close, .d_read = i2c_spk_read,
	.d_write = i2c_spk_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap,
	.d_strategy = eno_strat, .d_type = 0
};

/*
 * /dev/hakios-speaker-pcm: Safe, conservative-volume 48 kHz 16-bit signed stereo PCM
 * output through MT6895 AFE DL1 DMA -> O00/O01 -> I2S3 -> Dual TFA9873N1B.
 *   - Hard kernel attenuation ceiling: every sample shifted >> 2 (-12 dB max).
 *   - Hard 5.0 s max playback duration; stuck-DMA timeout guard (300 ms).
 *   - Guaranteed TFA9873 AMPE=0, PWDN=1 restore BEFORE stopping I2S3 on close().
 */
static uint32_t
afe_dl1_hw_pos_for(uint64_t ring_pa)
{
	uint32_t cur = i2c_rd(i2c_afe_cached, 0x05cu);
	uint32_t base = (uint32_t)(ring_pa & 0xffffffffu);
	if (cur >= base && (cur - base) < AFE_DL1_RING_BYTES) {
		return (cur - base) & ~3u;
	}
	return 0u;
}

static uint32_t
afe_dl1_hw_pos(void)
{
	return afe_dl1_hw_pos_for(i2c_pcm_st.ring_pa);
}

static void
afe_dl1_ring_write_at(uint8_t *ring_va, bool is_sram, uint32_t *wr_pos_io, const void *src, uint32_t nbytes)
{
	const uint8_t *s = (const uint8_t *)src;
	uint32_t pos = *wr_pos_io;
	while (nbytes > 0u) {
		uint32_t chunk = AFE_DL1_RING_BYTES - pos;
		if (chunk > nbytes) {
			chunk = nbytes;
		}
		memcpy(ring_va + pos, s, chunk);
		if (!is_sram) {
			FlushPoC_DcacheRegion((vm_offset_t)(ring_va + pos), chunk);
		}
		pos = (pos + chunk) % AFE_DL1_RING_BYTES;
		s += chunk;
		nbytes -= chunk;
	}
	*wr_pos_io = pos;
	__asm__ volatile ("dsb sy" ::: "memory");
}

static void
afe_dl1_ring_write_bytes(const void *src, uint32_t nbytes)
{
	afe_dl1_ring_write_at(i2c_pcm_st.ring_va, i2c_pcm_st.is_sram, &i2c_pcm_st.wr_pos, src, nbytes);
}

static uint32_t
afe_dl1_ring_free_bytes(uint32_t hw_pos)
{
	uint32_t used = (i2c_pcm_st.wr_pos + AFE_DL1_RING_BYTES - hw_pos) % AFE_DL1_RING_BYTES;
	if (used + 512u >= AFE_DL1_RING_BYTES) {
		return 0u;
	}
	return AFE_DL1_RING_BYTES - used - 512u;
}

static int
i2c_spk_pcm_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	if (!i2c_spk_inited) {
		printf("i2c: spk: pcm: refusing open before TFA9873 init\n");
		return EAGAIN;
	}
	if (i2c_afe_cached == 0 || i2c_topckgen_cached == 0 || i2c_apmixed_cached == 0) {
		return ENXIO;
	}
	if (!i2c_spk_take_exclusive()) {
		return EBUSY;
	}
	memset(&i2c_pcm_st, 0, sizeof(i2c_pcm_st));
	if (!afe_dl1_acquire_ring(&i2c_pcm_st.ring_va, &i2c_pcm_st.ring_pa, &i2c_pcm_st.is_sram)) {
		i2c_spk_release_exclusive();
		return ENOMEM;
	}
	i2c_pcm_st.open = true;
	return 0;
}

static int
i2c_spk_pcm_start_hw(void)
{
	/* Stage A: bring up AFE clocks + I2S3 BCK/LRCK while DL1 DMA stays stopped */
	if (!afe_i2s3_dl1_prepare_i2s3(i2c_pcm_st.ring_pa, i2c_pcm_st.is_sram)) {
		return ENXIO;
	}
	/* Stage B: power on both TFA9873 amps (~75 ms) with 0 audio frames consumed */
	lck_mtx_lock(&i2c6_lock);
	if (!i2c6_clock_is_on()) {
		lck_mtx_unlock(&i2c6_lock);
		afe_i2s3_dl1_stop();
		return ENXIO;
	}
	tfa_power_on_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
	tfa_power_on_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
	lck_mtx_unlock(&i2c6_lock);

	/* Stage C: assert DL1_ON now that amps are ready and pre-filled PCM starts at offset 0 */
	afe_i2s3_dl1_enable_dma(i2c_pcm_st.ring_pa, i2c_pcm_st.is_sram);
	{
		uint32_t lm = i2c_rd(i2c_afe_cached, 0xbc8u);
		uint32_t rm = i2c_rd(i2c_afe_cached, 0xbc4u);
		uint32_t do_e = i2c_sample_i2s3_edges_1ms("dl1_pcm_conn01");
		if (do_e == 0u && (lm != 0u || rm != 0u)) {
			/* Fallback: enable I2S3 TINYCONN direct DL1_CH1/CH2 bypass (bit 13 = 0x2000 in AFE_I2S_CON3) */
			i2c_wr(i2c_afe_cached, 0x040u, i2c_rd(i2c_afe_cached, 0x040u) | (1u << 13));
			i2c_spin_us(1000);
			printf("i2c: spk: dl1: DO(24) idle on CONN0/1 (MON=%08x/%08x); enabled I2S3 TINYCONN (I2S3=%08x TC5=%08x)\n",
			    lm, rm, i2c_rd(i2c_afe_cached, 0x040u), i2c_rd(i2c_afe_cached, 0x52cu));
			(void)i2c_sample_i2s3_edges_1ms("dl1_pcm_tinyconn");
		}
	}
	i2c_pcm_st.last_hw_pos = afe_dl1_hw_pos();
	i2c_pcm_st.started = true;
	return 0;
}

static int
i2c_spk_pcm_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t tmp[512 * 2];           /* 512 stereo frames = 2048 bytes per chunk */

	if (!i2c_pcm_st.open) {
		return EBADF;
	}
	if (i2c_pcm_st.dma_stuck) {
		return EIO;
	}

	while (uio_resid(uio) >= 4) {
		if (i2c_pcm_st.total_frames >= AFE_DL1_MAX_FRAMES) {
			/* Hard 5.0 s duration cap reached: consume quietly */
			break;
		}
		user_ssize_t avail = uio_resid(uio);
		uint32_t rem_frames = AFE_DL1_MAX_FRAMES - i2c_pcm_st.total_frames;
		uint32_t want_bytes = (avail > (user_ssize_t)sizeof(tmp)) ? (uint32_t)sizeof(tmp) : (uint32_t)avail;
		want_bytes &= ~3u;
		if (want_bytes / 4u > rem_frames) {
			want_bytes = rem_frames * 4u;
		}
		if (want_bytes == 0u) {
			break;
		}

		int err = uiomove((caddr_t)tmp, (int)want_bytes, uio);
		if (err != 0) {
			return err;
		}

		/* Enforce hard -12 dB ceiling (>> 2) on every sample inside kernel */
		uint32_t nsamp = want_bytes / 2u;
		for (uint32_t i = 0; i < nsamp; i++) {
			int32_t s = tmp[i];
			uint32_t a_in = (uint32_t)(s < 0 ? -s : s);
			if (a_in > i2c_pcm_st.peak_in) {
				i2c_pcm_st.peak_in = a_in;
			}
			int16_t att = (int16_t)(s >> 2);
			uint32_t a_out = (uint32_t)(att < 0 ? -att : att);
			if (a_out > i2c_pcm_st.peak_out) {
				i2c_pcm_st.peak_out = a_out;
			}
			tmp[i] = att;
		}

		if (!i2c_pcm_st.started) {
			/* Pre-fill 24 KiB (128 ms) before enabling I2S3 + amps + DL1; shorter clips start in close() */
			afe_dl1_ring_write_bytes(tmp, want_bytes);
			i2c_pcm_st.total_frames += want_bytes / 4u;
			if (i2c_pcm_st.wr_pos >= 24576u) {
				int rc = i2c_spk_pcm_start_hw();
				if (rc != 0) {
					return rc;
				}
			}
			continue;
		}

		/* Hardware-paced ring wait with 300 ms stuck-DMA guard */
		uint32_t stuck_ms = 0u;
		for (;;) {
			uint32_t hw = afe_dl1_hw_pos();
			if (hw != i2c_pcm_st.last_hw_pos) {
				i2c_pcm_st.cur_advances++;
				i2c_pcm_st.last_hw_pos = hw;
				stuck_ms = 0u;
				uint32_t lm = i2c_rd(i2c_afe_cached, 0xbc8u);
				uint32_t rm = i2c_rd(i2c_afe_cached, 0xbc4u);
				if (lm != 0u) i2c_pcm_st.last_lmon = lm;
				if (rm != 0u) i2c_pcm_st.last_rmon = rm;
				if (!i2c_pcm_st.mid_checked && i2c_pcm_st.total_frames >= 12000u && (lm != 0u || rm != 0u)) {
					i2c_pcm_st.mid_checked = true;
					uint32_t do_mid = i2c_sample_i2s3_edges_1ms("dl1_pcm_mid");
					if (do_mid == 0u && (i2c_rd(i2c_afe_cached, 0x040u) & (1u << 13)) == 0u) {
						i2c_wr(i2c_afe_cached, 0x040u, i2c_rd(i2c_afe_cached, 0x040u) | (1u << 13));
						i2c_spin_us(1000);
						printf("i2c: spk: dl1: mid DO(24) idle (MON=%08x/%08x); enabled TINYCONN (I2S3=%08x)\n",
						    lm, rm, i2c_rd(i2c_afe_cached, 0x040u));
						(void)i2c_sample_i2s3_edges_1ms("dl1_pcm_mid_tc");
					}
				}
			}
			if (afe_dl1_ring_free_bytes(hw) >= want_bytes) {
				break;
			}
			delay_for_interval(5u, NSEC_PER_MSEC);
			stuck_ms += 5u;
			if (stuck_ms >= 300u) {
				printf("i2c: spk: dl1: DMA cursor stuck at off=0x%x (CUR=%08x AGENT=%08x); aborting safely\n",
				    hw, i2c_rd(i2c_afe_cached, 0x05cu), i2c_rd(i2c_afe_cached, 0x1b00u));
				i2c_pcm_st.dma_stuck = true;
				return EIO;
			}
		}

		afe_dl1_ring_write_bytes(tmp, want_bytes);
		i2c_pcm_st.total_frames += want_bytes / 4u;
	}
	return 0;
}

static int
i2c_spk_pcm_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	unsigned bl_after = 0;

	if (!i2c_pcm_st.open) {
		return 0;
	}

	/* If small audio was pre-filled without crossing threshold, start now so it plays */
	if (!i2c_pcm_st.started && i2c_pcm_st.total_frames > 0u) {
		(void)i2c_spk_pcm_start_hw();
	}

	if (i2c_pcm_st.started && !i2c_pcm_st.dma_stuck) {
		/* Write 4096 bytes (~21 ms) of silence tail and wait bounded <= 220 ms for drain */
		uint32_t zero_chunk[256];
		memset(zero_chunk, 0, sizeof(zero_chunk));
		for (unsigned k = 0; k < 4u; k++) {
			uint32_t hw = afe_dl1_hw_pos();
			if (afe_dl1_ring_free_bytes(hw) >= sizeof(zero_chunk)) {
				afe_dl1_ring_write_bytes(zero_chunk, sizeof(zero_chunk));
			}
		}
		uint32_t target_drain = (i2c_pcm_st.wr_pos + AFE_DL1_RING_BYTES - afe_dl1_hw_pos()) % AFE_DL1_RING_BYTES;
		uint32_t drain_ms = (target_drain / 192u) + 25u;
		if (drain_ms > 220u) {
			drain_ms = 220u;
		}
		for (uint32_t elapsed = 0; elapsed < drain_ms; elapsed += 10u) {
			uint32_t hw = afe_dl1_hw_pos();
			if (hw != i2c_pcm_st.last_hw_pos) {
				i2c_pcm_st.cur_advances++;
				i2c_pcm_st.last_hw_pos = hw;
			}
			uint32_t lm = i2c_rd(i2c_afe_cached, 0xbc8u);
			uint32_t rm = i2c_rd(i2c_afe_cached, 0xbc4u);
			if (lm != 0u) i2c_pcm_st.last_lmon = lm;
			if (rm != 0u) i2c_pcm_st.last_rmon = rm;
			delay_for_interval(10u, NSEC_PER_MSEC);
		}
	}

	/* ALWAYS power off BOTH TFA9873 amps BEFORE stopping DL1/I2S3 clocks */
	if (i2c_pcm_st.started) {
		lck_mtx_lock(&i2c6_lock);
		if (i2c6_clock_is_on()) {
			tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
			tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
			if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
				printf("i2c: spk: dl1: ktz8863a post-pcm sanity raw11 = %u [OK]\n", bl_after);
			}
		}
		lck_mtx_unlock(&i2c6_lock);
		afe_i2s3_dl1_stop();
	}

	printf("i2c: spk: dl1: done backend=%s frames=%u (%u ms) cur_adv=%u stuck=%u peak_in=%u peak_out=%u mon=0x%08x/0x%08x bl=%u\n",
	    i2c_pcm_st.is_sram ? "sram" : "dram",
	    i2c_pcm_st.total_frames, i2c_pcm_st.total_frames / 48u,
	    i2c_pcm_st.cur_advances, i2c_pcm_st.dma_stuck ? 1u : 0u,
	    i2c_pcm_st.peak_in, i2c_pcm_st.peak_out,
	    i2c_pcm_st.last_lmon, i2c_pcm_st.last_rmon, bl_after);

	i2c_pcm_st.open = false;
	i2c_spk_release_exclusive();
	return 0;
}

static const struct cdevsw i2c_spk_pcm_cdevsw = {
	.d_open = i2c_spk_pcm_open, .d_close = i2c_spk_pcm_close, .d_read = eno_rdwrt,
	.d_write = i2c_spk_pcm_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap,
	.d_strategy = eno_strat, .d_type = 0
};

static void
tfa9873_register_dev(void)
{
	if (i2c_spk_major >= 0) {
		return;
	}
	i2c_spk_major = cdevsw_add(-1, &i2c_spk_cdevsw);
	if (i2c_spk_major < 0) {
		printf("i2c: spk: cdevsw_add failed\n");
		return;
	}
	if (devfs_make_node(makedev(i2c_spk_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0600, HAKIOS_SPK_DEV_NAME) == NULL) {
		printf("i2c: spk: cannot make /dev/%s (major %d)\n", HAKIOS_SPK_DEV_NAME, i2c_spk_major);
		return;
	}
	i2c_spk_pcm_major = cdevsw_add(-1, &i2c_spk_pcm_cdevsw);
	if (i2c_spk_pcm_major >= 0) {
		if (devfs_make_node(makedev(i2c_spk_pcm_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
		    0600, HAKIOS_SPK_PCM_DEV_NAME) != NULL) {
			printf("i2c: spk: /dev/%s ready (AFE DL1 48kHz s16le stereo, hard -12dB cap)\n",
			    HAKIOS_SPK_PCM_DEV_NAME);
		}
	}
	printf("i2c: spk: /dev/%s ready (zero boot writes; run 'init' then 'tone'|'left'|'right'|'stop')\n",
	    HAKIOS_SPK_DEV_NAME);
}

/*
 * =========================================================================
 * CoreAudio Default Output Sink (hakios_audio_set_sink -> MT6895 AFE DL1 + Dual TFA9873)
 * =========================================================================
 * Connects iOS mediaserverd (/dev/hakios-audio, 48kHz s16le stereo) directly to
 * MT6895 AFE DL1 SRAM DMA (0x1e102000, 32 KiB) -> O00/O01 -> I2S3 -> Dual TFA9873N1B.
 *
 * Safety & latency invariants:
 *   - mt6895_ca_sink() runs in mediaserverd's RT thread under audio_lock: lock-free SPSC
 *     ring push (~3 us), NEVER sleeps, NEVER touches I2C or MMIO.
 *   - Hard kernel attenuation ceiling: <= -12 dB (Q15 <= 8192); tracks iOS volume slider
 *     downward via hakios_audio_volume(), muted -> 0.
 *   - Zero-pop 10 ms fade-in on start and 10 ms fade-out + silence tail on idle/mute.
 *   - Auto-start on non-silent audio, auto-stop after 1.5 s silence -> restores BOTH
 *     TFA9873 to AMPE=0, PWDN=1 (SYS0=0x4211) BEFORE stopping I2S3/DL1 + checks ktz8863a.
 */
#define CA_RING_FRAMES          16384u                  /* 64 KiB = 341.3 ms @ 48 kHz stereo */
#define CA_RING_MASK            (CA_RING_FRAMES - 1u)
#define CA_SILENCE_THR          8u
#define CA_IDLE_OFF_US          1500000ull              /* 1.5 s silence -> fade-out & PWDN=1 */
#define CA_MUTE_OFF_US          300000ull               /* 0.3 s muted -> fade-out & PWDN=1 */
#define CA_MAX_Q15              8192u                   /* hard -12 dB ceiling */
#define CA_PREFILL_FRAMES       2880u                   /* Wave 53: 60 ms @ 48 kHz pre-buffer before HW start */
#define CA_PREFILL_MAX_WAIT_US  90000ull                /* 90 ms cap so <60 ms UI clicks (Tink.caf) still play */
#define CA_LOW_WATER_FRAMES     960u                    /* 20 ms low-water drift threshold */
#define CA_HIGH_WATER_FRAMES    4800u                   /* 100 ms high-water drift threshold */
#define CA_TARGET_QUEUE_BYTES   8192u                   /* 42.6 ms in AFE SRAM; keeps 60 ms cushion in ca_ring */
#define CA_RAMP_STEP            18u                     /* ~9.5 ms full 0..8192 slew @ 48 kHz */
#define CA_RATIO_NOM            65536u                  /* 1.000x Q16 */
#define CA_RATIO_MIN            62914u                  /* 0.960x Q16 (~46080 fps floor) */
#define CA_RATIO_MAX            68157u                  /* 1.040x Q16 (~49920 fps ceiling) */

struct ca_resamp_state {
	uint32_t ratio_q16;
	uint32_t frac_q16;
	int32_t  last_l;
	int32_t  last_r;
};

static int16_t  ca_ring[CA_RING_FRAMES * 2u];
static uint32_t ca_head;
static uint32_t ca_tail;
static uint64_t ca_last_sound_us;
static uint64_t ca_last_write_us;
static uint64_t ca_frames_in;
static uint64_t ca_frames_sound;
static uint64_t ca_frames_dropped;
static uint64_t ca_frames_out;
static uint64_t ca_conceal_frames;
static uint32_t ca_prefill_waits;
static uint32_t ca_prefill_ready;
static uint32_t ca_last_ratio_q16 = CA_RATIO_NOM;
static uint32_t ca_last_do_edges;
static uint32_t ca_starts;
static uint32_t ca_stops;
static uint32_t ca_underruns;
static uint32_t ca_dma_stucks;
static uint32_t ca_peak_in;
static uint32_t ca_peak_out;
static uint32_t ca_last_below;
static uint32_t ca_last_q15;
static uint32_t ca_last_bl;
static bool     ca_last_muted;
static bool     ca_registered;
static bool     ca_worker_started;
static volatile uint32_t ca_hw_running;

static inline uint64_t
ca_now_us(void)
{
	uint64_t ns = 0ull;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / 1000ull;
}

static uint32_t
ca_below_to_q15(uint32_t below, bool muted)
{
	/* Exact round(8192 * 10^(-i/160)) for i=0..47 eighths of a dB (0 .. -5.875 dB under -12 dB cap) */
	static const uint16_t kSubOctTbl[48] = {
		8192u, 8075u, 7960u, 7846u, 7734u, 7623u, 7514u, 7407u,
		7301u, 7197u, 7094u, 6993u, 6893u, 6794u, 6697u, 6601u,
		6507u, 6414u, 6323u, 6232u, 6143u, 6055u, 5969u, 5884u,
		5799u, 5717u, 5635u, 5554u, 5475u, 5397u, 5320u, 5244u,
		5169u, 5095u, 5022u, 4950u, 4880u, 4810u, 4741u, 4673u,
		4607u, 4541u, 4476u, 4412u, 4349u, 4287u, 4226u, 4165u,
	};
	if (muted || below >= 720u) {
		return 0u;
	}
	uint32_t oct = below / 48u;
	uint32_t rem = below % 48u;
	if (oct >= 14u) {
		return 0u;
	}
	uint32_t val = ((uint32_t)kSubOctTbl[rem]) >> oct;
	return (val > CA_MAX_Q15) ? CA_MAX_Q15 : val;
}

static uint32_t
mt6895_ca_sink(const int16_t *frames, uint32_t count)
{
	uint32_t loudest = 0u;
	uint64_t now = ca_now_us();

	if (frames == NULL || count == 0u) {
		return 0u;
	}
	for (uint32_t i = 0u; i < count * 2u; i++) {
		int32_t s = frames[i];
		uint32_t a = (uint32_t)(s < 0 ? -s : s);
		if (a > loudest) {
			loudest = a;
		}
	}
	__atomic_store_n(&ca_last_write_us, now, __ATOMIC_RELEASE);
	if (loudest > CA_SILENCE_THR) {
		__atomic_store_n(&ca_last_sound_us, now, __ATOMIC_RELEASE);
		ca_frames_sound += count;
		if (loudest > ca_peak_in) {
			ca_peak_in = loudest;
		}
	}
	if (__atomic_load_n(&i2c_ca_quiesce_req, __ATOMIC_ACQUIRE) != 0u) {
		return count;
	}

	uint32_t tail = __atomic_load_n(&ca_tail, __ATOMIC_ACQUIRE);
	uint32_t head = ca_head;
	uint32_t used = head - tail;
	uint32_t avail = (used < CA_RING_FRAMES) ? (CA_RING_FRAMES - used) : 0u;
	uint32_t take = (count <= avail) ? count : avail;

	uint32_t idx = head & CA_RING_MASK;
	uint32_t first = CA_RING_FRAMES - idx;
	if (first > take) {
		first = take;
	}
	if (first > 0u) {
		memcpy(&ca_ring[idx * 2u], frames, (size_t)first * 4u);
	}
	if (take > first) {
		memcpy(&ca_ring[0], frames + (size_t)first * 2u, (size_t)(take - first) * 4u);
	}
	__atomic_store_n(&ca_head, head + take, __ATOMIC_RELEASE);

	ca_frames_in += count;
	ca_frames_dropped += (count - take);
	return take;
}

static uint32_t
ca_render_chunk_paced(int16_t *out, uint32_t want_frames, uint32_t target_q15,
    uint32_t *cur_q15_io, struct ca_resamp_state *rs, bool active_sound, uint32_t *non_silent_out)
{
	uint32_t head = __atomic_load_n(&ca_head, __ATOMIC_ACQUIRE);
	uint32_t tail = ca_tail;
	uint32_t avail = head - tail;
	uint32_t q = *cur_q15_io;
	uint32_t consumed = 0u;
	uint32_t concealed = 0u;
	uint32_t ns_out = 0u;

	if (target_q15 > CA_MAX_Q15) {
		target_q15 = CA_MAX_Q15;
	}

	/* Wave 53 adaptive Q16 drift compensation targeting CA_PREFILL_FRAMES (60 ms) cushion */
	if (rs != NULL) {
		uint32_t r = rs->ratio_q16;
		if (r < CA_RATIO_MIN || r > CA_RATIO_MAX) {
			r = CA_RATIO_NOM;
		}
		if (active_sound && avail > 0u) {
			if (avail < CA_LOW_WATER_FRAMES) {
				r = (r > CA_RATIO_MIN + 384u) ? (r - 384u) : CA_RATIO_MIN;
			} else if (avail < CA_PREFILL_FRAMES - 480u) {
				uint32_t slow_tgt = 64000u; /* ~46875 Hz tracks mediaserverd 47005 fps cleanly */
				if (r > slow_tgt + 96u) {
					r -= 96u;
				} else if (r > slow_tgt) {
					r = slow_tgt;
				}
			} else if (avail > CA_HIGH_WATER_FRAMES) {
				r = (r + 128u < CA_RATIO_MAX) ? (r + 128u) : CA_RATIO_MAX;
			} else {
				/* Deadband [50..100 ms]: relax smoothly back to nominal 1.000x (65536) */
				if (r + 64u < CA_RATIO_NOM) {
					r += 64u;
				} else if (r > CA_RATIO_NOM + 64u) {
					r -= 64u;
				} else {
					r = CA_RATIO_NOM;
				}
			}
		} else if (!active_sound) {
			r = CA_RATIO_NOM;
		}
		rs->ratio_q16 = r;
		ca_last_ratio_q16 = r;
	}

	for (uint32_t i = 0u; i < want_frames; i++) {
		if (q < target_q15) {
			q = (q + CA_RAMP_STEP < target_q15) ? (q + CA_RAMP_STEP) : target_q15;
		} else if (q > target_q15) {
			q = (q > target_q15 + CA_RAMP_STEP) ? (q - CA_RAMP_STEP) : target_q15;
		}
		int32_t l = 0, r = 0;
		if (rs != NULL) {
			if (avail > 0u) {
				uint32_t pos = rs->frac_q16;
				uint32_t idx0 = tail & CA_RING_MASK;
				int32_t s1_l = ca_ring[idx0 * 2u];
				int32_t s1_r = ca_ring[idx0 * 2u + 1u];
				l = rs->last_l + (int32_t)(((int64_t)(s1_l - rs->last_l) * (int64_t)pos) >> 16);
				r = rs->last_r + (int32_t)(((int64_t)(s1_r - rs->last_r) * (int64_t)pos) >> 16);
				uint32_t next_frac = pos + rs->ratio_q16;
				uint32_t adv = next_frac >> 16;
				if (adv > avail) {
					adv = avail;
				}
				if (adv > 0u) {
					uint32_t last_idx = (tail + adv - 1u) & CA_RING_MASK;
					rs->last_l = ca_ring[last_idx * 2u];
					rs->last_r = ca_ring[last_idx * 2u + 1u];
					tail += adv;
					avail -= adv;
					consumed += adv;
				}
				rs->frac_q16 = next_frac & 0xffffu;
			} else {
				/* Smooth ~5 ms exponential decay to zero on empty ring (zero click) */
				rs->last_l = (rs->last_l * 248) >> 8;
				rs->last_r = (rs->last_r * 248) >> 8;
				l = rs->last_l;
				r = rs->last_r;
				rs->frac_q16 = 0u;
				if (active_sound) {
					concealed++;
				}
			}
		} else if (avail > 0u) {
			uint32_t idx0 = tail & CA_RING_MASK;
			l = ca_ring[idx0 * 2u];
			r = ca_ring[idx0 * 2u + 1u];
			tail++;
			avail--;
			consumed++;
		}
		int32_t ol = (int32_t)(((int64_t)l * (int64_t)q) >> 15);
		int32_t or_ = (int32_t)(((int64_t)r * (int64_t)q) >> 15);
		if (ol > 8192) ol = 8192; else if (ol < -8192) ol = -8192;
		if (or_ > 8192) or_ = 8192; else if (or_ < -8192) or_ = -8192;
		uint32_t al = (uint32_t)(ol < 0 ? -ol : ol);
		uint32_t ar = (uint32_t)(or_ < 0 ? -or_ : or_);
		if (al > ca_peak_out) ca_peak_out = al;
		if (ar > ca_peak_out) ca_peak_out = ar;
		if (al > 32u || ar > 32u) {
			ns_out++;
		}
		out[i * 2u] = (int16_t)ol;
		out[i * 2u + 1u] = (int16_t)or_;
	}
	if (consumed > 0u) {
		__atomic_store_n(&ca_tail, tail, __ATOMIC_RELEASE);
		ca_frames_out += consumed;
	}
	if (concealed > 0u) {
		ca_conceal_frames += concealed;
	}
	if (non_silent_out != NULL) {
		*non_silent_out = ns_out;
	}
	*cur_q15_io = q;
	return want_frames;
}

static void
mt6895_ca_hw_stop(uint8_t *ring_va, bool is_sram, uint64_t ring_pa, uint32_t *wr_pos_io,
    uint32_t *cur_q15_io, struct ca_resamp_state *rs)
{
	int16_t fade_buf[512 * 2u];
	unsigned bl_after = 0u;

	/* 1. Smoothly fade gain -> 0 + write 21 ms zero tail so amps turn off with zero pop */
	if (ring_va != NULL && i2c_afe_cached != 0) {
		for (unsigned k = 0u; k < 2u; k++) {
			(void)ca_render_chunk_paced(fade_buf, 512u, 0u, cur_q15_io, rs, false, NULL);
			afe_dl1_ring_write_at(ring_va, is_sram, wr_pos_io, fade_buf, sizeof(fade_buf));
		}
		memset(fade_buf, 0, sizeof(fade_buf));
		for (unsigned k = 0u; k < 2u; k++) {
			afe_dl1_ring_write_at(ring_va, is_sram, wr_pos_io, fade_buf, sizeof(fade_buf));
		}
		uint32_t hw = afe_dl1_hw_pos_for(ring_pa);
		uint32_t rem = (*wr_pos_io + AFE_DL1_RING_BYTES - hw) % AFE_DL1_RING_BYTES;
		uint32_t wait_ms = (rem / 192u) + 20u;
		if (wait_ms > 100u) {
			wait_ms = 100u;
		}
		delay_for_interval(wait_ms, NSEC_PER_MSEC);
	}

	/* 2. ALWAYS power off BOTH TFA9873 (AMPE=0, PWDN=1) BEFORE stopping I2S3/DL1 */
	lck_mtx_lock(&i2c6_lock);
	if (i2c6_clock_is_on()) {
		tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
		tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
		if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
			ca_last_bl = bl_after;
			printf("i2c: audio-sink: ktz8863a post-stop sanity raw11 = %u [OK]\n", bl_after);
		}
	}
	lck_mtx_unlock(&i2c6_lock);

	/* 3. Stop AFE DL1 + I2S3 cleanly */
	afe_i2s3_dl1_stop();
	__atomic_store_n(&ca_hw_running, 0u, __ATOMIC_RELEASE);
	ca_stops++;
}

static void
mt6895_ca_worker(__unused void *arg, __unused wait_result_t wr)
{
	int16_t chunk[512 * 2u];
	struct ca_resamp_state rs;
	uint8_t *ring_va = NULL;
	uint64_t ring_pa = 0ull;
	bool     is_sram = false;
	uint32_t wr_pos = 0u;
	uint32_t last_hw = 0u;
	uint32_t stuck_ms = 0u;
	uint32_t cur_q15 = 0u;
	uint64_t muted_since_us = 0ull;
	uint64_t prefill_since_us = 0ull;
	uint64_t session_start_out = 0ull;
	bool     mid_edge_checked = false;
	bool     active = false;

	memset(&rs, 0, sizeof(rs));
	rs.ratio_q16 = CA_RATIO_NOM;

	for (;;) {
		uint64_t now = ca_now_us();
		uint32_t below = 0u, gen = 0u;
		bool muted = false;
		if (hakios_audio_volume(&below, &muted, &gen)) {
			ca_last_below = below;
			ca_last_muted = muted;
		} else {
			below = 0u;
			muted = false;
		}
		uint32_t target_q15 = ca_below_to_q15(below, muted);
		ca_last_q15 = target_q15;

		uint32_t quiesce = __atomic_load_n(&i2c_ca_quiesce_req, __ATOMIC_ACQUIRE);
		uint32_t yield_req = __atomic_load_n(&i2c_ca_yield_req, __ATOMIC_ACQUIRE);
		uint64_t last_snd = __atomic_load_n(&ca_last_sound_us, __ATOMIC_ACQUIRE);
		uint32_t head = __atomic_load_n(&ca_head, __ATOMIC_ACQUIRE);
		uint32_t tail = ca_tail;
		uint32_t avail = head - tail;

		if (!active) {
			if (quiesce != 0u) {
				prefill_since_us = 0ull;
				delay_for_interval(20u, NSEC_PER_MSEC);
				continue;
			}
			/* Discard stale silence while amps are off so the ring stays fresh */
			bool recent_sound = (last_snd != 0ull && now >= last_snd && (now - last_snd) < 250000ull);
			if (!recent_sound || muted || target_q15 == 0u || !i2c_spk_inited || yield_req != 0u) {
				prefill_since_us = 0ull;
				if (avail > 0u) {
					__atomic_store_n(&ca_tail, head, __ATOMIC_RELEASE);
				}
				delay_for_interval(8u, NSEC_PER_MSEC);
				continue;
			}
			if (avail == 0u || i2c_afe_cached == 0 || i2c_topckgen_cached == 0 || i2c_apmixed_cached == 0) {
				delay_for_interval(4u, NSEC_PER_MSEC);
				continue;
			}

			/*
			 * Wave 53起播预缓冲门限: wait until ca_ring accumulates >= 2880 frames (60 ms @ 48 kHz)
			 * before starting DL1 DMA + dual TFA9873 (bounded at 90 ms for tiny <60 ms UI clicks).
			 */
			if (prefill_since_us == 0ull) {
				prefill_since_us = now;
			}
			if (avail < CA_PREFILL_FRAMES && (now - prefill_since_us) < CA_PREFILL_MAX_WAIT_US) {
				ca_prefill_waits++;
				delay_for_interval(4u, NSEC_PER_MSEC);
				continue;
			}
			uint32_t prefill_frames = avail;
			prefill_since_us = 0ull;
			ca_prefill_ready++;

			/* Try to acquire shared speaker hardware exclusively */
			lck_mtx_lock(&i2c_spk_ctl_lock);
			if (i2c_spk_busy) {
				lck_mtx_unlock(&i2c_spk_ctl_lock);
				delay_for_interval(8u, NSEC_PER_MSEC);
				continue;
			}
			i2c_spk_busy = true;
			lck_mtx_unlock(&i2c_spk_ctl_lock);

			if (!afe_dl1_acquire_ring(&ring_va, &ring_pa, &is_sram) ||
			    !afe_i2s3_dl1_prepare_i2s3(ring_pa, is_sram)) {
				lck_mtx_lock(&i2c_spk_ctl_lock);
				i2c_spk_busy = false;
				lck_mtx_unlock(&i2c_spk_ctl_lock);
				delay_for_interval(20u, NSEC_PER_MSEC);
				continue;
			}

			/* Power on BOTH TFA9873 amps (~75 ms while ca_ring accumulates additional cushion) */
			lck_mtx_lock(&i2c6_lock);
			bool i2c_ok = i2c6_clock_is_on();
			if (i2c_ok) {
				tfa_power_on_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
				tfa_power_on_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
			}
			lck_mtx_unlock(&i2c6_lock);
			if (!i2c_ok) {
				afe_i2s3_dl1_stop();
				lck_mtx_lock(&i2c_spk_ctl_lock);
				i2c_spk_busy = false;
				lck_mtx_unlock(&i2c_spk_ctl_lock);
				delay_for_interval(20u, NSEC_PER_MSEC);
				continue;
			}

			/* Only trim extreme >300 ms burst lag; preserve full 60..140 ms prefill cushion */
			head = __atomic_load_n(&ca_head, __ATOMIC_ACQUIRE);
			tail = ca_tail;
			if (head - tail > 14400u) {
				__atomic_store_n(&ca_tail, head - 9600u, __ATOMIC_RELEASE);
				tail = head - 9600u;
			}
			uint32_t post_on_avail = head - tail;

			/* Reset adaptive resampler and pre-fill 8 KiB (42.6 ms) into SRAM with smooth fade-in */
			memset(&rs, 0, sizeof(rs));
			rs.ratio_q16 = CA_RATIO_NOM;
			wr_pos = 0u;
			cur_q15 = 0u;
			session_start_out = ca_frames_out;
			mid_edge_checked = false;
			for (unsigned p = 0u; p < (CA_TARGET_QUEUE_BYTES / 2048u); p++) {
				(void)ca_render_chunk_paced(chunk, 512u, target_q15, &cur_q15, &rs, true, NULL);
				afe_dl1_ring_write_at(ring_va, is_sram, &wr_pos, chunk, sizeof(chunk));
			}

			afe_i2s3_dl1_enable_dma(ring_pa, is_sram);
			uint32_t do_start = i2c_sample_i2s3_edges_1ms("ca_sink_start");
			if (do_start > ca_last_do_edges) {
				ca_last_do_edges = do_start;
			}
			last_hw = afe_dl1_hw_pos_for(ring_pa);
			stuck_ms = 0u;
			muted_since_us = 0ull;
			active = true;
			__atomic_store_n(&ca_hw_running, 1u, __ATOMIC_RELEASE);
			ca_starts++;
			printf("i2c: audio-sink: CoreAudio active #%u (prefill=%u->%u below=%u muted=%d q15=%u/%u do0=%u)\n",
			    ca_starts, prefill_frames, post_on_avail, below, (int)muted, target_q15, CA_MAX_Q15, do_start);
			continue;
		}

		/* Running state: track mute timer & DMA cursor */
		if (muted || target_q15 == 0u) {
			if (muted_since_us == 0ull) {
				muted_since_us = now;
			}
		} else {
			muted_since_us = 0ull;
		}

		uint32_t hw = afe_dl1_hw_pos_for(ring_pa);
		if (hw != last_hw) {
			last_hw = hw;
			stuck_ms = 0u;
		} else {
			stuck_ms += 4u;
		}

		bool idle_expired = (last_snd == 0ull) || (now >= last_snd && (now - last_snd) >= CA_IDLE_OFF_US);
		bool mute_expired = (muted_since_us != 0ull && now >= muted_since_us && (now - muted_since_us) >= CA_MUTE_OFF_US);
		bool dma_stuck = (stuck_ms >= 300u);
		if (dma_stuck) {
			ca_dma_stucks++;
			printf("i2c: audio-sink: DMA cursor stuck at 0x%x; stopping safely\n", hw);
		}

		if (quiesce != 0u || yield_req != 0u || idle_expired || mute_expired || dma_stuck) {
			mt6895_ca_hw_stop(dma_stuck ? NULL : ring_va, is_sram, ring_pa, &wr_pos, &cur_q15, &rs);
			active = false;
			lck_mtx_lock(&i2c_spk_ctl_lock);
			i2c_spk_busy = false;
			lck_mtx_unlock(&i2c_spk_ctl_lock);
			printf("i2c: audio-sink: CoreAudio stopped #%u (reason=%s out=%llu drop=%llu cnc=%llu ur=%u ratio=%u do=%u pk=%u/%u)\n",
			    ca_stops,
			    quiesce ? "quiesce" : yield_req ? "yield" : dma_stuck ? "stuck" : mute_expired ? "mute" : "idle",
			    (unsigned long long)ca_frames_out, (unsigned long long)ca_frames_dropped,
			    (unsigned long long)ca_conceal_frames, ca_underruns,
			    rs.ratio_q16, ca_last_do_edges, ca_peak_in, ca_peak_out);
			continue;
		}

		/* Keep AFE SRAM ring topped up to CA_TARGET_QUEUE_BYTES (~42.6 ms) ahead of DMA */
		uint32_t queued = (wr_pos + AFE_DL1_RING_BYTES - hw) % AFE_DL1_RING_BYTES;
		if (queued > 24576u) {
			/* DMA overtook wr_pos (underrun): jump ahead cleanly */
			wr_pos = (hw + 4096u) & (AFE_DL1_RING_BYTES - 1u);
			queued = 4096u;
			ca_underruns++;
		}
		/* Only trim extreme >300 ms burst accumulation in ca_ring */
		if (avail > 14400u) {
			__atomic_store_n(&ca_tail, head - 7200u, __ATOMIC_RELEASE);
		}
		bool active_sound = (last_snd != 0ull && now >= last_snd && (now - last_snd) < 300000ull);
		while (queued + 2048u <= CA_TARGET_QUEUE_BYTES) {
			uint32_t ns_out = 0u;
			(void)ca_render_chunk_paced(chunk, 512u, target_q15, &cur_q15, &rs, active_sound, &ns_out);
			afe_dl1_ring_write_at(ring_va, is_sram, &wr_pos, chunk, sizeof(chunk));
			queued += 2048u;
			if (!mid_edge_checked && ns_out >= 128u && (ca_frames_out - session_start_out) >= 2400u) {
				mid_edge_checked = true;
				uint32_t do_mid = i2c_sample_i2s3_edges_1ms("ca_sink_mid");
				if (do_mid > ca_last_do_edges) {
					ca_last_do_edges = do_mid;
				}
			}
		}
		delay_for_interval(4u, NSEC_PER_MSEC);
	}
}

static void
mt6895_ca_sink_register(void)
{
	if (!ca_worker_started) {
		thread_t th = THREAD_NULL;
		if (kernel_thread_start(mt6895_ca_worker, NULL, &th) == KERN_SUCCESS) {
			thread_set_thread_name(th, "mt6895-audio-sink");
			thread_deallocate(th);
			ca_worker_started = true;
		} else {
			printf("i2c: audio-sink: failed to start worker thread\n");
			return;
		}
	}
	if (!ca_registered) {
		hakios_audio_set_sink("MT6895 AFE DL1 + dual TFA9873 (auto-wake, -12dB cap)", mt6895_ca_sink);
		ca_registered = true;
	}
}

static void
hakios_mt6895_audio_prepare_return(void)
{
	__atomic_store_n(&i2c_ca_quiesce_req, 1u, __ATOMIC_RELEASE);
	if (ca_registered) {
		hakios_audio_set_sink("nothing", NULL);
		ca_registered = false;
	}
	for (unsigned ms = 0u; ms < 500u && __atomic_load_n(&ca_hw_running, __ATOMIC_ACQUIRE) != 0u; ms += 5u) {
		delay_for_interval(5u, NSEC_PER_MSEC);
	}
	if (__atomic_load_n(&ca_hw_running, __ATOMIC_ACQUIRE) != 0u) {
		lck_mtx_lock(&i2c6_lock);
		if (i2c6_clock_is_on()) {
			tfa_power_off_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)");
			tfa_power_off_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)");
		}
		lck_mtx_unlock(&i2c6_lock);
		afe_i2s3_dl1_stop();
		__atomic_store_n(&ca_hw_running, 0u, __ATOMIC_RELEASE);
	}
}

void
hakios_mt6895_ca_sink_live_stats(uint32_t *running, uint32_t *starts, uint32_t *stops,
    uint32_t *prefill_ready, uint32_t *prefill_waits, uint32_t *ratio_q16,
    uint32_t *do_edges, uint64_t *frames_out, uint64_t *conceal_frames,
    uint32_t *q15_out, uint32_t *peak_out)
{
	if (running)        *running        = __atomic_load_n(&ca_hw_running, __ATOMIC_ACQUIRE);
	if (starts)         *starts         = ca_starts;
	if (stops)          *stops          = ca_stops;
	if (prefill_ready)  *prefill_ready  = ca_prefill_ready;
	if (prefill_waits)  *prefill_waits  = ca_prefill_waits;
	if (ratio_q16)      *ratio_q16      = ca_last_ratio_q16;
	if (do_edges)       *do_edges       = ca_last_do_edges;
	if (frames_out)     *frames_out     = ca_frames_out;
	if (conceal_frames) *conceal_frames = ca_conceal_frames;
	if (q15_out)        *q15_out        = ca_last_q15;
	if (peak_out)       *peak_out       = ca_peak_out;
}

static int
audio_sink_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[448];
	uint32_t head = __atomic_load_n(&ca_head, __ATOMIC_ACQUIRE);
	uint32_t tail = __atomic_load_n(&ca_tail, __ATOMIC_ACQUIRE);
	uint32_t running = __atomic_load_n(&ca_hw_running, __ATOMIC_ACQUIRE);
	snprintf(buf, sizeof(buf),
	    "audio_sink: reg=%d inited=%d state=%s starts=%u stops=%u "
	    "prefill(%u/%u thr=%u) pace(ratio=%u cnc=%llu do=%u) "
	    "frames(in=%llu snd=%llu out=%llu drop=%llu q=%u) ur=%u stuck=%u "
	    "vol(below=%u muted=%d q15=%u/%u) peak=%u/%u bl=%u ro=1",
	    (int)ca_registered, (int)i2c_spk_inited, running ? "RUN" : "OFF",
	    ca_starts, ca_stops,
	    ca_prefill_ready, ca_prefill_waits, CA_PREFILL_FRAMES,
	    ca_last_ratio_q16, (unsigned long long)ca_conceal_frames, ca_last_do_edges,
	    (unsigned long long)ca_frames_in, (unsigned long long)ca_frames_sound,
	    (unsigned long long)ca_frames_out, (unsigned long long)ca_frames_dropped,
	    head - tail, ca_underruns, ca_dma_stucks,
	    ca_last_below, (int)ca_last_muted, ca_last_q15, CA_MAX_Q15,
	    ca_peak_in, ca_peak_out, ca_last_bl);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, audio_sink, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, audio_sink_sysctl, "A",
    "MT6895 CoreAudio default sink (AFE DL1 + dual TFA9873 auto-wake/idle-pwdn) RO telemetry");

/*
 * Stage 2b-2 probe for dual Goodix/NXP TFA9873N1B (0x0b73) amps on i2c-6 (0x34 RCV/Left,
 * 0x35 SPK/Right), I2S3 GPIO pins (21/22/24/23), and MT6895 Audio PD/clocks + /dev/hakios-speaker.
 *
 * Writes NOTHING to TFA9873 at boot; registers /dev/hakios-speaker for controlled init & tone.
 */
static void
hakios_mt6895_i2c_probe_tfa(void)
{
	static const struct {
		uint8_t     addr7;
		const char *side;
	} amps[] = {
		{ 0x34u, "Left(RCV)"  },
		{ 0x35u, "Right(SPK)" },
	};
	static const uint8_t tfa_regs[] = {
		0x00u, 0x01u, 0x02u, 0x03u, 0x04u,
		0x10u, 0x11u, 0x12u, 0x13u,
		0x20u, 0x21u, 0x22u, 0x23u, 0x24u, 0x25u, 0x26u, 0x27u,
	};
	unsigned i, r;
	unsigned bl_after = 0;

	i2c_log_gpio_pin_ro("tfa_reset", TFA_RESET_PIN);
	i2c_log_gpio_pin_ro("spk_sw", TFA_SW_PIN);
	i2c_log_gpio_pin_ro("I2S3_BCK", I2S3_BCK_PIN);
	i2c_log_gpio_pin_ro("I2S3_LRCK", I2S3_LRCK_PIN);
	i2c_log_gpio_pin_ro("I2S3_DO", I2S3_DO_PIN);
	i2c_log_gpio_pin_ro("I2S0_DI", I2S0_DI_PIN);

	i2c_probe_audio_platform_ro();

	lck_mtx_lock(&i2c6_lock);
	if (!i2c6_clock_is_on()) {
		printf("i2c: tfa: i2c-6 clock is off; skipping amp probe\n");
		lck_mtx_unlock(&i2c6_lock);
		return;
	}
	for (i = 0; i < sizeof(amps) / sizeof(amps[0]); i++) {
		uint16_t vals[sizeof(tfa_regs)];
		bool ok[sizeof(tfa_regs)];
		uint32_t stat = 0, fifo = 0, raw = 0;

		for (r = 0; r < sizeof(tfa_regs); r++) {
			uint16_t val_le = 0;

			ok[r] = i2c_smbus_word(i2c6_base, amps[i].addr7, tfa_regs[r],
			    &val_le, &stat, &fifo, &raw);
			vals[r] = ok[r]
			    ? (uint16_t)(((val_le & 0xffu) << 8) | ((val_le >> 8) & 0xffu))
			    : 0xffffu;
			i2c_spin_us(150);
		}
		printf("i2c: tfa: %s (0x%02x) SYS(00..04): %04x %04x %04x %04x %04x\n",
		    amps[i].side, amps[i].addr7,
		    vals[0], vals[1], vals[2], vals[3], vals[4]);
		printf("i2c: tfa: %s (0x%02x) STA(10..13): %04x %04x %04x %04x\n",
		    amps[i].side, amps[i].addr7,
		    vals[5], vals[6], vals[7], vals[8]);
		printf("i2c: tfa: %s (0x%02x) TDM(20..27): %04x %04x %04x %04x %04x %04x %04x %04x\n",
		    amps[i].side, amps[i].addr7,
		    vals[9], vals[10], vals[11], vals[12], vals[13], vals[14], vals[15], vals[16]);
	}
	lck_mtx_unlock(&i2c6_lock);

	/* Optional boot-time AFE-only SGEN edge test (only if afe_sgen=1/2) */
	i2c_run_afe_i2s3_sgen_test();

	/* Register /dev/hakios-speaker for controlled two-step init -> tone verification */
	tfa9873_register_dev();

	/*
	 * Optional headless boot-arg triggers (no hakid/shell needed):
	 *   spk_init=1   run TFA9873 init + readback [MATCH] check (keeps PWDN=1, AMPE=0)
	 *   spk_tone=1   if init succeeded ([MATCH]), play bounded low-amp stereo tone then stop
	 *                (spk_tone=2 = Left only, spk_tone=3 = Right only; optional spk_amp=0..5, spk_ms=100..5000)
	 */
	{
		int spk_init_arg = 0, spk_tone_arg = 0, spk_amp_arg = 3, spk_ms_arg = 1500;

		if (PE_parse_boot_argn("spk_init", &spk_init_arg, sizeof(spk_init_arg)) && spk_init_arg != 0) {
			int rc_l, rc_r;

			lck_mtx_lock(&i2c6_lock);
			if (i2c6_clock_is_on()) {
				rc_l = tfa_init_one_locked(TFA9873_LEFT_ADDR, "Left(RCV)", false);
				rc_r = tfa_init_one_locked(TFA9873_RIGHT_ADDR, "Right(SPK)", true);
				if (rc_l == 0 && rc_r == 0) {
					i2c_spk_inited = true;
				}
			}
			lck_mtx_unlock(&i2c6_lock);
		}
		if (PE_parse_boot_argn("spk_tone", &spk_tone_arg, sizeof(spk_tone_arg)) && spk_tone_arg != 0) {
			(void)PE_parse_boot_argn("spk_amp", &spk_amp_arg, sizeof(spk_amp_arg));
			(void)PE_parse_boot_argn("spk_ms", &spk_ms_arg, sizeof(spk_ms_arg));
			if (!i2c_spk_inited) {
				printf("i2c: spk: spk_tone=%d refused because spk_init did not [MATCH]\n",
				    spk_tone_arg);
			} else {
				bool use_l = (spk_tone_arg == 1 || spk_tone_arg == 2);
				bool use_r = (spk_tone_arg == 1 || spk_tone_arg == 3);

				(void)i2c_spk_play_tone(use_l, use_r,
				    (spk_ms_arg < 0) ? 1500u : (unsigned)spk_ms_arg,
				    (spk_amp_arg < 0) ? 3u : (unsigned)spk_amp_arg);
			}
		}
	}

	/* Register CoreAudio default output sink (auto-wakes TFA9873 on non-silent audio, auto-PWDN after 1.5s idle) */
	mt6895_ca_sink_register();

	lck_mtx_lock(&i2c6_lock);
	if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
		ca_last_bl = bl_after;
		printf("i2c: tfa: ktz8863a post-probe sanity raw11 = %u [OK]\n", bl_after);
	} else {
		printf("i2c: tfa: ktz8863a post-probe sanity FAILED\n");
	}
	lck_mtx_unlock(&i2c6_lock);
}

/*
 * =========================================================================
 * MT6895 CPU DVFS (mediatek,cpufreq-hw) pure read-only probe (boot-arg cpufreq_probe=1|2)
 * =========================================================================
 * Zero hardware writes. Verified addresses from xaga vendor DTB:
 *   - APMIXEDSYS      0x1000c000 (pll-con: 0x20c LL, 0x21c BL, 0x22c B, 0x23c DSU/CCI)
 *   - MCUSYS_AO_CFG   0x0c530000 (clk-div: 0xa2a0 LL, 0xa2a4 BL, 0xa2a8 B, 0xa2e0 DSU)
 *   - CSRAM cpufreq   0x0011bc00 (performance-controller@0011bc00):
 *       domain0 (A55 cpu0..3) = 0x0011bc10 (size 0x120)
 *       domain1 (A78 cpu4..6) = 0x0011bd30 (size 0x120)
 *       domain2 (A78 cpu7)    = 0x0011be50 (size 0x120)
 *     Offsets per mediatek-cpufreq-hw.c:
 *       0x000..0x07c = REG_FREQ_LUT_TABLE (32 x 32-bit)
 *       0x084        = REG_FREQ_ENABLE
 *       0x088        = REG_FREQ_PERF_STATE
 *       0x08c        = REG_FREQ_HW_STATE
 *       0x090..0x10c = REG_EM_POWER_TBL
 *       0x110        = REG_FREQ_LATENCY
 *   - ESRAM (level>=2) 0x00112400 (cpudvfs.ko EEM voltage/freq table)
 */
#define MT6895_MCUSYS_DIV_PAGE  0x0c53a000ull
#define MT6895_CSRAM_PAGE       0x0011b000ull
#define MT6895_CSRAM_MAP_SIZE   0x2000u         /* covers 0x0011b000..0x0011cfff */
#define MT6895_CSRAM_HDR_OFF    0xc00u          /* 0x0011bc00 */
#define MT6895_ESRAM_PAGE       0x00112000ull
#define MT6895_ESRAM_OFF        0x400u          /* 0x00112400 */

#define CPUFREQ_LUT_OFF         0x000u
#define CPUFREQ_ENABLE_OFF      0x084u
#define CPUFREQ_PERF_STATE_OFF  0x088u
#define CPUFREQ_HW_STATE_OFF    0x08cu
#define CPUFREQ_LATENCY_OFF     0x110u

static uint32_t
cpufreq_rd32(vm_offset_t base, uint32_t off)
{
	uint32_t v = *(volatile uint32_t *)(base + off);
	__builtin_arm_dsb(0xf);
	return v;
}

static void
hakios_mt6895_cpufreq_probe_ro(int level)
{
	vm_offset_t apmixed, mcusys_div, csram;
	static const struct {
		const char *name;
		uint32_t con0_off;
		uint32_t con1_off;
		uint32_t div_off;
	} clusters[4] = {
		{ "LL(A55)", 0x208u, 0x20cu, 0x2a0u },
		{ "BL(A78)", 0x218u, 0x21cu, 0x2a4u },
		{ "B(A78) ", 0x228u, 0x22cu, 0x2a8u },
		{ "DSU/CCI", 0x238u, 0x23cu, 0x2e0u },
	};
	static const struct {
		const char *name;
		uint32_t off;
	} domains[3] = {
		{ "dom0(A55 0..3)", 0xc10u },
		{ "dom1(A78 4..6)", 0xd30u },
		{ "dom2(A78 7)   ", 0xe50u },
	};
	unsigned i;

	printf("cpufreq: === MT6895 read-only probe (level=%d, zero writes) ===\n", level);

	/* 1. APMIXEDSYS ARMPLLs + MCUSYS_AO_CFG clock dividers/muxes */
	apmixed = (i2c_apmixed_cached != 0)
	    ? i2c_apmixed_cached
	    : ml_io_map(MT6895_APMIXED_PHYS, 0x1000u);
	mcusys_div = ml_io_map(MT6895_MCUSYS_DIV_PAGE, 0x1000u);

	if (apmixed != 0 && mcusys_div != 0) {
		for (i = 0; i < 4; i++) {
			uint32_t con0 = cpufreq_rd32(apmixed, clusters[i].con0_off);
			uint32_t con1 = cpufreq_rd32(apmixed, clusters[i].con1_off);
			uint32_t divr = cpufreq_rd32(mcusys_div, clusters[i].div_off);
			uint32_t post = (con1 >> 24) & 7u;
			uint32_t pcw = con1 & 0x3fffffu;
			uint32_t vco_mhz = (uint32_t)((26ull * (uint64_t)pcw) >> 14);
			uint32_t pll_mhz = (post < 8u) ? (vco_mhz >> post) : 0u;

			printf("cpufreq: pll %s: con0=%08x con1=%08x (en=%u post=%u vco=%u pll=%u MHz) div_reg=%08x (mux=%u div=%u)\n",
			    clusters[i].name, con0, con1, con0 & 1u, post, vco_mhz, pll_mhz,
			    divr, (divr >> 9) & 3u, (divr >> 17) & 0x1fu);
		}
	} else {
		printf("cpufreq: failed to map APMIXED (%#lx) or MCUSYS_DIV (%#lx)\n",
		    (unsigned long)apmixed, (unsigned long)mcusys_div);
	}

	/* 2. CSRAM mediatek,cpufreq-hw (0x0011bc00..0x0011bf70) */
	csram = ml_io_map(MT6895_CSRAM_PAGE, MT6895_CSRAM_MAP_SIZE);
	if (csram == 0) {
		printf("cpufreq: failed to map CSRAM 0x0011b000\n");
		return;
	}

	printf("cpufreq: csram hdr(11bc00..0c): %08x %08x %08x %08x\n",
	    cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0x0u),
	    cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0x4u),
	    cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0x8u),
	    cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0xcu));

	for (i = 0; i < 3; i++) {
		uint32_t base = domains[i].off;
		uint32_t en = cpufreq_rd32(csram, base + CPUFREQ_ENABLE_OFF);
		uint32_t perf = cpufreq_rd32(csram, base + CPUFREQ_PERF_STATE_OFF);
		uint32_t hw = cpufreq_rd32(csram, base + CPUFREQ_HW_STATE_OFF);
		uint32_t lat = cpufreq_rd32(csram, base + CPUFREQ_LATENCY_OFF);
		unsigned row;

		printf("cpufreq: %s @0x%06x: EN(84)=%08x PERF(88)=%08x HW(8c)=%08x LAT(110)=%08x\n",
		    domains[i].name, 0x0011b000u + base, en, perf, hw, lat);

		for (row = 0; row < 32; row += 8) {
			uint32_t v0 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 0u) * 4u);
			uint32_t v1 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 1u) * 4u);
			uint32_t v2 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 2u) * 4u);
			uint32_t v3 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 3u) * 4u);
			uint32_t v4 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 4u) * 4u);
			uint32_t v5 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 5u) * 4u);
			uint32_t v6 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 6u) * 4u);
			uint32_t v7 = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + (row + 7u) * 4u);

			printf("cpufreq:   dom%u lut[%02u..%02u]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			    i, row, row + 7u, v0, v1, v2, v3, v4, v5, v6, v7);
		}
	}

	/* 3. Optional ESRAM (0x00112400) EEM voltage/freq header when cpufreq_probe >= 2 */
	if (level >= 2) {
		vm_offset_t esram = ml_io_map(MT6895_ESRAM_PAGE, 0x1000u);

		if (esram != 0) {
			printf("cpufreq: esram hdr(112400..0c): %08x %08x %08x %08x\n",
			    cpufreq_rd32(esram, MT6895_ESRAM_OFF + 0x0u),
			    cpufreq_rd32(esram, MT6895_ESRAM_OFF + 0x4u),
			    cpufreq_rd32(esram, MT6895_ESRAM_OFF + 0x8u),
			    cpufreq_rd32(esram, MT6895_ESRAM_OFF + 0xcu));
			for (i = 0; i < 3; i++) {
				/* cpudvfs.ko eem_cur_volt_proc_show: stride 176 B (0xb0), freq at +12 (u16), volt at +140 (u8 * 625 uV) */
				uint32_t coff = MT6895_ESRAM_OFF + i * 176u;
				uint16_t f0 = *(volatile uint16_t *)(esram + coff + 12u);
				uint16_t f1 = *(volatile uint16_t *)(esram + coff + 14u);
				uint8_t u0 = *(volatile uint8_t *)(esram + coff + 140u);
				uint8_t u1 = *(volatile uint8_t *)(esram + coff + 141u);

				__builtin_arm_dsb(0xf);
				printf("cpufreq: esram cluster%u: opp0=%u MHz (%u uV), opp1=%u MHz (%u uV)\n",
				    i, f0, (unsigned)u0 * 625u, f1, (unsigned)u1 * 625u);
			}
		} else {
			printf("cpufreq: failed to map ESRAM 0x00112000\n");
		}
	}

	printf("cpufreq: === read-only probe done ===\n");
}

static vm_offset_t cpufreq_csram_va;
static struct {
	bool     active;
	uint32_t base_off;
	uint32_t orig_en;
	uint32_t orig_perf;
} cpufreq_saved[3];

static void
cpufreq_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(base + off) = val;
	__builtin_arm_dsb(0xf);
}

static uint32_t
cpufreq_read_pll_mhz(vm_offset_t apmixed, uint32_t con1_off, uint32_t *post_out)
{
	uint32_t con1 = cpufreq_rd32(apmixed, con1_off);
	uint32_t post = (con1 >> 24) & 7u;
	uint32_t pcw = con1 & 0x3fffffu;
	uint32_t vco_mhz = (uint32_t)((26ull * (uint64_t)pcw) >> 14);

	if (post_out != NULL) {
		*post_out = post;
	}
	return (post < 8u) ? (vco_mhz >> post) : 0u;
}

static void
hakios_mt6895_cpufreq_boost(unsigned target_mhz, uint32_t en_val, uint32_t dom_mask)
{
	vm_offset_t apmixed, mcusys_div, csram;
	uint32_t hdr0, hdr2;
	static const struct {
		unsigned dom;
		const char *name;
		uint32_t csram_off;
		uint32_t pll_con1_off;
		uint32_t div_off;
	} targets[3] = {
		{ 0u, "A55 0..3", 0xc10u, 0x20cu, 0x2a0u },
		{ 1u, "A78 4..6", 0xd30u, 0x21cu, 0x2a4u },
		{ 2u, "A78 7",    0xe50u, 0x22cu, 0x2a8u },
	};
	unsigned i;

	/* Clamp to factory LUT ceiling (2850 MHz on xaga A78). */
	if (target_mhz < 1000u) {
		target_mhz = 1000u;
	}
	if (target_mhz > 2850u) {
		target_mhz = 2850u;
	}

	apmixed = (i2c_apmixed_cached != 0)
	    ? i2c_apmixed_cached
	    : ml_io_map(MT6895_APMIXED_PHYS, 0x1000u);
	mcusys_div = ml_io_map(MT6895_MCUSYS_DIV_PAGE, 0x1000u);
	csram = (cpufreq_csram_va != 0)
	    ? cpufreq_csram_va
	    : ml_io_map(MT6895_CSRAM_PAGE, MT6895_CSRAM_MAP_SIZE);
	if (apmixed == 0 || csram == 0) {
		printf("cpufreq: boost refused (map failed)\n");
		return;
	}
	cpufreq_csram_va = csram;

	hdr0 = cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0x0u);
	hdr2 = cpufreq_rd32(csram, MT6895_CSRAM_HDR_OFF + 0x8u);
	if (hdr0 != 0x55aa55aau || hdr2 != 0x55aa55aau) {
		printf("cpufreq: boost refused (bad csram magic %08x/%08x)\n", hdr0, hdr2);
		return;
	}

	{
		int bcpu = -1;
		uint32_t bmp = 0, bpt = 0, badd = 0, bpmu = 0, bpmcr = 0;
		cpu_measure_current_core(&bcpu, &bmp, &bpt, &badd, &bpmu, &bpmcr);
		printf("cpufreq: boost request target=%u MHz (en_val=%#x dom_mask=%#x) | pre cpu%d(mpidr=0x%x): add=%u pmu=%u MHz fm(LL=%u BL=%u B=%u kHz)\n",
		    target_mhz, en_val, dom_mask, bcpu, bmp, badd, bpmu,
		    mt6895_fmeter_abist_khz(32u), mt6895_fmeter_abist_khz(33u), mt6895_fmeter_abist_khz(34u));
	}

	for (i = 0; i < 3; i++) {
		unsigned d = targets[i].dom;
		uint32_t base = targets[i].csram_off;
		uint32_t orig_en, orig_perf, orig_hw, orig_freq;
		uint32_t post_before = 0, post_after = 0;
		uint32_t pll_before, pll_after;
		uint32_t div_before = 0, div_after = 0;
		unsigned row, best_row = 32u, best_freq = 0u;
		uint32_t new_en, new_perf, new_hw;

		if ((dom_mask & (1u << d)) == 0u) {
			printf("cpufreq: boost dom%u (%s): skipped by dom_mask=%#x\n", d, targets[i].name, dom_mask);
			continue;
		}
		orig_en = cpufreq_rd32(csram, base + CPUFREQ_ENABLE_OFF);
		orig_perf = cpufreq_rd32(csram, base + CPUFREQ_PERF_STATE_OFF);
		orig_hw = cpufreq_rd32(csram, base + CPUFREQ_HW_STATE_OFF);
		orig_freq = (orig_perf < 32u)
		    ? (cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + orig_perf * 4u) & 0xfffu)
		    : 0u;
		if (orig_hw == 0u) {
			printf("cpufreq: boost dom%u (%s): skipped (HW_STATE=0)\n", d, targets[i].name);
			continue;
		}
		/* LUT is sorted descending (row 0 = 2850 MHz); pick first valid row <= target_mhz. */
		for (row = 0; row < 32u; row++) {
			uint32_t entry = cpufreq_rd32(csram, base + CPUFREQ_LUT_OFF + row * 4u);
			uint32_t mhz = entry & 0xfffu;

			if (entry == 0u || mhz == 0u) {
				break;
			}
			if (mhz <= target_mhz) {
				best_row = row;
				best_freq = mhz;
				break;
			}
		}
		if (best_row >= 32u || best_freq == 0u) {
			printf("cpufreq: boost dom%u (%s): no LUT row <= %u MHz\n", d, targets[i].name, target_mhz);
			continue;
		}

		pll_before = cpufreq_read_pll_mhz(apmixed, targets[i].pll_con1_off, &post_before);
		if (mcusys_div != 0) {
			div_before = cpufreq_rd32(mcusys_div, targets[i].div_off);
		}

		cpufreq_saved[d].base_off = base;
		cpufreq_saved[d].orig_en = orig_en;
		cpufreq_saved[d].orig_perf = orig_perf;
		cpufreq_saved[d].active = true;

		if ((orig_en & 1u) == 0u) {
			cpufreq_wr32(csram, base + CPUFREQ_ENABLE_OFF, en_val);
			i2c_spin_us(2000u);
		}
		if (orig_perf == best_row) {
			uint32_t kick_row = (best_row == 0u) ? 5u : 0u;
			cpufreq_wr32(csram, base + CPUFREQ_PERF_STATE_OFF, kick_row);
			i2c_spin_us(5000u);
		}
		cpufreq_wr32(csram, base + CPUFREQ_PERF_STATE_OFF, best_row);
		i2c_spin_us(10000u);

		new_en = cpufreq_rd32(csram, base + CPUFREQ_ENABLE_OFF);
		new_perf = cpufreq_rd32(csram, base + CPUFREQ_PERF_STATE_OFF);
		new_hw = cpufreq_rd32(csram, base + CPUFREQ_HW_STATE_OFF);
		pll_after = cpufreq_read_pll_mhz(apmixed, targets[i].pll_con1_off, &post_after);
		if (mcusys_div != 0) {
			div_after = cpufreq_rd32(mcusys_div, targets[i].div_off);
		}

		printf("cpufreq: boost dom%u (%s): row %u(%u MHz)->row %u(%u MHz) | EN %08x->%08x PERF %u->%u HW %08x | pll %u(post=%u)->%u(post=%u) MHz div %08x->%08x [%s]\n",
		    d, targets[i].name, orig_perf, orig_freq, best_row, best_freq,
		    orig_en, new_en, orig_perf, new_perf, new_hw,
		    pll_before, post_before, pll_after, post_after,
		    div_before, div_after,
		    (pll_after + 50u >= best_freq) ? "OK" : "NO_CHANGE");
	}

	/* Read-only snapshot of MCUSYS_AO_CFG CPU_PLLDIV_CFG/DCM window (0x0c53a280..0x0c53a2fc) after boost */
	if (mcusys_div != 0) {
		unsigned off;

		for (off = 0x280u; off < 0x300u; off += 0x20u) {
			printf("cpufreq: mcusys[a%03x..a%03x]: %08x %08x %08x %08x %08x %08x %08x %08x\n",
			    off, off + 0x1cu,
			    cpufreq_rd32(mcusys_div, off + 0x00u), cpufreq_rd32(mcusys_div, off + 0x04u),
			    cpufreq_rd32(mcusys_div, off + 0x08u), cpufreq_rd32(mcusys_div, off + 0x0cu),
			    cpufreq_rd32(mcusys_div, off + 0x10u), cpufreq_rd32(mcusys_div, off + 0x14u),
			    cpufreq_rd32(mcusys_div, off + 0x18u), cpufreq_rd32(mcusys_div, off + 0x1cu));
		}
	}
	{
		int acpu = -1;
		uint32_t amp = 0, apt = 0, aadd = 0, apmu = 0, apmcr = 0;
		cpu_measure_current_core(&acpu, &amp, &apt, &aadd, &apmu, &apmcr);
		printf("cpufreq: post cpu%d(mpidr=0x%x): add=%u pmu=%u MHz fm(LL=%u BL=%u B=%u CCI=%u kHz)\n",
		    acpu, amp, aadd, apmu,
		    mt6895_fmeter_abist_khz(32u), mt6895_fmeter_abist_khz(33u),
		    mt6895_fmeter_abist_khz(34u), mt6895_fmeter_abist_khz(35u));
	}
}

/*
 * MT6895 MCUSYS DCM diagnostic & reversible toggle (boot-1342).
 * Maps MP_CPUSYS_TOP_BASE (0x0c538000, size 0x5000 per stock DT dcm@10001000):
 *   +0x22a0/+0x22a4/+0x22a8 = CPU_PLLDIV_CFG0/1/2 (bits [25:24] = CPU_PLL_DIV_X_DCM)
 *   +0x22e0                 = BUS_PLLDIV_CFG (bits [31,25,24,11] = LAST_COR_IDLE + BUS_PLL_DIV_DCM)
 *   +0x2440                 = MCSIC_DCM0 (bits [15:0] = CPUBIU_DCM)
 *   +0x2500/+0x2510/+0x2518/+0x25c0 = MP_ADB/MISC/MCUSYS_DCM_CFG
 *   +0x4880/+0x489c         = MP0_DCM_CFG0 / MP0_DCM_CFG7 (bit 0 = CORE_STALL_DCM, bit 4 = FCM_STALL_DCM)
 * Saves originals on first write and always restores in hakios_mt6895_cpufreq_quiesce().
 */
#define MT6895_MP_CPUSYS_TOP_PA   0x0c538000ull
#define MT6895_MP_CPUSYS_TOP_SZ   0x5000u

static const uint32_t cpu_dcm_offs[11] = {
	0x22a0u, 0x22a4u, 0x22a8u, 0x22e0u,
	0x2440u, 0x2500u, 0x2510u, 0x2518u, 0x25c0u,
	0x4880u, 0x489cu
};
static vm_offset_t cpu_dcm_va;
static vm_offset_t cpu_percore_va;
static bool cpu_dcm_saved;
static uint32_t cpu_dcm_orig[11];

/*
 * MT6895 TOPCKGEN hardware ABIST frequency meter (verified against clk-fmeter-mt6895.c:368-459).
 * IDs: 32=FM_ARMPLL_LL_CK, 33=FM_ARMPLL_BL_CK, 34=FM_ARMPLL_B_CK, 35=FM_CCIPLL_CK, 71=FM_MCUSYS_ARM_OUT_ALL.
 */
static uint32_t
mt6895_fmeter_abist_khz(uint32_t id)
{
	vm_offset_t top = (i2c_topckgen_cached != 0) ? i2c_topckgen_cached : ml_io_map(0x10000000ull, 0x1000u);
	uint32_t orig_dbg, orig_misc, temp;
	unsigned i;

	if (top == 0) {
		return 0u;
	}
	i2c_topckgen_cached = top;

	for (i = 0; i < 30u && (cpufreq_rd32(top, 0x220u) & 0x10u) != 0u; i++) {
		i2c_spin_us(10u);
	}
	cpufreq_wr32(top, 0x220u, cpufreq_rd32(top, 0x220u) & 0xffff7fffu);
	cpufreq_wr32(top, 0x220u, cpufreq_rd32(top, 0x220u) | 0x00008000u);

	orig_dbg  = cpufreq_rd32(top, 0x28cu);
	orig_misc = cpufreq_rd32(top, 0x240u);
	cpufreq_wr32(top, 0x28cu, (orig_dbg & 0xff80fffcu) | ((id & 0x7fu) << 16));
	cpufreq_wr32(top, 0x240u, (orig_misc & 0x00ffffffu) | (3u << 24));
	cpufreq_wr32(top, 0x220u, 0x9000u);
	cpufreq_wr32(top, 0x220u, 0x9010u);

	for (i = 0; i <= 30u; i++) {
		i2c_spin_us(10u);
		if ((cpufreq_rd32(top, 0x220u) & 0x10u) == 0u) {
			break;
		}
	}
	temp = cpufreq_rd32(top, 0x224u) & 0xffffu;
	cpufreq_wr32(top, 0x28cu, orig_dbg);
	cpufreq_wr32(top, 0x240u, orig_misc);
	cpufreq_wr32(top, 0x220u, 0x8000u);
	if (i > 30u) {
		return 0u;
	}
	return ((temp * 26000u) / 1024u) * 4u;
}

static vm_offset_t
cpu_dcm_ensure_va(void)
{
	if (cpu_dcm_va == 0) {
		cpu_dcm_va = ml_io_map(MT6895_MP_CPUSYS_TOP_PA, MT6895_MP_CPUSYS_TOP_SZ);
	}
	return cpu_dcm_va;
}

static void
hakios_mt6895_cpu_dcm_apply(int mode)
{
	vm_offset_t base = cpu_dcm_ensure_va();
	unsigned i;

	if (base == 0) {
		return;
	}
	if (!cpu_dcm_saved) {
		for (i = 0; i < 11u; i++) {
			cpu_dcm_orig[i] = cpufreq_rd32(base, cpu_dcm_offs[i]);
		}
		cpu_dcm_saved = true;
	}
	if (mode <= 0) {
		for (i = 0; i < 11u; i++) {
			cpufreq_wr32(base, cpu_dcm_offs[i], cpu_dcm_orig[i]);
		}
		cpu_dcm_mode = 0;
		return;
	}
	/* Level 1: restore all to saved first, then clear CPU_PLL_DIV_0/1/2_DCM & CORE/FCM_STALL_DCM */
	for (i = 0; i < 11u; i++) {
		cpufreq_wr32(base, cpu_dcm_offs[i], cpu_dcm_orig[i]);
	}
	cpufreq_wr32(base, 0x22a0u, cpu_dcm_orig[0] & ~(3u << 24));
	cpufreq_wr32(base, 0x22a4u, cpu_dcm_orig[1] & ~(3u << 24));
	cpufreq_wr32(base, 0x22a8u, cpu_dcm_orig[2] & ~(3u << 24));
	cpufreq_wr32(base, 0x489cu, cpu_dcm_orig[10] & ~((1u << 0) | (1u << 4)));
	if (mode >= 2) {
		/* Level 2: additionally clear BUS_PLL_DIV, LAST_COR_IDLE, CPUBIU, ADB, APB, MISC, MP0_QDCM */
		cpufreq_wr32(base, 0x22e0u, cpu_dcm_orig[3] & ~((1u << 31) | (3u << 24) | (1u << 11)));
		cpufreq_wr32(base, 0x2440u, cpu_dcm_orig[4] & ~0xffffu);
		cpufreq_wr32(base, 0x2500u, cpu_dcm_orig[5] & ~(1u << 17));
		cpufreq_wr32(base, 0x2510u, cpu_dcm_orig[6] & ~((1u << 15) | (1u << 16) | (1u << 17) | (1u << 18) | (1u << 21)));
		cpufreq_wr32(base, 0x2518u, cpu_dcm_orig[7] & ~((1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6)));
		cpufreq_wr32(base, 0x25c0u, cpu_dcm_orig[8] & ~((1u << 8) | (0xfu << 15)));
		cpufreq_wr32(base, 0x4880u, cpu_dcm_orig[9] & ~((1u << 16) | 0xfu));
	}
	cpu_dcm_mode = (mode >= 2) ? 2 : 1;
}

static void
hakios_mt6895_cpu_dcm_quiesce(void)
{
	if (cpu_dcm_saved && cpu_dcm_va != 0 && cpu_dcm_mode != 0) {
		hakios_mt6895_cpu_dcm_apply(0);
	}
}

static void
cpu_measure_current_core(int *out_cpu, uint32_t *out_mpidr, uint32_t *out_part,
    uint32_t *out_add_mhz, uint32_t *out_pmu_mhz, uint32_t *out_pmcr)
{
	uint64_t v0, v1, ns = 0, x = 0;
	uint64_t pmcr_orig = 0, c0 = 0, c1 = 0, mpidr = 0, midr = 0;
	const uint64_t rounds = 10000; /* 500k dependent adds */
	boolean_t irq = ml_set_interrupts_enabled(FALSE);

	*out_cpu = cpu_number();
	__asm__ volatile ("mrs %0, mpidr_el1" : "=r"(mpidr));
	__asm__ volatile ("mrs %0, midr_el1"  : "=r"(midr));
	__asm__ volatile ("mrs %0, pmcr_el0"  : "=r"(pmcr_orig));
	/* Enable PMU + reset cycle counter + clear D (bit 3) so PMCCNTR counts 1:1 core cycles */
	__asm__ volatile ("msr pmcr_el0, %0" : : "r"((pmcr_orig | 5ull) & ~0x8ull));
	__asm__ volatile ("msr pmcntenset_el0, %0" : : "r"(1ull << 31));
	__asm__ volatile ("isb");

	v0 = mach_absolute_time();
	__asm__ volatile ("mrs %0, pmccntr_el0" : "=r"(c0));
	for (uint64_t i = 0; i < rounds; i++) {
		__asm__ volatile (
		    ".rept 50\n\tadd %0, %0, #1\n\t.endr" : "+r"(x));
	}
	__asm__ volatile ("mrs %0, pmccntr_el0" : "=r"(c1));
	v1 = mach_absolute_time();

	__asm__ volatile ("msr pmcr_el0, %0" : : "r"(pmcr_orig));
	__asm__ volatile ("isb");
	(void)ml_set_interrupts_enabled(irq);

	absolutetime_to_nanoseconds(v1 - v0, &ns);
	*out_mpidr = (uint32_t)(mpidr & 0xffffffu);
	*out_part  = (uint32_t)((midr >> 4) & 0xfffu);
	*out_add_mhz = ns ? (uint32_t)(rounds * 50ull * 1000ull / ns) : 0u;
	*out_pmu_mhz = (ns && c1 > c0) ? (uint32_t)((c1 - c0) * 1000ull / ns) : 0u;
	*out_pmcr = (uint32_t)pmcr_orig;
}

static uint32_t cpufreq_rekick_cnt = 0;

static int
cpu_clk_diag_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[4096];
	size_t pos = 0;
	vm_offset_t apmixed = (i2c_apmixed_cached != 0) ? i2c_apmixed_cached : ml_io_map(MT6895_APMIXED_PHYS, 0x1000u);
	vm_offset_t csram   = (cpufreq_csram_va != 0) ? cpufreq_csram_va : ml_io_map(MT6895_CSRAM_PAGE, MT6895_CSRAM_MAP_SIZE);
	vm_offset_t mcu     = cpu_dcm_ensure_va();
	if (cpu_percore_va == 0) {
		cpu_percore_va = ml_io_map(0x0c530000ull, 0x4000u);
	}
	uint32_t p_ll = 0, p_bl = 0, p_b = 0, p_dsu = 0;
	uint32_t post_ll = 0, post_bl = 0, post_b = 0, post_dsu = 0;
	uint32_t fm_ll = mt6895_fmeter_abist_khz(32u);
	uint32_t fm_bl = mt6895_fmeter_abist_khz(33u);
	uint32_t fm_b  = mt6895_fmeter_abist_khz(34u);
	uint32_t fm_cci = mt6895_fmeter_abist_khz(35u);
	uint32_t fm_arm = mt6895_fmeter_abist_khz(71u);

	if (apmixed != 0) {
		i2c_apmixed_cached = apmixed;
		p_ll  = cpufreq_read_pll_mhz(apmixed, 0x20cu, &post_ll);
		p_bl  = cpufreq_read_pll_mhz(apmixed, 0x21cu, &post_bl);
		p_b   = cpufreq_read_pll_mhz(apmixed, 0x22cu, &post_b);
		p_dsu = cpufreq_read_pll_mhz(apmixed, 0x23cu, &post_dsu);
	}
	pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
	    "cpu_clk_diag: dcm_off=%d rekick=%u pll(LL=%u/p%u BL=%u/p%u B=%u/p%u DSU=%u/p%u) fmeter(LL=%u BL=%u B=%u CCI=%u ARM=%u kHz)\n",
	    cpu_dcm_mode, cpufreq_rekick_cnt, p_ll, post_ll, p_bl, post_bl, p_b, post_b, p_dsu, post_dsu,
	    fm_ll, fm_bl, fm_b, fm_cci, fm_arm);
	if (apmixed != 0 && pos + 320 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  apmixed: LL=(%08x,%08x,%08x,%08x) BL=(%08x,%08x,%08x,%08x) B=(%08x,%08x,%08x,%08x)\n",
		    cpufreq_rd32(apmixed, 0x208u), cpufreq_rd32(apmixed, 0x20cu),
		    cpufreq_rd32(apmixed, 0x210u), cpufreq_rd32(apmixed, 0x214u),
		    cpufreq_rd32(apmixed, 0x218u), cpufreq_rd32(apmixed, 0x21cu),
		    cpufreq_rd32(apmixed, 0x220u), cpufreq_rd32(apmixed, 0x224u),
		    cpufreq_rd32(apmixed, 0x228u), cpufreq_rd32(apmixed, 0x22cu),
		    cpufreq_rd32(apmixed, 0x230u), cpufreq_rd32(apmixed, 0x234u));
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  fhctl: hp_en=%08x LL=(%08x,%08x,%08x,%08x) BL=(%08x,%08x,%08x,%08x) B=(%08x,%08x,%08x,%08x)\n",
		    cpufreq_rd32(apmixed, 0xe00u),
		    cpufreq_rd32(apmixed, 0xe3cu), cpufreq_rd32(apmixed, 0xe44u),
		    cpufreq_rd32(apmixed, 0xe48u), cpufreq_rd32(apmixed, 0xe4cu),
		    cpufreq_rd32(apmixed, 0xe50u), cpufreq_rd32(apmixed, 0xe58u),
		    cpufreq_rd32(apmixed, 0xe5cu), cpufreq_rd32(apmixed, 0xe60u),
		    cpufreq_rd32(apmixed, 0xe64u), cpufreq_rd32(apmixed, 0xe6cu),
		    cpufreq_rd32(apmixed, 0xe70u), cpufreq_rd32(apmixed, 0xe74u));
	}
	if (csram != 0 && pos + 256 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  csram: d0(en=%x perf=%u hw=%x lat=%x) d1(en=%x perf=%u hw=%x lat=%x) d2(en=%x perf=%u hw=%x lat=%x) cap=%x th=(%x,%x,%x,%x)\n",
		    cpufreq_rd32(csram, 0xc10u + 0x84u), cpufreq_rd32(csram, 0xc10u + 0x88u),
		    cpufreq_rd32(csram, 0xc10u + 0x8cu), cpufreq_rd32(csram, 0xc10u + 0x114u),
		    cpufreq_rd32(csram, 0xd30u + 0x84u), cpufreq_rd32(csram, 0xd30u + 0x88u),
		    cpufreq_rd32(csram, 0xd30u + 0x8cu), cpufreq_rd32(csram, 0xd30u + 0x114u),
		    cpufreq_rd32(csram, 0xe50u + 0x84u), cpufreq_rd32(csram, 0xe50u + 0x88u),
		    cpufreq_rd32(csram, 0xe50u + 0x8cu), cpufreq_rd32(csram, 0xe50u + 0x114u),
		    cpufreq_rd32(csram, 0xc00u + 0xfa0u),
		    cpufreq_rd32(csram, 0xc00u + 0x1208u), cpufreq_rd32(csram, 0xc00u + 0x120cu),
		    cpufreq_rd32(csram, 0xc00u + 0x1210u), cpufreq_rd32(csram, 0xc00u + 0x1214u));
	}
	if (mcu != 0 && pos + 256 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  mcu: div=(%08x,%08x,%08x,bus=%08x) dcm=(biu=%08x adb=%08x/%08x misc=%08x mcu=%08x mp0=%08x/%08x/%08x)\n",
		    cpufreq_rd32(mcu, 0x22a0u), cpufreq_rd32(mcu, 0x22a4u),
		    cpufreq_rd32(mcu, 0x22a8u), cpufreq_rd32(mcu, 0x22e0u),
		    cpufreq_rd32(mcu, 0x2440u), cpufreq_rd32(mcu, 0x2500u),
		    cpufreq_rd32(mcu, 0x2510u), cpufreq_rd32(mcu, 0x2518u),
		    cpufreq_rd32(mcu, 0x25c0u), cpufreq_rd32(mcu, 0x4880u),
		    cpufreq_rd32(mcu, 0x489cu), cpufreq_rd32(mcu, 0x48a0u));
	}
	if (cpu_percore_va != 0 && pos + 420 < sizeof(buf)) {
		static const unsigned pc_ids[4] = { 0u, 4u, 5u, 7u };
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  percore:");
		for (unsigned pi = 0; pi < 4u && pos + 96 < sizeof(buf); pi++) {
			uint32_t pb = pc_ids[pi] * 0x800u;
			pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
			    " c%u(238=%x 240=%x 700=%x 708=%x 710=%x)",
			    pc_ids[pi],
			    cpufreq_rd32(cpu_percore_va, pb + 0x238u),
			    cpufreq_rd32(cpu_percore_va, pb + 0x240u),
			    cpufreq_rd32(cpu_percore_va, pb + 0x700u),
			    cpufreq_rd32(cpu_percore_va, pb + 0x708u),
			    cpufreq_rd32(cpu_percore_va, pb + 0x710u));
		}
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
	}
	if (mcu != 0 && pos + 360 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  mcu_ext: a280=(%x,%x,%x,%x) a290=(%x,%x,%x,%x) a2ac=(%x,%x,%x,%x,%x) c8e0=(%x,%x,%x,%x)\n",
		    cpufreq_rd32(mcu, 0x2280u), cpufreq_rd32(mcu, 0x2284u),
		    cpufreq_rd32(mcu, 0x2288u), cpufreq_rd32(mcu, 0x228cu),
		    cpufreq_rd32(mcu, 0x2290u), cpufreq_rd32(mcu, 0x2294u),
		    cpufreq_rd32(mcu, 0x2298u), cpufreq_rd32(mcu, 0x229cu),
		    cpufreq_rd32(mcu, 0x22acu), cpufreq_rd32(mcu, 0x22b0u),
		    cpufreq_rd32(mcu, 0x22b4u), cpufreq_rd32(mcu, 0x22b8u),
		    cpufreq_rd32(mcu, 0x22bcu),
		    cpufreq_rd32(mcu, 0x48e0u), cpufreq_rd32(mcu, 0x48e4u),
		    cpufreq_rd32(mcu, 0x48e8u), cpufreq_rd32(mcu, 0x48ecu));
	}
	if (cpu_percore_va != 0 && pos + 380 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  c0_7_300:");
		for (unsigned ci = 0u; ci < 8u && pos + 16 < sizeof(buf); ci++) {
			pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " c%u=%x",
			    ci, cpufreq_rd32(cpu_percore_va, ci * 0x800u + 0x300u));
		}
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " smi(qos=%u ostd=%u)\n",
		    smi_qos_saved_cnt, larb_ostd_saved_cnt);
		unsigned diffs = 0u;
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  c4_vs_c7:");
		for (uint32_t off = 0x000u; off < 0x800u && diffs < 12u && pos + 32 < sizeof(buf); off += 4u) {
			if (off == 0x214u || off == 0x21cu || off == 0x224u) continue;
			uint32_t v4 = cpufreq_rd32(cpu_percore_va, 4u * 0x800u + off);
			uint32_t v7 = cpufreq_rd32(cpu_percore_va, 7u * 0x800u + off);
			if (v4 != v7) {
				pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", off, v4, v7);
				diffs++;
			}
		}
		if (diffs == 0u) {
			pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " identical(000..7fc excl counters)");
		}
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
	}
	uint32_t ncpu = processor_avail_count;
	if (ncpu > 8u) ncpu = 8u;
	for (uint32_t c = 0; c < ncpu && pos + 96 < sizeof(buf); c++) {
		if (processor_array[c] == NULL) continue;
		(void)thread_bind(processor_array[c]);
		delay_for_interval(2u, NSEC_PER_MSEC);
		int got_cpu = -1;
		uint32_t mpidr = 0, part = 0, add_mhz = 0, pmu_mhz = 0, pmcr = 0;
		cpu_measure_current_core(&got_cpu, &mpidr, &part, &add_mhz, &pmu_mhz, &pmcr);
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  cpu%u(got=%d mpidr=0x%03x part=0x%03x): add=%uMHz pmu=%uMHz pmcr=0x%x\n",
		    c, got_cpu, mpidr, part, add_mhz, pmu_mhz, pmcr);
		if (got_cpu == (int)c && part == 0xd41u && mpidr == 0x400u) {
			hakios_fb_set_even_split(add_mhz >= 2200u ? 1 : 0);
		}
	}
	(void)thread_bind(PROCESSOR_NULL);
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

static int
cpu_dcm_off_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = cpu_dcm_mode;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err == 0 && req->newptr != USER_ADDR_NULL) {
		if (val < 0) val = 0;
		if (val > 2) val = 2;
		hakios_mt6895_cpu_dcm_apply(val);
	}
	return err;
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_clk_diag, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cpu_clk_diag_sysctl, "A", "MT6895 per-core live add/PMU MHz, ARMPLL, CSRAM, and MCUSYS DCM telemetry");
SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_dcm_off, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cpu_dcm_off_sysctl, "I", "MT6895 MCUSYS DCM override (0=stock, 1=plldiv+stall off, 2=all mcusys dcm off)");

static int cpu_clk_fix_mode;
static bool cpu_clk_fix_saved;
static uint32_t cpu_clk_fix_plldiv_orig[3], cpu_clk_fix_en_orig[3], cpu_clk_fix_perf_orig[3];
static uint32_t cpu_clk_fix_sweep[4];

static void
hakios_mt6895_cpu_clk_fix_apply(int mode)
{
	vm_offset_t mcu = cpu_dcm_ensure_va();
	vm_offset_t csram = (cpufreq_csram_va != 0) ? cpufreq_csram_va : ml_io_map(MT6895_CSRAM_PAGE, MT6895_CSRAM_MAP_SIZE);
	static const uint32_t div_offs[3] = { 0x22a0u, 0x22a4u, 0x22a8u };
	static const uint32_t dom_offs[3] = { 0xc10u, 0xd30u, 0xe50u };
	unsigned i;
	if (mcu == 0 || csram == 0) return;
	cpufreq_csram_va = csram;
	if (!cpu_clk_fix_saved) {
		for (i = 0; i < 3u; i++) {
			cpu_clk_fix_plldiv_orig[i] = cpufreq_rd32(mcu, div_offs[i]);
			cpu_clk_fix_en_orig[i] = cpufreq_rd32(csram, dom_offs[i] + CPUFREQ_ENABLE_OFF);
			cpu_clk_fix_perf_orig[i] = cpufreq_rd32(csram, dom_offs[i] + CPUFREQ_PERF_STATE_OFF);
		}
		cpu_clk_fix_saved = true;
	}
	if (mode <= 0) {
		for (i = 0; i < 3u; i++) {
			cpufreq_wr32(mcu, div_offs[i], cpu_clk_fix_plldiv_orig[i]);
			cpufreq_wr32(csram, dom_offs[i] + CPUFREQ_ENABLE_OFF, cpu_clk_fix_en_orig[i]);
			cpufreq_wr32(csram, dom_offs[i] + CPUFREQ_PERF_STATE_OFF, cpu_clk_fix_perf_orig[i]);
		}
		i2c_spin_us(2000u);
		cpu_clk_fix_mode = 0;
		return;
	}
	if (mode == 1) {
		for (i = 0; i < 3u; i++) cpufreq_wr32(mcu, div_offs[i], cpu_clk_fix_plldiv_orig[i] & ~0x1000u);
		i2c_spin_us(2000u);
	} else if (mode == 2) {
		cpufreq_wr32(csram, dom_offs[0] + CPUFREQ_PERF_STATE_OFF, 5u);
		cpufreq_wr32(csram, dom_offs[1] + CPUFREQ_PERF_STATE_OFF, 5u);
		i2c_spin_us(5000u);
		cpufreq_wr32(csram, dom_offs[0] + CPUFREQ_PERF_STATE_OFF, 0u);
		cpufreq_wr32(csram, dom_offs[1] + CPUFREQ_PERF_STATE_OFF, 0u);
		i2c_spin_us(5000u);
	} else if (mode == 3) {
		cpufreq_wr32(csram, dom_offs[0] + CPUFREQ_ENABLE_OFF, 1u);
		for (i = 0; i < 3u; i++) cpufreq_wr32(csram, dom_offs[i] + CPUFREQ_PERF_STATE_OFF, 5u);
		i2c_spin_us(5000u);
		for (i = 0; i < 3u; i++) {
			cpufreq_wr32(csram, dom_offs[i] + CPUFREQ_PERF_STATE_OFF, 0u);
			cpufreq_wr32(mcu, div_offs[i], cpu_clk_fix_plldiv_orig[i] & ~0x1000u);
		}
		i2c_spin_us(5000u);
	} else if (mode == 4) {
		uint32_t post = 0, mp = 0, pt = 0, am = 0, pm = 0, pc = 0;
		int gc = -1;
		vm_offset_t apm = (i2c_apmixed_cached != 0) ? i2c_apmixed_cached : ml_io_map(MT6895_APMIXED_PHYS, 0x1000u);
		if (processor_array[1] != NULL) { (void)thread_bind(processor_array[1]); delay_for_interval(2u, NSEC_PER_MSEC); }
		cpufreq_wr32(csram, dom_offs[1] + CPUFREQ_PERF_STATE_OFF, 13u);
		i2c_spin_us(5000u);
		cpu_clk_fix_sweep[0] = (apm != 0) ? cpufreq_read_pll_mhz(apm, 0x21cu, &post) : 0u;
		cpu_measure_current_core(&gc, &mp, &pt, &am, &pm, &pc);
		cpu_clk_fix_sweep[1] = am;
		cpufreq_wr32(csram, dom_offs[1] + CPUFREQ_PERF_STATE_OFF, 0u);
		i2c_spin_us(5000u);
		cpu_clk_fix_sweep[2] = (apm != 0) ? cpufreq_read_pll_mhz(apm, 0x21cu, &post) : 0u;
		cpu_measure_current_core(&gc, &mp, &pt, &am, &pm, &pc);
		cpu_clk_fix_sweep[3] = am;
		(void)thread_bind(PROCESSOR_NULL);
	}
	cpu_clk_fix_mode = mode;
}

void
hakios_mt6895_cpufreq_post_smp_kick(void)
{
	hakios_mt6895_cpu_clk_fix_apply(3);
	cpufreq_rekick_cnt++;
	printf("cpufreq: post_smp/guard kick #%u applied (dom0..2 PERF 5->0 + plldiv ~0x1000)\n", cpufreq_rekick_cnt);
}

void
hakios_mt6895_cpufreq_guard_poll(void)
{
	vm_offset_t mcu = cpu_dcm_ensure_va();
	if (mcu == 0) {
		return;
	}
	uint32_t d0 = cpufreq_rd32(mcu, 0x22a0u);
	uint32_t d1 = cpufreq_rd32(mcu, 0x22a4u);
	if (((d0 | d1) & 0x1000u) != 0u) {
		hakios_mt6895_cpufreq_post_smp_kick();
	}
}

static void hakios_mt6895_cpu_clk_fix_quiesce(void)
{
	if (cpu_clk_fix_saved && cpu_clk_fix_mode != 0) hakios_mt6895_cpu_clk_fix_apply(0);
}

static int cpu_clk_fix_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = cpu_clk_fix_mode;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err == 0 && req->newptr != USER_ADDR_NULL) {
		if (val < 0) val = 0;
		if (val > 4) val = 4;
		hakios_mt6895_cpu_clk_fix_apply(val);
	}
	return err;
}

static int cpu_clk_deep_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char buf[3584];
	size_t pos = 0;
	vm_offset_t csram = (cpufreq_csram_va != 0) ? cpufreq_csram_va : ml_io_map(MT6895_CSRAM_PAGE, MT6895_CSRAM_MAP_SIZE);
	vm_offset_t mcu = cpu_dcm_ensure_va();
	unsigned cnt = 0;
	pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "cpu_clk_deep: fix=%d sw(p13=%u/%u p0=%u/%u)\n",
	    cpu_clk_fix_mode, cpu_clk_fix_sweep[0], cpu_clk_fix_sweep[1], cpu_clk_fix_sweep[2], cpu_clk_fix_sweep[3]);
	if (csram != 0 && pos + 512 < sizeof(buf)) {
		cpufreq_csram_va = csram;
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  d1_vs_d2:");
		for (uint32_t o = 0x80u; o < 0x120u && pos + 32 < sizeof(buf); o += 4u) {
			uint32_t v1 = cpufreq_rd32(csram, 0xd30u + o), v2 = cpufreq_rd32(csram, 0xe50u + o);
			if (v1 != v2) { pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", o, v1, v2); cnt++; }
		}
		if (!cnt) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " same");
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n  d0_vs_d2:");
		cnt = 0;
		for (uint32_t o = 0x80u; o < 0x120u && pos + 32 < sizeof(buf); o += 4u) {
			uint32_t v0 = cpufreq_rd32(csram, 0xc10u + o), v2 = cpufreq_rd32(csram, 0xe50u + o);
			if (v0 != v2) { pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", o, v0, v2); cnt++; }
		}
		if (!cnt) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " same");
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n  csram_f70:");
		for (uint32_t o = 0xf70u; o < 0x1000u && pos + 24 < sizeof(buf); o += 4u) {
			uint32_t v = cpufreq_rd32(csram, o);
			if (v) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " %x=%x", o, v);
		}
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
	}
	if (mcu != 0 && pos + 1024 < sizeof(buf)) {
		static const uint32_t ws[4][2] = {{0x2200u,0x2280u},{0x22a0u,0x2300u},{0x2800u,0x2880u},{0x4800u,0x4900u}};
		static const char *wn[4] = {"a200","a2a0","a800","c800"};
		for (unsigned k = 0; k < 4u; k++) {
			pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  %s:", wn[k]);
			for (uint32_t o = ws[k][0]; o < ws[k][1] && pos + 24 < sizeof(buf); o += 4u) {
				uint32_t v = cpufreq_rd32(mcu, o);
				if (v) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " %x=%x", o + 0x8000u, v);
			}
			pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
		}
	}
	return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_clk_deep, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, cpu_clk_deep_sysctl, "A", "MT6895 deep CSRAM diff and MCUSYS scan (RO)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, cpu_clk_fix, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, cpu_clk_fix_sysctl, "I", "MT6895 reversible CPU half-clock probe/fix (0..4)");

/*
 * MT6895 DVFSRC (0x1c00f000) + TOPCKGEN display clock telemetry & single-variable DRAM floor.
 *
 * Verified on xaga hardware (boot-1138):
 *   - 0x1c00f000 is bus-accessible; LK hands off BASIC_CONTROL=0x00000008 (bit0=0, disabled),
 *     LEVEL(0x5f0)=0, SW_REQ(0x018)=0, SW_BW/PEAK/HRT=0, FORCE=0.
 *   - TF-A 0xc2000506 returns ot=0, ft=0, vcore_uv[0..4]=575..750mV, dram_khz[0..8]=800..6400MHz.
 *
 * Modes (opt-in, default 0 = untouched):
 *   dvfsrc=1: strictly read-only TF-A OPP query + TOPCKGEN snapshot (no 0x1c00f000 boot touch).
 *   dvfsrc=2: stock MTK_SIP_DVFSRC_INIT -> RMW ONLY SW_REQ[15:12] = dvfsrc_dram (0..7, default 6
 *             = 5500 MHz; NO manual VCORE, NO FORCE, NO BW blast) -> MTK_SIP_DVFSRC_START ->
 *             bounded idle + actual-gear wait; quiesce RMW-restores ONLY SW_REQ[15:12].
 */
#define MT6895_DVFSRC_PHYS              0x1c00f000ull
#define MT6895_DVFSRC_SIZE              0x1000u
#define DVFSRC_REG_BASIC_CONTROL        0x000u
#define DVFSRC_REG_SW_REQ               0x018u
#define DVFSRC_REG_SW_HRT_BW            0x20cu
#define DVFSRC_REG_LEVEL                0x5f0u

#define MTK_SIP_VCOREFS_CONTROL         0xc2000506ull
#define MTK_SIP_DVFSRC_INIT             0ull
#define MTK_SIP_DVFSRC_START            1ull
#define MTK_SIP_VCOREFS_GET_OPP_TYPE    2ull
#define MTK_SIP_VCOREFS_GET_FW_TYPE     3ull
#define MTK_SIP_VCOREFS_GET_VCORE_UV    4ull
#define MTK_SIP_VCOREFS_GET_DRAM_FREQ   5ull

#define MT6895_DVFSRC_NUM_OPP           27u
#define MT6895_DVFSRC_NUM_VCORE         5u
#define MT6895_DVFSRC_NUM_DRAM          9u

static const struct {
	uint8_t vcore_opp;
	uint8_t dram_opp;
} dvfsrc_opp_mt6895[MT6895_DVFSRC_NUM_OPP] = {
	{ 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, 0 },
	{ 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 },
	{ 1, 2 }, { 2, 2 }, { 3, 2 }, { 4, 2 },
	{ 1, 3 }, { 2, 3 }, { 3, 3 }, { 4, 3 },
	{ 2, 4 }, { 3, 4 }, { 4, 4 },
	{ 3, 5 }, { 4, 5 },
	{ 3, 6 }, { 4, 6 },
	{ 4, 7 },
	{ 4, 8 },
};

static vm_offset_t dvfsrc_base_va;
static bool dvfsrc_voted;
static bool dvfsrc_hrt_voted;
static uint32_t dvfsrc_orig_dram_lvl;
static uint32_t dvfsrc_orig_hrt_bw;
static char dvfsrc_summary[512] = "disabled";

SYSCTL_STRING(_kern_hakios, OID_AUTO, dvfsrc, CTLFLAG_RD | CTLFLAG_LOCKED,
    dvfsrc_summary, sizeof(dvfsrc_summary),
    "MT6895 DVFSRC OPP table and TOPCKGEN display clock status");

static void
dvfsrc_smc(uint64_t sub, uint64_t a2, uint64_t a3, uint64_t *r0, uint64_t *r1)
{
	register uint64_t x0 __asm__("x0") = MTK_SIP_VCOREFS_CONTROL;
	register uint64_t x1 __asm__("x1") = sub;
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
	if (r0 != NULL) {
		*r0 = x0;
	}
	if (r1 != NULL) {
		*r1 = x1;
	}
}

static int
dvfsrc_decode_opp_checked(uint32_t lvl_reg)
{
	uint32_t raw = lvl_reg & 0x3fu;

	if (raw >= MT6895_DVFSRC_NUM_OPP) {
		return -1;
	}
	return (int)((MT6895_DVFSRC_NUM_OPP - 1u) - raw);
}

static void
hakios_mt6895_dvfsrc_setup(int mode, unsigned target_dram, unsigned target_hrt)
{
	uint64_t r0 = 0, r1 = 0;
	int64_t ot_rc = -1, ft_rc = -1;
	uint64_t opp_type = 0, fw_type = 0;
	uint32_t vcore_uv[MT6895_DVFSRC_NUM_VCORE] = { 0 };
	uint32_t dram_khz[MT6895_DVFSRC_NUM_DRAM] = { 0 };
	uint32_t clk_cfg1 = 0u, clk_cfg2 = 0u;
	unsigned i;

	dvfsrc_smc(MTK_SIP_VCOREFS_GET_OPP_TYPE, 0, 0, &r0, &r1);
	ot_rc = (int64_t)r0;
	if (r0 == 0) {
		opp_type = r1;
	}
	dvfsrc_smc(MTK_SIP_VCOREFS_GET_FW_TYPE, 0, 0, &r0, &r1);
	ft_rc = (int64_t)r0;
	if (r0 == 0) {
		fw_type = r1;
	}
	for (i = 0; i < MT6895_DVFSRC_NUM_VCORE; i++) {
		dvfsrc_smc(MTK_SIP_VCOREFS_GET_VCORE_UV, i, 0, &r0, &r1);
		if (r0 == 0 && r1 <= 0xffffffffull) {
			vcore_uv[i] = (uint32_t)r1;
		}
	}
	for (i = 0; i < MT6895_DVFSRC_NUM_DRAM; i++) {
		dvfsrc_smc(MTK_SIP_VCOREFS_GET_DRAM_FREQ, i, 0, &r0, &r1);
		if (r0 == 0 && r1 <= 0xffffffffull) {
			dram_khz[i] = (uint32_t)r1;
		}
	}

	if (i2c_topckgen_cached == 0) {
		i2c_topckgen_cached = ml_io_map(MT6895_TOPCKGEN_PHYS, 0x1000u);
	}
	if (i2c_topckgen_cached != 0) {
		clk_cfg1 = cpufreq_rd32(i2c_topckgen_cached, 0x020u);
		clk_cfg2 = cpufreq_rd32(i2c_topckgen_cached, 0x030u);
	}

	printf("dvfsrc: [mode=%d target_dram=%u] ot=%llu(rc=%lld) ft=%llu(rc=%lld) topckgen cfg1=%08x(disp0=%u disp1=%u) cfg2=%08x(mminfra=%u)\n",
	    mode, target_dram, (unsigned long long)opp_type, (long long)ot_rc,
	    (unsigned long long)fw_type, (long long)ft_rc,
	    clk_cfg1, clk_cfg1 & 0xfu, (clk_cfg1 >> 8) & 0xfu,
	    clk_cfg2, clk_cfg2 & 0xfu);
	printf("dvfsrc: vcore_uv[0..4]=%u,%u,%u,%u,%u dram_khz[0..8]=%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
	    vcore_uv[0], vcore_uv[1], vcore_uv[2], vcore_uv[3], vcore_uv[4],
	    dram_khz[0], dram_khz[1], dram_khz[2], dram_khz[3], dram_khz[4],
	    dram_khz[5], dram_khz[6], dram_khz[7], dram_khz[8]);

	if (mode == 1) {
		snprintf(dvfsrc_summary, sizeof(dvfsrc_summary),
		    "ro mode=1 ot=%llu(rc=%lld) ft=%llu(rc=%lld) cfg1=%08x(d0=%u,d1=%u) cfg2=%08x(mm=%u) v=%u,%u,%u,%u,%u d=%u,%u,%u,%u,%u,%u,%u,%u,%u",
		    (unsigned long long)opp_type, (long long)ot_rc,
		    (unsigned long long)fw_type, (long long)ft_rc,
		    clk_cfg1, clk_cfg1 & 0xfu, (clk_cfg1 >> 8) & 0xfu,
		    clk_cfg2, clk_cfg2 & 0xfu,
		    vcore_uv[0], vcore_uv[1], vcore_uv[2], vcore_uv[3], vcore_uv[4],
		    dram_khz[0], dram_khz[1], dram_khz[2], dram_khz[3], dram_khz[4],
		    dram_khz[5], dram_khz[6], dram_khz[7], dram_khz[8]);
		return;
	}

	/* mode >= 2: single-variable stock INIT + SW_REQ[15:12] DRAM floor + START (no VCORE/FORCE/BW writes). */
	if (target_dram >= MT6895_DVFSRC_NUM_DRAM - 1u) {
		target_dram = MT6895_DVFSRC_NUM_DRAM - 2u; /* clamp <= 7 (6400 MHz); gear 7 == gear 8 */
	}
	if (dram_khz[target_dram] == 0u) {
		printf("dvfsrc: refusing vote: dram_khz[%u] == 0\n", target_dram);
		snprintf(dvfsrc_summary, sizeof(dvfsrc_summary), "refused_zero_freq target_dram=%u", target_dram);
		return;
	}
	if (dvfsrc_base_va == 0) {
		dvfsrc_base_va = ml_io_map(MT6895_DVFSRC_PHYS, MT6895_DVFSRC_SIZE);
	}
	if (dvfsrc_base_va == 0) {
		printf("dvfsrc: failed to map 0x%llx\n", (unsigned long long)MT6895_DVFSRC_PHYS);
		snprintf(dvfsrc_summary, sizeof(dvfsrc_summary), "map_failed");
		return;
	}

	{
		uint32_t b_basic, b_req, b_lvl;
		uint64_t init_r0 = 0, init_r1 = 0, start_r0 = 0, start_r1 = 0;
		uint32_t init_basic, init_req, init_lvl;
		uint32_t new_req, a_basic, a_req, a_lvl;
		int a_opp = -1;
		unsigned a_v = 0u, a_d = 0u;
		unsigned idle_us = 0u, opp_us = 0u;
		bool reached = false;

		b_basic = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_BASIC_CONTROL);
		b_req   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_REQ);
		b_lvl   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
		printf("dvfsrc: BEFORE basic=%08x req=%08x lvl=%08x\n", b_basic, b_req, b_lvl);

		/* Exact stock mtk-dvfsrc.ko (.text+0xca4): MTK_SIP_DVFSRC_INIT(0, 0) */
		dvfsrc_smc(MTK_SIP_DVFSRC_INIT, 0, 0, &init_r0, &init_r1);
		init_basic = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_BASIC_CONTROL);
		init_req   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_REQ);
		init_lvl   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
		printf("dvfsrc: POST_INIT r0=%lld dt=%llu basic=%08x req=%08x lvl=%08x\n",
		    (long long)init_r0, (unsigned long long)init_r1, init_basic, init_req, init_lvl);
		if (init_r0 != 0) {
			snprintf(dvfsrc_summary, sizeof(dvfsrc_summary),
			    "init_fail r0=%lld basic=%08x lvl=%08x", (long long)init_r0, init_basic, init_lvl);
			return;
		}

		/* Save only our SW_REQ[15:12] DRAM field for clean RMW restore on quiesce. */
		dvfsrc_orig_dram_lvl = (init_req >> 12) & 0xfu;
		if (target_dram < dvfsrc_orig_dram_lvl) {
			target_dram = dvfsrc_orig_dram_lvl;
		}
		new_req = (init_req & ~0xf000u) | ((target_dram & 0xfu) << 12);
		cpufreq_wr32(dvfsrc_base_va, DVFSRC_REG_SW_REQ, new_req);
		dvfsrc_voted = true;

		if (target_hrt > 0u) {
			uint32_t cur_hrt = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_HRT_BW);
			int fb_hz_arg = 60;

			/* Scale display HRT bandwidth floor for 120/144 Hz dual-pipe OVL4/OVL6 scanout
			 * (288 * 30 MB/s = 8640 MB/s vs 60 Hz's 113 = 3390 MB/s) to prevent RDMA0 FIFO
			 * drain (r0ff_min -> 0x1) under concurrent GPU + display load. Cleanly restored
			 * via dvfsrc_orig_hrt_bw in hakios_mt6895_dvfsrc_quiesce(). */
			(void)PE_parse_boot_argn("fb_hz", &fb_hz_arg, sizeof(fb_hz_arg));
			if (fb_hz_arg >= 120 && target_hrt < 288u) {
				target_hrt = 288u;
			}
			if (target_hrt > 0x3ffu) {
				target_hrt = 0x3ffu;
			}
			dvfsrc_orig_hrt_bw = cur_hrt;
			if (target_hrt > cur_hrt) {
				cpufreq_wr32(dvfsrc_base_va, DVFSRC_REG_SW_HRT_BW, target_hrt);
				dvfsrc_hrt_voted = true;
			}
		}

		/*
		 * BL31 INIT (0x4822541c) sets SW_BW_6 (0x1c00f200) = 0x3ff as a boot lock
		 * pinning OPP 26 (6400 MHz / 750 mV), and skips re-locking when BASIC_CONTROL.bit0
		 * is already 1 on Android warm handoff. BL31 START (0x48225a74) permanently clears
		 * 0x1c00f200 = 0 (one-shot until cold reset), which would make dvfsrc_quiesce()
		 * drop DRAM to 800 MHz / 550 mV while 144 Hz dual-layer OVL + mtkloader + early
		 * Android boot are still running. Keep the boot lock armed when target_dram >= 7
		 * (already 6400 MHz) so stock Android's mtk_dvfsrc_start releases it at late_initcall.
		 */
		if ((mode == 2 && target_dram < 7u) || mode >= 3) {
			dvfsrc_smc(MTK_SIP_DVFSRC_START, 0, 0, &start_r0, &start_r1);
		} else {
			start_r0 = 0;
		}

		/* Bounded wait per stock + Sol audit: >=2T -> idle (bit16=0) -> >=2T -> actual dram_opp >= target. */
		i2c_spin_us(10u);
		for (i = 0; i < 200u; i++) {
			a_lvl = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
			if (((a_lvl >> 16) & 1u) == 0u) {
				break;
			}
			i2c_spin_us(10u);
			idle_us += 10u;
		}
		i2c_spin_us(10u);
		for (i = 0; i < 200u; i++) {
			a_lvl = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
			a_opp = dvfsrc_decode_opp_checked(a_lvl);
			if (((a_lvl >> 16) & 1u) == 0u && a_opp >= 0 &&
			    dvfsrc_opp_mt6895[a_opp].dram_opp >= target_dram) {
				reached = true;
				break;
			}
			i2c_spin_us(10u);
			opp_us += 10u;
		}

		a_basic = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_BASIC_CONTROL);
		a_req   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_REQ);
		a_lvl   = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
		a_opp   = dvfsrc_decode_opp_checked(a_lvl);
		if (a_opp >= 0) {
			a_v = dvfsrc_opp_mt6895[a_opp].vcore_opp;
			a_d = dvfsrc_opp_mt6895[a_opp].dram_opp;
		}

		printf("dvfsrc: AFTER mode=%d start_r0=%lld boot_lock=%u bw6=%u target_d=%u(%ukHz) hrt=%u reached=%u idle=%uus opp=%uus | basic=%08x req=%08x hrt_reg=%u lvl=%08x (opp=%d v=%u[%uuV] d=%u[%ukHz] busy=%u)\n",
		    mode, (long long)start_r0,
		    ((mode == 2 && target_dram >= 7u) ? 1u : 0u),
		    cpufreq_rd32(dvfsrc_base_va, 0x200u),
		    target_dram, dram_khz[target_dram], target_hrt,
		    reached ? 1u : 0u, idle_us, opp_us,
		    a_basic, a_req, cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_HRT_BW),
		    a_lvl, a_opp, a_v, vcore_uv[a_v], a_d, dram_khz[a_d],
		    (a_lvl >> 16) & 1u);

		snprintf(dvfsrc_summary, sizeof(dvfsrc_summary),
		    "ok mode=%d dt=%llu target_d=%u(%ukHz) reached=%u basic=%08x->%08x req=%08x->%08x lvl=%08x->%08x opp=%d(%ukHz/%uuV) idle=%uus opp=%uus",
		    mode, (unsigned long long)init_r1, target_dram, dram_khz[target_dram],
		    reached ? 1u : 0u, b_basic, a_basic, b_req, a_req, b_lvl, a_lvl,
		    a_opp, dram_khz[a_d], vcore_uv[a_v], idle_us, opp_us);
	}
}

static void
hakios_mt6895_dvfsrc_quiesce(void)
{
	uint32_t cur_req, rest_req;
	unsigned i;

	if (!dvfsrc_voted || dvfsrc_base_va == 0) {
		return;
	}
	/* RMW-restore ONLY our SW_REQ[15:12] field, preserving all other live request bits. */
	cur_req = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_SW_REQ);
	rest_req = (cur_req & ~0xf000u) | ((dvfsrc_orig_dram_lvl & 0xfu) << 12);
	cpufreq_wr32(dvfsrc_base_va, DVFSRC_REG_SW_REQ, rest_req);
	if (dvfsrc_hrt_voted) {
		cpufreq_wr32(dvfsrc_base_va, DVFSRC_REG_SW_HRT_BW, dvfsrc_orig_hrt_bw);
		dvfsrc_hrt_voted = false;
	}
	i2c_spin_us(10u);
	for (i = 0; i < 200u; i++) {
		if (((cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL) >> 16) & 1u) == 0u) {
			break;
		}
		i2c_spin_us(10u);
	}
	dvfsrc_voted = false;
}

/*
 * MT6895 display SMI QoS init (opt-in smi_qos=1/2, default 0 = untouched).
 *
 * Verified live on boot-1142 against stock mtk-smi.ko (sol-smi-ovl-audit.md §2.1-2.2):
 *   LK leaves SMI_DISP_COMM/MDP_COMM/SUB0/SUB1/LARB0/LARB20 at raw reset defaults:
 *   M4U_TH=0x06080608 (stock 0x0e100e10), FIFO_TH=0x05070507 (stock 0x0506090a),
 *   DCM=0x4ff (stock 0x4f1), SUB PREULTRA_MASK1=0x7147 (stock 0x2105),
 *   LARB CMD_THRT=0x370246 (stock 0x370256).
 *
 * Precondition gates (all checked BEFORE touching any SMI register):
 *   - SPM_PWR_STATUS (0x1c001f34) & 2ND (0x1c001f38): bits 25(DISP), 26(DISP1), 27(MM_INFRA) == 1
 *   - MMSYS0/1_CG1 (0x14000110 / 0x14400110): bit 20 (smi_common) == 0 (clock ON)
 *   - MMINFRA_CG0 (0x1e800100): bit 2 (mminfra_smi) == 0 (clock ON)
 * Never touches BUS_SEL (0x220), NON_SEC_CON (0x380+), or base+0; quiesce restores every written word.
 */
#define SMI_QOS_MAX_SAVED               32u

struct smi_qos_saved_reg {
	vm_offset_t va;
	uint32_t    off;
	uint32_t    orig;
};

static struct smi_qos_saved_reg smi_qos_saved[SMI_QOS_MAX_SAVED];
static unsigned smi_qos_saved_cnt;

static void
smi_qos_write_saved(vm_offset_t va, uint32_t off, uint32_t val)
{
	uint32_t orig = cpufreq_rd32(va, off);

	if (smi_qos_saved_cnt < SMI_QOS_MAX_SAVED) {
		smi_qos_saved[smi_qos_saved_cnt].va = va;
		smi_qos_saved[smi_qos_saved_cnt].off = off;
		smi_qos_saved[smi_qos_saved_cnt].orig = orig;
		smi_qos_saved_cnt++;
	}
	cpufreq_wr32(va, off, val);
}

static void
hakios_mt6895_smi_qos_setup(int mode)
{
	vm_offset_t spm, mm0, mm1, mminfra;
	vm_offset_t disp_comm, mdp_comm, sub0, sub1, larb0, larb20;
	uint32_t pwr1, pwr2, cg_mm0, cg_mm1, cg_mmi;
	static const struct {
		uint32_t off;
		uint32_t val;
	} comm_tbl[] = {
		{ 0x100u, 0x0000000bu }, /* SMI_L1LEN */
		{ 0x234u, 0x0e100e10u }, /* SMI_M4U_TH */
		{ 0x238u, 0x0506090au }, /* SMI_FIFO_TH1 */
		{ 0x23cu, 0x0506090au }, /* SMI_FIFO_TH2 */
		{ 0x300u, 0x000004f1u }, /* SMI_DCM */
		{ 0x444u, 0x00000001u }, /* SMI_DUMMY */
	};
	static const struct {
		uint32_t off;
		uint32_t val;
	} sub_tbl[] = {
		{ 0x100u, 0x0000000au }, /* SMI_L1LEN */
		{ 0x244u, 0x00002105u }, /* SMI_PREULTRA_MASK1 */
		{ 0x300u, 0x000004f1u }, /* SMI_DCM */
		{ 0x444u, 0x00000001u }, /* SMI_DUMMY */
	};
	static const struct {
		uint32_t off;
		uint32_t val;
	} larb_tbl[] = {
		{ 0x024u, 0x00370256u }, /* SMI_LARB_CMD_THRT_CON */
		{ 0x524u, 0x00370256u }, /* internal CMD_THRT_CON */
		{ 0x040u, 0x00000001u }, /* SMI_LARB_SW_FLAG */
	};
	unsigned i;

	spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		printf("smi_qos: failed to map SPM; aborting\n");
		return;
	}
	i2c_spm_cached = spm;
	pwr1 = cpufreq_rd32(spm, 0xf34u);
	pwr2 = cpufreq_rd32(spm, 0xf38u);
	if ((pwr1 & 0x0e000000u) != 0x0e000000u || (pwr2 & 0x0e000000u) != 0x0e000000u) {
		printf("smi_qos: SPM power gate not ready (f34=%08x f38=%08x); aborting\n", pwr1, pwr2);
		return;
	}

	mm0 = ml_io_map(0x14000000ull, 0x1000u);
	mm1 = ml_io_map(0x14400000ull, 0x1000u);
	mminfra = ml_io_map(0x1e800000ull, 0x1000u);
	if (mm0 == 0 || mm1 == 0 || mminfra == 0) {
		printf("smi_qos: failed to map CG regs; aborting\n");
		return;
	}
	cg_mm0 = cpufreq_rd32(mm0, 0x110u);
	cg_mm1 = cpufreq_rd32(mm1, 0x110u);
	cg_mmi = cpufreq_rd32(mminfra, 0x100u);
	if ((cg_mm0 & (1u << 20)) != 0u || (cg_mm1 & (1u << 20)) != 0u || (cg_mmi & (1u << 2)) != 0u) {
		printf("smi_qos: CG not ready (mm0=%08x mm1=%08x mmi=%08x); aborting\n",
		    cg_mm0, cg_mm1, cg_mmi);
		return;
	}

	disp_comm = ml_io_map(0x1e801000ull, 0x1000u);
	mdp_comm  = ml_io_map(0x1e80f000ull, 0x1000u);
	sub0      = ml_io_map(0x14023000ull, 0x1000u);
	sub1      = ml_io_map(0x14423000ull, 0x1000u);
	larb0     = ml_io_map(0x14021000ull, 0x1000u);
	larb20    = ml_io_map(0x14421000ull, 0x1000u);
	if (disp_comm == 0 || mdp_comm == 0 || sub0 == 0 || sub1 == 0 || larb0 == 0 || larb20 == 0) {
		printf("smi_qos: failed to map SMI blocks; aborting\n");
		return;
	}

	smi_qos_saved_cnt = 0u;
	for (i = 0; i < sizeof(comm_tbl) / sizeof(comm_tbl[0]); i++) {
		smi_qos_write_saved(disp_comm, comm_tbl[i].off, comm_tbl[i].val);
		smi_qos_write_saved(mdp_comm,  comm_tbl[i].off, comm_tbl[i].val);
	}
	for (i = 0; i < sizeof(sub_tbl) / sizeof(sub_tbl[0]); i++) {
		smi_qos_write_saved(sub0, sub_tbl[i].off, sub_tbl[i].val);
		smi_qos_write_saved(sub1, sub_tbl[i].off, sub_tbl[i].val);
	}
	for (i = 0; i < sizeof(larb_tbl) / sizeof(larb_tbl[0]); i++) {
		smi_qos_write_saved(larb0,  larb_tbl[i].off, larb_tbl[i].val);
		smi_qos_write_saved(larb20, larb_tbl[i].off, larb_tbl[i].val);
	}

	/* Optional mode>=2: also set stock display HRT L1ARB on DISP port0 (0x104) & MDP port1 (0x108). */
	if (mode >= 2) {
		smi_qos_write_saved(disp_comm, 0x104u, 0x00001fffu);
		smi_qos_write_saved(mdp_comm,  0x108u, 0x00001fffu);
	}

	printf("smi_qos: mode=%d applied %u regs | disp(100=%x 234=%08x 238=%08x 300=%x) sub0(244=%x) larb0(024=%08x)\n",
	    mode, smi_qos_saved_cnt,
	    cpufreq_rd32(disp_comm, 0x100u), cpufreq_rd32(disp_comm, 0x234u),
	    cpufreq_rd32(disp_comm, 0x238u), cpufreq_rd32(disp_comm, 0x300u),
	    cpufreq_rd32(sub0, 0x244u), cpufreq_rd32(larb0, 0x024u));
}

static void
hakios_mt6895_smi_qos_quiesce(void)
{
	while (smi_qos_saved_cnt > 0u) {
		smi_qos_saved_cnt--;
		cpufreq_wr32(smi_qos_saved[smi_qos_saved_cnt].va,
		    smi_qos_saved[smi_qos_saved_cnt].off,
		    smi_qos_saved[smi_qos_saved_cnt].orig);
	}
}

/*
 * MT6895 MMSYS0/1 stock SODI policy (opt-in mmsys_sodi=1, default 0 = untouched).
 * Per Sol R16 Audit #4 §1.3 (mt6895_mtk_sodi_config CPU branch 0x89c90..0x89d5c):
 *   - Guards: SPM f34/f38 bits 25..27 == 1, MMSYS0/1 0xf0 & 0x3c3c == 0,
 *     MMSYS0 0xf8 == 0xdf, MMSYS1 0xf8 == 0xff, and baseline 0xf4 == 0x3f3ff000 / 0x400 == 0.
 *   - Writes in exact stock order: mm0+0xf4=0xf500 -> mm0+0x400=0x7 -> mm1+0xf4=0xf500 -> mm1+0x400=0x7
 *     with per-word dirty_mask and readback verification (aborts & rolls back on mismatch).
 *   - Quiesce restores dirty_mask words in exact reverse order while clocks & DVFSRC remain held.
 */
static struct smi_qos_saved_reg mmsys_sodi_saved[4];
static uint32_t mmsys_sodi_dirty_mask;

static void
hakios_mt6895_mmsys_sodi_quiesce(void)
{
	int idx;

	for (idx = 3; idx >= 0; idx--) {
		if ((mmsys_sodi_dirty_mask & (1u << idx)) != 0u && mmsys_sodi_saved[idx].va != 0) {
			cpufreq_wr32(mmsys_sodi_saved[idx].va,
			    mmsys_sodi_saved[idx].off,
			    mmsys_sodi_saved[idx].orig);
			(void)cpufreq_rd32(mmsys_sodi_saved[idx].va, mmsys_sodi_saved[idx].off);
		}
	}
	mmsys_sodi_dirty_mask = 0u;
}

static void
hakios_mt6895_mmsys_sodi_setup(int mode)
{
	vm_offset_t spm, mm0, mm1;
	uint32_t pwr1, pwr2, mm0_f0, mm1_f0, mm0_f8, mm1_f8;
	uint32_t orig[4], targets[4] = { 0x0000f500u, 0x00000007u, 0x0000f500u, 0x00000007u };
	uint32_t expected_orig[4] = { 0x3f3ff000u, 0x00000000u, 0x3f3ff000u, 0x00000000u };
	uint32_t offs[4] = { 0x0f4u, 0x400u, 0x0f4u, 0x400u };
	vm_offset_t vas[4];
	unsigned i;

	if (mode <= 0) {
		return;
	}

	spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		printf("mmsys_sodi: failed to map SPM; aborting\n");
		return;
	}
	i2c_spm_cached = spm;
	pwr1 = cpufreq_rd32(spm, 0xf34u);
	pwr2 = cpufreq_rd32(spm, 0xf38u);
	if ((pwr1 & 0x0e000000u) != 0x0e000000u || (pwr2 & 0x0e000000u) != 0x0e000000u) {
		printf("mmsys_sodi: SPM power gate not ready (f34=%08x f38=%08x); aborting\n", pwr1, pwr2);
		return;
	}

	mm0 = ml_io_map(0x14000000ull, 0x1000u);
	mm1 = ml_io_map(0x14400000ull, 0x1000u);
	if (mm0 == 0 || mm1 == 0) {
		printf("mmsys_sodi: failed to map MMSYS0/1; aborting\n");
		return;
	}

	mm0_f0 = cpufreq_rd32(mm0, 0x0f0u);
	mm1_f0 = cpufreq_rd32(mm1, 0x0f0u);
	mm0_f8 = cpufreq_rd32(mm0, 0x0f8u);
	mm1_f8 = cpufreq_rd32(mm1, 0x0f8u);
	if ((mm0_f0 & 0x3c3cu) != 0u || (mm1_f0 & 0x3c3cu) != 0u || mm0_f8 != 0xdfu || mm1_f8 != 0xffu) {
		printf("mmsys_sodi: guard mismatch (f0=%08x/%08x f8=%08x/%08x); aborting\n",
		    mm0_f0, mm1_f0, mm0_f8, mm1_f8);
		return;
	}

	vas[0] = mm0;
	vas[1] = mm0;
	vas[2] = mm1;
	vas[3] = mm1;
	for (i = 0; i < 4u; i++) {
		orig[i] = cpufreq_rd32(vas[i], offs[i]);
		if (orig[i] != expected_orig[i]) {
			printf("mmsys_sodi: baseline mismatch idx=%u off=0x%x got=%08x exp=%08x; aborting\n",
			    i, offs[i], orig[i], expected_orig[i]);
			return;
		}
	}

	mmsys_sodi_dirty_mask = 0u;
	for (i = 0; i < 4u; i++) {
		uint32_t rb;

		mmsys_sodi_saved[i].va = vas[i];
		mmsys_sodi_saved[i].off = offs[i];
		mmsys_sodi_saved[i].orig = orig[i];
		cpufreq_wr32(vas[i], offs[i], targets[i]);
		mmsys_sodi_dirty_mask |= (1u << i);
		rb = cpufreq_rd32(vas[i], offs[i]);
		if (rb != targets[i]) {
			printf("mmsys_sodi: readback mismatch idx=%u off=0x%x got=%08x exp=%08x; rolling back\n",
			    i, offs[i], rb, targets[i]);
			hakios_mt6895_mmsys_sodi_quiesce();
			return;
		}
	}

	printf("mmsys_sodi: mode=%d applied 4 words (mask=0x%x) | mm0(f4=%08x 400=%x) mm1(f4=%08x 400=%x)\n",
	    mode, mmsys_sodi_dirty_mask,
	    cpufreq_rd32(mm0, 0x0f4u), cpufreq_rd32(mm0, 0x400u),
	    cpufreq_rd32(mm1, 0x0f4u), cpufreq_rd32(mm1, 0x400u));
}

/*
 * MT6895 SMI LARB0/20 stock OSTDL init (opt-in larb_ostd=1[p7/9] or 2[all 16], default 0 = untouched).
 * Per Sol R16 Audit #4 §2 (mtk_smi_larb_bw_set +0x900 full-word STR, independent of mmsys_sodi).
 */
#define LARB_OSTD_MAX_SAVED             32u
static struct smi_qos_saved_reg larb_ostd_saved[LARB_OSTD_MAX_SAVED];
static unsigned larb_ostd_saved_cnt;

static void
hakios_mt6895_larb_ostd_quiesce(void)
{
	while (larb_ostd_saved_cnt > 0u) {
		larb_ostd_saved_cnt--;
		cpufreq_wr32(larb_ostd_saved[larb_ostd_saved_cnt].va,
		    larb_ostd_saved[larb_ostd_saved_cnt].off,
		    larb_ostd_saved[larb_ostd_saved_cnt].orig);
		(void)cpufreq_rd32(larb_ostd_saved[larb_ostd_saved_cnt].va,
		    larb_ostd_saved[larb_ostd_saved_cnt].off);
	}
}

static void
larb_ostd_write_saved(vm_offset_t va, uint32_t off, uint32_t val)
{
	uint32_t orig = cpufreq_rd32(va, off);

	if (larb_ostd_saved_cnt < LARB_OSTD_MAX_SAVED) {
		larb_ostd_saved[larb_ostd_saved_cnt].va = va;
		larb_ostd_saved[larb_ostd_saved_cnt].off = off;
		larb_ostd_saved[larb_ostd_saved_cnt].orig = orig;
		larb_ostd_saved_cnt++;
	}
	cpufreq_wr32(va, off, val);
}

static void
hakios_mt6895_larb_ostd_setup(int mode)
{
	vm_offset_t spm, mm0, mm1, mminfra, larb0, larb20;
	uint32_t pwr1, pwr2, cg_mm0, cg_mm1, cg_mmi;
	static const uint32_t stock_ostd[16] = {
		2u, 6u, 6u, 4u, 4u, 2u, 2u, 64u,
		38u, 38u, 32u, 32u, 14u, 14u, 7u, 1u
	};
	unsigned p;

	if (mode <= 0) {
		return;
	}

	spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		printf("larb_ostd: failed to map SPM; aborting\n");
		return;
	}
	i2c_spm_cached = spm;
	pwr1 = cpufreq_rd32(spm, 0xf34u);
	pwr2 = cpufreq_rd32(spm, 0xf38u);
	if ((pwr1 & 0x0e000000u) != 0x0e000000u || (pwr2 & 0x0e000000u) != 0x0e000000u) {
		printf("larb_ostd: SPM power gate not ready (f34=%08x f38=%08x); aborting\n", pwr1, pwr2);
		return;
	}

	mm0 = ml_io_map(0x14000000ull, 0x1000u);
	mm1 = ml_io_map(0x14400000ull, 0x1000u);
	mminfra = ml_io_map(0x1e800000ull, 0x1000u);
	if (mm0 == 0 || mm1 == 0 || mminfra == 0) {
		printf("larb_ostd: failed to map CG regs; aborting\n");
		return;
	}
	cg_mm0 = cpufreq_rd32(mm0, 0x110u);
	cg_mm1 = cpufreq_rd32(mm1, 0x110u);
	cg_mmi = cpufreq_rd32(mminfra, 0x100u);
	if ((cg_mm0 & (1u << 20)) != 0u || (cg_mm1 & (1u << 20)) != 0u || (cg_mmi & (1u << 2)) != 0u) {
		printf("larb_ostd: CG not ready (mm0=%08x mm1=%08x mmi=%08x); aborting\n",
		    cg_mm0, cg_mm1, cg_mmi);
		return;
	}

	larb0  = ml_io_map(0x14021000ull, 0x1000u);
	larb20 = ml_io_map(0x14421000ull, 0x1000u);
	if (larb0 == 0 || larb20 == 0) {
		printf("larb_ostd: failed to map LARB0/20; aborting\n");
		return;
	}

	larb_ostd_saved_cnt = 0u;
	if (mode == 1) {
		/* Minimal OVL display ports 7 (OVL0/1) & 9 (OVL4/6) only. */
		larb_ostd_write_saved(larb0,  0x21cu, stock_ostd[7]);
		larb_ostd_write_saved(larb0,  0x224u, stock_ostd[9]);
		larb_ostd_write_saved(larb20, 0x21cu, stock_ostd[7]);
		larb_ostd_write_saved(larb20, 0x224u, stock_ostd[9]);
	} else {
		/* Full 16-port stock OSTDL table on both LARB0 & LARB20 (32 saved words). */
		for (p = 0; p < 16u; p++) {
			uint32_t off = 0x200u + (p << 2);
			larb_ostd_write_saved(larb0,  off, stock_ostd[p]);
			larb_ostd_write_saved(larb20, off, stock_ostd[p]);
		}
	}

	printf("larb_ostd: mode=%d applied %u regs | larb0(p7=%x p9=%x) larb20(p7=%x p9=%x)\n",
	    mode, larb_ostd_saved_cnt,
	    cpufreq_rd32(larb0, 0x21cu), cpufreq_rd32(larb0, 0x224u),
	    cpufreq_rd32(larb20, 0x21cu), cpufreq_rd32(larb20, 0x224u));
}

/*
 * Helper: verify both RDMA0 & RDMA2 output line counters (+0x12c) advance over ~15 ms (IRQs enabled).
 */
static bool
ovl_proto_check_rdma_progress(vm_offset_t rdma0, vm_offset_t rdma2,
    uint32_t *y0_start, uint32_t *y0_end, uint32_t *y2_start, uint32_t *y2_end)
{
	uint32_t s0 = cpufreq_rd32(rdma0, 0x12cu);
	uint32_t s2 = cpufreq_rd32(rdma2, 0x12cu);
	uint32_t e0 = s0, e2 = s2;
	bool m0 = false, m2 = false;
	unsigned step;

	for (step = 0; step < 30u; step++) {
		i2c_spin_us(500u);
		e0 = cpufreq_rd32(rdma0, 0x12cu);
		e2 = cpufreq_rd32(rdma2, 0x12cu);
		if (e0 != s0) {
			m0 = true;
		}
		if (e2 != s2) {
			m2 = true;
		}
		if (m0 && m2) {
			break;
		}
	}
	if (y0_start != NULL) { *y0_start = s0; }
	if (y0_end   != NULL) { *y0_end   = e0; }
	if (y2_start != NULL) { *y2_start = s2; }
	if (y2_end   != NULL) { *y2_end   = e2; }
	return m0 && m2;
}

/*
 * Candidate D (Sol R16 Audit #6 §1): OVL0/1/4/6 +0x208 = 0xffffffff (stock mtk_ovl_start).
 * Always performs a short-pulse (~20 ms) verify + restore check BEFORE optional long hold (mode==2).
 * Never touches MUTEX REQ; restores OVL6 -> OVL4 -> OVL1 -> OVL0 before SMI/DVFS quiesce on return.
 */
static vm_offset_t ovl_208_va[4];   /* OVL0, OVL1, OVL4, OVL6 */
static uint32_t    ovl_208_orig[4];
static uint32_t    ovl_208_dirty_mask;

static void
hakios_mt6895_ovl_208_quiesce(void)
{
	int idx;

	for (idx = 3; idx >= 0; idx--) {
		if ((ovl_208_dirty_mask & (1u << idx)) != 0u && ovl_208_va[idx] != 0) {
			*(volatile uint32_t *)(ovl_208_va[idx] + 0x208u) = ovl_208_orig[idx];
			__builtin_arm_dsb(0xf);
			(void)*(volatile uint32_t *)(ovl_208_va[idx] + 0x208u);
		}
	}
	ovl_208_dirty_mask = 0u;
}

static void
ovl_208_apply_4stores(void)
{
	boolean_t irq_state;
	unsigned i;

	irq_state = ml_set_interrupts_enabled(FALSE);
	__builtin_arm_dsb(0xf);
	for (i = 0; i < 4u; i++) {
		ovl_208_dirty_mask |= (1u << i);
		*(volatile uint32_t *)(ovl_208_va[i] + 0x208u) = 0xffffffffu;
	}
	__builtin_arm_dsb(0xf);
	(void)ml_set_interrupts_enabled(irq_state);
}

static void
hakios_mt6895_ovl_208_setup(int mode)
{
	static const uint64_t phys[4] = {
		0x14002000ull, 0x14402000ull, 0x14004000ull, 0x14404000ull
	};
	vm_offset_t spm, mm0, mm1, mminfra, mtx0, mtx1, rdma0, rdma2;
	uint32_t pwr1, pwr2, cg0_0, cg0_1, cg1_0, cg1_1, cg_mmi;
	uint32_t req0, req1, rb[4], y0s, y0e, y2s, y2e;
	unsigned i;
	bool ok;

	if (mode <= 0) {
		return;
	}
	spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		printf("ovl_208: failed to map SPM; aborting\n");
		return;
	}
	i2c_spm_cached = spm;
	pwr1 = cpufreq_rd32(spm, 0xf34u);
	pwr2 = cpufreq_rd32(spm, 0xf38u);
	if ((pwr1 & 0x0e000000u) != 0x0e000000u || (pwr2 & 0x0e000000u) != 0x0e000000u) {
		printf("ovl_208: SPM gate not ready (f34=%08x f38=%08x); aborting\n", pwr1, pwr2);
		return;
	}

	mm0 = ml_io_map(0x14000000ull, 0x1000u);
	mm1 = ml_io_map(0x14400000ull, 0x1000u);
	mminfra = ml_io_map(0x1e800000ull, 0x1000u);
	mtx0 = ml_io_map(0x14001000ull, 0x1000u);
	mtx1 = ml_io_map(0x14401000ull, 0x1000u);
	rdma0 = ml_io_map(0x14006000ull, 0x1000u);
	rdma2 = ml_io_map(0x14406000ull, 0x1000u);
	if (mm0 == 0 || mm1 == 0 || mminfra == 0 || mtx0 == 0 || mtx1 == 0 || rdma0 == 0 || rdma2 == 0) {
		printf("ovl_208: failed to map guard blocks; aborting\n");
		return;
	}

	cg0_0 = cpufreq_rd32(mm0, 0x100u);
	cg0_1 = cpufreq_rd32(mm1, 0x100u);
	cg1_0 = cpufreq_rd32(mm0, 0x110u);
	cg1_1 = cpufreq_rd32(mm1, 0x110u);
	cg_mmi = cpufreq_rd32(mminfra, 0x100u);
	if ((cg0_0 & 0x203u) != 0u || (cg0_1 & 0x203u) != 0u ||
	    (cg1_0 & ((1u << 12) | (1u << 20))) != 0u ||
	    (cg1_1 & ((1u << 12) | (1u << 20))) != 0u ||
	    (cg_mmi & (1u << 2)) != 0u) {
		printf("ovl_208: CG not ready (cg0=%08x/%08x cg1=%08x/%08x mmi=%08x); aborting\n",
		    cg0_0, cg0_1, cg1_0, cg1_1, cg_mmi);
		return;
	}

	req0 = cpufreq_rd32(mtx0, 0x024u);
	req1 = cpufreq_rd32(mtx1, 0x024u);
	if (req0 != 3u || req1 != 3u) {
		printf("ovl_208: MUTEX REQ mismatch (%x/%x != 3/3); aborting\n", req0, req1);
		return;
	}

	for (i = 0; i < 4u; i++) {
		uint32_t en, cur;

		ovl_208_va[i] = ml_io_map(phys[i], 0x1000u);
		if (ovl_208_va[i] == 0) {
			printf("ovl_208: failed to map OVL[%u]; aborting\n", i);
			return;
		}
		en = cpufreq_rd32(ovl_208_va[i], 0x00cu);
		cur = cpufreq_rd32(ovl_208_va[i], 0x208u);
		if (en != 0x00e00001u || cur != 0u) {
			printf("ovl_208: guard mismatch idx=%u en=%08x 208=%08x; aborting\n", i, en, cur);
			return;
		}
		ovl_208_orig[i] = cur;
	}

	/* Step 1: Mandatory short-pulse verify + restore (20 ms, IRQs enabled outside 4-store section). */
	ovl_208_dirty_mask = 0u;
	ovl_208_apply_4stores();
	ok = true;
	for (i = 0; i < 4u; i++) {
		rb[i] = cpufreq_rd32(ovl_208_va[i], 0x208u);
		if (rb[i] != 0x00ffffffu && rb[i] != 0xffffffffu) {
			ok = false;
		}
	}
	if (!ok || cpufreq_rd32(mtx0, 0x024u) != 3u || cpufreq_rd32(mtx1, 0x024u) != 3u) {
		printf("ovl_208: pulse readback/REQ failed (%08x %08x %08x %08x); restoring\n",
		    rb[0], rb[1], rb[2], rb[3]);
		hakios_mt6895_ovl_208_quiesce();
		return;
	}
	i2c_spin_us(15000u);
	ok = ovl_proto_check_rdma_progress(rdma0, rdma2, &y0s, &y0e, &y2s, &y2e);
	hakios_mt6895_ovl_208_quiesce();
	for (i = 0; i < 4u; i++) {
		rb[i] = cpufreq_rd32(ovl_208_va[i], 0x208u);
		if (rb[i] != ovl_208_orig[i]) {
			ok = false;
		}
	}
	if (!ok || !ovl_proto_check_rdma_progress(rdma0, rdma2, NULL, NULL, NULL, NULL) ||
	    cpufreq_rd32(mtx0, 0x024u) != 3u || cpufreq_rd32(mtx1, 0x024u) != 3u) {
		printf("ovl_208: pulse/restore verify FAILED (rb=%08x/%08x/%08x/%08x y0=%x->%x y2=%x->%x); staying restored\n",
		    rb[0], rb[1], rb[2], rb[3], y0s, y0e, y2s, y2e);
		return;
	}
	printf("ovl_208: short-pulse PASS (y0=%x->%x y2=%x->%x restored=0/0/0/0 req=3/3)\n",
	    y0s, y0e, y2s, y2e);

	if (mode < 2) {
		return;
	}

	/* Step 2 (mode>=2): Re-apply for long hold; loader_return restores OVL6->4->1->0 before SMI/DVFS quiesce. */
	ovl_208_apply_4stores();
	for (i = 0; i < 4u; i++) {
		rb[i] = cpufreq_rd32(ovl_208_va[i], 0x208u);
		if (rb[i] != 0x00ffffffu && rb[i] != 0xffffffffu) {
			printf("ovl_208: hold readback mismatch idx=%u got=%08x; rolling back\n", i, rb[i]);
			hakios_mt6895_ovl_208_quiesce();
			return;
		}
	}
	printf("ovl_208: mode=%d HOLD active (0=%08x 1=%08x 4=%08x 6=%08x)\n",
	    mode, rb[0], rb[1], rb[2], rb[3]);
}

/*
 * Candidate C (Sol R16 Audit #6 §2): Paired redundant LK OVL0 L1 + OVL1 L1 off prototype.
 * Preserves inherited MUTEX0/1 REQ=3 (NEVER writes MUTEX), validates zero-mask baseline,
 * uses heuristic tail window (2400 < out_y < 2460, 50 ms deadline, IRQs enabled),
 * performs mandatory short-pulse (~25 ms) off->on verify before optional long hold (mode==2),
 * and restores via stock mtk_ovl_layer_on (e0=1 -> DSB -> SRC|=2) before SMI/DVFS quiesce on return.
 */
static vm_offset_t ovl_l1_va0, ovl_l1_va1;
static vm_offset_t ovl_l1_rdma0, ovl_l1_rdma2;
static uint32_t    ovl_l1_saved_src0, ovl_l1_saved_src1;
static bool        ovl_l1_dirty;

static void
hakios_mt6895_ovl_l1_off_quiesce(void)
{
	uint32_t cur0, cur1;

	if (!ovl_l1_dirty || ovl_l1_va0 == 0 || ovl_l1_va1 == 0) {
		return;
	}
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(ovl_l1_va0 + 0x0e0u) = 1u;
	*(volatile uint32_t *)(ovl_l1_va1 + 0x0e0u) = 1u;
	__builtin_arm_dsb(0xf);
	cur0 = *(volatile uint32_t *)(ovl_l1_va0 + 0x02cu);
	cur1 = *(volatile uint32_t *)(ovl_l1_va1 + 0x02cu);
	*(volatile uint32_t *)(ovl_l1_va0 + 0x02cu) = cur0 | (ovl_l1_saved_src0 & 2u);
	*(volatile uint32_t *)(ovl_l1_va1 + 0x02cu) = cur1 | (ovl_l1_saved_src1 & 2u);
	__builtin_arm_dsb(0xf);
	(void)*(volatile uint32_t *)(ovl_l1_va0 + 0x02cu);
	(void)*(volatile uint32_t *)(ovl_l1_va1 + 0x02cu);
	ovl_l1_dirty = false;
}

static vm_offset_t ovl_l1_dsi0, ovl_l1_ovl4, ovl_l1_ovl6;

static bool
ovl_l1_wait_tail_window(vm_offset_t rdma0, vm_offset_t rdma2, uint32_t *y0_out, uint32_t *y2_out)
{
	unsigned iter;
	uint32_t p0 = 0u, p2 = 0u;
	bool have_prev = false;

	/* Prefer true vertical blanking common window: DSI0 VFP_PERIOD (0->1) + OVL4/6 WAIT_SOF (2) */
	if (ovl_l1_dsi0 == 0) { ovl_l1_dsi0 = ml_io_map(0x14017000ull, 0x1000u); }
	if (ovl_l1_ovl4 == 0) { ovl_l1_ovl4 = ml_io_map(0x14004000ull, 0x1000u); }
	if (ovl_l1_ovl6 == 0) { ovl_l1_ovl6 = ml_io_map(0x14404000ull, 0x1000u); }
	if (ovl_l1_dsi0 != 0 && ovl_l1_ovl4 != 0 && ovl_l1_ovl6 != 0 &&
	    (cpufreq_rd32(ovl_l1_dsi0, 0x014u) & 3u) != 0u) {
		bool saw_active = false;
		for (iter = 0; iter < 4000u; iter++) {
			uint32_t s164 = cpufreq_rd32(ovl_l1_dsi0, 0x164u);
			if ((s164 & (1u << 12)) == 0u) {
				saw_active = true;
			} else if (saw_active) {
				uint32_t d4 = cpufreq_rd32(ovl_l1_ovl4, 0x240u) & 0x3ffu;
				uint32_t d6 = cpufreq_rd32(ovl_l1_ovl6, 0x240u) & 0x3ffu;
				if (d4 == 2u && d6 == 2u) {
					if (y0_out != NULL) { *y0_out = cpufreq_rd32(rdma0, 0x12cu); }
					if (y2_out != NULL) { *y2_out = cpufreq_rd32(rdma2, 0x12cu); }
					return true;
				}
			}
			i2c_spin_us(10u);
		}
	}

	/* Fallback heuristic tail window: 2400 < out_y < 2460 on both RDMA0 & RDMA2, non-wrapping, max 50 ms. */
	for (iter = 0; iter < 5000u; iter++) {
		uint32_t y0 = cpufreq_rd32(rdma0, 0x12cu);
		uint32_t y2 = cpufreq_rd32(rdma2, 0x12cu);

		if (have_prev && y0 > 2400u && y0 < 2460u && y2 > 2400u && y2 < 2460u &&
		    y0 >= p0 && y2 >= p2) {
			if (y0_out != NULL) { *y0_out = y0; }
			if (y2_out != NULL) { *y2_out = y2; }
			return true;
		}
		p0 = y0;
		p2 = y2;
		have_prev = true;
		i2c_spin_us(10u);
	}
	return false;
}

static void
ovl_l1_do_4store_off(void)
{
	boolean_t irq_state;

	irq_state = ml_set_interrupts_enabled(FALSE);
	ovl_l1_dirty = true;
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(ovl_l1_va0 + 0x02cu) = ovl_l1_saved_src0 & ~2u;
	*(volatile uint32_t *)(ovl_l1_va1 + 0x02cu) = ovl_l1_saved_src1 & ~2u;
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)(ovl_l1_va0 + 0x0e0u) = 0u;
	*(volatile uint32_t *)(ovl_l1_va1 + 0x0e0u) = 0u;
	__builtin_arm_dsb(0xf);
	(void)ml_set_interrupts_enabled(irq_state);
}

static void
hakios_mt6895_ovl_l1_off_setup(int mode)
{
	vm_offset_t spm, mm0, mm1, mminfra, mtx0, mtx1, rdma0, rdma2;
	uint32_t pwr1, pwr2, cg0_0, cg0_1, cg1_0, cg1_1, cg_mmi;
	uint32_t wy0 = 0u, wy2 = 0u, ay0 = 0u, ay2 = 0u, y0s = 0u, y0e = 0u, y2s = 0u, y2e = 0u;
	uint32_t s0, s1, e0, e1;
	bool ok;

	if (mode <= 0) {
		return;
	}
	spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		printf("ovl_l1_off: failed to map SPM; aborting\n");
		return;
	}
	i2c_spm_cached = spm;
	pwr1 = cpufreq_rd32(spm, 0xf34u);
	pwr2 = cpufreq_rd32(spm, 0xf38u);
	if ((pwr1 & 0x0e000000u) != 0x0e000000u || (pwr2 & 0x0e000000u) != 0x0e000000u) {
		printf("ovl_l1_off: SPM gate not ready (%08x/%08x); aborting\n", pwr1, pwr2);
		return;
	}

	mm0 = ml_io_map(0x14000000ull, 0x1000u);
	mm1 = ml_io_map(0x14400000ull, 0x1000u);
	mminfra = ml_io_map(0x1e800000ull, 0x1000u);
	mtx0 = ml_io_map(0x14001000ull, 0x1000u);
	mtx1 = ml_io_map(0x14401000ull, 0x1000u);
	rdma0 = ml_io_map(0x14006000ull, 0x1000u);
	rdma2 = ml_io_map(0x14406000ull, 0x1000u);
	ovl_l1_va0 = ml_io_map(0x14002000ull, 0x1000u);
	ovl_l1_va1 = ml_io_map(0x14402000ull, 0x1000u);
	if (mm0 == 0 || mm1 == 0 || mminfra == 0 || mtx0 == 0 || mtx1 == 0 ||
	    rdma0 == 0 || rdma2 == 0 || ovl_l1_va0 == 0 || ovl_l1_va1 == 0) {
		printf("ovl_l1_off: failed to map display blocks; aborting\n");
		return;
	}
	ovl_l1_rdma0 = rdma0;
	ovl_l1_rdma2 = rdma2;

	cg0_0 = cpufreq_rd32(mm0, 0x100u);
	cg0_1 = cpufreq_rd32(mm1, 0x100u);
	cg1_0 = cpufreq_rd32(mm0, 0x110u);
	cg1_1 = cpufreq_rd32(mm1, 0x110u);
	cg_mmi = cpufreq_rd32(mminfra, 0x100u);
	if ((cg0_0 & 0x203u) != 0u || (cg0_1 & 0x203u) != 0u ||
	    (cg1_0 & (1u << 20)) != 0u || (cg1_1 & (1u << 20)) != 0u ||
	    (cg_mmi & (1u << 2)) != 0u) {
		printf("ovl_l1_off: CG not ready; aborting\n");
		return;
	}

	/* Verify inherited MUTEX0/1 state (read-only, NEVER modify MUTEX). */
	if (cpufreq_rd32(mtx0, 0x020u) != 1u || cpufreq_rd32(mtx0, 0x024u) != 3u || cpufreq_rd32(mtx0, 0x02cu) != 0x41u ||
	    cpufreq_rd32(mtx1, 0x020u) != 1u || cpufreq_rd32(mtx1, 0x024u) != 3u || cpufreq_rd32(mtx1, 0x02cu) != 0xc3u) {
		printf("ovl_l1_off: MUTEX baseline mismatch; aborting\n");
		return;
	}

	/* Full Sol Audit #6 §2.2 OVL0/1 physical L1 baseline admission check. */
	ovl_l1_saved_src0 = cpufreq_rd32(ovl_l1_va0, 0x02cu);
	ovl_l1_saved_src1 = cpufreq_rd32(ovl_l1_va1, 0x02cu);
	if (cpufreq_rd32(ovl_l1_va0, 0x00cu) != 0x00e00001u || cpufreq_rd32(ovl_l1_va1, 0x00cu) != 0x00e00001u ||
	    cpufreq_rd32(ovl_l1_va0, 0x024u) != 0x07000005u || cpufreq_rd32(ovl_l1_va1, 0x024u) != 0x07000005u ||
	    ovl_l1_saved_src0 != 2u || ovl_l1_saved_src1 != 2u ||
	    cpufreq_rd32(ovl_l1_va0, 0x050u) != 0x21ffu || cpufreq_rd32(ovl_l1_va1, 0x050u) != 0x21ffu ||
	    cpufreq_rd32(ovl_l1_va0, 0x058u) != 0x099c021cu || cpufreq_rd32(ovl_l1_va1, 0x058u) != 0x099c021cu ||
	    cpufreq_rd32(ovl_l1_va0, 0x064u) != 0x10e0u || cpufreq_rd32(ovl_l1_va1, 0x064u) != 0x10e0u ||
	    (cpufreq_rd32(ovl_l1_va0, 0x2d8u) & 0x70u) != 0u || (cpufreq_rd32(ovl_l1_va1, 0x2d8u) & 0x70u) != 0u ||
	    (cpufreq_rd32(ovl_l1_va0, 0x2dcu) & 0xf0u) != 0u || (cpufreq_rd32(ovl_l1_va1, 0x2dcu) & 0xf0u) != 0u ||
	    cpufreq_rd32(ovl_l1_va0, 0x324u) != 0u || cpufreq_rd32(ovl_l1_va1, 0x324u) != 0u ||
	    (cpufreq_rd32(ovl_l1_va0, 0x0e0u) & 1u) != 1u || (cpufreq_rd32(ovl_l1_va1, 0x0e0u) & 1u) != 1u ||
	    cpufreq_rd32(ovl_l1_va0, 0xf60u) != 0xfeb88000u || cpufreq_rd32(ovl_l1_va1, 0xf60u) != 0xfeb88870u) {
		printf("ovl_l1_off: OVL0/1 L1 admission guard mismatch; aborting\n");
		return;
	}

	/* Step 1: Mandatory short-pulse (~25 ms, <=50 ms) OFF -> ON verify. */
	if (ovl_l1_ovl4 == 0) { ovl_l1_ovl4 = ml_io_map(0x14004000ull, 0x1000u); }
	if (ovl_l1_ovl6 == 0) { ovl_l1_ovl6 = ml_io_map(0x14404000ull, 0x1000u); }
	printf("ovl_l1_off: pre-pulse ista o4=%08x o6=%08x\n",
	    ovl_l1_ovl4 ? cpufreq_rd32(ovl_l1_ovl4, 0x008u) : 0u,
	    ovl_l1_ovl6 ? cpufreq_rd32(ovl_l1_ovl6, 0x008u) : 0u);
	if (!ovl_l1_wait_tail_window(rdma0, rdma2, &wy0, &wy2)) {
		printf("ovl_l1_off: tail window timeout (50 ms) before pulse; skipping\n");
		return;
	}
	ovl_l1_do_4store_off();
	ay0 = cpufreq_rd32(rdma0, 0x12cu);
	ay2 = cpufreq_rd32(rdma2, 0x12cu);
	s0 = cpufreq_rd32(ovl_l1_va0, 0x02cu);
	s1 = cpufreq_rd32(ovl_l1_va1, 0x02cu);
	e0 = cpufreq_rd32(ovl_l1_va0, 0x0e0u);
	e1 = cpufreq_rd32(ovl_l1_va1, 0x0e0u);
	ok = ((s0 & 2u) == 0u && (s1 & 2u) == 0u && (e0 & 1u) == 0u && (e1 & 1u) == 0u &&
	    cpufreq_rd32(mtx0, 0x024u) == 3u && cpufreq_rd32(mtx1, 0x024u) == 3u);
	if (ok) {
		i2c_spin_us(15000u);
		ok = ovl_proto_check_rdma_progress(rdma0, rdma2, &y0s, &y0e, &y2s, &y2e);
	}
	(void)ovl_l1_wait_tail_window(rdma0, rdma2, NULL, NULL);
	{
		boolean_t irq_state = ml_set_interrupts_enabled(FALSE);
		hakios_mt6895_ovl_l1_off_quiesce();
		(void)ml_set_interrupts_enabled(irq_state);
	}
	s0 = cpufreq_rd32(ovl_l1_va0, 0x02cu);
	s1 = cpufreq_rd32(ovl_l1_va1, 0x02cu);
	e0 = cpufreq_rd32(ovl_l1_va0, 0x0e0u);
	e1 = cpufreq_rd32(ovl_l1_va1, 0x0e0u);
	if (!ok || (s0 & 2u) != 2u || (s1 & 2u) != 2u || (e0 & 1u) != 1u || (e1 & 1u) != 1u ||
	    cpufreq_rd32(mtx0, 0x024u) != 3u || cpufreq_rd32(mtx1, 0x024u) != 3u ||
	    !ovl_proto_check_rdma_progress(rdma0, rdma2, NULL, NULL, NULL, NULL)) {
		printf("ovl_l1_off: short-pulse verify FAILED (win=%u/%u->%u/%u src=%x/%x e0=%08x/%08x); staying ON\n",
		    wy0, wy2, ay0, ay2, s0, s1, e0, e1);
		return;
	}
	printf("ovl_l1_off: short-pulse PASS (win=%u/%u->%u/%u prog=%x->%x/%x->%x restored src=%x/%x e0=%08x/%08x)\n",
	    wy0, wy2, ay0, ay2, y0s, y0e, y2s, y2e, s0, s1, e0, e1);

	if (mode < 2) {
		return;
	}

	/* Step 2 (mode>=2): Re-apply OFF in tail window for video hold; loader_return restores ON first. */
	if (!ovl_l1_wait_tail_window(rdma0, rdma2, &wy0, &wy2)) {
		printf("ovl_l1_off: tail window timeout (50 ms) before hold; skipping hold\n");
		return;
	}
	ovl_l1_do_4store_off();
	ay0 = cpufreq_rd32(rdma0, 0x12cu);
	ay2 = cpufreq_rd32(rdma2, 0x12cu);
	s0 = cpufreq_rd32(ovl_l1_va0, 0x02cu);
	s1 = cpufreq_rd32(ovl_l1_va1, 0x02cu);
	e0 = cpufreq_rd32(ovl_l1_va0, 0x0e0u);
	e1 = cpufreq_rd32(ovl_l1_va1, 0x0e0u);
	if ((s0 & 2u) != 0u || (s1 & 2u) != 0u || (e0 & 1u) != 0u || (e1 & 1u) != 0u ||
	    !ovl_proto_check_rdma_progress(rdma0, rdma2, &y0s, &y0e, &y2s, &y2e)) {
		printf("ovl_l1_off: hold verify FAILED; rolling back ON\n");
		hakios_mt6895_ovl_l1_off_quiesce();
		return;
	}
	printf("ovl_l1_off: mode=%d HOLD OFF active (win=%u/%u->%u/%u src=%x/%x e0=%08x/%08x prog=%x->%x/%x->%x ista=%08x/%08x)\n",
	    mode, wy0, wy2, ay0, ay2, s0, s1, e0, e1, y0s, y0e, y2s, y2e,
	    ovl_l1_ovl4 ? cpufreq_rd32(ovl_l1_ovl4, 0x008u) : 0u,
	    ovl_l1_ovl6 ? cpufreq_rd32(ovl_l1_ovl6, 0x008u) : 0u);
}

void
hakios_mt6895_ovl_prepare_return(void)
{
	uint32_t wy0 = 0u, wy2 = 0u, ay0 = 0u, ay2 = 0u;
	boolean_t irq_state;
	bool got_win = false;

	hakios_mt6895_audio_prepare_return();
	if (!ovl_l1_dirty || ovl_l1_va0 == 0 || ovl_l1_va1 == 0) {
		return;
	}
	if (ovl_l1_rdma0 != 0 && ovl_l1_rdma2 != 0) {
		got_win = ovl_l1_wait_tail_window(ovl_l1_rdma0, ovl_l1_rdma2, &wy0, &wy2);
	}
	irq_state = ml_set_interrupts_enabled(FALSE);
	hakios_mt6895_ovl_l1_off_quiesce();
	(void)ml_set_interrupts_enabled(irq_state);
	if (ovl_l1_rdma0 != 0 && ovl_l1_rdma2 != 0) {
		ay0 = cpufreq_rd32(ovl_l1_rdma0, 0x12cu);
		ay2 = cpufreq_rd32(ovl_l1_rdma2, 0x12cu);
	}
	printf("ovl_l1_off: return restore %s (win=%u/%u->%u/%u src=%x/%x e0=%08x/%08x)\n",
	    got_win ? "tail" : "timeout", wy0, wy2, ay0, ay2,
	    cpufreq_rd32(ovl_l1_va0, 0x02cu), cpufreq_rd32(ovl_l1_va1, 0x02cu),
	    cpufreq_rd32(ovl_l1_va0, 0x0e0u), cpufreq_rd32(ovl_l1_va1, 0x0e0u));
}

__attribute__((weak)) void
hakios_mt6895_cpufreq_dvfs_quiesce(void)
{
}

void
hakios_mt6895_cpufreq_quiesce(void)
{
	unsigned d;

	__atomic_store_n(&i2c_ca_quiesce_req, 1u, __ATOMIC_RELEASE);
	if (__atomic_load_n(&ca_hw_running, __ATOMIC_ACQUIRE) != 0u) {
		afe_i2s3_dl1_stop();
		__atomic_store_n(&ca_hw_running, 0u, __ATOMIC_RELEASE);
	}
	hakios_mt6895_cpufreq_dvfs_quiesce();
	hakios_mt6895_cpu_clk_fix_quiesce();
	hakios_mt6895_cpu_dcm_quiesce();
	{
		extern void hakios_tearguard_quiesce_stock_rdma_golden(void);
		hakios_tearguard_quiesce_stock_rdma_golden();
	}
	hakios_mt6895_ovl_l1_off_quiesce();
	hakios_mt6895_ovl_208_quiesce();
	hakios_mt6895_mmsys_sodi_quiesce();
	hakios_mt6895_larb_ostd_quiesce();
	hakios_mt6895_smi_qos_quiesce();
	hakios_mt6895_disp_clk_quiesce();
	hakios_mt6895_dvfsrc_quiesce();
	if (cpufreq_csram_va == 0) {
		return;
	}
	for (d = 0; d < 3u; d++) {
		if (!cpufreq_saved[d].active) {
			continue;
		}
		cpufreq_wr32(cpufreq_csram_va, cpufreq_saved[d].base_off + CPUFREQ_PERF_STATE_OFF,
		    cpufreq_saved[d].orig_perf);
		i2c_spin_us(2000u);
		cpufreq_wr32(cpufreq_csram_va, cpufreq_saved[d].base_off + CPUFREQ_ENABLE_OFF,
		    cpufreq_saved[d].orig_en);
		cpufreq_saved[d].active = false;
	}
}

/*
 * =========================================================================
 * boot-1347: Display clock (DISP0/DISP1/MMINFRA) + left/right pipe HW audit
 * =========================================================================
 * All mux offsets & parent indices verified directly from stock clk-mt6895.c:
 *   TOPCKGEN 0x10000000:
 *     CLK_CFG_UPDATE = 0x004 (bit4=DISP0, bit5=DISP1, bit8=MMINFRA)
 *     CLK_CFG_1 = 0x020 (_SET=0x024, _CLR=0x028): disp0_sel[3:0], disp1_sel[11:8]
 *       idx 8 = mainpll_d5 (436.8 MHz @ 0.650V), idx 11 = univpll_d4 (624 MHz @ 0.725V)
 *     CLK_CFG_2 = 0x030 (_SET=0x034, _CLR=0x038): mminfra_sel[3:0]
 *       idx 7 = mainpll_d5 (436.8 MHz @ 0.650V), idx 10 = univpll_d4 (624 MHz @ 0.725V)
 */
static bool     disp_clk_saved;
static uint32_t disp_clk_orig_d0, disp_clk_orig_d1, disp_clk_orig_mm;
static int      disp_clk_boost_mode;

static void
disp_clk_set_mux(vm_offset_t top, uint32_t set_off, uint32_t clr_off,
    uint32_t shift, uint32_t val, uint32_t upd_bit)
{
	cpufreq_wr32(top, clr_off, 0xfu << shift);
	cpufreq_wr32(top, set_off, (val & 0xfu) << shift);
	cpufreq_wr32(top, 0x004u, 1u << upd_bit);
	for (unsigned i = 0; i < 100u; i++) {
		if ((cpufreq_rd32(top, 0x004u) & (1u << upd_bit)) == 0u) {
			break;
		}
		i2c_spin_us(5u);
	}
}

static void
hakios_mt6895_disp_clk_quiesce(void)
{
	if (!disp_clk_saved || i2c_topckgen_cached == 0) {
		return;
	}
	disp_clk_set_mux(i2c_topckgen_cached, 0x024u, 0x028u, 0u, disp_clk_orig_d0, 4u);
	disp_clk_set_mux(i2c_topckgen_cached, 0x024u, 0x028u, 8u, disp_clk_orig_d1, 5u);
	disp_clk_set_mux(i2c_topckgen_cached, 0x034u, 0x038u, 0u, disp_clk_orig_mm, 8u);
	disp_clk_boost_mode = 0;
	disp_clk_saved = false;
}

static int
disp_clk_boost_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	int val = disp_clk_boost_mode;
	int err = sysctl_handle_int(oidp, &val, 0, req);
	if (err != 0 || req->newptr == USER_ADDR_NULL) {
		return err;
	}
	if (val < 0) val = 0;
	if (val > 2) val = 2;

	if (i2c_topckgen_cached == 0) {
		i2c_topckgen_cached = ml_io_map(MT6895_TOPCKGEN_PHYS, 0x1000u);
	}
	if (i2c_topckgen_cached == 0) {
		return ENXIO;
	}
	if (val == 0) {
		hakios_mt6895_disp_clk_quiesce();
		return 0;
	}
	/* Gate strictly on live DVFSRC OPP (opp >= 20 -> >=650mV, opp >= 25 -> >=725mV). */
	if (dvfsrc_base_va == 0) {
		dvfsrc_base_va = ml_io_map(MT6895_DVFSRC_PHYS, MT6895_DVFSRC_SIZE);
	}
	if (dvfsrc_base_va == 0) {
		return EBUSY;
	}
	uint32_t lvl = cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL);
	int opp = dvfsrc_decode_opp_checked(lvl);
	int req_opp = (val >= 2) ? 25 : 20;
	if (opp < req_opp) {
		printf("disp_clk_boost: refused mode=%d (live dvfsrc_opp=%d < %d)\n", val, opp, req_opp);
		return EPERM;
	}
	if (!disp_clk_saved) {
		uint32_t c1 = cpufreq_rd32(i2c_topckgen_cached, 0x020u);
		uint32_t c2 = cpufreq_rd32(i2c_topckgen_cached, 0x030u);
		disp_clk_orig_d0 = c1 & 0xfu;
		disp_clk_orig_d1 = (c1 >> 8) & 0xfu;
		disp_clk_orig_mm = c2 & 0xfu;
		disp_clk_saved = true;
	}
	uint32_t t_d = (val >= 2) ? 11u : 8u;   /* 11=univpll_d4(624MHz), 8=mainpll_d5(436.8MHz) */
	uint32_t t_m = (val >= 2) ? 10u : 7u;   /* 10=univpll_d4(624MHz), 7=mainpll_d5(436.8MHz) */
	disp_clk_set_mux(i2c_topckgen_cached, 0x024u, 0x028u, 0u, t_d, 4u);
	disp_clk_set_mux(i2c_topckgen_cached, 0x024u, 0x028u, 8u, t_d, 5u);
	disp_clk_set_mux(i2c_topckgen_cached, 0x034u, 0x038u, 0u, t_m, 8u);
	disp_clk_boost_mode = val;
	uint32_t rb1 = cpufreq_rd32(i2c_topckgen_cached, 0x020u);
	uint32_t rb2 = cpufreq_rd32(i2c_topckgen_cached, 0x030u);
	printf("disp_clk_boost: mode=%d applied (opp=%d) cfg1=%08x(d0=%u d1=%u) cfg2=%08x(mm=%u)\n",
	    val, opp, rb1, rb1 & 0xfu, (rb1 >> 8) & 0xfu, rb2, rb2 & 0xfu);
	return 0;
}

static int
disp_hw_audit_sysctl SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	static char buf[3584];
	size_t pos = 0;

	vm_offset_t spm = (i2c_spm_cached != 0) ? i2c_spm_cached : ml_io_map(MT6895_SPM_PHYS, 0x1000u);
	if (spm == 0) {
		return SYSCTL_OUT(req, "disp_hw_audit: no_spm", 22);
	}
	i2c_spm_cached = spm;
	uint32_t p1 = cpufreq_rd32(spm, 0xf34u), p2 = cpufreq_rd32(spm, 0xf38u);
	if ((p1 & 0x0e000000u) != 0x0e000000u || (p2 & 0x0e000000u) != 0x0e000000u) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "disp_hw_audit: spm_off(%08x/%08x)", p1, p2);
		return SYSCTL_OUT(req, buf, pos + 1);
	}
	if (i2c_topckgen_cached == 0) {
		i2c_topckgen_cached = ml_io_map(MT6895_TOPCKGEN_PHYS, 0x1000u);
	}
	uint32_t c1 = i2c_topckgen_cached ? cpufreq_rd32(i2c_topckgen_cached, 0x020u) : 0u;
	uint32_t c2 = i2c_topckgen_cached ? cpufreq_rd32(i2c_topckgen_cached, 0x030u) : 0u;
	int opp = -1;
	if (dvfsrc_base_va != 0) {
		opp = dvfsrc_decode_opp_checked(cpufreq_rd32(dvfsrc_base_va, DVFSRC_REG_LEVEL));
	}
	pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
	    "disp_hw_audit: boost=%d opp=%d topckgen(cfg1=%08x d0=%u d1=%u mdp0=%u mdp1=%u | cfg2=%08x mm=%u)\n",
	    disp_clk_boost_mode, opp, c1, c1 & 0xfu, (c1 >> 8) & 0xfu, (c1 >> 16) & 0xfu, (c1 >> 24) & 0xfu,
	    c2, c2 & 0xfu);

	static vm_offset_t aud_mm0, aud_mm1, aud_o4, aud_o6, aud_r0, aud_r2, aud_d0, aud_d1;
	if (aud_mm0 == 0) aud_mm0 = ml_io_map(0x14000000ull, 0x1000u);
	if (aud_mm1 == 0) aud_mm1 = ml_io_map(0x14400000ull, 0x1000u);
	if (aud_o4  == 0) aud_o4  = ml_io_map(0x14004000ull, 0x1000u);
	if (aud_o6  == 0) aud_o6  = ml_io_map(0x14404000ull, 0x1000u);
	if (aud_r0  == 0) aud_r0  = ml_io_map(0x14006000ull, 0x1000u);
	if (aud_r2  == 0) aud_r2  = ml_io_map(0x14406000ull, 0x1000u);
	if (aud_d0  == 0) aud_d0  = ml_io_map(0x14015000ull, 0x1000u);
	if (aud_d1  == 0) aud_d1  = ml_io_map(0x14415000ull, 0x1000u);

	if (aud_mm0 && aud_mm1 && pos + 200 < sizeof(buf)) {
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
		    "  mmsys0/1: f0=%x/%x f4=%x/%x f8=%x/%x 400=%x/%x cg0=%x/%x cg1=%x/%x\n",
		    cpufreq_rd32(aud_mm0, 0x0f0u), cpufreq_rd32(aud_mm1, 0x0f0u),
		    cpufreq_rd32(aud_mm0, 0x0f4u), cpufreq_rd32(aud_mm1, 0x0f4u),
		    cpufreq_rd32(aud_mm0, 0x0f8u), cpufreq_rd32(aud_mm1, 0x0f8u),
		    cpufreq_rd32(aud_mm0, 0x400u), cpufreq_rd32(aud_mm1, 0x400u),
		    cpufreq_rd32(aud_mm0, 0x100u), cpufreq_rd32(aud_mm1, 0x100u),
		    cpufreq_rd32(aud_mm0, 0x110u), cpufreq_rd32(aud_mm1, 0x110u));
	}
	if (aud_r0 && aud_r2 && pos + 512 < sizeof(buf)) {
		unsigned n = 0u;
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  rdma0_vs_2:");
		for (uint32_t off = 0x000u; off <= 0x120u && n < 16u && pos + 36 < sizeof(buf); off += 4u) {
			if (off == 0x044u || off == 0x12cu || off == 0x130u) continue;
			uint32_t v0 = cpufreq_rd32(aud_r0, off), v2 = cpufreq_rd32(aud_r2, off);
			if (v0 != v2) {
				pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", off, v0, v2);
				n++;
			}
		}
		if (n == 0u) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " identical");
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
	}
	if (aud_d0 && aud_d1 && pos + 512 < sizeof(buf)) {
		unsigned n = 0u;
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  dsc0_vs_1:");
		for (uint32_t off = 0x000u; off <= 0x0a0u && n < 16u && pos + 36 < sizeof(buf); off += 4u) {
			uint32_t v0 = cpufreq_rd32(aud_d0, off), v1 = cpufreq_rd32(aud_d1, off);
			if (v0 != v1) {
				pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", off, v0, v1);
				n++;
			}
		}
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " [d0:0=%x,18=%x,1c=%x,20=%x,24=%x]\n",
		    cpufreq_rd32(aud_d0, 0x000u), cpufreq_rd32(aud_d0, 0x018u), cpufreq_rd32(aud_d0, 0x01cu),
		    cpufreq_rd32(aud_d0, 0x020u), cpufreq_rd32(aud_d0, 0x024u));
	}
	if (aud_o4 && aud_o6 && pos + 512 < sizeof(buf)) {
		unsigned n = 0u;
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "  ovl4_vs_6:");
		for (uint32_t off = 0x000u; off <= 0x250u && n < 16u && pos + 36 < sizeof(buf); off += 4u) {
			if (off == 0x0c0u || off == 0x240u || off == 0x244u || off == 0x248u) continue;
			uint32_t v4 = cpufreq_rd32(aud_o4, off), v6 = cpufreq_rd32(aud_o6, off);
			if (v4 != v6) {
				pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " +%x(%x/%x)", off, v4, v6);
				n++;
			}
		}
		if (n == 0u) pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, " identical");
		pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "\n");
	}
	return SYSCTL_OUT(req, buf, pos + 1);
}

SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_clk_boost, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, disp_clk_boost_sysctl, "I",
    "MT6895 DISP0/DISP1/MMINFRA clock OPP boost (0=orig, 1=436.8MHz, 2=624MHz; VCORE-gated)");
SYSCTL_PROC(_kern_hakios, OID_AUTO, disp_hw_audit, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, disp_hw_audit_sysctl, "A",
    "MT6895 TOPCKGEN DISP0/1 clock and left/right pipe (MMSYS/OVL/RDMA/DSC) RO symmetry audit");
