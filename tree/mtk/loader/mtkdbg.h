/*
 * Debug output for bare-metal code on the X6826B (MT6768) that runs with the MMU off:
 *
 *  - plog_*: the ramoops console zone that Android's pstore keeps across a warm reset. What is
 *    written here shows up after the next Android boot as /sys/fs/pstore/console-ramoops-0.
 *    Zone layout from Android's ramoops (mem 0x4d010000 size 0xe0000, console 0x40000): dump
 *    records first, then console at 0x4d09f000. Header: sig "DBGC", start (next write), size.
 *  - fbcon_*: text on the panel. The panel is video mode (td4160, BURST_VDO): OVL0 layer 0
 *    scans LK's framebuffer continuously, so pixels written there appear on the next frame.
 *    OVL0 has per-pixel alpha enabled (LK sets aen=1), so every pixel needs alpha 0xff.
 *
 * Everything here is device memory (MMU off): no unaligned accesses, no SIMD, no dc zva.
 * Build with -mgeneral-regs-only -mstrict-align -fno-builtin.
 */
#ifndef MTKDBG_H
#define MTKDBG_H

#include <stdint.h>
#include "font8x16.h"

/*
 * Every address below is a fact about one board, and mtk/<soc>/loader/board.h gives them for its SoC
 * (build.sh includes that file first). What is left here is the MT6768 / x6826b default, which is what
 * a build without a board header gets.
 */
#ifndef RAMOOPS_CONSOLE
#define RAMOOPS_CONSOLE      0x4d09f000ULL
#endif
#ifndef RAMOOPS_CONSOLE_SIZE
#define RAMOOPS_CONSOLE_SIZE 0x40000u
#endif
#define RAMOOPS_SIG          0x43474244u
/* the pmsg zone: Android's request for one XNU boot comes in it (boot-xnu.sh), the kernel's lines for the
 * host go out in it (kern.redwood.host_keep) */
#ifndef RAMOOPS_PMSG
#define RAMOOPS_PMSG         0x4d0e0000ULL
#endif
#ifndef RAMOOPS_PMSG_SIZE
#define RAMOOPS_PMSG_SIZE    0x10000u
#endif

#ifndef TOPRGU_BASE
#define TOPRGU_BASE          0x10007000ULL
#endif
#define TOPRGU_MODE          (TOPRGU_BASE + 0x00)
#define TOPRGU_LENGTH        (TOPRGU_BASE + 0x04)
#define TOPRGU_RESTART       (TOPRGU_BASE + 0x08)
#define TOPRGU_SWRST         (TOPRGU_BASE + 0x14)
#define TOPRGU_MODE_KEY      0x22000000u
#define TOPRGU_RESTART_KEY   0x1971u
#define TOPRGU_SWRST_KEY     0x1209u

/* LK's framebuffer (mblock "framebuffer"), the layer LK shows the logo on. */
#ifndef LK_FB_BASE
#define LK_FB_BASE           0x787b0000ULL
#endif
#ifndef LK_FB_SIZE
#define LK_FB_SIZE           0x1050000ULL
#endif
#ifndef LK_FB_PITCH
#define LK_FB_PITCH          2944u      /* 736 pixels: LK aligns the width to 32 */
#endif
#ifndef LK_FB_PITCH_MAX
#define LK_FB_PITCH_MAX      4096u      /* the widest pitch LK's layer may have and still be this panel */
#endif
#ifndef PANEL_W
#define PANEL_W              720u
#endif
#ifndef PANEL_H
#define PANEL_H              1640u
#endif

#ifndef DISP_MUTEX_EN
#define DISP_MUTEX_EN        0x14001020ULL
#endif
#ifndef DISP_MUTEX_RUN
#define DISP_MUTEX_RUN       0x14001024ULL
#endif

#ifndef OVL0_BASE
#define OVL0_BASE            0x1400b000ULL
#endif
#ifndef OVL_SRC_CON
#define OVL_SRC_CON          0x02c      /* a bit per layer the hardware composes */
#endif
#ifndef OVL_L0_CON
#define OVL_L0_CON           0x030
#endif
#ifndef OVL_L0_PITCH
#define OVL_L0_PITCH         0x044
#endif
#ifndef OVL_L0_ADDR
#define OVL_L0_ADDR          0xf40
#endif

static inline uint32_t rd32(uint64_t a) { return *(volatile uint32_t *)a; }
static inline void wr32(uint64_t a, uint32_t v) { *(volatile uint32_t *)a = v; }

/* ---- time ---- */

#ifdef BOARD_NO_TIMEBASE
/*
 * Some cores are not allowed to look at the architected counter, and the mrs then traps.  A
 * trap with no vector installed is not an error we can see: it is the end of the boot.  The
 * spin budget in the delays below cannot save us from that, because it lives after the mrs --
 * the instruction never returns.  What that looks like from outside is a screen showing
 * everything drawn before the first delay and nothing after it, which is exactly the shape of
 * the hang this board has been showing.  So: a counter that costs one register, and delays
 * that are counted instructions.
 */
static uint32_t dbg_soft_ticks;

static inline uint64_t dbg_ticks(void) { return ++dbg_soft_ticks; }
static inline uint64_t dbg_freq(void) { return 1000000u; }
#else
static inline uint64_t dbg_ticks(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v));
	return v;
}

static inline uint64_t dbg_freq(void)
{
	uint64_t f;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
	return f ? f : 13000000u;
}
#endif

/*
 * Wait for at least `us` microseconds, but never wait forever.
 *
 * The physical counter is the nice way to do this, and on the SoCs this loader
 * was first written for it is always running: the boot ROM has set up the
 * timebase long before us.  It is not something we can assume on every board
 * though.  What happens when CNTPCT_EL0 does not advance is not a short delay,
 * it is a hang: `while (ticks < end)` never becomes false, so the whole boot
 * stops dead at the first delay on the path.  That is exactly how a board with
 * a stopped counter looks from outside -- a screen showing whatever was drawn
 * before the first dbg_delay_ms() and nothing after it, for as long as you are
 * willing to watch.
 *
 * So every wait here is bounded twice: by the counter, and by a fixed amount of
 * spinning.  If the counter is stuck at one value it will take the spin budget
 * and carry on.  The budget is calibrated so that a running counter always wins
 * -- on a real timebase the loop exits on the first condition long before the
 * budget is reached -- which means the spin path only ever costs us anything on
 * a board where the alternative was a hang.
 */
#define DBG_SPINS_PER_US 200u   /* loose: a core at 2 GHz gets ~2000 cycles/us */
#define DBG_SPIN_MAX     (1u << 26)   /* keeps the multiply in 32 bits */

#ifdef BOARD_NO_TIMEBASE
static inline void dbg_delay_us(uint32_t us)
{
	uint32_t n = us > DBG_SPIN_MAX / DBG_SPINS_PER_US ? DBG_SPIN_MAX
	                                                  : us * DBG_SPINS_PER_US;
	while (n--) {
		__asm__ volatile("nop");
	}
}

static inline void dbg_delay_ms(uint32_t ms)
{
	while (ms--) {
		dbg_delay_us(1000);
	}
}
#else
static inline void dbg_delay_us(uint32_t us)
{
	uint64_t end = dbg_ticks() + (dbg_freq() / 1000000u) * us + 1;
	uint32_t spin = us > DBG_SPIN_MAX / DBG_SPINS_PER_US
	                    ? DBG_SPIN_MAX
	                    : us * DBG_SPINS_PER_US;

	while (dbg_ticks() < end) {
		if (--spin == 0) {
			return;
		}
	}
}

static inline void dbg_delay_ms(uint32_t ms)
{
	uint64_t end = dbg_ticks() + dbg_freq() / 1000 * ms;
	/* A millisecond is a thousand microseconds; saturate rather than wrap. */
	uint32_t spin = ms > DBG_SPIN_MAX / (1000u * DBG_SPINS_PER_US)
	                    ? DBG_SPIN_MAX
	                    : ms * 1000u * DBG_SPINS_PER_US;

	while (dbg_ticks() < end) {
		if (--spin == 0) {
			return;
		}
	}
}
#endif

/* ---- watchdog ---- */

static inline void wdt_disable(void)
{
	wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
	wr32(TOPRGU_MODE, TOPRGU_MODE_KEY);
}

/*
 * A warm reset, as Linux's mtk_wdt_restart does it: DRAM (and so pstore) survives.
 *
 * The length register is the part that was missing. The only reset this board has ever been
 * seen to take is the 31-second watchdog that ufs_self_test arms, and that one programmes
 * LENGTH, reloads RESTART and only then sets MODE's enable bit. Setting MODE and asking SWRST
 * without a reload value does nothing here -- which is exactly what was observed: the phone
 * stayed on whatever the loader last drew, through both PSCI system reset (0x84000009, returns
 * without effect) and a bare SWRST.
 *
 * LENGTH is programmed with the same expression the working one uses, (seconds * 32768 / 512)
 * << 5 | 0x8, so the unit is the one this SoC has already been measured with.
 */
static inline void __attribute__((noreturn)) wdt_reset(void)
{
	uint32_t t = 2;

	wr32(TOPRGU_LENGTH, ((t * 32768u / 512u) << 5) | 0x8u);
	wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
	wr32(TOPRGU_MODE, TOPRGU_MODE_KEY | 0x1u);
	/* Ask for it directly as well; if the counter is what was missing this is belt and braces. */
	wr32(TOPRGU_SWRST, TOPRGU_SWRST_KEY);
	for (;;) {
		__asm__ volatile("wfe");
	}
}

/*
 * The same thing, without waiting for it here: arm the counter and return, so what follows -- a
 * fault message, a last line of text -- is on the screen for `seconds` before the board goes
 * round again. wdt_reset() is the noreturn form of this and does exactly these three writes.
 */
static inline void wdt_arm(uint32_t seconds)
{
	uint32_t t = seconds > 31 ? 31 : seconds;

	wr32(TOPRGU_LENGTH, ((t * 32768u / 512u) << 5) | 0x8u);
	wr32(TOPRGU_RESTART, TOPRGU_RESTART_KEY);
	wr32(TOPRGU_MODE, TOPRGU_MODE_KEY | 0x1u);
}

/* ---- ramoops console ---- */

struct ramoops_hdr {
	uint32_t sig;
	uint32_t start;
	uint32_t size;
};

#define PLOG_HDR  ((volatile struct ramoops_hdr *)RAMOOPS_CONSOLE)
#define PLOG_DATA ((volatile char *)(RAMOOPS_CONSOLE + sizeof(struct ramoops_hdr)))
#define PLOG_CAP  (RAMOOPS_CONSOLE_SIZE - sizeof(struct ramoops_hdr))

/*
 * BOARD_NO_PLOG: leave the ramoops ring alone.
 *
 * The ring is a piece of DRAM that Android's ramoops driver has already claimed: the driver owns
 * that memory and, while it is running, the region is ordinary writable RAM. Nothing on xaga
 * guarantees that stays true once LK has handed control to a program of its own. Where the
 * region is not ours to touch, the very first plog_putc() is where the loader stops -- and it is
 * the first write, not a later one, that stops it, which is what makes this worth a switch rather
 * than a comment. Every character then costs a screen glyph as well, so a board that cannot use
 * the ring also loses nothing it needs: the screen is the console that matters here, and XNU's
 * own log comes back through pstore from the kernel side, not through this ring.
 */
#ifdef BOARD_NO_PLOG
static inline void plog_reset(void) { }
static inline void plog_putc(char c) { (void)c; }
#else
static inline void plog_reset(void)
{
	PLOG_HDR->sig = RAMOOPS_SIG;
	PLOG_HDR->start = 0;
	PLOG_HDR->size = 0;
}

static inline void plog_putc(char c)
{
	uint32_t at = PLOG_HDR->start, size = PLOG_HDR->size;

	if (PLOG_HDR->sig != RAMOOPS_SIG || at >= PLOG_CAP || size > PLOG_CAP) {
		plog_reset();
		at = size = 0;
	}
	PLOG_DATA[at] = c;
	if (++at == PLOG_CAP) {
		at = 0;
	}
	if (size < PLOG_CAP) {
		size++;
	}
	PLOG_HDR->start = at;
	PLOG_HDR->size = size;
}
#endif /* BOARD_NO_PLOG */

/* ---- framebuffer text ---- */

struct fbcon {
	uint64_t base;
	uint32_t pitch, w, h;
	uint32_t x, y, top, scale;
	uint32_t fg, bg;
};

static struct fbcon fbc;

static inline void fb_px(uint32_t x, uint32_t y, uint32_t c)
{
	*(volatile uint32_t *)(fbc.base + (uint64_t)y * fbc.pitch + (uint64_t)x * 4) = c;
}

static inline void fb_rect(uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t c)
{
	if (!fbc.base) {
		return;
	}
	for (uint32_t y = y0; y < y0 + h && y < fbc.h; y++) {
		for (uint32_t x = x0; x < x0 + w && x < fbc.w; x++) {
			fb_px(x, y, c);
		}
	}
}

static inline void fbcon_init(uint64_t base, uint32_t pitch, uint32_t top, uint32_t scale)
{
	fbc.base = base;
	fbc.pitch = pitch;
	fbc.w = PANEL_W;
	fbc.h = PANEL_H;
	fbc.x = 0;
	fbc.y = fbc.top = top;
	fbc.scale = scale;
	fbc.fg = 0xffffffffu;
	fbc.bg = 0xff000000u;
}

static inline void fbcon_newline(void)
{
	uint32_t lh = 16 * fbc.scale;

	fbc.x = 0;
	fbc.y += lh;
	if (fbc.y + lh > fbc.h) {
		fbc.y = fbc.top;
	}
	/* clear the line about to be written, and a marker line under it */
	fb_rect(0, fbc.y, fbc.w, lh, fbc.bg);
	if (fbc.y + 2 * lh <= fbc.h) {
		fb_rect(0, fbc.y + lh, fbc.w, 2, 0xffff3030u);
	}
}

static inline void fbcon_putc(char c)
{
	uint32_t cw = 8 * fbc.scale;

	if (!fbc.base) {
		return;
	}
	if (c == '\n') {
		fbcon_newline();
		return;
	}
	if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) {
		c = '?';
	}
	if (fbc.x + cw > fbc.w) {
		fbcon_newline();
	}
	const unsigned char *g = font8x16[(unsigned char)c - 0x20];
	for (uint32_t row = 0; row < 16 * fbc.scale; row++) {
		unsigned char bits = g[row / fbc.scale];
		for (uint32_t col = 0; col < cw; col++) {
			fb_px(fbc.x + col, fbc.y + row, (bits & (0x80 >> (col / fbc.scale))) ? fbc.fg : fbc.bg);
		}
	}
	fbc.x += cw;
}

/* ---- both ---- */

/*
 * A third sink, off unless snap_begin() turned it on. The watcher on the second core has nowhere
 * else to put its text: flash is not its to write (XNU has run its own UFS driver by then), the
 * screen holds one page, and BOARD_NO_PLOG leaves no ring. So its console also appends to a
 * buffer in DRAM, which survives the reset; the next run of mtkloader reads it out, writes it
 * into the logbook at the end of xnusys, and shows it a page at a time.
 */
extern char *dbg_tee;
extern uint32_t dbg_tee_cap, dbg_tee_at;

static inline void dbg_tee_putc(char c)
{
	if (dbg_tee && dbg_tee_at < dbg_tee_cap) {
		dbg_tee[dbg_tee_at++] = c;
	}
}

#ifdef BOARD_NO_FB_TEXT
/*
 * Text drawing is the suspect: the trace bands get one character out of it and then stop, which
 * is a hang inside fbcon_putc and not in any of the work around it.  Until that is understood
 * the console writes nothing -- with BOARD_NO_PLOG there is nowhere left for it to go, and every
 * marker on this board is a colour band anyway.
 */
static inline void dbg_putc(char c)
{
	dbg_tee_putc(c);
	(void)c;
}
#else
static inline void dbg_putc(char c)
{
	dbg_tee_putc(c);
	plog_putc(c);
	fbcon_putc(c);
}
#endif
static inline void dbg_puts(const char *s)
{
	while (*s) {
		dbg_putc(*s++);
	}
}

static inline void dbg_hex(uint64_t v, int digits)
{
	static const char hex[] = "0123456789abcdef";
	for (int i = (digits - 1) * 4; i >= 0; i -= 4) {
		dbg_putc(hex[(v >> i) & 0xf]);
	}
}

static inline void dbg_dec(uint64_t v)
{
	char buf[21];
	int n = 0;
	do {
		buf[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	while (n) {
		dbg_putc(buf[--n]);
	}
}

/* "name+off: w0 w1 w2 w3" lines for a register block; only the log gets these when quiet. */
static inline void dbg_dump(const char *name, uint64_t base, uint32_t from, uint32_t to, int quiet)
{
	uint64_t fb = fbc.base;

	if (quiet) {
		fbc.base = 0;
	}
	for (uint32_t off = from; off < to; off += 16) {
		dbg_puts(name);
		dbg_putc('+');
		dbg_hex(off, 3);
		dbg_putc(':');
		for (uint32_t i = 0; i < 16 && off + i < to; i += 4) {
			dbg_putc(' ');
			dbg_hex(rd32(base + off + i), 8);
		}
		dbg_putc('\n');
	}
	fbc.base = fb;
}

#endif /* MTKDBG_H */
