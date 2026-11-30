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
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

#define HAKIOS_SHOW_SELECTOR 0x7fu

struct hakios_show_req {
	uint64_t pixels;
	uint32_t width;
	uint32_t height;
	uint32_t rowBytes;
	uint32_t pad;
};

static int
hakios_show_pixels(const unsigned char *pixels, uint32_t width, uint32_t height,
                   uint32_t rowBytes, int hold_sec)
{
	io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("HakiosMali610"));
	if (!svc) {
		printf("metal_render_smoke: present FAIL: HakiosMali610 service not found\n");
		return 2;
	}
	io_connect_t conn = 0;
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS) {
		printf("metal_render_smoke: present FAIL: IOServiceOpen kr=%#x\n", (unsigned)kr);
		return 2;
	}

	struct hakios_show_req req = {
		.pixels = (uint64_t)(uintptr_t)pixels,
		.width = width,
		.height = height,
		.rowBytes = rowBytes,
		.pad = 0,
	};

	const int total_flips = hold_sec > 0 ? hold_sec * 20 : 1; /* 20 Hz hold refresh */
	int shown = 0;
	for (int i = 0; i < total_flips; i++) {
		kr = IOConnectCallStructMethod(conn, HAKIOS_SHOW_SELECTOR, &req, sizeof(req), NULL, NULL);
		if (kr != KERN_SUCCESS) {
			printf("metal_render_smoke: present FAIL: kHakiosShow(0x7f) flip #%d kr=%#x\n",
			       i, (unsigned)kr);
			IOServiceClose(conn);
			return 2;
		}
		shown++;
		if (i + 1 < total_flips)
			usleep(50000);
	}
	IOServiceClose(conn);
	printf("metal_render_smoke: present PASS %ux%u via kHakiosShow(0x7f) (%d flips, hold=%ds)\n",
	       width, height, shown, hold_sec);
	return 0;
}

/* Render a 2x2 GPU-cleared color test card (TL=Red, TR=Green, BL=Blue, BR=Yellow) using 4 real
 * Metal render passes in one command buffer, verify every quadrant's readback, then scan out via
 * kHakiosShow(0x7f). Using distinct quadrants immediately verifies both scanout and RGB channel order. */
static int
present_quadrant_card(id<MTLDevice> device, id<MTLCommandQueue> queue, uint32_t size, int hold_sec)
{
	if (size < 64) size = 64;
	if (size > 2048) size = 2048;
	size &= ~1u;
	const uint32_t half = size / 2;

	/* {R, G, B, A} */
	static const unsigned char colors[4][4] = {
		{ 240,  32,  32, 255 }, /* TL: Red    */
		{  32, 224,  64, 255 }, /* TR: Green  */
		{  32,  96, 240, 255 }, /* BL: Blue   */
		{ 240, 224,  32, 255 }, /* BR: Yellow */
	};
	static const char *names[4] = { "TL-Red", "TR-Green", "BL-Blue", "BR-Yellow" };

	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	                                                                                 width:half
	                                                                                height:half
	                                                                             mipmapped:NO];
	desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	desc.storageMode = MTLStorageModeShared;

	id<MTLTexture> quads[4];
	for (int q = 0; q < 4; q++) {
		quads[q] = [device newTextureWithDescriptor:desc];
		if (quads[q] == nil) {
			printf("metal_render_smoke: present FAIL: newTextureWithDescriptor quad %d nil\n", q);
			return 2;
		}
	}

	id<MTLCommandBuffer> cmdbuf = [queue commandBuffer];
	if (cmdbuf == nil) {
		printf("metal_render_smoke: present FAIL: commandBuffer nil\n");
		return 2;
	}
	for (int q = 0; q < 4; q++) {
		MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
		rp.colorAttachments[0].texture = quads[q];
		rp.colorAttachments[0].loadAction = MTLLoadActionClear;
		rp.colorAttachments[0].storeAction = MTLStoreActionStore;
		rp.colorAttachments[0].clearColor = MTLClearColorMake(
		    colors[q][0] / 255.0, colors[q][1] / 255.0, colors[q][2] / 255.0, 1.0);
		id<MTLRenderCommandEncoder> enc = [cmdbuf renderCommandEncoderWithDescriptor:rp];
		if (enc == nil) {
			printf("metal_render_smoke: present FAIL: renderCommandEncoder quad %d nil\n", q);
			return 2;
		}
		[enc endEncoding];
	}
	[cmdbuf commit];
	[cmdbuf waitUntilCompleted];
	if (cmdbuf.status == MTLCommandBufferStatusError) {
		printf("metal_render_smoke: present FAIL: cmdbuf error: %s\n",
		       cmdbuf.error ? cmdbuf.error.localizedDescription.UTF8String : "?");
		return 2;
	}

	const uint32_t full_row = size * 4;
	const uint32_t half_row = half * 4;
	unsigned char *canvas = calloc(size, full_row);
	unsigned char *qbuf = calloc(half, half_row);
	if (canvas == NULL || qbuf == NULL) {
		free(canvas);
		free(qbuf);
		printf("metal_render_smoke: present FAIL: calloc\n");
		return 2;
	}

	for (int q = 0; q < 4; q++) {
		[quads[q] getBytes:qbuf
		       bytesPerRow:half_row
		        fromRegion:MTLRegionMake2D(0, 0, half, half)
		       mipmapLevel:0];
		const unsigned char *p = qbuf + (half / 2) * half_row + (half / 2) * 4;
		/* BGRA8: p[0]=B, p[1]=G, p[2]=R, p[3]=A */
		if (p[2] != colors[q][0] || p[1] != colors[q][1] ||
		    p[0] != colors[q][2] || p[3] != colors[q][3]) {
			printf("metal_render_smoke: present FAIL: %s mismatch got=%d,%d,%d,%d want=%d,%d,%d,%d\n",
			       names[q], p[2], p[1], p[0], p[3],
			       colors[q][0], colors[q][1], colors[q][2], colors[q][3]);
			free(qbuf);
			free(canvas);
			return 2;
		}
		const uint32_t ox = (q & 1) ? half : 0;
		const uint32_t oy = (q & 2) ? half : 0;
		for (uint32_t y = 0; y < half; y++) {
			memcpy(canvas + (size_t)(oy + y) * full_row + (size_t)ox * 4,
			       qbuf + (size_t)y * half_row, half_row);
		}
	}
	free(qbuf);
	printf("metal_render_smoke: present card %ux%u verified (TL=Red TR=Green BL=Blue BR=Yellow)\n",
	       size, size);
	fflush(stdout);

	int rc = hakios_show_pixels(canvas, size, size, full_row, hold_sec);
	free(canvas);
	return rc;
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
		int present = 0;
		uint32_t present_size = 512;
		int hold_sec = 4;
		for (int i = 1; i < argc; i++) {
			if (strcmp(argv[i], "--present") == 0) {
				present = 1;
			} else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
				present_size = (uint32_t)strtoul(argv[++i], NULL, 0);
			} else if (strcmp(argv[i], "--hold") == 0 && i + 1 < argc) {
				hold_sec = atoi(argv[++i]);
			}
		}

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

		if (present) {
			int prc = present_quadrant_card(device, queue, present_size, hold_sec);
			if (prc != 0)
				return prc;
		}
		printf("metal_render_smoke: done\n");
		return 0;
	}
}
