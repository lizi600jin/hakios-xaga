/* HakiOS xaga attn127: attn126 crashed wifid (SIGSEGV x40, no shim output at all) because it
 * interposed socket/ioctl/recvfrom/recv. The kernel already prints every 80211 request with the
 * process name (K81 80211 wifid set type=... / get type=... / err=...), so those taps were
 * redundant. attn127 keeps only the two things the kernel cannot tell us: whether a userland
 * PF_SYSTEM class-6 event socket works at all (HKEMON), and whether an active set10 issued from
 * outside wifid reaches the sta thread and yields BSS results (HKSCAN). No __interpose, no dlsym,
 * no getifaddrs. Each stage of the constructor prints a marker so a crash can be localised.
 */
/* HakiOS xaga attn126: on top of attn123's schedule, the shim now (1) opens its own
 * PF_SYSTEM kernel-event socket and logs every class-6/subclass-1 Apple80211 event
 * (HKEMON), (2) taps wifid's own socket/ioctl/recvfrom/recv calls so we can see whether
 * wifid creates an event socket and what it asks (HKSOCK/HKIOCTL/HKEV), and (3) after
 * on3 actively drives the scan path itself: set19 on, then SIOCSA80211 type=10 with a
 * zeroed 5456-byte apple80211_scan_request (all channels), waits for SCAN_DONE, and drains
 * type=11 results (HKSCAN). Kernel side unchanged from attn124/125.
 */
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
#include <stdlib.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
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

/* ===================== attn126: active scan + 80211 event-channel taps ===================== */

#define A126_SIOCSA80211     0x802869c8u   /* _IOW('i',200, apple80211req[40]) */
#define A126_SIOCGA80211     0xc02869c9u   /* _IOWR('i',201, ...) */
#define A126_SIOCSKEVFILT    0x800c6502u   /* _IOW('e',2, kev_request[12]) */
#define A126_PF_SYSTEM       32
#define A126_SOCK_RAW        3
#define A126_SYSPROTO_EVENT  1
#define A126_SCAN_REQ_LEN    5456u
#define A126_SCAN_RESULT_LEN 1164u

struct a126_80211req {
	char name[16];
	int32_t type;
	int32_t val;
	uint32_t len;
	uint32_t pad;
	void *data;
};
typedef char a126_req_size_check[(sizeof(struct a126_80211req) == 40) ? 1 : -1];

static volatile int g_a126_mon_fd = -1;
static volatile int g_a126_scan_done_ev;
static int g_a126_evfds[16];
static int g_a126_evfds_n;

static uint32_t
a126_u32(const unsigned char *p)
{
	uint32_t v;
	memcpy(&v, p, sizeof(v));
	return v;
}

static int16_t
a126_i16(const unsigned char *p)
{
	int16_t v;
	memcpy(&v, p, sizeof(v));
	return v;
}

static const char *
a126_evname(uint32_t code)
{
	switch (code) {
	case 1: return "POWER";
	case 2: return "SSID";
	case 3: return "BSSID";
	case 4: return "LINK";
	case 9: return "ASSOC_DONE";
	case 10: return "SCAN_DONE";
	default: return "?";
	}
}

static int
a126_is_evfd(int fd)
{
	int i;
	for (i = 0; i < g_a126_evfds_n; i++) {
		if (g_a126_evfds[i] == fd) {
			return 1;
		}
	}
	return 0;
}

static void
a126_track_evfd(int fd)
{
	if (fd < 0 || a126_is_evfd(fd)) {
		return;
	}
	if (g_a126_evfds_n < (int)(sizeof(g_a126_evfds) / sizeof(g_a126_evfds[0]))) {
		g_a126_evfds[g_a126_evfds_n++] = fd;
	}
}

/* Format one received kern_event_msg (header 24 bytes, first vector = 16-byte ifname). Returns code or -1. */
static int
a126_kev_line(const char *tag, int fd, const unsigned char *b, ssize_t n)
{
	char line[320];
	char nm[17];
	uint32_t code, cls, sub, id, tot;

	if (n < 24) {
		return -1;
	}
	code = a126_u32(b + 20);
	cls = a126_u32(b + 8);
	sub = a126_u32(b + 12);
	id = a126_u32(b + 16);
	tot = a126_u32(b + 0);
	memset(nm, 0, sizeof(nm));
	if (n >= 40) {
		memcpy(nm, b + 24, 16);
	}
	snprintf(line, sizeof(line),
	    "%s fd=%d n=%zd code=%u(%s) v=%u c=%u s=%u id=%u tot=%u name='%s'\n",
	    tag, fd, n, code, a126_evname(code), a126_u32(b + 4), cls, sub, id, tot, nm);
	conlog(line);
	return (int)code;
}

/* Our own PF_SYSTEM kernel-event listener: proves whether the kernel's class-6 events reach userland at all. */
static void *
a126_event_monitor(__unused void *argument)
{
	char line[256];
	int fd = socket(A126_PF_SYSTEM, A126_SOCK_RAW, A126_SYSPROTO_EVENT);
	struct {
		uint32_t vendor, cls, sub;
	} filt;
	int frc, fe;

	g_a126_mon_fd = fd;
	if (fd < 0) {
		snprintf(line, sizeof(line), "HKEMON socket(PF_SYSTEM,RAW,EVENT) fail errno=%d\n", errno);
		conlog(line);
		return NULL;
	}
	memset(&filt, 0, sizeof(filt));
	filt.vendor = 1;       /* KEV_VENDOR_APPLE */
	filt.cls = 6;         /* KEV_IEEE80211_CLASS */
	filt.sub = 1;
	errno = 0;
	frc = ioctl(fd, A126_SIOCSKEVFILT, &filt);
	fe = errno;
	snprintf(line, sizeof(line), "HKEMON up fd=%d filter rc=%d errno=%d\n", fd, frc, fe);
	conlog(line);

	for (;;) {
		unsigned char buf[2048];
		ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, NULL, NULL);
		int code;

		if (n <= 0) {
			snprintf(line, sizeof(line), "HKEMON recv n=%zd errno=%d\n", n, errno);
			conlog(line);
			sleep(1);
			continue;
		}
		code = a126_kev_line("HKEMON", fd, buf, n);
		if (code == 10) {
			g_a126_scan_done_ev++;
		}
	}
}

/* One Apple80211 ioctl on a plain AF_INET datagram socket (same ABI IO80211.framework uses). */
static int
a126_req(int fd, unsigned long cmd, int type, int val, void *buf, uint32_t len,
    struct a126_80211req *rr, int *errout)
{
	struct a126_80211req r;
	int rc, e;

	memset(&r, 0, sizeof(r));
	memcpy(r.name, "en0", 4);
	r.type = type;
	r.val = val;
	r.len = len;
	r.data = buf;
	errno = 0;
	rc = ioctl(fd, cmd, &r);
	e = errno;
	if (rr != NULL) {
		*rr = r;
	}
	if (errout != NULL) {
		*errout = e;
	}
	return rc;
}

static void
a126_log_power(int fd, const char *tag, long gen)
{
	unsigned char b[24];
	int e = 0, rc;

	memset(b, 0, sizeof(b));
	rc = a126_req(fd, A126_SIOCGA80211, 19, 0, b, sizeof(b), NULL, &e);
	{
		char line[256];
		snprintf(line, sizeof(line),
		    "HKSCAN g%ld %s get19 rc=%d errno=%d ver=%u radios=%u state0=%u\n",
		    gen, tag, rc, e, a126_u32(b + 0), a126_u32(b + 4), a126_u32(b + 8));
		conlog(line);
	}
}

static void
a126_log_state(int fd, const char *tag, long gen)
{
	struct a126_80211req rr;
	int e = 0, rc;
	char line[200];

	memset(&rr, 0, sizeof(rr));
	rc = a126_req(fd, A126_SIOCGA80211, 13, 0, NULL, 0, &rr, &e);
	snprintf(line, sizeof(line), "HKSCAN g%ld %s get13 rc=%d errno=%d state=%d\n",
	    gen, tag, rc, e, rr.val);
	conlog(line);
}

static void *
a126_scan_worker(void *argument)
{
	long gen = (long)(uintptr_t)argument;
	char line[384];
	int fd, rc, e = 0, i;
	int before_ev, waited_ms, got = 0;
	unsigned char *sr;

	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		snprintf(line, sizeof(line), "HKSCAN g%ld dgram socket fail errno=%d\n", gen, errno);
		conlog(line);
		return NULL;
	}
	snprintf(line, sizeof(line), "HKSCAN g%ld fd=%d begin\n", gen, fd);
	conlog(line);

	a126_log_power(fd, "pre", gen);

	/* Make sure the radio is powered through the same kernel path wifid uses. */
	{
		uint32_t pset[6] = { 1, 1, 1, 0, 0, 0 };   /* version=1 radios=1 state[0]=on */
		rc = a126_req(fd, A126_SIOCSA80211, 19, 0, pset, sizeof(pset), NULL, &e);
		snprintf(line, sizeof(line), "HKSCAN g%ld set19on rc=%d errno=%d\n", gen, rc, e);
		conlog(line);
	}
	sleep(3);
	a126_log_power(fd, "post-on", gen);
	a126_log_state(fd, "post-on", gen);

	/* Zeroed 5456-byte SCAN_REQ: version 1, active, channel_count=0 -> every channel the radio knows. */
	sr = calloc(1, A126_SCAN_REQ_LEN);
	if (sr == NULL) {
		conlog("HKSCAN no scan req memory\n");
		close(fd);
		return NULL;
	}
	sr[0x00] = 1;                 /* version */
	sr[0x04] = 1;                 /* bss_type: infrastructure */
	sr[0x34] = 1;                 /* scan_type: 1 active */
	/* dwell 0 / channel_count 0 at 0x3c..0x47 stay zero: firmware defaults, all channels */

	before_ev = g_a126_scan_done_ev;
	rc = a126_req(fd, A126_SIOCSA80211, 10, 0, sr, A126_SCAN_REQ_LEN, NULL, &e);
	snprintf(line, sizeof(line), "HKSCAN g%ld set10 rc=%d errno=%d reqlen=%u done_ev_before=%d\n",
	    gen, rc, e, A126_SCAN_REQ_LEN, before_ev);
	conlog(line);
	free(sr);

	/* ask_scan is async: the sta thread runs the firmware scan (~5s) and posts SCAN_DONE. */
	waited_ms = 0;
	for (i = 0; i < 60 && g_a126_scan_done_ev == before_ev; i++) {
		usleep(200 * 1000);
		waited_ms += 200;
	}
	snprintf(line, sizeof(line), "HKSCAN g%ld wait_ms=%d done_ev=%d->%d\n",
	    gen, waited_ms, before_ev, g_a126_scan_done_ev);
	conlog(line);
	usleep(500 * 1000);

	/* Drain SCAN_RESULT (type 11): one BSS per get, EIO when the list is exhausted. */
	for (i = 0; i < 128; i++) {
		unsigned char res[A126_SCAN_RESULT_LEN];
		uint8_t slen;
		char ssid[33];
		int k;

		memset(res, 0, sizeof(res));
		rc = a126_req(fd, A126_SIOCGA80211, 11, 0, res, sizeof(res), NULL, &e);
		if (rc != 0) {
			snprintf(line, sizeof(line), "HKSCAN g%ld result end idx=%d rc=%d errno=%d\n",
			    gen, i, rc, e);
			conlog(line);
			break;
		}
		got++;
		slen = res[0x60];
		if (slen > 32) {
			slen = 32;
		}
		for (k = 0; k < slen; k++) {
			unsigned char ch = res[0x61 + k];
			ssid[k] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
		}
		ssid[slen] = '\0';
		snprintf(line, sizeof(line),
		    "HKSCAN g%ld bss[%d] ch=%u rssi=%d bssid=%02x:%02x:%02x:%02x:%02x:%02x ssid_len=%u ssid='%s' age=%u\n",
		    gen, i, a126_u32(res + 0x08), (int)a126_i16(res + 0x16),
		    res[0x1c], res[0x1d], res[0x1e], res[0x1f], res[0x20], res[0x21],
		    slen, ssid, a126_u32(res + 0x84));
		conlog(line);
	}
	snprintf(line, sizeof(line), "HKSCAN g%ld RESULTS=%d\n", gen, got);
	conlog(line);

	a126_log_state(fd, "after", gen);
	{
		unsigned char cc[4];
		memset(cc, 0, sizeof(cc));
		rc = a126_req(fd, A126_SIOCGA80211, 51, 0, cc, 3, NULL, &e);
		snprintf(line, sizeof(line), "HKSCAN g%ld get51 cc rc=%d errno=%d '%c%c%c'\n",
		    gen, rc, e, cc[0] ? cc[0] : '?', cc[1] ? cc[1] : '?', cc[2] ? cc[2] : '?');
		conlog(line);
	}
	close(fd);
	snprintf(line, sizeof(line), "HKSCAN g%ld done\n", gen);
	conlog(line);
	return NULL;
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
			if (beat == 46 || beat == 70) {
				pthread_t st126;
				if (pthread_create(&st126, NULL, a126_scan_worker,
				    (void *)(uintptr_t)(beat == 46 ? 1 : 2)) == 0) {
					pthread_detach(st126);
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

	/* Stage markers: raw writes only, so a crash before any snprintf still leaves a trail. */
	conlog("HK127 s1 enter\n");
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fault_reporter;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	conlog("HK127 s2 sigaction ok\n");

	g_base = wifid_base_for(0);
	if (g_base == 0) {
		g_base = (uintptr_t)_dyld_get_image_header(0);
	}
	conlog("HK127 s3 base ok\n");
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
	conlog("HK127 s4 images ok\n");
	conlog("HK127 attn127 active: active set10 scan + HKEMON kev monitor, no interpose\n");
	pref_report();
	conlog("HK127 s5 pref ok\n");
	if (pthread_create(&thread, NULL, shim_heartbeat, NULL) != 0) {
		conlog("hakios: wifid shim: no heartbeat thread\n");
	}
	conlog("HK127 s6 heartbeat thread ok\n");
	{
		pthread_t emon;
		if (pthread_create(&emon, NULL, a126_event_monitor, NULL) == 0) {
			pthread_detach(emon);
		} else {
			conlog("HKEMON no monitor thread\n");
		}
	}
	conlog("HK127 s7 constructor done\n");
}