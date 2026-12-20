/*
 * wificonnect v2 (attn134)
 *
 * attn132 lesson: WiFiNetworkGetSSID() does NOT return a CFString here;
 * interpreting it as one produced garbage fragments ('h55e', 'Ab', ...).
 * The tbd exports both _WiFiNetworkGetSSID and _WiFiNetworkGetSSIDData.
 * v2 decodes defensively with CFGetTypeID(), does exact byte matching,
 * builds the fallback network with CFData, and keeps re-scanning /
 * re-trying association for ~12 minutes so an iPhone hotspot that closes
 * from idleness can simply be re-opened without reflashing.
 *
 * Usage: wificonnect [initial_wait_sec] [ssid] [password]
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>
#include <time.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <string.h>

/* ---- async-signal-safe fatal reporter (attn135) ------------------------
 * The attn134 run proved the client associates far enough to push SSID +
 * channel 6 into the 802.11 layer (HKEMON code=2 c=6), then died of SIGBUS
 * ~40 ms later with no stack. We cannot symbolicate on-device, so dump the
 * fault address, PC and LR straight to /dev/console. */
static void
puthex(char **p, unsigned long long v)
{
    static const char hx[] = "0123456789abcdef";
    char t[18]; int n = 0;
    *(*p)++ = '0'; *(*p)++ = 'x';
    if (!v) { *(*p)++ = '0'; return; }
    while (v && n < 16) { t[n++] = hx[v & 0xf]; v >>= 4; }
    while (n--) *(*p)++ = t[n];
}

static void
fatal_handler(int sig, siginfo_t *si, void *uctx)
{
    char b[256]; char *p = b;
    ucontext_t *uc = (ucontext_t *)uctx;
    const char *nm = "?";
    if (sig == SIGBUS) nm = "SIGBUS";
    else if (sig == SIGSEGV) nm = "SIGSEGV";
    else if (sig == SIGILL) nm = "SIGILL";
    else if (sig == SIGABRT) nm = "SIGABRT";
    const char *pre = "\nWFJOIN FATAL sig=";
    while (*pre) *p++ = *pre++;
    while (*nm) *p++ = *nm++;
    const char *k1 = " code="; while (*k1) *p++ = *k1++;
    puthex(&p, (unsigned long long)si->si_code);
    const char *k2 = " addr="; while (*k2) *p++ = *k2++;
    puthex(&p, (unsigned long long)(unsigned long)si->si_addr);
#if defined(__arm64__) || defined(__aarch64__)
    const char *k3 = " pc="; while (*k3) *p++ = *k3++;
    puthex(&p, (unsigned long long)uc->uc_mcontext->__ss.__pc);
    const char *k4 = " lr="; while (*k4) *p++ = *k4++;
    puthex(&p, (unsigned long long)uc->uc_mcontext->__ss.__lr);
    const char *k5 = " sp="; while (*k5) *p++ = *k5++;
    puthex(&p, (unsigned long long)uc->uc_mcontext->__ss.__sp);
#endif
    *p++ = '\n'; *p = 0;
    int fd = open("/dev/console", O_WRONLY);
    if (fd >= 0) { (void)write(fd, b, strlen(b)); close(fd); }
    _exit(70 + (sig & 0xf));
}

static void
install_fatal_handlers(void)
{
    static char altstack[64 * 1024];
    stack_t ss; ss.ss_sp = altstack; ss.ss_size = sizeof(altstack); ss.ss_flags = 0;
    (void)sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fatal_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}

typedef const void *WFManagerRef;
typedef const void *WFDeviceRef;
typedef const void *WFNetworkRef;
typedef void (*ScanCb)(WFDeviceRef, CFArrayRef, long, void *);
typedef void (*AssocCb)(WFDeviceRef, WFNetworkRef, long, void *);

typedef WFManagerRef (*fn_mgr_create)(CFAllocatorRef, int);
typedef void (*fn_mgr_schedule)(WFManagerRef, CFRunLoopRef, CFStringRef);
typedef CFArrayRef (*fn_mgr_copy_devices)(WFManagerRef);
typedef WFDeviceRef (*fn_mgr_get_device)(WFManagerRef);
typedef Boolean (*fn_mgr_set_power)(WFManagerRef, Boolean);
typedef Boolean (*fn_dev_get_power)(WFDeviceRef);
typedef int (*fn_scan_async)(WFDeviceRef, CFDictionaryRef, ScanCb, void *);
typedef int (*fn_assoc_async)(WFDeviceRef, WFNetworkRef, CFDictionaryRef, AssocCb, void *);
typedef int (*fn_net_set_password)(WFNetworkRef, CFStringRef);
typedef CFTypeRef (*fn_net_get_ssid)(WFNetworkRef);
typedef CFDataRef (*fn_net_get_ssid_data)(WFNetworkRef);
typedef WFNetworkRef (*fn_net_create_any)(CFAllocatorRef, const void *);
typedef WFNetworkRef (*fn_net_create)(CFAllocatorRef, CFStringRef);
typedef CFTypeRef (*fn_dev_copy_prop)(WFDeviceRef, CFStringRef);

static void
clog(const char *s)
{
    int fd = open("/dev/console", O_WRONLY);
    if (fd >= 0) { (void)write(fd, s, strlen(s)); close(fd); }
    fputs(s, stdout); fflush(stdout);
}

static void
clogf(const char *fmt, ...)
{
    char b[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    clog(b);
}

static void
hex_encode(const unsigned char *p, size_t n, char *out, size_t outsz)
{
    static const char hx[] = "0123456789abcdef";
    size_t j = 0;
    for (size_t i = 0; i < n && j + 3 < outsz; i++) {
        out[j++] = hx[p[i] >> 4];
        out[j++] = hx[p[i] & 15];
    }
    out[j] = 0;
}

/* returns 1 when en0 has a real (non link-local) IPv4 address */
static int
en0_has_ip(char *ipbuf, size_t ipsz)
{
    struct ifaddrs *ifa = NULL, *p;
    int ok = 0;
    ipbuf[0] = 0;
    if (getifaddrs(&ifa) != 0 || ifa == NULL)
        return 0;
    for (p = ifa; p != NULL; p = p->ifa_next) {
        if (p->ifa_addr == NULL || p->ifa_addr->sa_family != AF_INET)
            continue;
        if (strncmp(p->ifa_name, "en0", 3) != 0)
            continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        inet_ntop(AF_INET, &sin->sin_addr, ipbuf, ipsz);
        if (strncmp(ipbuf, "169.254.", 8) != 0 && strcmp(ipbuf, "0.0.0.0") != 0)
            ok = 1;
    }
    freeifaddrs(ifa);
    return ok;
}

static void
log_ifaddrs(const char *tag)
{
    struct ifaddrs *ifa = NULL, *p;
    if (getifaddrs(&ifa) != 0 || ifa == NULL) {
        clogf("WFJOIN %s getifaddrs failed\n", tag);
        return;
    }
    for (p = ifa; p != NULL; p = p->ifa_next) {
        if (p->ifa_addr == NULL || p->ifa_addr->sa_family != AF_INET)
            continue;
        if (strncmp(p->ifa_name, "en", 2) != 0 && strncmp(p->ifa_name, "bridge", 6) != 0)
            continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        char ip[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
        clogf("WFJOIN %s iface=%s ipv4=%s\n", tag, p->ifa_name, ip);
    }
    freeifaddrs(ifa);
}

static char g_target_ssid[128] = "Apple";
static char g_password[256] = "123456789";
static WFNetworkRef g_found_net = NULL;
static volatile int g_scan_done, g_assoc_done;
static long g_scan_error = -9999, g_assoc_error = -9999;
static fn_net_get_ssid g_get_ssid = NULL;
static fn_net_get_ssid_data g_get_ssid_data = NULL;

/*
 * Decode a WiFiNetwork's SSID into raw bytes + display string.
 * Returns byte length (0 if unavailable).
 */
static size_t
decode_ssid(WFNetworkRef net, unsigned char *raw, size_t rawsz,
            char *show, size_t showsz, CFTypeID *tid_out, int *src_out)
{
    raw[0] = 0; show[0] = 0;
    if (tid_out) *tid_out = 0;
    if (src_out) *src_out = 0;

    /* source 1: dedicated SSIDData getter (expected CFData) */
    if (g_get_ssid_data != NULL) {
        CFDataRef d = g_get_ssid_data(net);
        if (d != NULL) {
            CFTypeID tid = CFGetTypeID(d);
            if (tid_out) *tid_out = tid;
            if (tid == CFDataGetTypeID()) {
                const UInt8 *b = CFDataGetBytePtr(d);
                CFIndex n = CFDataGetLength(d);
                if (n > 0 && (size_t)n < rawsz) {
                    memcpy(raw, b, (size_t)n);
                    raw[n] = 0;
                    CFStringRef s = CFStringCreateWithBytes(kCFAllocatorDefault,
                        b, n, kCFStringEncodingUTF8, false);
                    if (s) {
                        CFStringGetCString(s, show, showsz, kCFStringEncodingUTF8);
                        CFRelease(s);
                    }
                    if (!show[0])
                        hex_encode(b, (size_t)n, show, showsz);
                    if (src_out) *src_out = 1;
                    return (size_t)n;
                }
            }
        }
    }

    /* source 2: generic GetSSID, branch on its real CFTypeID */
    if (g_get_ssid != NULL) {
        CFTypeRef v = g_get_ssid(net);
        if (v != NULL) {
            CFTypeID tid = CFGetTypeID(v);
            if (tid_out) *tid_out = tid;
            if (tid == CFDataGetTypeID()) {
                CFDataRef d = (CFDataRef)v;
                const UInt8 *b = CFDataGetBytePtr(d);
                CFIndex n = CFDataGetLength(d);
                if (n > 0 && (size_t)n < rawsz) {
                    memcpy(raw, b, (size_t)n);
                    raw[n] = 0;
                    CFStringRef s = CFStringCreateWithBytes(kCFAllocatorDefault,
                        b, n, kCFStringEncodingUTF8, false);
                    if (s) {
                        CFStringGetCString(s, show, showsz, kCFStringEncodingUTF8);
                        CFRelease(s);
                    }
                    if (!show[0])
                        hex_encode(b, (size_t)n, show, showsz);
                    if (src_out) *src_out = 2;
                    return (size_t)n;
                }
            } else if (tid == CFStringGetTypeID()) {
                CFStringRef s = (CFStringRef)v;
                CFStringGetCString(s, show, showsz, kCFStringEncodingUTF8);
                CFIndex n = CFStringGetLength(s);
                CFIndex used = 0;
                if ((size_t)n < rawsz) {
                    CFStringGetBytes(s, CFRangeMake(0, n), kCFStringEncodingUTF8,
                                     0, false, raw, (CFIndex)(rawsz - 1), &used);
                    raw[used] = 0;
                }
                if (src_out) *src_out = 3;
                return (size_t)used;
            } else {
                clogf("WFJOIN GetSSID unexpected type id=%lu\n", (unsigned long)tid);
            }
        }
    }
    return 0;
}

static int
network_matches(WFNetworkRef net, long idx)
{
    unsigned char raw[160];
    char show[256];
    CFTypeID tid = 0;
    int src = 0;
    size_t len = decode_ssid(net, raw, sizeof(raw), show, sizeof(show), &tid, &src);
    size_t tlen = strlen(g_target_ssid);

    if (idx < 48) {
        char hex[340];
        hex_encode(raw, len, hex, sizeof(hex));
        clogf("WFJOIN  net[%ld] src=%d tid=%lu len=%zu str='%s' hex=%s\n",
              idx, src, (unsigned long)tid, len,
              show[0] ? show : "", len ? hex : "-");
    }

    if (g_found_net != NULL)
        return 0;

    /* exact raw-byte match (strongest) */
    if (len == tlen && memcmp(raw, g_target_ssid, tlen) == 0) {
        g_found_net = (WFNetworkRef)CFRetain(net);
        clogf("WFJOIN  >>> EXACT byte match at index %ld ('%s')\n", idx, g_target_ssid);
        return 1;
    }
    /* decoded string compare, case-insensitive fallback */
    if (show[0] && strcasecmp(show, g_target_ssid) == 0) {
        g_found_net = (WFNetworkRef)CFRetain(net);
        clogf("WFJOIN  >>> string match at index %ld\n", idx);
        return 1;
    }
    /* last resort: object description contains target */
    CFStringRef d = CFCopyDescription(net);
    if (d) {
        char dbuf[640];
        dbuf[0] = 0;
        CFStringGetCString(d, dbuf, sizeof(dbuf), kCFStringEncodingUTF8);
        if (strstr(dbuf, g_target_ssid) != NULL) {
            g_found_net = (WFNetworkRef)CFRetain(net);
            clogf("WFJOIN  >>> description match at index %ld: %.200s\n", idx, dbuf);
        }
        CFRelease(d);
    }
    return g_found_net != NULL;
}

static void
scan_callback(WFDeviceRef dev, CFArrayRef results, long error, void *ctx)
{
    long n = results ? CFArrayGetCount(results) : -1;
    (void)dev; (void)ctx;
    g_scan_done = 1;
    g_scan_error = error;
    clogf("WFJOIN scan cb error=%ld count=%ld\n", error, n);
    if (!results) { CFRunLoopStop(CFRunLoopGetCurrent()); return; }

    for (long i = 0; i < n; i++) {
        WFNetworkRef net = CFArrayGetValueAtIndex(results, i);
        network_matches(net, i);
    }
    CFRunLoopStop(CFRunLoopGetCurrent());
}

static void
assoc_callback(WFDeviceRef dev, WFNetworkRef net, long error, void *ctx)
{
    (void)dev; (void)net; (void)ctx;
    /* attn135: callback may arrive on wifid's XPC reply thread. Keep it to
     * plain stores only -- no fprintf, no CFRunLoopStop, no CF calls -- so a
     * bad ABI shows up as a catchable fault elsewhere and never as a dead
     * process before we have printed anything useful. */
    g_assoc_error = error;
    g_assoc_done = 1;
}

static void
spin(double s)
{
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, s, false);
}

static int
run_scan_round(WFDeviceRef dev, fn_scan_async p_scan, int round)
{
    CFMutableDictionaryRef opts = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    g_scan_done = 0;
    g_scan_error = -9999;
    int rc = p_scan(dev, opts, scan_callback, NULL);
    CFRelease(opts);
    clogf("WFJOIN round %d ScanAsync rc=%d\n", round, rc);
    for (int i = 0; i < 25 && !g_scan_done; i++)
        spin(1.0);
    if (!g_scan_done)
        clogf("WFJOIN round %d scan timeout (no callback)\n", round);
    return g_found_net != NULL;
}

static int
try_associate(WFDeviceRef dev, WFNetworkRef target,
              fn_net_set_password p_setpw, fn_assoc_async p_assoc)
{
    CFStringRef pass = CFStringCreateWithCString(kCFAllocatorDefault,
        g_password, kCFStringEncodingUTF8);
    if (p_setpw && pass) {
        int pr = p_setpw(target, pass);
        clogf("WFJOIN WiFiNetworkSetPassword rc=%d\n", pr);
    }

    CFMutableDictionaryRef v_pw = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef v_empty = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (pass) {
        CFDictionarySetValue(v_pw, CFSTR("Password"), pass);
        CFDictionarySetValue(v_pw, CFSTR("password"), pass);
        CFDictionarySetValue(v_pw, CFSTR("WiFiPassword"), pass);
    }
    CFDictionaryRef variants[3] = { v_empty, v_pw, NULL };
    const char *vname[3] = { "empty-dict", "pw-dict", "null" };

    int joined = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        g_assoc_done = 0;
        g_assoc_error = -9999;
        int rc = p_assoc(dev, target, variants[attempt], assoc_callback, NULL);
        clogf("WFJOIN AssociateAsync attempt=%d(%s) opts=%p rc=%d\n",
              attempt, vname[attempt], (const void *)variants[attempt], rc);
        for (int i = 0; i < 40 && !g_assoc_done; i++) {
            char wip[64];
            spin(0.5);
            if ((i % 4) == 3 && en0_has_ip(wip, sizeof(wip)))
                clogf("WFJOIN en0 IPv4 %s while waiting (attempt %d, ~%ds)\n",
                      wip, attempt, (i + 1) / 2);
        }
        clogf("WFJOIN attempt=%d end done=%d err=%ld\n",
              attempt, g_assoc_done, g_assoc_error);

        /* even without a callback, poll for a real link/IP */
        for (int i = 0; i < 12; i++) {
            char ip[64];
            if (en0_has_ip(ip, sizeof(ip))) {
                clogf("WFJOIN en0 got IPv4 %s after attempt %d\n", ip, attempt);
                joined = 1;
                break;
            }
            spin(2.0);
        }
        if (joined || (g_assoc_done && g_assoc_error == 0)) {
            joined = 1;
            break;
        }
        sleep(2);
    }

    if (pass) CFRelease(pass);
    CFRelease(v_pw);
    CFRelease(v_empty);
    return joined;
}

static void
dump_props(WFDeviceRef dev, fn_dev_copy_prop p_prop)
{
    if (!p_prop)
        return;
    static const char *props[] = {"SSID", "BSSID", "Power", "LinkStatus",
                                  "AssociationError", "IPv4Addresses",
                                  "InterfaceName", "SupportedPhyModes"};
    for (unsigned i = 0; i < sizeof(props)/sizeof(props[0]); i++) {
        CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault,
            props[i], kCFStringEncodingUTF8);
        CFTypeRef v = p_prop(dev, k);
        char buf[400];
        buf[0] = 0;
        if (v) {
            CFStringRef d = CFCopyDescription(v);
            if (d) {
                CFStringGetCString(d, buf, sizeof(buf), kCFStringEncodingUTF8);
                CFRelease(d);
            }
            CFRelease(v);
        }
        clogf("WFJOIN prop %-18s = %s\n", props[i], buf[0] ? buf : "(null)");
        CFRelease(k);
    }
}

int
main(int argc, char **argv)
{
    void *mw;
    fn_mgr_create p_create; fn_mgr_schedule p_sched; fn_mgr_copy_devices p_devs;
    fn_mgr_get_device p_getdev; fn_mgr_set_power p_setpwr; fn_dev_get_power p_getpwr;
    fn_scan_async p_scan; fn_assoc_async p_assoc; fn_net_set_password p_setpw;
    fn_net_create_any p_create_ssid; fn_net_create p_create_net; fn_dev_copy_prop p_prop;
    WFManagerRef mgr = NULL; WFDeviceRef dev = NULL; CFArrayRef devs = NULL;
    int wait_s = 30;

    install_fatal_handlers();

    /* attn135: "ipwatch" mode = a second, independent launchd job that only
     * polls en0. It survives the association client being killed, which is the
     * whole point: attn134 died mid-flight and we never learned whether the
     * link came up. */
    if (argc > 1 && strcmp(argv[1], "ipwatch") == 0) {
        char last[64] = "";
        for (int tick = 0; ; tick++) {
            char ip[64];
            if (en0_has_ip(ip, sizeof(ip))) {
                if (strcmp(ip, last) != 0) {
                    clogf("IPWATCH en0 IPv4 %s at %ds\n", ip, tick * 5);
                    strncpy(last, ip, sizeof(last) - 1);
                }
            } else if (tick % 6 == 0) {
                clogf("IPWATCH en0 no IPv4 (%ds)\n", tick * 5);
            }
            sleep(5);
        }
    }

    if (argc > 1) wait_s = atoi(argv[1]);
    if (argc > 2) { strncpy(g_target_ssid, argv[2], sizeof(g_target_ssid)-1); }
    if (argc > 3) { strncpy(g_password, argv[3], sizeof(g_password)-1); }

    if (getenv("OS_ACTIVITY_DT_MODE") == NULL) {
        setenv("OS_ACTIVITY_DT_MODE", "YES", 1);
        execv(argv[0], argv);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    clogf("WFJOIN v3 start pid=%d wait=%ds target='%s' passlen=%zu\n",
        (int)getpid(), wait_s, g_target_ssid, strlen(g_password));
    sleep((unsigned)wait_s);

    mw = dlopen("/System/Library/PrivateFrameworks/MobileWiFi.framework/MobileWiFi", RTLD_NOW);
    if (!mw) { clogf("WFJOIN dlopen fail: %s\n", dlerror()); return 1; }

    p_create = (fn_mgr_create)dlsym(mw, "WiFiManagerClientCreate");
    p_sched = (fn_mgr_schedule)dlsym(mw, "WiFiManagerClientScheduleWithRunLoop");
    p_devs = (fn_mgr_copy_devices)dlsym(mw, "WiFiManagerClientCopyDevices");
    p_getdev = (fn_mgr_get_device)dlsym(mw, "WiFiManagerClientGetDevice");
    p_setpwr = (fn_mgr_set_power)dlsym(mw, "WiFiManagerClientSetPower");
    p_getpwr = (fn_dev_get_power)dlsym(mw, "WiFiDeviceClientGetPower");
    p_scan = (fn_scan_async)dlsym(mw, "WiFiDeviceClientScanAsync");
    p_assoc = (fn_assoc_async)dlsym(mw, "WiFiDeviceClientAssociateAsync");
    p_setpw = (fn_net_set_password)dlsym(mw, "WiFiNetworkSetPassword");
    g_get_ssid = (fn_net_get_ssid)dlsym(mw, "WiFiNetworkGetSSID");
    g_get_ssid_data = (fn_net_get_ssid_data)dlsym(mw, "WiFiNetworkGetSSIDData");
    p_create_ssid = (fn_net_create_any)dlsym(mw, "WiFiNetworkCreateWithSsid");
    p_create_net = (fn_net_create)dlsym(mw, "WiFiNetworkCreate");
    p_prop = (fn_dev_copy_prop)dlsym(mw, "WiFiDeviceClientCopyProperty");

    clogf("WFJOIN syms scan=%p assoc=%p setpw=%p getSsid=%p getSsidData=%p createSsid=%p prop=%p\n",
        (void *)p_scan, (void *)p_assoc, (void *)p_setpw,
        (void *)g_get_ssid, (void *)g_get_ssid_data,
        (void *)p_create_ssid, (void *)p_prop);
    if (!p_create || !p_sched || !p_scan || !p_assoc) {
        clog("WFJOIN missing required symbols\n"); return 2;
    }

    mgr = p_create(kCFAllocatorDefault, 0);
    if (!mgr) { clog("WFJOIN manager NULL\n"); return 3; }
    p_sched(mgr, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);

    for (int i = 0; i < 15 && !dev; i++) {
        spin(1.0);
        if (p_devs) {
            if (devs) CFRelease(devs);
            devs = p_devs(mgr);
            long n = devs ? CFArrayGetCount(devs) : 0;
            if (n > 0) dev = (WFDeviceRef)CFArrayGetValueAtIndex(devs, 0);
        }
        if (!dev && p_getdev) dev = p_getdev(mgr);
    }
    if (!dev) { clog("WFJOIN no device\n"); return 4; }
    clogf("WFJOIN device=%p\n", (const void *)dev);

    if (p_getpwr && !p_getpwr(dev) && p_setpwr) {
        clog("WFJOIN power was off, powering on\n");
        p_setpwr(mgr, true);
        spin(4.0);
    }

    /* ~12 minute overall window; hotspot may be reopened during it */
    time_t deadline = time(NULL) + 720;
    int round = 0;
    int final_ok = 0;

    while (time(NULL) < deadline) {
        round++;
        if (g_found_net) { CFRelease(g_found_net); g_found_net = NULL; }

        int found = run_scan_round(dev, p_scan, round);

        WFNetworkRef target = g_found_net;
        if (!target) {
            clogf("WFJOIN round %d: '%s' not visible yet (scanErr=%ld); retry in 12s\n",
                  round, g_target_ssid, g_scan_error);
            sleep(12);
            continue;
        }

        clogf("WFJOIN round %d: target network=%p, joining\n", round, (const void *)target);
        int joined = try_associate(dev, target, p_setpw, p_assoc);

        sleep(10);
        char ip[64];
        int hasip = en0_has_ip(ip, sizeof(ip));
        log_ifaddrs("post-join");
        dump_props(dev, p_prop);

        if (joined || hasip) {
            clogf("WFJOIN SUCCESS joined=%d ip=%s\n", joined, hasip ? ip : "(none yet)");
            final_ok = 1;
            /* keep polling a little for DHCP, then finish */
            for (int i = 0; i < 15 && !hasip; i++) {
                sleep(4);
                hasip = en0_has_ip(ip, sizeof(ip));
                if (hasip) clogf("WFJOIN DHCP en0=%s\n", ip);
            }
            log_ifaddrs("final");
            dump_props(dev, p_prop);
            break;
        }

        clogf("WFJOIN round %d: join did not complete; rescanning\n", round);
        CFRelease(target);
        g_found_net = NULL;
        sleep(8);
    }

    if (!final_ok) {
        /* one last directed-create attempt for the logs */
        if (p_create_ssid) {
            size_t tlen = strlen(g_target_ssid);
            CFDataRef td = CFDataCreate(kCFAllocatorDefault,
                (const UInt8 *)g_target_ssid, (CFIndex)tlen);
            WFNetworkRef n2 = NULL;
            if (td) {
                n2 = p_create_ssid(kCFAllocatorDefault, td);
                clogf("WFJOIN CreateWithSsid(CFData) -> %p\n", (const void *)n2);
                CFRelease(td);
            }
            if (!n2) {
                CFStringRef ts = CFStringCreateWithCString(kCFAllocatorDefault,
                    g_target_ssid, kCFStringEncodingUTF8);
                n2 = p_create_ssid(kCFAllocatorDefault, ts);
                clogf("WFJOIN CreateWithSsid(CFString) -> %p\n", (const void *)n2);
                if (ts) CFRelease(ts);
            }
            if (n2) CFRelease(n2);
        }
        if (p_create_net) {
            CFStringRef ts = CFStringCreateWithCString(kCFAllocatorDefault,
                g_target_ssid, kCFStringEncodingUTF8);
            WFNetworkRef n3 = p_create_net(kCFAllocatorDefault, ts);
            clogf("WFJOIN WiFiNetworkCreate -> %p\n", (const void *)n3);
            if (n3) CFRelease(n3);
            if (ts) CFRelease(ts);
        }
        log_ifaddrs("giveup");
        clog("WFJOIN exit: no successful join within window\n");
        return 5;
    }

    clog("WFJOIN exit ok\n");
    return 0;
}
