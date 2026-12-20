/* HakiOS xaga attn123: attn120 shim with a calmer schedule: off1/on1 at beat 2/4, then hold on;
 * clients_dump at beat 10/20/30; second off/on at beat 40/42. Kernel side logs HKHB/set19/sta into loader_log. */
/* HakiOS xaga attn120: attn119 proved wifid_base good (mgr captured, pwr=1/unl=1) but HKFORCE(1) was a no-op
 * because [mgr+0x12c] was already 1. Now: dump CFSet clients ([mgr+0x60]), toggle SetPowerExt 0 -> 1 twice,
 * then call the per-client power fn 0x1000e9ccc(client,on) directly.
 * attn119: main image base found via dyld image name "wifid" (image 0 is NOT the main exe)
 * ; fixed capture offsets 0x69b94->x20, 0x67d90/0x67d9c->x21 (backups 0x64878->x19, 0x5f364->x21)
 * ; HKST mgr state line; HKFORCE ungated, logs desired power.
 * attn118: wifid shim - MKB caller attribution. attn117: lr=0x100820878 is below wifid base 0x100a90000 -> caller is another loaded image. Now every record carries its owner image name, and the heartbeat rotates through all records (HKREC).
 *
 * attn112: interpose MKBGetDeviceLockState -> 0, MKBUserUnlockedSinceBoot -> 1 (stable).
 * attn113: HKPREF probe -> AllowEnable=1 (CFNumber).
 * attn114: attempted to capture WiFiManager from caller x20 at lr_off 0x69b94 and
 *          force WiFiManagerSetPowerExt(mgr,1,NULL). Result: shim ran
 *          (unlocked_calls=3 lockstate_calls=2) but mgr stayed 0 -> the expected
 *          call site wasn't among them, or base/offset didn't match.
 * attn115: diagnostic - record (which, lr_offset, x19..x23) for every MKB call in a
 *          ring buffer and print the newest entries from the 3s heartbeat:
 *            HKMKB n=%d which=%lu off=%#lx x19=.. x20=.. x21=.. x22=.. x23=..
 *          Also print base/magic in HKSHIM to confirm the image base.
 *          If it does match lr_off==0x69b94 with x20!=0, mgr is captured and the
 *          HKFORCE path from attn114 fires (kept).
 */
#include <mach/mach.h>
#include <mach/vm_page_size.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>
#include <pthread.h>
#include <sys/stat.h>
#include <errno.h>
#include <CoreFoundation/CoreFoundation.h>

static volatile unsigned shim_locks, shim_unlocks;
static volatile uintptr_t g_base;      /* wifid main image base */
static volatile uintptr_t g_mgr;       /* captured WiFiManager pointer */
static volatile int g_force_tries;
static volatile int g_note_total;

struct mkbrec {
	uint32_t which;
	uint32_t seq;
	uintptr_t lr, x19, x20, x21, x22, x23;
	const char *own;
};
static struct mkbrec g_recs[16];

extern int shim_unlocked_since_boot(void);
extern int shim_get_device_lock_state(const void *options);

extern int MKBGetDeviceLockState(const void *options);
extern int MKBUserUnlockedSinceBoot(void);

static void
conlog(const char *msg)
{
	ssize_t r = write(2, msg, strlen(msg));
	(void)r;
	int fd = open("/dev/console", O_WRONLY | O_NONBLOCK);
	if (fd >= 0) {
		ssize_t w = write(fd, msg, strlen(msg));
		(void)w;
		close(fd);
	}
}

/* attn118: which loaded image does this address belong to? */
static unsigned
img_count(void)
{
	extern uint32_t _dyld_image_count(void) __attribute__((weak_import));
	if (&_dyld_image_count == 0) {
		return 0;
	}
	return (unsigned)_dyld_image_count();
}

static const char *
img_owner(uintptr_t addr)
{
	extern uint32_t _dyld_image_count(void) __attribute__((weak_import));
	extern const struct mach_header *_dyld_get_image_header(uint32_t) __attribute__((weak_import));
	extern const char *_dyld_get_image_name(uint32_t) __attribute__((weak_import));
	uint32_t cnt, i;
	uintptr_t best = 0;
	int besti = -1;
	const char *name;

	if (&_dyld_image_count == 0 || &_dyld_get_image_header == 0 || &_dyld_get_image_name == 0) {
		return "?";
	}
	cnt = _dyld_image_count();
	for (i = 0; i < cnt; i++) {
		uintptr_t h = (uintptr_t)_dyld_get_image_header(i);
		if (h != 0 && h <= addr && h >= best) {
			best = h;
			besti = (int)i;
		}
	}
	if (besti < 0) {
		return "?";
	}
	name = _dyld_get_image_name((uint32_t)besti);
	if (name == NULL) {
		return "?";
	}
	{
		const char *sl = strrchr(name, '/');
		return sl != NULL ? sl + 1 : name;
	}
}

/* attn119: the main exe's mach_header, found by image name (image 0 is NOT the main exe under HakiOS's dyld). */
static uintptr_t
wifid_base_for(uintptr_t addr)
{
	extern uint32_t _dyld_image_count(void) __attribute__((weak_import));
	extern const struct mach_header *_dyld_get_image_header(uint32_t) __attribute__((weak_import));
	extern const char *_dyld_get_image_name(uint32_t) __attribute__((weak_import));
	uint32_t cnt, i;
	uintptr_t best = 0;

	if (&_dyld_image_count == 0 || &_dyld_get_image_header == 0 || &_dyld_get_image_name == 0) {
		return 0;
	}
	cnt = _dyld_image_count();
	for (i = 0; i < cnt; i++) {
		uintptr_t h = (uintptr_t)_dyld_get_image_header(i);
		const char *nm = _dyld_get_image_name(i);
		const char *b;
		if (h == 0 || nm == NULL) {
			continue;
		}
		b = strrchr(nm, '/');
		b = b != NULL ? b + 1 : nm;
		if (strcmp(b, "wifid") != 0) {
			continue;
		}
		if (h > best && (addr == 0 || h <= addr)) {
			best = h;
		}
	}
	return best;
}

/* x0=caller lr, x1..x5=x19..x23, x6=which */
void
shim_note_regs(uintptr_t lr, uintptr_t x19, uintptr_t x20, uintptr_t x21,
    uintptr_t x22, uintptr_t x23, uintptr_t which)
{
	uintptr_t base = g_base;
	uintptr_t off = 0;
	int seq;

	if (base == 0 && lr != 0) {
		base = wifid_base_for(lr);
		if (base != 0) {
			g_base = base;
		}
	}
	if (base != 0 && lr > base && lr < base + 0x600000) {
		off = lr - base;
	}
	if (which != 0) {
		shim_unlocks++;
	} else {
		shim_locks++;
	}
	seq = g_note_total++;
	{
		int i = seq & 15;
		g_recs[i].which = (uint32_t)which;
		g_recs[i].seq = (uint32_t)seq;
		g_recs[i].lr = lr;
		g_recs[i].x19 = x19;
		g_recs[i].x20 = x20;
		g_recs[i].x21 = x21;
		g_recs[i].x22 = x22;
		g_recs[i].x23 = x23;
		g_recs[i].own = img_owner(lr);
	}
	if (off == 0x69b94 && x20 != 0 && g_mgr == 0) {
		g_mgr = x20;
		conlog("HKCAP via=0x69b94 x20\n");
	}
	if ((off == 0x67d90 || off == 0x67d9c) && x21 != 0 && g_mgr == 0) {
		/* attn119: real return sites (0x67d8c bl unlocked -> 0x67d90, 0x67d98 bl lockstate -> 0x67d9c); x21 = manager */
		g_mgr = x21;
		conlog("HKCAP via=0x67d90 x21\n");
	}
	if (off == 0x64878 && x19 != 0 && g_mgr == 0) {
		g_mgr = x19;
		conlog("HKCAP via=0x64878 x19\n");
	}
	if (off == 0x5f364 && x21 != 0 && g_mgr == 0) {
		g_mgr = x21;
		conlog("HKCAP via=0x5f364 x21\n");
	}
	/* attn116: print each MKB call immediately (attn115's heartbeat ring never reached the console). */
	{
		char line[288];
		snprintf(line, sizeof(line),
		    "HKMKB n=%d w=%lu lr=%#lx own=%s 19=%#lx 20=%#lx 21=%#lx 22=%#lx 23=%#lx\n",
		    seq, (unsigned long)which, (unsigned long)lr, img_owner(lr),
		    (unsigned long)x19, (unsigned long)x20, (unsigned long)x21, (unsigned long)x22, (unsigned long)x23);
		conlog(line);
	}
}

__asm__(
".text\n"
".p2align 2\n"
".globl _shim_unlocked_since_boot\n"
"_shim_unlocked_since_boot:\n"
"  stp x29, x30, [sp, #-0x20]!\n"
"  mov x29, sp\n"
"  mov x0, x30\n"
"  mov x1, x19\n"
"  mov x2, x20\n"
"  mov x3, x21\n"
"  mov x4, x22\n"
"  mov x5, x23\n"
"  mov w6, #1\n"
"  bl _shim_note_regs\n"
"  mov w0, #1\n"
"  ldp x29, x30, [sp], #0x20\n"
"  ret\n"
".p2align 2\n"
".globl _shim_get_device_lock_state\n"
"_shim_get_device_lock_state:\n"
"  stp x29, x30, [sp, #-0x20]!\n"
"  mov x29, sp\n"
"  mov x0, x30\n"
"  mov x1, x19\n"
"  mov x2, x20\n"
"  mov x3, x21\n"
"  mov x4, x22\n"
"  mov x5, x23\n"
"  mov w6, #0\n"
"  bl _shim_note_regs\n"
"  mov w0, #0\n"
"  ldp x29, x30, [sp], #0x20\n"
"  ret\n"
);

__attribute__((used))
static const struct {
	const void *replacement;
	const void *replacee;
} mkb_interpose[2] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)&shim_get_device_lock_state, (const void *)&MKBGetDeviceLockState },
	{ (const void *)&shim_unlocked_since_boot, (const void *)&MKBUserUnlockedSinceBoot },
};

static void
fault_reporter(int sig, siginfo_t *info, void *ucontext)
{
	ucontext_t *uc = (ucontext_t *)ucontext;
	uintptr_t pc = 0, lr = 0;
	char line[192];
	int n;

#if defined(__arm64__)
	pc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
	lr = (uintptr_t)uc->uc_mcontext->__ss.__lr;
#endif
	n = snprintf(line, sizeof(line),
	    "HKCRASH sig=%d addr=%p pc=%#lx lr=%#lx unlocked=%u lockstate=%u mgr=%d\n",
	    sig, info != NULL ? info->si_addr : NULL,
	    (unsigned long)pc, (unsigned long)lr, shim_unlocks, shim_locks,
	    g_mgr != 0 ? 1 : 0);
	if (n > 0) {
		conlog(line);
	}
	_exit(139);
}

/* attn113: what does the WiFi preference file say about AllowEnable (the saved power state)? */
static void
pref_report(void)
{
	static const char *paths[] = {
		"/private/var/preferences/SystemConfiguration/com.apple.wifi.plist",
		"/Library/Preferences/SystemConfiguration/com.apple.wifi.plist",
	};
	char line[224];

	for (int i = 0; i < 2; i++) {
		struct stat st;
		if (stat(paths[i], &st) != 0) {
			snprintf(line, sizeof(line), "HKPREF f=%d missing errno=%d\n", i, errno);
			conlog(line);
			continue;
		}
		int fd = open(paths[i], O_RDONLY);
		if (fd < 0) continue;
		static char buf[32768];
		ssize_t n = read(fd, buf, sizeof(buf));
		close(fd);
		if (n <= 0) continue;
		CFDataRef data = CFDataCreate(NULL, (const UInt8 *)buf, (CFIndex)n);
		CFPropertyListRef pl = data != NULL ? CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL) : NULL;
		if (data != NULL) CFRelease(data);
		long allow = -999, keys = -1;
		int atype = -1;
		if (pl != NULL && CFGetTypeID(pl) == CFDictionaryGetTypeID()) {
			keys = (long)CFDictionaryGetCount((CFDictionaryRef)pl);
			CFTypeRef v = CFDictionaryGetValue((CFDictionaryRef)pl, CFSTR("AllowEnable"));
			if (v != NULL) {
				if (CFGetTypeID(v) == CFBooleanGetTypeID()) { allow = CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0; atype = 0; }
				else if (CFGetTypeID(v) == CFNumberGetTypeID()) { int iv = -1; CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &iv); allow = iv; atype = 1; }
				else atype = 2;
			}
		}
		snprintf(line, sizeof(line), "HKPREF f=%d size=%ld keys=%ld allow=%ld atype=%d\n", i, (long)n, keys, allow, atype);
		conlog(line);
		if (pl != NULL) CFRelease(pl);
	}
}

/* attn120: helpers to poke wifid's own power path and report. */
static int
ptr_sane(uintptr_t p)
{
	return p >= 0x100000000ULL && p < 0x800000000000ULL && (p & 7) == 0;
}

/* dump the clients in [mgr+0x60] (CFSet): ptr, isa, cached power +0x14, comm +0x40, [comm+0x2c]. */
static void
clients_dump(const char *tag)
{
	char line[256];
	uintptr_t mgr = g_mgr;
	CFTypeRef cs;
	void *vals[8];
	CFIndex i, n;

	if (mgr == 0) {
		return;
	}
	cs = *(void *volatile *)(mgr + 0x60);
	if (cs == NULL || CFGetTypeID(cs) != CFSetGetTypeID()) {
		snprintf(line, sizeof(line), "HKCLI %s noset\n", tag);
		conlog(line);
		return;
	}
	n = CFSetGetCount((CFSetRef)cs);
	if (n > 8) {
		n = 8;
	}
	CFSetGetValues((CFSetRef)cs, (const void **)vals);
	snprintf(line, sizeof(line), "HKCLI %s n=%ld\n", tag, (long)n);
	conlog(line);
	for (i = 0; i < n; i++) {
		uintptr_t c = (uintptr_t)vals[i];
		uintptr_t isa = 0, comm = 0;
		int cp = -999, comp = -999;
		if (!ptr_sane(c)) {
			continue;
		}
		isa = *(volatile uintptr_t *)c;
		cp = *(volatile int *)(c + 0x14);
		comm = *(volatile uintptr_t *)(c + 0x40);
		if (ptr_sane(comm)) {
			comp = *(volatile int *)(comm + 0x2c);
		}
		snprintf(line, sizeof(line),
		    "HKCLI %s i=%ld c=%#lx isa=%#lx cpwr=%d comm=%#lx compwr=%d\n",
		    tag, (long)i, (unsigned long)c, (unsigned long)isa, cp,
		    (unsigned long)comm, comp);
		conlog(line);
	}
}

/* SetPowerExt(mgr, on, NULL) with before/after read of [mgr+0x12c]. */
static void
power_ext(int on, const char *tag)
{
	char line[224];
	uintptr_t mgr = g_mgr, base = g_base;
	typedef void (*setpower_fn)(void *, int, void *);
	setpower_fn fn;
	int p0, p1;

	if (mgr == 0 || base == 0) {
		return;
	}
	fn = (setpower_fn)(base + 0x6bc08);
	p0 = *(volatile int *)(mgr + 0x12c);
	fn((void *)mgr, on, NULL);
	p1 = *(volatile int *)(mgr + 0x12c);
	snprintf(line, sizeof(line), "HKTOG %s on=%d pre=%d post=%d\n", tag, on, p0, p1);
	conlog(line);
}

/* call 0x1000e9ccc(client, on) directly (the function the applier calls for event 15). */
static void
client_power(int on, const char *tag)
{
	char line[224];
	uintptr_t mgr = g_mgr, base = g_base;
	CFTypeRef cs;
	void *vals[8];
	uintptr_t c;
	int (*fn)(void *, int);
	int ret;

	if (mgr == 0 || base == 0) {
		return;
	}
	cs = *(void *volatile *)(mgr + 0x60);
	if (cs == NULL || CFGetTypeID(cs) != CFSetGetTypeID() || CFSetGetCount((CFSetRef)cs) < 1) {
		snprintf(line, sizeof(line), "HKCLI %s empty\n", tag);
		conlog(line);
		return;
	}
	vals[0] = NULL;
	CFSetGetValues((CFSetRef)cs, (const void **)vals);
	c = (uintptr_t)vals[0];
	if (!ptr_sane(c)) {
		return;
	}
	fn = (int (*)(void *, int))(base + 0xe9ccc);
	ret = fn((void *)c, on);
	snprintf(line, sizeof(line), "HKCLI %s direct on=%d ret=%d cpwr=%d\n", tag, on, ret,
	    *(volatile int *)(c + 0x14));
	conlog(line);
}

static void *
shim_heartbeat(__unused void *argument)
{
	char line[256];
	int beat = 0;

	for (;;) {
		sleep(3);
		beat++;
		{
			uintptr_t mgr = g_mgr;
			int pwr = -1;
			unsigned unl = 0;
			int total = g_note_total;
			struct mkbrec *r = NULL;

			if (mgr != 0) {
				pwr = *(volatile int *)(mgr + 0x12c);
				unl = *(volatile unsigned char *)(mgr + 0x528);
			}
			if (total > 0) {
				int nslot = total < 16 ? total : 16;
				r = &g_recs[((beat - 1) % nslot) & 15];
			}
			/* attn116: carry the newest MKB call record inside the HKSHIM line itself */
			snprintf(line, sizeof(line),
			    "HKSHIM pid=%d unlocked=%u lockstate=%u interpose=1 mgr=%d pwr=%d unl=%u base=%#lx magic=%#x n=%d imgs=%u\n",
			    (int)getpid(), shim_unlocks, shim_locks, mgr != 0 ? 1 : 0, pwr, unl,
			    (unsigned long)g_base, g_base != 0 ? *(volatile uint32_t *)g_base : 0u, total, img_count());
			conlog(line);
			if (mgr != 0) {
				CFTypeRef cs = *(void *volatile *)(mgr + 0x60);
				long nc = -1;
				if (cs != NULL && CFGetTypeID(cs) == CFSetGetTypeID()) {
					nc = (long)CFSetGetCount((CFSetRef)cs);
				}
				snprintf(line, sizeof(line),
				    "HKST pwr=%d unl=%u blk=%d f208=%d f348=%#x f368=%#lx f8be=%d cset=%ld f720=%#lx f5c0=%#lx\n",
				    *(volatile int *)(mgr + 0x12c), (unsigned)*(volatile unsigned char *)(mgr + 0x528),
				    *(void *volatile *)(mgr + 0x130) != NULL ? 1 : 0,
				    (int)*(volatile unsigned char *)(mgr + 0x208),
				    (unsigned)*(volatile unsigned int *)(mgr + 0x348),
				    (unsigned long)*(volatile uintptr_t *)(mgr + 0x368),
				    (int)*(volatile unsigned char *)(mgr + 0x8be), nc,
				    (unsigned long)*(volatile uintptr_t *)(mgr + 0x720),
				    (unsigned long)*(volatile uintptr_t *)(mgr + 0x5c0));
				conlog(line);
			}
			if (r != NULL) {
				snprintf(line, sizeof(line),
				    "HKREC n=%d w=%u lr=%#lx own=%s 19=%#lx 20=%#lx 21=%#lx 22=%#lx 23=%#lx\n",
				    (int)r->seq, (unsigned)r->which,
				    (unsigned long)r->lr,
				    r->own != NULL ? r->own : "?",
				    (unsigned long)r->x19,
				    (unsigned long)r->x20, (unsigned long)r->x21,
				    (unsigned long)r->x22, (unsigned long)r->x23);
				conlog(line);
			}
			if (beat <= 2 || (beat % 10) == 0) {
				pref_report();
			}
			if (mgr != 0) {
				if (beat == 2) {
					clients_dump("b2");
					power_ext(0, "off1");
				} else if (beat == 4) {
					power_ext(1, "on1");
				} else if (beat == 10 || beat == 20 || beat == 30) {
					clients_dump("b10");
				} else if (beat == 40) {
					power_ext(0, "off3");
				} else if (beat == 42) {
					power_ext(1, "on3");
				}
			}
		}
	}
	return NULL;
}

__attribute__((constructor))
static void
wifid_shim_init(void)
{
	struct sigaction sa;
	char line[192];
	pthread_t thread;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fault_reporter;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);

	g_base = wifid_base_for(0);
	if (g_base == 0) {
		g_base = (uintptr_t)_dyld_get_image_header(0);
	}
	snprintf(line, sizeof(line),
	    "hakios: wifid shim: loaded pid=%d interpose=2 base=%p magic=%#x\n",
	    (int)getpid(), (void *)g_base,
	    g_base != 0 ? *(volatile uint32_t *)g_base : 0u);
	conlog(line);
	{
		extern uint32_t _dyld_image_count(void) __attribute__((weak_import));
		extern const char *_dyld_get_image_name(uint32_t) __attribute__((weak_import));
		if (&_dyld_image_count != 0) {
			uint32_t cnt = _dyld_image_count();
			snprintf(line, sizeof(line), "HKIMG count=%u wifid_base=%p\n", (unsigned)cnt, (void *)g_base);
			conlog(line);
			for (uint32_t i = 0; i < cnt; i++) {
				const void *h = (const void *)_dyld_get_image_header(i);
				const char *nm = &_dyld_get_image_name != 0 ? _dyld_get_image_name(i) : NULL;
				const char *b = nm != NULL ? strrchr(nm, '/') : NULL;
				b = b != NULL ? b + 1 : nm;
				if (i == 0 || (b != NULL && strcmp(b, "wifid") == 0)) {
					snprintf(line, sizeof(line), "HKIMG i=%u hdr=%p magic=%#x name=%s\n", (unsigned)i, h,
					    h != NULL ? *(volatile uint32_t *)h : 0u, nm != NULL ? nm : "?");
					conlog(line);
				}
			}
		}
	}
	pref_report();
	if (pthread_create(&thread, NULL, shim_heartbeat, NULL) != 0) {
		conlog("hakios: wifid shim: no heartbeat thread\n");
	}
}