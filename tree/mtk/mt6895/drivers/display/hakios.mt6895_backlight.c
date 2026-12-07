/*
 * MT6895 display PWM (disp_pwm0 at 0x1100e000): the screen's backlight.
 *
 * The panel is lit by the loader before this kernel runs, and nothing here has ever touched the
 * brightness. sysfs on the Android side calls it lcd-backlight, its compatible is
 * "mediatek,disp-leds", and the device tree points the display at disp_pwm0 -- so the brightness
 * is a duty cycle in a one-page MMIO window, not an I2C register and not the general-purpose PWM
 * block at 0x11008000.
 *
 * The window is not documented in any source in this tree, so this driver starts by reading it
 * rather than by writing to it. `dump` prints the page; a value that changes when Android's
 * brightness changes is the duty cycle. Writing is a separate step, and only after the dump says
 * which word it is.
 *
 *   /dev/hakios-backlight
 *     dump            read the page and print every non-zero word, with offsets
 *     raw             same, but every word including the zeros
 *     set <off> <val> write val at byte offset off (the step after dump has named the word)
 *     level <0..4095> write the duty cycle once the offset is known (boot-arg blamevel=<off>)
 *
 * sysctl, so a run can be followed without the device node:
 *   kern.hakios.backlight_base      the mapped address, 0 if not mapped
 *   kern.hakios.backlight_words     how many non-zero words the last dump found
 */

#include <kern/clock.h>
#include <kern/locks.h>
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
#include <vm/vm_kern.h>

SYSCTL_DECL(_kern_hakios);

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void ml_io_unmap(vm_offset_t address, vm_size_t size);

/* disp_pwm0@1100e000, from the phone's own device tree. One page. */
#define DISP_PWM_BASE           0x1100e000ull
#define DISP_PWM_SIZE           0x1000u
#define DISP_PWM_WORDS          (DISP_PWM_SIZE / 4u)

#define BACKLIGHT_NAME          "hakios-backlight"
#define BACKLIGHT_MAX_LEVEL     4095u           /* what sysfs reports as max_brightness */

static vm_offset_t backlight_base;
static unsigned backlight_words;                /* non-zero words the last dump found */
static unsigned backlight_duty_off = ~0u;       /* byte offset of the duty cycle, once known */

static uint32_t
backlight_rd(uint32_t at)
{
	uint32_t v = *(volatile uint32_t *)(backlight_base + at);

	__asm__ volatile ("dsb sy" ::: "memory");
	return v;
}

static void
backlight_wr(uint32_t at, uint32_t v)
{
	*(volatile uint32_t *)(backlight_base + at) = v;
	__asm__ volatile ("dsb sy" ::: "memory");
}

SYSCTL_QUAD(_kern_hakios, OID_AUTO, backlight_base, CTLFLAG_RD | CTLFLAG_LOCKED,
    &backlight_base, "the mapped address of disp_pwm0, 0 if it was not mapped");
SYSCTL_INT(_kern_hakios, OID_AUTO, backlight_words, CTLFLAG_RD | CTLFLAG_LOCKED,
    &backlight_words, 0, "how many non-zero words the last dump of disp_pwm0 found");
SYSCTL_INT(_kern_hakios, OID_AUTO, backlight_duty_off, CTLFLAG_RD | CTLFLAG_LOCKED,
    &backlight_duty_off, 0, "byte offset of the duty cycle once it has been identified");

/*
 * The dump.
 *
 * Every word that is not zero, with its offset, in one line each. A page of a block that is
 * clocked and configured reads as a handful of set words and a lot of zeros; a page that is
 * not clocked reads as all zeros or all ones, and that distinction is the first thing to know
 * before trying to write anything.
 */
static void
backlight_dump(bool all)
{
	uint32_t at;
	unsigned found = 0;

	if (backlight_base == 0) {
		printf("backlight: not mapped\n");
		return;
	}
	printf("backlight: disp_pwm0 at %#llx, page of %u words\n",
	    (unsigned long long)DISP_PWM_BASE, DISP_PWM_WORDS);

	for (at = 0; at < DISP_PWM_SIZE; at += 4u) {
		uint32_t v = backlight_rd(at);

		if (v != 0u) {
			found++;
		}
		if (v != 0u || all) {
			printf("backlight:   +%03x %08x %u\n", at, v, v);
		}
	}
	backlight_words = found;
	printf("backlight: %u of %u words are not zero\n", found, DISP_PWM_WORDS);
	if (found == 0u) {
		printf("backlight: every word reads zero -- either the block's clock is off\n");
		printf("backlight: or this is not the block the panel's brightness lives in\n");
	} else if (found == DISP_PWM_WORDS) {
		printf("backlight: every word reads ones -- the block is probably not answering\n");
	}
}

static int
backlight_open(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	return 0;
}

static int
backlight_close(dev_t dev, int flags, int devtype, struct proc *p)
{
	(void)dev;
	(void)flags;
	(void)devtype;
	(void)p;
	return 0;
}

/*
 * read: the words, as text, one per line. Same content as `dump` writes to the log, so a
 * program can parse it without a second path through the driver.
 */
static int
backlight_read(dev_t dev, struct uio *uio, int ioflag)
{
	char line[64];
	uint32_t at;
	int rc = 0;

	(void)dev;
	(void)ioflag;

	if (backlight_base == 0) {
		return ENXIO;
	}
	for (at = 0; at < DISP_PWM_SIZE && rc == 0; at += 4u) {
		uint32_t v = backlight_rd(at);
		int n;

		if (v == 0u) {
			continue;
		}
		n = snprintf(line, sizeof(line), "+%03x %08x %u\n", at, v, v);
		rc = uiomove(line, (size_t)n, uio);
	}
	return rc;
}

static int
backlight_write(dev_t dev, struct uio *uio, int ioflag)
{
	char cmd[64];
	size_t want;
	unsigned off, val;
	int n;
	int rc;

	(void)dev;
	(void)ioflag;

	if (backlight_base == 0) {
		return ENXIO;
	}
	want = MIN((size_t)uio_resid(uio), sizeof(cmd) - 1u);
	if (want == 0u) {
		return 0;
	}
	rc = uiomove(cmd, want, uio);
	if (rc != 0) {
		return rc;
	}
	cmd[want] = '\0';

	if (strncmp(cmd, "dump", 4) == 0) {
		backlight_dump(false);
		return 0;
	}
	if (strncmp(cmd, "raw", 3) == 0) {
		backlight_dump(true);
		return 0;
	}
	if (sscanf(cmd, "set %x %x", &off, &val) == 2) {
		if (off >= DISP_PWM_SIZE || (off & 3u) != 0u) {
			printf("backlight: set: offset %#x is not a word in the page\n", off);
			return EINVAL;
		}
		printf("backlight: set +%03x was %08x, writing %08x\n", off,
		    backlight_rd(off), val);
		backlight_wr(off, val);
		printf("backlight: set +%03x now %08x\n", off, backlight_rd(off));
		return 0;
	}
	if (strncmp(cmd, "level ", 6) == 0) {
		unsigned level = 0;

		n = sscanf(cmd, "level %u", &level);
		if (n != 1) {
			return EINVAL;
		}
		if (backlight_duty_off == ~0u) {
			printf("backlight: level: the duty offset is not known yet; dump the page,\n");
			printf("backlight: level: change the brightness on the Android side, dump again,\n");
			printf("backlight: level: and boot with blamevel=<offset> once a word moved\n");
			return EINVAL;
		}
		if (level > BACKLIGHT_MAX_LEVEL) {
			level = BACKLIGHT_MAX_LEVEL;
		}
		backlight_wr(backlight_duty_off, level);
		printf("backlight: level %u written to +%03x, reads %08x\n",
		    level, backlight_duty_off, backlight_rd(backlight_duty_off));
		return 0;
	}
	printf("backlight: commands: dump | raw | set <hexoff> <hexval> | level <0..%u>\n",
	    BACKLIGHT_MAX_LEVEL);
	return EINVAL;
}

static const struct cdevsw backlight_cdevsw = {
	.d_open = backlight_open, .d_close = backlight_close, .d_read = backlight_read,
	.d_write = backlight_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_select = eno_select, .d_mmap = eno_mmap,
	.d_strategy = eno_strat, .d_type = 0
};

static int backlight_major = -1;

void
hakios_mt6895_backlight_start(void)
{
	int arg = 0;

	/*
	 * boot-arg bl=1 (or backlight=1) asks for this driver at all. Off by default: reading a
	 * page of an unknown MMIO block is harmless, but it is still a thing this kernel does not
	 * need to do on a run that is not about the display.
	 */
	if (!PE_parse_boot_argn("bl", &arg, sizeof(arg)) &&
	    !PE_parse_boot_argn("backlight", &arg, sizeof(arg))) {
		return;
	}
	if (arg == 0) {
		return;
	}

	backlight_base = ml_io_map(DISP_PWM_BASE, DISP_PWM_SIZE);
	if (backlight_base == 0) {
		printf("backlight: cannot map %#llx\n", (unsigned long long)DISP_PWM_BASE);
		return;
	}
	printf("backlight: disp_pwm0 mapped at %#llx (page %u words)\n",
	    (unsigned long long)DISP_PWM_BASE, DISP_PWM_WORDS);

	/* The duty offset can be named on the command line once a dump has found it. */
	{
		int off = 0;

		if (PE_parse_boot_argn("blamevel", &off, sizeof(off)) && off > 0 &&
		    (unsigned)off < DISP_PWM_SIZE) {
			backlight_duty_off = (unsigned)off;
			printf("backlight: duty offset %#x from the command line, reads %08x\n",
			    backlight_duty_off, backlight_rd(backlight_duty_off));
		}
	}

	backlight_dump(false);

	backlight_major = cdevsw_add(-1, &backlight_cdevsw);
	if (backlight_major < 0) {
		printf("backlight: cdevsw_add failed\n");
		return;
	}
	if (devfs_make_node(makedev(backlight_major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL,
	    0600, BACKLIGHT_NAME) == NULL) {
		printf("backlight: cannot make /dev/%s (major %d)\n", BACKLIGHT_NAME,
		    backlight_major);
		return;
	}
	printf("backlight: /dev/%s major %d; write dump/raw/set/level\n", BACKLIGHT_NAME,
	    backlight_major);
}
