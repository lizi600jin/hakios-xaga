/*
 * HakiosMetal —— Metal 插件的发现链外壳（骨架，未编译、未上真机）。
 *
 * 结构与门控取自本仓库老树（hackios-mtk，Adreno 642L 版）的 userland/src/HakiosMetal.m：
 * 类在 bundle 加载时用 objc_allocateClassPair(_MTLDevice) 现造（SDK 的 Metal.tbd 里没有 _MTLDevice），
 * 声明 MTLDevice 与私有的 MTLDeviceSPI，缺的方法走 forwardInvocation 记一行"asked and not implemented"再回零，
 * 进程放行由 boot-arg metal=N（1 只放 metal_test/smoke，2 除 backboardd 外都放，3 全放）+ bundle 旁的
 * HakiosMetal.clients 文件决定。
 *
 * 设备本体走另一条路：不自己实现 Metal 对象图，而是把 metal2vulkan（UniXNU/AdrenoMetal，MIT）+ Mesa PanVK
 * 造出来的设备对象交还给 Metal，再补答 acceleratorPort（见 docs/GPU-M1-REFERENCE-ALIGNMENT.md）。
 *
 * 未验证：本仓库环境没有 clang / 没有 iOS SDK，一行都没编译过，也从未在真机加载。
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "HakiosMetalBridge.h"

static Class gBase;                  /* Metal 私有的 _MTLDevice */
static unsigned gPort;               /* 内核发布属性的那个 IOAcceleratorES 端口 */
static id gDevice;                   /* 交还给 Metal 的设备（桥给的） */
static Protocol *gProtocols[64];
static unsigned gProtocolCount;

static void
hk_say(NSString *text)
{
	NSLog(@"HakiosMetal: %@", text);
	static FILE *out;                    /* 沙盒里拿不到控制台时留一份文件 */
	if (out == NULL) {
		char path[256];
		NSString *temp = NSTemporaryDirectory();
		snprintf(path, sizeof path, "%s/hakiosmetal-%s.log",
		    temp.length ? temp.fileSystemRepresentation : "/tmp", getprogname());
		out = fopen(path, "a");
	}
	if (out != NULL) {
		fprintf(out, "%s\n", text.UTF8String);
		fflush(out);
	}
}

/* The bridge reports every unimplemented selector here before Metal raises on it: one line each. */
static void
hk_bridge_missing(const char *cls, const char *selector)
{
	hk_say([NSString stringWithFormat:@"bridge: %s does not implement %s",
	    cls ? cls : "?", selector ? selector : "?"]);
}

/* The process's first problem, one line: a refusal or a gap the front end noted. */
static void
hk_bridge_problem(const char *text)
{
	if (text != NULL)
		hk_say([NSString stringWithFormat:@"bridge: first problem: %s", text]);
}

static void
hk_bridge_console(const char *line)
{
	if (line != NULL)
		hk_say([NSString stringWithFormat:@"bridge: %s", line]);
}

/* ---------------------------------------------------------------- 放行：金属门 + 名单 */

/* 名单就在 bundle 里：<Extensions>/HakiosMetal.bundle/HakiosMetal.clients（与 build-bundle.sh 一致）。
 * iOS 的 bundle 是扁平目录（HakiosMetal.bundle/HakiosMetal），所以只剥一次文件名：再剥一次就跑到
 * bundle 外面，成了 <Extensions>/HakiosMetal.clients —— 那个文件没人打包。 */
static BOOL
hk_listed_in_bundle(const char *name)
{
	Dl_info info;
	char path[1024], line[256];
	char *slash;
	FILE *file;
	BOOL listed = NO;

	if (dladdr((const void *)&hk_listed_in_bundle, &info) == 0 || info.dli_fname == NULL)
		return NO;
	strlcpy(path, info.dli_fname, sizeof(path));
	if ((slash = strrchr(path, '/')) == NULL) return NO;
	*slash = '\0';                       /* .../HakiosMetal.bundle */
	strlcat(path, "/HakiosMetal.clients", sizeof path);
	if ((file = fopen(path, "r")) == NULL) return NO;
	while (!listed && fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, " \t\r\n#")] = '\0';
		listed = strcmp(line, "*") == 0 || (line[0] != '\0' && strcmp(line, name) == 0);
	}
	fclose(file);
	return listed;
}

static BOOL
hk_shown_to_this_process(void)
{
	char args[1024] = "";
	size_t size = sizeof(args) - 1;
	const char *name = getprogname();
	int level = 1;

	if (name == NULL)
		return NO;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) == 0) {
		const char *at = strstr(args, "metal=");
		if (at != NULL)
			level = atoi(at + 6);
	}
	if (level >= 3 || (level == 2 && strcmp(name, "backboardd") != 0) ||
	    (level == 1 && (strcmp(name, "metal_smoke") == 0 || strcmp(name, "metal_render_smoke") == 0 || strcmp(name, "metal_test") == 0)))
		return YES;
	if (hk_listed_in_bundle(name)) {
		hk_say([NSString stringWithFormat:@"%s is shown the device: HakiosMetal.clients beside the bundle names it", name]);
		return YES;
	}
	hk_say([NSString stringWithFormat:@"%s is not shown the device (metal=%d; 1 is smoke/test only, 2 all but backboardd, 3 all)",
	    name, level]);
	return NO;
}

/* ---------------------------------------------------------------- 缺方法的转发：按签名回零并记一行 */

static id
hk_signature(id self, SEL _cmd, SEL selector)
{
	for (unsigned i = 0; i < gProtocolCount; i++) {
		for (int required = 1; required >= 0; required--) {
			struct objc_method_description d = protocol_getMethodDescription(gProtocols[i], selector, required, YES);
			if (d.name != NULL && d.types != NULL) {
				id (*make)(Class, SEL, const char *) = (id (*)(Class, SEL, const char *))objc_msgSend;
				return make(objc_getClass("NSMethodSignature"),
				    sel_registerName("signatureWithObjCTypes:"), d.types);
			}
		}
	}
	struct objc_super sup = { self, gBase };
	id (*send)(struct objc_super *, SEL, SEL) = (id (*)(struct objc_super *, SEL, SEL))objc_msgSendSuper;
	(void)_cmd;
	return send(&sup, sel_registerName("methodSignatureForSelector:"), selector);
}

static void
hk_forward(id self, SEL _cmd, id invocation)
{
	static NSMutableSet *seen;
	SEL selector = ((SEL (*)(id, SEL))objc_msgSend)(invocation, sel_registerName("selector"));
	id signature = ((id (*)(id, SEL))objc_msgSend)(invocation, sel_registerName("methodSignature"));
	NSUInteger length = ((NSUInteger (*)(id, SEL))objc_msgSend)(signature, sel_registerName("methodReturnLength"));
	NSString *name = NSStringFromSelector(selector);

	(void)self; (void)_cmd;
	@synchronized(gBase) {
		if (seen == nil) seen = [NSMutableSet new];
		if (![seen containsObject:name]) {
			[seen addObject:name];
			const char *encoding = ((const char *(*)(id, SEL))objc_msgSend)(signature, sel_registerName("methodReturnType"));
			hk_say([NSString stringWithFormat:@"asked and not implemented: -%@ (returns %lu bytes, type %s; answered with zero)",
			    name, (unsigned long)length, encoding ? encoding : "?"]);
		}
	}
	if (length != 0) {
		void *zero = calloc(1, length);
		((void (*)(id, SEL, void *))objc_msgSend)(invocation, sel_registerName("setReturnValue:"), zero);
		free(zero);
	}
}

/* ---------------------------------------------------------------- 设备外壳 */

/* A root smoke test must not leave a shared /tmp/hakios-m2v (0700) that
 * prevents mobile from creating its runtime cache. Check the actual write,
 * and prefer the app's cache/temp directories when confstr is unavailable. */
static NSString *
hk_cache_directory(void)
{
	NSMutableArray *roots = [NSMutableArray array];
	char userCache[1024] = {};
	size_t count = confstr(_CS_DARWIN_USER_CACHE_DIR, userCache, sizeof userCache);
	if (count > 1 && count <= sizeof userCache)
		[roots addObject:[NSString stringWithUTF8String:userCache]];
	[roots addObjectsFromArray:NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES)];
	NSString *temp = NSTemporaryDirectory();
	if (temp.length) [roots addObject:temp];
	[roots addObject:@"/tmp"];
	for (NSString *root in roots) {
		NSString *path = [root stringByAppendingPathComponent:
		    [NSString stringWithFormat:@"hakios-m2v-%u", (unsigned)geteuid()]];
		NSError *error = nil;
		if (![[NSFileManager defaultManager] createDirectoryAtPath:path withIntermediateDirectories:YES
		    attributes:@{NSFilePosixPermissions: @0700} error:&error]) {
			hk_say([NSString stringWithFormat:@"cache refused %@: %@", path, error]);
			continue;
		}
		NSString *probe = [path stringByAppendingPathComponent:@".write-XXXXXX"];
		char *name = strdup(probe.fileSystemRepresentation);
		int fd = name ? mkstemp(name) : -1;
		int saved = name ? errno : ENOMEM;
		if (fd >= 0) { close(fd); unlink(name); }
		free(name);
		if (fd >= 0) return path;
		hk_say([NSString stringWithFormat:@"cache not writable %@: %s", path, strerror(saved)]);
	}
	return nil;
}

static id
hk_device_init(id self, SEL _cmd, unsigned port)
{
	struct objc_super sup = { self, gBase };
	id (*send)(struct objc_super *, SEL) = (id (*)(struct objc_super *, SEL))objc_msgSendSuper;

	self = send(&sup, @selector(init));
	gPort = port;
	hk_say([NSString stringWithFormat:@"a device for the accelerator port %u (%@)", port,
	    self ? @"shell made" : @"_MTLDevice's init gave nil"]);
	if (self == nil)
		return nil;

	if (!hk_shown_to_this_process())
		return nil;

	/* 真正的设备来自桥（metal2vulkan + PanVK）；桥没有设备时返回 nil，Metal 会把插件丢掉，不会拿到半成品。 */
	NSString *bundle = nil;
	Dl_info dli;
	if (dladdr((const void *)&hk_device_init, &dli) != 0 && dli.dli_fname != NULL) {
		bundle = [[NSString stringWithUTF8String:dli.dli_fname] stringByDeletingLastPathComponent];
	}
	if (bundle == nil || bundle.length == 0) {
		bundle = [[NSBundle bundleForClass:[self class]] bundlePath];
	}
	NSString *icd = nil;
	const char *env_icd = getenv("HAKIOS_VULKAN_ICD");
	if (env_icd != NULL && env_icd[0] != '\0') {
		icd = [NSString stringWithUTF8String:env_icd];
	} else {
		icd = [bundle stringByAppendingPathComponent:@"libvulkan_panfrost.dylib"];
		if (access(icd.UTF8String, R_OK) != 0 &&
		    access("/private/var/hakios/libvulkan_panfrost.dylib", R_OK) == 0) {
			icd = @"/private/var/hakios/libvulkan_panfrost.dylib";
		}
	}
	uint64_t registryID = 0;
	id device = nil;

	if (port != 0) {
		if (void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL)) {
			if (auto retain = (int (*)(unsigned))dlsym(iokit, "IOObjectRetain"))
				retain(port);
			if (auto entryID = (int (*)(unsigned, uint64_t *))dlsym(iokit, "IORegistryEntryGetRegistryEntryID"))
				entryID(port, &registryID);
		}
	}

	NSString *cache = hk_cache_directory();
	if (cache == nil) {
		hk_say(@"no writable cache for the bridge");
		return nil;
	}
	hk_say([NSString stringWithFormat:@"open bridge uid=%u icd=%@ cache=%@ registry=%llu",
	    (unsigned)geteuid(), icd, cache, (unsigned long long)registryID]);

	/* Real entry point of the bridge (Ken-u/MaliMetal frontend, MIT): no missing_out buffer, the
	 * unimplemented selectors and the reasons go through hooks instead. */
	native_bridge_metal_set_console(hk_bridge_console);
	native_bridge_metal_problem_hook = hk_bridge_problem;
	@try {
		device = native_bridge_metal_open(icd.UTF8String, cache.fileSystemRepresentation, registryID, hk_bridge_missing);
	} @catch (NSException *e) {
		hk_say([NSString stringWithFormat:@"exception: %@", e.description]);
		device = nil;
	}
	if (device == nil) {
		char problem[192] = "", status[192] = "";
		native_bridge_metal_first_problem(problem, sizeof problem);
		native_bridge_metal_status(status, sizeof status);
		hk_say([NSString stringWithFormat:@"no device from the bridge: %s (%s)",
		    problem[0] ? problem : "native_bridge_metal_open returned nil", status]);
		return nil;
	}
	gDevice = device;
	hk_say([NSString stringWithFormat:@"device: %@", [device name]]);
	hk_say([NSString stringWithFormat:@"Flutter featureSet=5: %d; Apple1: %d",
	    (int)[device supportsFeatureSet:(MTLFeatureSet)5],
	    (int)[device supportsFamily:(MTLGPUFamily)1001]]);

	/* Metal 的 _MTLDevice 自答 acceleratorPort，但它的 state 从未初始化；返回的对象被问到时补答端口。 */
	class_replaceMethod(object_getClass(device), sel_registerName("acceleratorPort"),
	    imp_implementationWithBlock(^unsigned(id d) { (void)d; return port; }), "I16@0:8");

	/*
	 * DSH diagnostic: the runtime's own counters, twice, without waiting for the process to end.
	 * The bridge's status line alone cannot say whether the application ever committed work: a
	 * Flutter window that comes up black is either "nothing was submitted" or "something was
	 * submitted and the GPU drew black", and c/D/F separate the two.
	 */
	for (NSNumber *delay in @[@3.0, @8.0]) {
		dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
		    (int64_t)(delay.doubleValue * NSEC_PER_SEC)),
		    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
			char status[256] = "", formats[192] = "";
			native_bridge_metal_status(status, sizeof status);
			native_bridge_metal_formats(formats, sizeof formats);
			hk_say([NSString stringWithFormat:@"COUNTERS @%.0fs %s | %s",
			    delay.doubleValue, status, formats]);
		});
	}
	return device;
}

static id
hk_device_name(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return @"HakiOS Mali-G610 (Metal over metal2vulkan + PanVK)";
}

static uint64_t
hk_device_registry_id(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return gPort;
}

static uint64_t
hk_device_max_buffer_length(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return 256ull << 20;              /* 与老树同值：不是承诺，只是 Metal 的上限问询 */
}

static uint64_t
hk_device_dedicated_memory(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return 0;                          /* UMA：没有独立显存 */
}

static uint64_t
hk_device_shared_memory(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return 1ull << 30;                 /* CoreImage 的 CIMetalDeviceGetLimits 要求非零 */
}

static BOOL
hk_no(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return NO;
}

static BOOL
hk_yes(id self, SEL _cmd)
{
	(void)self; (void)_cmd;
	return YES;
}

static BOOL
hk_no_feature_set(id self, SEL _cmd, NSUInteger set)
{
	(void)self; (void)_cmd; (void)set;
	return NO;
}

/* ---------------------------------------------------------------- 注册（加载时，且只对本进程放行时） */

__attribute__((constructor)) static void
hk_register_device(void)
{
	Class device;

	if (!hk_shown_to_this_process())
		return;
	gBase = objc_getClass("_MTLDevice");
	if (gBase == Nil) {
		hk_say(@"this system has no _MTLDevice: no device class is registered");
		return;
	}
	if (objc_getClass("HakiosMetalDevice") != Nil)
		return;
	device = objc_allocateClassPair(gBase, "HakiosMetalDevice", 0);
	if (device == Nil) {
		hk_say(@"could not make the class HakiosMetalDevice");
		return;
	}
	/* MTLAddDevice 断言 conformsToProtocol:MTLDevice；_MTLDevice 自己不声明，类来声明。 */
	class_addProtocol(device, @protocol(MTLDevice));
	gProtocols[gProtocolCount++] = @protocol(MTLDevice);
	/* 第二轮断言的是私有 MTLDeviceSPI：SDK 里没有，按名字从系统 Metal 里取。 */
	static const char *const privateProtocols[] = { "MTLDeviceSPI", NULL };
	for (const char *const *name = privateProtocols; *name != NULL; name++) {
		Protocol *protocol = objc_getProtocol(*name);
		if (protocol != NULL && gProtocolCount < sizeof(gProtocols) / sizeof(gProtocols[0])) {
			class_addProtocol(device, protocol);
			gProtocols[gProtocolCount++] = protocol;
		} else {
			hk_say([NSString stringWithFormat:@"the protocol %s is not in this system's Metal", *name]);
		}
	}
	class_addMethod(device, @selector(initWithAcceleratorPort:), (IMP)hk_device_init, "@@:I");
	class_addMethod(device, @selector(name), (IMP)hk_device_name, "@@:");
	class_addMethod(device, sel_registerName("registryID"), (IMP)hk_device_registry_id, "Q@:");
	class_addMethod(device, sel_registerName("maxBufferLength"), (IMP)hk_device_max_buffer_length, "Q@:");
	class_addMethod(device, sel_registerName("dedicatedMemorySize"), (IMP)hk_device_dedicated_memory, "Q@:");
	class_addMethod(device, sel_registerName("sharedMemorySize"), (IMP)hk_device_shared_memory, "Q@:");
	class_addMethod(device, sel_registerName("hasUnifiedMemory"), (IMP)hk_yes, "B@:");
	class_addMethod(device, sel_registerName("isLowPower"), (IMP)hk_no, "B@:");
	class_addMethod(device, sel_registerName("isRemovable"), (IMP)hk_no, "B@:");
	class_addMethod(device, sel_registerName("isHeadless"), (IMP)hk_no, "B@:");
	class_addMethod(device, sel_registerName("supportsFeatureSet:"), (IMP)hk_no_feature_set, "B@:Q");
	class_addMethod(device, sel_registerName("methodSignatureForSelector:"), (IMP)hk_signature, "@@::");
	class_addMethod(device, sel_registerName("forwardInvocation:"), (IMP)hk_forward, "v@:@");
	objc_registerClassPair(device);
	hk_say(@"the class HakiosMetalDevice is registered (a subclass of _MTLDevice)");
}
