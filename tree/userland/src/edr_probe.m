/*
 * edr_probe: dump the display/EDR surface the HDR path depends on.
 *
 * Read-only diagnostic. It asks IOKit for the IOMobileFramebuffer properties (the
 * display capability keys CoreBrightness/CoreAnimation look for), dumps the
 * IORegistry display node, and asks CoreAnimation's CADisplay for its EDR
 * headroom/nits KVC values where present. No hardware register writes.
 */
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <dlfcn.h>

static void
print_cf(const char *label, CFTypeRef obj, NSUInteger limit)
{
	CFStringRef desc;
	char buf[2048];

	if (obj == NULL) {
		printf("%s = (null)\n", label);
		return;
	}
	desc = CFCopyDescription(obj);
	if (desc == NULL) {
		printf("%s = <no description>\n", label);
		return;
	}
	if (!CFStringGetCString(desc, buf, sizeof(buf), kCFStringEncodingUTF8)) {
		buf[0] = '<'; buf[1] = 'u'; buf[2] = 'n'; buf[3] = 'c'; buf[4] = 'o'; buf[5] = 'n';
		buf[6] = 'v'; buf[7] = '>'; buf[8] = '\0';
	}
	if (limit != 0 && strlen(buf) > limit) {
		buf[limit] = '\0';
	}
	printf("%s = %s\n", label, buf);
	CFRelease(desc);
}

static void
dump_dict(const char *tag, CFDictionaryRef dict)
{
	CFIndex n, i;
	const void **keys, **vals;

	if (dict == NULL) {
		printf("%s: no properties\n", tag);
		return;
	}
	n = CFDictionaryGetCount(dict);
	printf("%s: %ld properties\n", tag, (long)n);
	if (n <= 0 || n > 256) return;
	keys = malloc(sizeof(void *) * (size_t)n);
	vals = malloc(sizeof(void *) * (size_t)n);
	if (!keys || !vals) { free(keys); free(vals); return; }
	CFDictionaryGetKeysAndValues(dict, keys, vals);
	for (i = 0; i < n; i++) {
		char kbuf[256];
		CFStringRef ks = CFCopyDescription(keys[i]);
		if (ks && CFStringGetCString(ks, kbuf, sizeof(kbuf), kCFStringEncodingUTF8)) {
			char label[300];
			snprintf(label, sizeof(label), "%s.%s", tag, kbuf);
			print_cf(label, vals[i], 360);
		}
		if (ks) CFRelease(ks);
	}
	free(keys);
	free(vals);
}

static void
dump_service(io_service_t svc, const char *tag)
{
	CFMutableDictionaryRef props = NULL;
	io_name_t name = "";
	io_name_t cls = "";

	IOObjectGetClass(svc, cls);
	IORegistryEntryGetName(svc, name);
	printf("service %s: class=%s name=%s\n", tag, cls, name);
	if (IORegistryEntryCreateCFProperties(svc, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
		dump_dict(tag, props);
		CFRelease(props);
	}
}

static void
probe_iokit(void)
{
	io_iterator_t it = 0;
	io_service_t svc;
	const char *classes[] = { "IOMobileFramebuffer", "IOFramebuffer", "IODisplay" };
	io_registry_entry_t disp;

	for (unsigned c = 0; c < sizeof(classes) / sizeof(classes[0]); c++) {
		if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching(classes[c]), &it) == KERN_SUCCESS) {
			while ((svc = IOIteratorNext(it)) != 0) {
				dump_service(svc, classes[c]);
				IOObjectRelease(svc);
			}
			IOObjectRelease(it);
		}
	}
	disp = IORegistryEntryFromPath(MACH_PORT_NULL, "IOService:/arm-io/disp0");
	if (disp != 0) {
		CFMutableDictionaryRef props = NULL;
		printf("service disp0 path: found\n");
		if (IORegistryEntryCreateCFProperties(disp, &props, kCFAllocatorDefault, 0) == KERN_SUCCESS && props) {
			dump_dict("disp0", props);
			CFRelease(props);
		}
		IOObjectRelease(disp);
	} else {
		printf("service disp0 path: not found\n");
	}
}


static Method
find_method_chain(Class cls, const char *name)
{
	for (Class c = cls; c != Nil; c = class_getSuperclass(c)) {
		Method m = class_getInstanceMethod(c, sel_registerName(name));
		if (m != NULL) return m;
	}
	return NULL;
}

static void
list_cadisplay_methods(Class cls)
{
	static const char *keys[] = { "edr", "headroom", "nits", "bright", "gamut", "hdr", "color", "maximum" };
	for (Class c = cls; c != Nil && c != objc_getClass("NSObject"); c = class_getSuperclass(c)) {
		unsigned count = 0;
		Method *ms = class_copyMethodList(c, &count);
		for (unsigned i = 0; i < count; i++) {
			const char *name = sel_getName(method_getName(ms[i]));
			char lower[160];
			unsigned j;
			for (j = 0; j + 1 < sizeof(lower) && name[j]; j++) {
				char ch = name[j];
				lower[j] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
			}
			lower[j] = 0;
			for (unsigned k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
				if (strstr(lower, keys[k]) != NULL) {
					const char *enc = method_getTypeEncoding(ms[i]);
					printf("CADisplay.method[%s] enc=%s\n", name, enc ? enc : "?");
					break;
				}
			}
		}
		if (ms) free(ms);
	}
}

static void
probe_cadisplay(void)
{
	void *ca = dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_NOW | RTLD_GLOBAL);
	Class cls;
	id disp;
	SEL main_sel, value_sel;
	NSString *keys[] = {
		@"currentEDRHeadroom", @"potentialEDRHeadroom", @"referenceEDRHeadroom",
		@"edrHeadroom", @"maximumExtendedDynamicRangeColorComponentValue",
		@"maximumPotentialExtendedDynamicRangeColorComponentValue",
		@"maximumReferenceExtendedDynamicRangeColorComponentValue",
		@"maximumFramesPerSecond", @"nativeBounds", @"bounds", @"name",
	};

	if (ca == NULL) { printf("QuartzCore: dlopen failed\n"); return; }
	cls = objc_getClass("CADisplay");
	main_sel = sel_registerName("mainDisplay");
	value_sel = sel_registerName("valueForKey:");
	if (cls == NULL) { printf("CADisplay: class missing\n"); return; }
	disp = ((id (*)(id, SEL))objc_msgSend)((id)cls, main_sel);
	if (disp == nil) { printf("CADisplay: mainDisplay nil\n"); return; }
	printf("CADisplay: mainDisplay=%p\n", (__bridge void *)disp);
	list_cadisplay_methods(cls);
	for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		@try {
			id v = ((id (*)(id, SEL, id))objc_msgSend)(disp, value_sel, keys[i]);
			printf("CADisplay.KVC[%s] = %s\n", [keys[i] UTF8String], v ? [[v description] UTF8String] : "(nil)");
		} @catch (id ex) {
			printf("CADisplay.KVC[%s] = <exception>\n", [keys[i] UTF8String]);
		}
	}
	{
		const char *obj_sels[] = { "supportedHDRModes", "allowedHDRModes", "preferredHDRModes", "colorMode", "currentMode" };
		for (unsigned i = 0; i < sizeof(obj_sels) / sizeof(obj_sels[0]); i++) {
			Method m = find_method_chain(cls, obj_sels[i]);
			if (m == NULL) { printf("CADisplay.%s = <absent>\n", obj_sels[i]); continue; }
			id v = ((id (*)(id, SEL))objc_msgSend)(disp, method_getName(m));
			printf("CADisplay.%s = %s\n", obj_sels[i], v ? [[v description] UTF8String] : "(nil)");
		}
		Method sm = find_method_chain(cls, "supportsExtendedColors");
		if (sm != NULL)
			printf("CADisplay.supportsExtendedColors = %d\n",
			    (int)((BOOL (*)(id, SEL))objc_msgSend)(disp, method_getName(sm)));
	}
	{
		const char *cands[] = { "currentEDRHeadroom", "potentialEDRHeadroom", "referenceEDRHeadroom",
			"maximumFramesPerSecond", "refreshRate", "maximumBitDepth", "maximumEDRHeadroom" };
		for (unsigned i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
			Method m = find_method_chain(cls, cands[i]);
			if (m == NULL) continue;
			const char *enc = method_getTypeEncoding(m);
			if (method_getNumberOfArguments(m) == 2 && enc != NULL) {
				char ret = enc[0];
				if (ret == 'd') {
					double v = ((double (*)(id, SEL))objc_msgSend)(disp, method_getName(m));
					printf("CADisplay.call[%s] = %.6f\n", cands[i], v);
				} else if (ret == 'f') {
					float v = ((float (*)(id, SEL))objc_msgSend)(disp, method_getName(m));
					printf("CADisplay.call[%s] = %.6f\n", cands[i], (double)v);
				} else if (ret == 'Q' || ret == 'q' || ret == 'I' || ret == 'i' || ret == 'B') {
					unsigned long v = ((unsigned long (*)(id, SEL))objc_msgSend)(disp, method_getName(m));
					printf("CADisplay.call[%s] = %lu\n", cands[i], v);
				} else {
					printf("CADisplay.call[%s] skipped (ret=%c enc=%s)\n", cands[i], ret, enc);
				}
			}
		}
	}
}

static void
probe_libedr(void)
{
	const char *paths[] = {
		"/System/Library/PrivateFrameworks/libEDR.framework/libEDR",
		"/System/Library/PrivateFrameworks/CoreBrightness.framework/CoreBrightness",
	};
	for (unsigned p = 0; p < sizeof(paths) / sizeof(paths[0]); p++) {
		void *h = dlopen(paths[p], RTLD_NOW | RTLD_GLOBAL);
		if (h == NULL) {
			printf("dlopen %s: failed (%s)\n", paths[p], dlerror() ? dlerror() : "?");
			continue;
		}
		printf("dlopen %s: ok\n", paths[p]);
		if (strstr(paths[p], "libEDR") != NULL) {
			const char *syms[] = {
				"EDRIsEnabled", "EDRGetDisplayHeadroom", "EDRGetDisplayMaxLuminance",
				"EDRGetDisplayBrightness", "EDRCreateClientForDisplay",
				"EDRGetDefaultMinScalingFactor", "EDRGetAmbientIlluminance",
			};
			for (unsigned i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
				printf("  libEDR.%s = %s\n", syms[i], dlsym(h, syms[i]) ? "present" : "absent");
			}
		}
	}
}

int
main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("edr_probe: begin (read-only)\n");
	probe_iokit();
	probe_cadisplay();
	probe_libedr();
	printf("edr_probe: end\n");
	return 0;
}