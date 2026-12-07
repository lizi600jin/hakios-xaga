/*
 * bo_leak: does making and dropping a host-page texture give the memory back?
 *
 * Round 4 taught the kernel to take a page of a process's memory and let the GPU read and write
 * it (selector 0x81, kHakiosBoCreateHost). Whether the other direction works -- the page, its
 * mapping and the kernel's descriptor going away when the surface is released -- nothing had
 * checked. A leak there is invisible until something makes many of them, and then the machine
 * dies of it: a PiliPlus that starts a video is exactly that shape.
 *
 * Each round makes an IOSurface of the given size, turns it into a texture (the call the
 * renderer makes for a drawable), drops both, and autopools. The count and the size are the
 * arguments:
 *
 *   bo_leak [rounds] [width] [height]
 *
 * The interesting number is not this program's own -- it prints its own high-water mark -- but
 * the kernel's "memory: ... wired ... MB" line before and after: run it with the log watched.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurfaceRef.h>
#import <IOSurface/IOSurfaceBase.h>
#include <stdio.h>
#include <stdlib.h>
#include <mach/mach.h>

static int
one_round(id<MTLDevice> device, NSUInteger width, NSUInteger height)
{
	NSDictionary *props = @{
		(__bridge NSString *) kIOSurfaceWidth: @(width),
		(__bridge NSString *) kIOSurfaceHeight: @(height),
		(__bridge NSString *) kIOSurfaceBytesPerElement: @4,
		(__bridge NSString *) kIOSurfaceBytesPerRow: @(width * 4),
		(__bridge NSString *) kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA),
		(__bridge NSString *) kIOSurfaceIsGlobal: @NO,
	};
	IOSurfaceRef surface = IOSurfaceCreate((__bridge CFDictionaryRef) props);
	if (surface == NULL)
		return 0;

	MTLTextureDescriptor *d = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	d.storageMode = MTLStorageModeShared;
	id<MTLTexture> texture = [device newTextureWithDescriptor:d iosurface:surface plane:0];
	const int made = texture != nil;

	/* drop in the order Metal expects: the texture first (it holds the surface), then the surface */
	texture = nil;
	CFRelease(surface);
	return made;
}

/* this process's own resident size, in MB: if the leak is in our pages it shows up here too */
static long
resident_mb(void)
{
	struct mach_task_basic_info info;
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
	if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
		return -1;
	return (long)(info.resident_size >> 20);
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		setvbuf(stdout, NULL, _IONBF, 0);
		const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 200;
		const NSUInteger width = argc > 2 ? (NSUInteger)atoi(argv[2]) : 1024;
		const NSUInteger height = argc > 3 ? (NSUInteger)atoi(argv[3]) : 1024;

		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		printf("bo_leak: device %s\n", device != nil ? [[device name] UTF8String] : "NIL");
		if (device == nil)
			return 2;
		printf("bo_leak: %u rounds of %lux%lu (%lu MiB each)\n", rounds,
		    (unsigned long)width, (unsigned long)height,
		    (unsigned long)((width * height * 4) >> 20));

		const long before = resident_mb();
		printf("bo_leak: resident before %ld MB\n", before);

		unsigned made = 0;
		for (unsigned i = 1; i <= rounds; i++) {
			@autoreleasepool {
				if (one_round(device, width, height))
					made++;
			}
			if (i % 50 == 0 || i == rounds) {
				printf("  %u/%u made, resident %ld MB\n", i, rounds, resident_mb());
			}
		}

		const long after = resident_mb();
		printf("bo_leak: resident after %ld MB (delta %+ld MB over %u rounds)\n",
		    after, after - before, rounds);
		printf("bo_leak: %u of %u textures made\n", made, rounds);
		printf("bo_leak: %s\n",
		    after - before > 50 ? "the process kept the memory: look at the kernel's wired count too"
		                        : "the process gave it back: check the kernel's wired count for the rest");
		return 0;
	}
}
