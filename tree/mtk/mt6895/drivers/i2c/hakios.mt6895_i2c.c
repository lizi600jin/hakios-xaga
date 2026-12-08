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
#include <sys/hakios.input.h>
#include <sys/hakios.power.h>
#include <vm/vm_kern.h>

SYSCTL_DECL(_kern_hakios);

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);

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
static vm_offset_t i2c_afe_cached;              /* 0x1e100000, gated read-only AFE check */
static volatile uint32_t i2c_gpio_sample_sink;  /* prevents DCE of tight DIN edge-sampling loop */
static void hakios_mt6895_i2c_probe_tfa(void);
static void hakios_mt6895_cpufreq_probe_ro(int level);
static void hakios_mt6895_cpufreq_boost(unsigned target_mhz, uint32_t en_val, uint32_t dom_mask);
static void hakios_mt6895_dvfsrc_setup(int mode, unsigned target_dram, unsigned target_hrt);
static void hakios_mt6895_dvfsrc_quiesce(void);
static void hakios_mt6895_smi_qos_setup(int mode);
static void hakios_mt6895_smi_qos_quiesce(void);
static void hakios_mt6895_mmsys_sodi_setup(int mode);
static void hakios_mt6895_mmsys_sodi_quiesce(void);
static void hakios_mt6895_larb_ostd_setup(int mode);
static void hakios_mt6895_larb_ostd_quiesce(void);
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
	int error = i2c5_mt6375_ready();

	if (error != 0) {
		return error;
	}
	if (!i2c_smbus_byte(i2c5_base, slave, command, value, &stat, NULL, NULL)) {
		return (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	return 0;
}

int
hakios_mt6895_i2c_mt6375_read16(uint8_t slave, uint8_t command, uint16_t *value)
{
	uint32_t stat = 0;
	int error = i2c5_mt6375_ready();

	if (error != 0) {
		return error;
	}
	if (!i2c_smbus_word(i2c5_base, slave, command, value, &stat, NULL, NULL)) {
		return (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	return 0;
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
	int error = i2c5_mt6375_ready();

	if (error != 0) {
		return error;
	}
	if (!i2c_write_reg8(i2c5_base, slave, command, value, &stat, NULL)) {
		return (stat & (I2C_INTR_COMP | I2C_INTR_ERRORS)) == 0 ? ETIMEDOUT : EIO;
	}
	return 0;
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

	if (i2c_wrap_s_cached == 0) {
		i2c_wrap_s_cached = ml_io_map(IIC_WRAP_S_BASE, IIC_WRAP_SIZE);
	}
	if (i2c_wrap_s_cached == 0) {
		return ENOMEM;
	}
	gates = i2c_rd(i2c_wrap_s_cached, IIC_CG_STA);
	if ((gates & (1u << 4)) != 0u) {
		return EAGAIN;
	}
	if (i2c7_base == 0) {
		i2c7_base = ml_io_map(0x11d04000ull, 0x1000u);
	}
	if (i2c7_base == 0) {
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
		return 0;
	}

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
		int cpufreq_dom_arg = 6; /* bit1=dom1(A78 4..6), bit2=dom2(A78 7) */

		if (PE_parse_boot_argn("cpufreq_probe", &cpufreq_arg, sizeof(cpufreq_arg)) && cpufreq_arg != 0) {
			hakios_mt6895_cpufreq_probe_ro(cpufreq_arg);
		}
		if (PE_parse_boot_argn("cpufreq_mhz", &cpufreq_mhz_arg, sizeof(cpufreq_mhz_arg)) && cpufreq_mhz_arg > 0) {
			(void)PE_parse_boot_argn("cpufreq_en", &cpufreq_en_arg, sizeof(cpufreq_en_arg));
			(void)PE_parse_boot_argn("cpufreq_dom", &cpufreq_dom_arg, sizeof(cpufreq_dom_arg));
			hakios_mt6895_cpufreq_boost((unsigned)cpufreq_mhz_arg,
			    (cpufreq_en_arg > 0) ? (uint32_t)cpufreq_en_arg : 1u,
			    (cpufreq_dom_arg > 0) ? (uint32_t)cpufreq_dom_arg : 6u);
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

	/* Optional MT6895 display SMI QoS init (opt-in smi_qos=1, default 0 = untouched). */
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

	/* Optional MT6895 LARB0/20 stock OSTDL init (opt-in larb_ostd=1[p7/9] or 2[all 16], default 0 = untouched). */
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
		i2c_afe_cached = ml_io_map(MT6895_AFE_PHYS, 0x1000u);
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

static void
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
		return;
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
 * Helper: bring up APLL2 (196.608 MHz) + TOPCKGEN + AFE clocks + I2S3 (48 kHz 32-bit master)
 * + AFE SGEN -> O0O1 (0x40). amp_div in [0..5]: 0=1/128, 1=1/64, 2=1/32, 3=1/16(-24dB), 4=1/8, 5=1/4.
 */
static bool
afe_i2s3_sgen_start(unsigned amp_div)
{
	uint32_t con0, con1, con2, pwr, eng2, auddiv0, auddiv2, top0, top2, sgen0;

	if (i2c_afe_cached == 0 || i2c_topckgen_cached == 0 || i2c_apmixed_cached == 0) {
		printf("i2c: spk: AFE/TOPCKGEN/APMIXED not mapped or audio PD off\n");
		return false;
	}
	if (amp_div > 5u) {
		amp_div = 5u;                   /* safety cap: max 1/4 (-12 dB) */
	}

	con0 = i2c_rd(i2c_apmixed_cached, 0x33cu);
	con1 = i2c_rd(i2c_apmixed_cached, 0x340u);
	con2 = i2c_rd(i2c_apmixed_cached, 0x344u);
	pwr  = i2c_rd(i2c_apmixed_cached, 0x34cu);
	eng2 = i2c_rd(i2c_topckgen_cached, 0x0e0u);
	printf("i2c: tfa: sgen: pre APLL2 CON0..2/PWR=%08x %08x %08x %08x TOP_0e0=%08x\n",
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

	/* 3. AFE clocks + APLL2 tuner + 24M engine + AFE_ON + I2S3 (48k 32-bit I2S) + SGEN->O0O1 */
	top0 = i2c_rd(i2c_afe_cached, 0x000u);
	top0 &= ~((1u << 2) | (1u << 9) | (1u << 18));  /* ungate afe_afe, afe_24m, afe_apll2_tuner */
	i2c_wr(i2c_afe_cached, 0x000u, top0);

	top2 = i2c_rd(i2c_afe_cached, 0x008u);
	top2 &= ~(1u << 9);                             /* ungate afe_i2s3_bclk */
	i2c_wr(i2c_afe_cached, 0x008u, top2);

	i2c_wr(i2c_afe_cached, 0x3f4u, (i2c_rd(i2c_afe_cached, 0x3f4u) & ~0x0000fff7u) | 0x00000374u);
	i2c_wr(i2c_afe_cached, 0x3f4u, i2c_rd(i2c_afe_cached, 0x3f4u) | 0x1u);
	i2c_wr(i2c_afe_cached, 0xdd0u, i2c_rd(i2c_afe_cached, 0xdd0u) | (1u << 1)); /* AFE_24M_ON */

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

static void
afe_i2s3_sgen_stop(void)
{
	if (i2c_afe_cached == 0) {
		return;
	}
	i2c_wr(i2c_afe_cached, 0x1f0u, 0x00000000u);
	i2c_wr(i2c_afe_cached, 0x1dcu, 0x0000007fu);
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

static int  i2c_spk_major = -1;
static bool i2c_spk_read_done;
static bool i2c_spk_inited;
static bool i2c_spk_busy;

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

	if (i2c_spk_busy) {
		return EBUSY;
	}
	i2c_spk_busy = true;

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

	i2c_spk_busy = false;
	return rc;
}

static const struct cdevsw i2c_spk_cdevsw = {
	.d_open = i2c_spk_open, .d_close = i2c_spk_close, .d_read = i2c_spk_read,
	.d_write = i2c_spk_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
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
	printf("i2c: spk: /dev/%s ready (zero boot writes; run 'init' then 'tone'|'left'|'right'|'stop')\n",
	    HAKIOS_SPK_DEV_NAME);
}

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

	lck_mtx_lock(&i2c6_lock);
	if (ktz8863a_read_raw_locked(&bl_after, NULL, NULL)) {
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
	} targets[2] = {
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

	printf("cpufreq: boost request target=%u MHz (en_val=%#x dom_mask=%#x, dom0 A55 already at 2000 MHz)\n",
	    target_mhz, en_val, dom_mask);

	for (i = 0; i < 2; i++) {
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
}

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

static bool
ovl_l1_wait_tail_window(vm_offset_t rdma0, vm_offset_t rdma2, uint32_t *y0_out, uint32_t *y2_out)
{
	unsigned iter;
	uint32_t p0 = 0u, p2 = 0u;
	bool have_prev = false;

	/* Heuristic tail window: 2400 < out_y < 2460 on both RDMA0 & RDMA2, non-wrapping, max 50 ms, IRQs enabled. */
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
	printf("ovl_l1_off: mode=%d HOLD OFF active (win=%u/%u->%u/%u src=%x/%x e0=%08x/%08x prog=%x->%x/%x->%x)\n",
	    mode, wy0, wy2, ay0, ay2, s0, s1, e0, e1, y0s, y0e, y2s, y2e);
}

void
hakios_mt6895_ovl_prepare_return(void)
{
	uint32_t wy0 = 0u, wy2 = 0u, ay0 = 0u, ay2 = 0u;
	boolean_t irq_state;
	bool got_win = false;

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

void
hakios_mt6895_cpufreq_quiesce(void)
{
	unsigned d;

	hakios_mt6895_ovl_l1_off_quiesce();
	hakios_mt6895_ovl_208_quiesce();
	hakios_mt6895_mmsys_sodi_quiesce();
	hakios_mt6895_larb_ostd_quiesce();
	hakios_mt6895_smi_qos_quiesce();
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
