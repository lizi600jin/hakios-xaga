/*
 * metal_smoke —— Phase M1 的探针（骨架，未编译）。
 *
 * 只问三件事，不做任何绘制：
 *   1. MTLCreateSystemDefaultDevice() 是否返回设备（metal=1 + HakiosMetal.clients 放行时才有）
 *   2. 设备名、registryID、maxBufferLength、dedicated/sharedMemorySize
 *   3. 命令队列能不能建（建不出来就是下一道墙，日志里会有 asked and not implemented 那一行）
 *
 * 编译与运行都要在真机镜像里（把本文件编成 /redwood/bin/metal_smoke，boot-arg 带 metal=1）；
 * 本仓库的云 VM 没有 clang / iOS SDK，这一行没被编译过。
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

@protocol HakiosMTLDeviceSPI <NSObject>
@optional
- (uint64_t)dedicatedMemorySize;
- (uint64_t)sharedMemorySize;
@end

static id<MTLDevice>
open_device(void)
{
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	if (device != nil) {
		printf("metal_smoke: opened via MTLCreateSystemDefaultDevice()\n");
		return device;
	}
	const char *bpath = getenv("HAKIOS_METAL_BUNDLE");
	if (bpath == NULL || bpath[0] == '\0')
		bpath = "/private/var/hakios/HakiosMetal.bundle";
	NSString *nsPath = [NSString stringWithUTF8String:bpath];
	NSBundle *bundle = [NSBundle bundleWithPath:nsPath];
	if (bundle == nil || ![bundle load]) {
		/* Also try direct dlopen if bpath is a Mach-O or NSBundle lacks Info.plist */
		NSString *bin = [nsPath hasSuffix:@".bundle"]
		    ? [nsPath stringByAppendingPathComponent:@"HakiosMetal"]
		    : nsPath;
		void *h = dlopen(bin.UTF8String, RTLD_NOW | RTLD_GLOBAL);
		if (h == NULL) {
			printf("metal_smoke: bundle load failed (%s): %s\n", bin.UTF8String, dlerror());
			return nil;
		}
	}
	Class cls = NSClassFromString(@"HakiosMetalDevice");
	if (cls == Nil) {
		printf("metal_smoke: HakiosMetalDevice class not registered after loading %s\n", bpath);
		return nil;
	}
	printf("metal_smoke: opened directly via %s (hot-test fallback)\n", bpath);
	id raw = [cls alloc];
	id (*initPort)(id, SEL, unsigned) = (id (*)(id, SEL, unsigned))objc_msgSend;
	return (id<MTLDevice>)initPort(raw, sel_registerName("initWithAcceleratorPort:"), 0u);
}

int
main(void)
{
	@autoreleasepool {
		id<MTLDevice> device = open_device();

		if (device == nil) {
			printf("metal_smoke: no device (metal=1 not set, or this process is not in HakiosMetal.clients)\n");
			return 1;
		}
		printf("metal_smoke: device \"%s\"\n", [[device name] UTF8String]);
		printf("metal_smoke: registryID %llu\n",
		    (unsigned long long)(uint64_t)[device registryID]);
		printf("metal_smoke: maxBufferLength %llu\n",
		    (unsigned long long)(uint64_t)[device maxBufferLength]);
		id<HakiosMTLDeviceSPI> spi = (id<HakiosMTLDeviceSPI>)device;
		uint64_t ded = [spi respondsToSelector:@selector(dedicatedMemorySize)] ? [spi dedicatedMemorySize] : 0;
		uint64_t shd = [spi respondsToSelector:@selector(sharedMemorySize)] ? [spi sharedMemorySize] : 0;
		printf("metal_smoke: dedicatedMemorySize %llu sharedMemorySize %llu\n",
		    (unsigned long long)ded, (unsigned long long)shd);
		printf("metal_smoke: unified memory %s\n", [device hasUnifiedMemory] ? "yes" : "no");

		size_t (*fn_status)(char *, size_t) = dlsym(RTLD_DEFAULT, "native_bridge_metal_status");
		size_t (*fn_formats)(char *, size_t) = dlsym(RTLD_DEFAULT, "native_bridge_metal_formats");
		if (fn_status != NULL) {
			char line[192] = "";
			fn_status(line, sizeof line);
			printf("metal_smoke: bridge status: %s\n", line);
			if (fn_formats != NULL) {
				fn_formats(line, sizeof line);
				printf("metal_smoke: bridge formats: %s\n", line);
			}
		} else {
			printf("metal_smoke: no bridge symbols in this process\n");
		}

		id<MTLCommandQueue> queue = [device newCommandQueue];
		printf("metal_smoke: command queue %s\n", queue ? "made" : "nil (this is the next wall)");

	}
	return 0;
}
