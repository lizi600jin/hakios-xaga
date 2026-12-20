/*
 * wifiscan: a real MobileWiFi/XPC client for wifid.
 *
 * attn127 proved the Apple80211 ioctl scan path works when our shim drives it directly
 * (set10 -> firmware scan -> 46/32 BSS -> SCAN_DONE), but wifid itself never sends set10.
 * The production trigger is an XPC scan request from a client (Settings/WiFiKit):
 *
 *   WiFiManagerClientCreate -> ScheduleWithRunLoop -> CopyDevices -> SetPower(on)
 *   -> WiFiDeviceClientScanAsync -> corewifi XPC -> wifid -[WiFiXPCManager __performScan:XPCConnection:]
 *
 * Every framework symbol is resolved with dlsym so a missing/renamed API is reported
 * instead of failing at link time. Signed with wifiscan.entitlements (com.apple.wifi.manager-access,
 * application-identifier com.apple.wifid), the same ldid pattern as wifipw_test.
 * stdout/stderr go to /dev/console via the LaunchDaemon plist; we also write /dev/console
 * directly so the lines survive any stdio weirdness.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdarg.h>

typedef const void *WFManagerRef;
typedef const void *WFDeviceRef;
typedef void (*WFScanCallback)(WFDeviceRef device, CFArrayRef results, long error, void *context);

typedef WFManagerRef (*fn_mgr_create)(CFAllocatorRef allocator, int flags);
typedef void (*fn_mgr_schedule)(WFManagerRef mgr, CFRunLoopRef rl, CFStringRef mode);
typedef CFArrayRef (*fn_mgr_copy_devices)(WFManagerRef mgr);
typedef WFDeviceRef (*fn_mgr_get_device)(WFManagerRef mgr);
typedef Boolean (*fn_mgr_set_power)(WFManagerRef mgr, Boolean on);
typedef Boolean (*fn_dev_get_power)(WFDeviceRef dev);
typedef int (*fn_dev_scan_async)(WFDeviceRef dev, CFDictionaryRef options,
                                 WFScanCallback cb, void *context);

static void
clog(const char *s)
{
    int fd = open("/dev/console", O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, s, strlen(s));
        close(fd);
    }
    fputs(s, stdout);
    fflush(stdout);
}

static void
clogf(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    clog(buf);
}

static volatile int g_cb_called;

/* --- entitlement self-check: are our ldid entitlements visible to the kernel/AMFI? --- */
static void
check_self_entitlements(void)
{
	void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_NOW);
	const void *(*p_task_from_self)(CFAllocatorRef);
	CFTypeRef (*p_copy_ent)(const void *task, CFStringRef key, CFErrorRef *err);
	const void *task;
	static const char *keys[] = {
		"com.apple.wifi.manager-access",
		"com.apple.wifi.manager",
		"com.apple.wifi.setup",
		"application-identifier",
	};
	unsigned i;

	if (sec == NULL) {
		clogf("WFSCAN dlopen Security FAILED: %s\n", dlerror());
		return;
	}
	p_task_from_self = (const void *(*)(CFAllocatorRef))dlsym(sec, "SecTaskCreateFromSelf");
	p_copy_ent = (CFTypeRef (*)(const void *, CFStringRef, CFErrorRef *))
	    dlsym(sec, "SecTaskCopyValueForEntitlement");
	if (p_task_from_self == NULL || p_copy_ent == NULL) {
		clog("WFSCAN Security symbols missing\n");
		return;
	}
	task = p_task_from_self(kCFAllocatorDefault);
	clogf("WFSCAN SecTask=%p\n", task);
	if (task == NULL) {
		return;
	}
	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, keys[i], kCFStringEncodingUTF8);
		CFErrorRef err = NULL;
		CFTypeRef v = p_copy_ent(task, k, &err);
		char buf[192];
		buf[0] = 0;
		if (v != NULL) {
			CFStringRef d = CFCopyDescription(v);
			if (d != NULL) {
				CFStringGetCString(d, buf, sizeof(buf), kCFStringEncodingUTF8);
				CFRelease(d);
			}
			CFRelease(v);
		}
		clogf("WFSCAN ent %-32s = %s%s\n", keys[i], v != NULL ? buf : "MISSING",
		    err != NULL ? " (error)" : "");
		if (err != NULL) {
			CFRelease(err);
		}
		CFRelease(k);
	}
}


static void
scan_callback(WFDeviceRef device, CFArrayRef results, long error, void *context)
{
    long n = (results != NULL) ? CFArrayGetCount(results) : -1;
    (void)device;
    (void)context;
    g_cb_called = 1;
    clogf("WFSCAN callback enter error=%ld result_count=%ld\n", error, n);
    if (results != NULL) {
        long i;
        for (i = 0; i < n && i < 6; i++) {
            CFTypeRef net = CFArrayGetValueAtIndex(results, i);
            CFStringRef desc = (net != NULL) ? CFCopyDescription(net) : NULL;
            char buf[320];
            buf[0] = 0;
            if (desc != NULL) {
                CFStringGetCString(desc, buf, sizeof(buf), kCFStringEncodingUTF8);
                CFRelease(desc);
            }
            clogf("WFSCAN net[%ld] %s\n", i, buf[0] ? buf : "(no description)");
        }
    }
    clog("WFSCAN callback done; stopping runloop\n");
    CFRunLoopStop(CFRunLoopGetCurrent());
}

static void
spin(double seconds)
{
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, false);
}

int
main(int argc, char **argv)
{
    void *mw;
    fn_mgr_create p_create;
    fn_mgr_schedule p_schedule;
    fn_mgr_copy_devices p_copy_devices;
    fn_mgr_get_device p_get_device;
    fn_mgr_set_power p_set_power;
    fn_dev_get_power p_get_power;
    fn_dev_scan_async p_scan_async;
    WFManagerRef mgr = NULL;
    WFDeviceRef dev = NULL;
    CFArrayRef devs = NULL;
    int rc;
    int wait_s;

    if (getenv("OS_ACTIVITY_DT_MODE") == NULL) {
        setenv("OS_ACTIVITY_DT_MODE", "YES", 1);
        execv(argv[0], argv);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* let launchd/wifid finish coming up before touching XPC */
    wait_s = (argc > 1) ? atoi(argv[1]) : 30;
    clogf("WFSCAN wifiscan start pid=%d, sleeping %ds for wifid\n", (int)getpid(), wait_s);
    sleep((unsigned)wait_s);

    mw = dlopen("/System/Library/PrivateFrameworks/MobileWiFi.framework/MobileWiFi", RTLD_NOW);
    if (mw == NULL) {
        clogf("WFSCAN dlopen MobileWiFi FAILED: %s\n", dlerror());
        return 1;
    }
    clog("WFSCAN dlopen MobileWiFi ok\n");

    p_create = (fn_mgr_create)dlsym(mw, "WiFiManagerClientCreate");
    p_schedule = (fn_mgr_schedule)dlsym(mw, "WiFiManagerClientScheduleWithRunLoop");
    p_copy_devices = (fn_mgr_copy_devices)dlsym(mw, "WiFiManagerClientCopyDevices");
    p_get_device = (fn_mgr_get_device)dlsym(mw, "WiFiManagerClientGetDevice");
    p_set_power = (fn_mgr_set_power)dlsym(mw, "WiFiManagerClientSetPower");
    p_get_power = (fn_dev_get_power)dlsym(mw, "WiFiDeviceClientGetPower");
    p_scan_async = (fn_dev_scan_async)dlsym(mw, "WiFiDeviceClientScanAsync");

    clogf("WFSCAN syms create=%p schedule=%p copyDevs=%p getDev=%p setPower=%p getPower=%p scanAsync=%p\n",
        (void *)p_create, (void *)p_schedule, (void *)p_copy_devices, (void *)p_get_device,
        (void *)p_set_power, (void *)p_get_power, (void *)p_scan_async);

    if (p_create == NULL || p_schedule == NULL || p_scan_async == NULL) {
        clog("WFSCAN missing required symbols, cannot proceed\n");
        return 2;
    }

    mgr = p_create(kCFAllocatorDefault, 0);
    clogf("WFSCAN manager=%p\n", (const void *)mgr);
    if (mgr == NULL) {
        clog("WFSCAN WiFiManagerClientCreate returned NULL\n");
        return 3;
    }
    p_schedule(mgr, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    clog("WFSCAN scheduled on current runloop\n");

    /* give the device-attachment callback time to populate the device list */
    for (int i = 0; i < 15 && dev == NULL; i++) {
        spin(1.0);
        if (p_copy_devices != NULL) {
            if (devs != NULL) CFRelease(devs);
            devs = p_copy_devices(mgr);
            long n = (devs != NULL) ? CFArrayGetCount(devs) : 0;
            if (i == 0 || n > 0)
                clogf("WFSCAN copyDevices try=%d count=%ld\n", i, n);
            if (n > 0)
                dev = (WFDeviceRef)CFArrayGetValueAtIndex(devs, 0);
        }
        if (dev == NULL && p_get_device != NULL) {
            dev = p_get_device(mgr);
            if (dev != NULL)
                clogf("WFSCAN getDevice -> %p\n", (const void *)dev);
        }
    }

    if (dev == NULL) {
        clog("WFSCAN no WiFiDeviceClient after 15s; still trying scan with NULL device is pointless, exit\n");
        return 4;
    }
    clogf("WFSCAN device=%p\n", (const void *)dev);

    if (p_get_power != NULL) {
        Boolean pw = p_get_power(dev);
        clogf("WFSCAN device power(before)=%d\n", (int)pw);
        if (!pw && p_set_power != NULL) {
            Boolean pr = p_set_power(mgr, true);
            clogf("WFSCAN WiFiManagerClientSetPower(on) -> %d\n", (int)pr);
            spin(3.0);
            clogf("WFSCAN device power(after)=%d\n", (int)p_get_power(dev));
        }
    } else if (p_set_power != NULL) {
        Boolean pr = p_set_power(mgr, true);
        clogf("WFSCAN setPower(on) -> %d (no getPower)\n", (int)pr);
        spin(3.0);
    }

    g_cb_called = 0;
    check_self_entitlements();

    /* attempt 1: NULL options (what attn129 used) */
    rc = p_scan_async(dev, NULL, scan_callback, NULL);
    clogf("WFSCAN ScanAsync(NULL) rc=%d errno=%d\n", rc, errno);
    for (int i = 0; i < 8 && !g_cb_called; i++)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);

    if (!g_cb_called) {
        /* attempt 2: empty dictionary */
        CFMutableDictionaryRef opts = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        rc = p_scan_async(dev, opts, scan_callback, NULL);
        clogf("WFSCAN ScanAsync({}) rc=%d errno=%d\n", rc, errno);
        for (int i = 0; i < 12 && !g_cb_called; i++)
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
        CFRelease(opts);
    }

    /* attn131: repeat the working variant 3 more times, 12s apart. If wifid really
     * drives the firmware each time, HKHB set10 climbs by one per scan; if it serves
     * from its scan cache the counter stays flat.
     */
    {
        CFMutableDictionaryRef opts;
        opts = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        for (int round = 1; round <= 3; round++) {
            sleep(12);
            g_cb_called = 0;
            rc = p_scan_async(dev, opts, scan_callback, NULL);
            clogf("WFSCAN round%d ScanAsync({}) rc=%d\n", round, rc);
            for (int i = 0; i < 15 && !g_cb_called; i++)
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
            clogf("WFSCAN round%d done cb=%d\n", round, (int)g_cb_called);
        }
        CFRelease(opts);
    }

    if (!g_cb_called) {
        /* attempt 3: sync variant, blocks until the scan finishes or errors out */
        int (*p_scan_sync)(WFDeviceRef, CFDictionaryRef, WFScanCallback, void *);
        p_scan_sync = (int (*)(WFDeviceRef, CFDictionaryRef, WFScanCallback, void *))
            dlsym(mw, "WiFiDeviceClientScan");
        clogf("WFSCAN scanSync sym=%p\n", (void *)p_scan_sync);
        if (p_scan_sync != NULL) {
            rc = p_scan_sync(dev, NULL, scan_callback, NULL);
            clogf("WFSCAN Scan(NULL) rc=%d errno=%d\n", rc, errno);
        }
    }

    if (!g_cb_called) {
        /* attempt 4: power-cycle then retry, in case the manager needs a transition */
        if (p_set_power != NULL) {
            clog("WFSCAN power cycle off/on then retry\n");
            p_set_power(mgr, false);
            spin(3.0);
            p_set_power(mgr, true);
            spin(5.0);
            rc = p_scan_async(dev, NULL, scan_callback, NULL);
            clogf("WFSCAN ScanAsync(after cycle) rc=%d errno=%d\n", rc, errno);
            for (int i = 0; i < 15 && !g_cb_called; i++)
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0, false);
        }
    }

    clogf("WFSCAN end cb_called=%d\n", (int)g_cb_called);
    clog("WFSCAN wifiscan exit\n");
    return 0;
}
