/*
 * metal_render_smoke -- the first *drawing* probe: clear an offscreen texture, read the pixels back,
 * check them, and (optionally) hand the same texture to the kernel's surface path.
 *
 * vk_test proves PanVK alone; metal_smoke proves a device and a queue exist; this one proves the
 * whole Metal -> metal2vulkan -> PanVK chain produces the pixels Metal says it produced. It needs no
 * shader library: a render pass whose only work is a clear still goes through Metal's encoder,
 * metal2vulkan's translator, PanVK's command buffer, the CSF queue and the kernel's BO.
 *
 *   metal_render_smoke            # 64x64 clear + readback, exit 0 on the expected pixels
 *   metal_render_smoke --present  # also tries the kHakiosSurface path (needs a live display service)
 *
 * Expected line:
 *   metal_render_smoke: PASS clear=32,64,96,255 readback(0,0)=32,64,96,255 readback(mid)=32,64,96,255 ...
 *
 * Not compiled here: no clang, no iPhoneOS SDK. The Metal code below is written against the public
 * API only; the presentation half is a shell around the kernel's private 0x7e/0x7f ioctls and is
 * deliberately separate so a failure there cannot take the readback result with it.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static id<MTLDevice>
open_device(void)
{
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	if (device != nil) {
		printf("metal_render_smoke: opened via MTLCreateSystemDefaultDevice()\n");
		return device;
	}
	const char *bpath = getenv("HAKIOS_METAL_BUNDLE");
	if (bpath == NULL || bpath[0] == '\0')
		bpath = "/private/var/hakios/HakiosMetal.bundle";
	NSString *nsPath = [NSString stringWithUTF8String:bpath];
	NSBundle *bundle = [NSBundle bundleWithPath:nsPath];
	if (bundle == nil || ![bundle load]) {
		NSString *bin = [nsPath hasSuffix:@".bundle"]
		    ? [nsPath stringByAppendingPathComponent:@"HakiosMetal"]
		    : nsPath;
		void *h = dlopen(bin.UTF8String, RTLD_NOW | RTLD_GLOBAL);
		if (h == NULL) {
			printf("metal_render_smoke: bundle load failed (%s): %s\n", bin.UTF8String, dlerror());
			return nil;
		}
	}
	Class cls = NSClassFromString(@"HakiosMetalDevice");
	if (cls == Nil) {
		printf("metal_render_smoke: HakiosMetalDevice class not registered after loading %s\n", bpath);
		return nil;
	}
	printf("metal_render_smoke: opened directly via %s (hot-test fallback)\n", bpath);
	id raw = [cls alloc];
	id (*initPort)(id, SEL, unsigned) = (id (*)(id, SEL, unsigned))objc_msgSend;
	return (id<MTLDevice>)initPort(raw, sel_registerName("initWithAcceleratorPort:"), 0u);
}

#define SIDE 64
/* 32/255, 64/255, 96/255 are exact enough that unorm rounding lands on 32, 64, 96. */
#define WANT_R 32
#define WANT_G 64
#define WANT_B 96
#define WANT_A 255

/* ------------------------------------------------------------------ presentation hook */

/* The display path in this tree is the kernel's private surface ioctls (0x7e kHakiosSurface,
 * 0x7f kHakiosShow), reached through IOAcceleratorES's user client. Nothing here is verified: it
 * only runs with --present, and it reports what it could not do instead of pretending to show
 * something. */
static int
present_texture(id<MTLTexture> texture)
{
	(void)texture;
	printf("metal_render_smoke: present: the kHakiosSurface path is not wired yet "
	       "(needs the display service and a drawable-backed texture)\n");
	return 0;
}

/* ------------------------------------------------------------------ the probe */

static int
fail(NSString *why)
{
	printf("metal_render_smoke: FAIL %s\n", why.UTF8String);
	return 2;
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		const int present = argc > 1 && strcmp(argv[1], "--present") == 0;

		id<MTLDevice> device = open_device();
		if (device == nil) {
			printf("metal_render_smoke: no device (metal=1? HakiosMetal.clients? kext loaded?)\n");
			return 1;
		}
		printf("metal_render_smoke: device \"%s\"\n", [[device name] UTF8String]);
		size_t (*fn_status)(char *, size_t) = dlsym(RTLD_DEFAULT, "native_bridge_metal_status");
		if (fn_status != NULL) {
			char line[192] = "";
			fn_status(line, sizeof line);
			printf("metal_render_smoke: bridge status: %s\n", line);
		}

		MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
		                                                                                 width:SIDE
		                                                                                height:SIDE
		                                                                             mipmapped:NO];
		desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
		desc.storageMode = MTLStorageModeShared;   /* readback must not need a blit on UMA */
		id<MTLTexture> texture = [device newTextureWithDescriptor:desc];
		if (texture == nil)
			return fail(@"newTextureWithDescriptor gave nil");

		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = texture;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(WANT_R / 255.0, WANT_G / 255.0,
		                                                       WANT_B / 255.0, 1.0);

		id<MTLCommandQueue> queue = [device newCommandQueue];
		if (queue == nil)
			return fail(@"newCommandQueue gave nil");
		id<MTLCommandBuffer> cmdbuf = [queue commandBuffer];
		if (cmdbuf == nil)
			return fail(@"commandBuffer gave nil");
		id<MTLRenderCommandEncoder> enc = [cmdbuf renderCommandEncoderWithDescriptor:pass];
		if (enc == nil)
			return fail(@"renderCommandEncoderWithDescriptor gave nil");
		[enc endEncoding];
		[cmdbuf commit];
		[cmdbuf waitUntilCompleted];

		if (cmdbuf.status == MTLCommandBufferStatusError) {
			printf("metal_render_smoke: FAIL command buffer error: %s\n",
			       cmdbuf.error ? cmdbuf.error.localizedDescription.UTF8String : "?");
			return 2;
		}

		const NSUInteger row = SIDE * 4;
		unsigned char *pixels = calloc(SIDE, row);
		if (pixels == NULL)
			return fail(@"calloc");
		[texture getBytes:pixels
		       bytesPerRow:row
		        fromRegion:MTLRegionMake2D(0, 0, SIDE, SIDE)
		       mipmapLevel:0];

		const unsigned char *a = pixels;
		const unsigned char *m = pixels + (SIDE / 2) * row + (SIDE / 2) * 4;
		/* BGRA8: byte 0 blue, 1 green, 2 red, 3 alpha */
		const int first_ok = a[0] == WANT_B && a[1] == WANT_G && a[2] == WANT_R && a[3] == WANT_A;
		const int mid_ok = m[0] == WANT_B && m[1] == WANT_G && m[2] == WANT_R && m[3] == WANT_A;
		printf("metal_render_smoke: %s clear=%d,%d,%d,%d readback(0,0)=%d,%d,%d,%d "
		       "readback(mid)=%d,%d,%d,%d (%dx%d, %s)\n",
		       first_ok && mid_ok ? "PASS" : "FAIL", WANT_R, WANT_G, WANT_B, WANT_A,
		       a[2], a[1], a[0], a[3], m[2], m[1], m[0], m[3], SIDE, SIDE,
		       [[device name] UTF8String]);
		free(pixels);

		if (!first_ok || !mid_ok)
			return 2;

		if (present)
			(void)present_texture(texture);
		printf("metal_render_smoke: done\n");
		return 0;
	}
}
