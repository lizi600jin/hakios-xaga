/*
 * metal_screen: put what Metal rendered on the panel, so it can be photographed.
 *
 * The kernel has the one primitive needed: selector 0x7f (kHakiosShow) takes width,
 * height, rowBytes and a pixel pointer, copies the pixels in, and hands them to
 * MiniIOMobileFramebufferShow -- which memcpy's them into the panel's frame buffer.
 *
 * The pattern is drawn by a fragment shader, not by a clear, so that seeing it proves the
 * command stream really ran: sixteen coloured cells in a four-by-four grid, a white border,
 * and a black cross through the middle. All three are easy to check in a photograph.
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <dlfcn.h>
#import <mach/mach.h>
#import <mach/mach_time.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <time.h>

struct hakios_show {
	uint64_t pixels;
	uint32_t width;
	uint32_t height;
	uint32_t rowBytes;
	uint32_t pad;
};

#define kHakiosShowSelector 0x7fu

static io_connect_t
open_gpu_service(void)
{
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault,
	    IOServiceMatching("HakiosMali610"));
	if (svc == 0) {
		fprintf(stderr, "metal_screen: no HakiosMali610 service\n");
		return 0;
	}
	io_connect_t conn = 0;
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "metal_screen: IOServiceOpen %#x\n", kr);
		return 0;
	}
	return conn;
}

static int
show_pixels(io_connect_t conn, const void *pixels, uint32_t width, uint32_t height,
    uint32_t rowBytes)
{
	struct hakios_show show = {
		.pixels = (uint64_t)(uintptr_t)pixels,
		.width = width,
		.height = height,
		.rowBytes = rowBytes,
		.pad = 0,
	};
	size_t outSize = sizeof show;
	kern_return_t kr = IOConnectCallStructMethod(conn, kHakiosShowSelector,
	    &show, sizeof show, &show, &outSize);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "metal_screen: kHakiosShow %#x\n", kr);
		return -1;
	}
	return 0;
}

@interface NSObject (HakiosMetalDeviceInit)
- (id)initWithAcceleratorPort:(unsigned)port;
@end

static id<MTLDevice>
metal_device(NSString **bundlePathOut)
{
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	if (device != nil)
		return device;

	NSString *bpath = [[[NSProcessInfo processInfo] environment] objectForKey:@"HAKIOS_METAL_BUNDLE"];
	if (bpath == nil)
		bpath = @"/private/var/hakios/HakiosMetal.bundle";
	NSString *bin = [bpath stringByAppendingPathComponent:@"HakiosMetal"];
	if (dlopen([bin UTF8String], RTLD_NOW) == NULL) {
		fprintf(stderr, "metal_screen: bundle load failed: %s\n", dlerror());
		return nil;
	}
	if (bundlePathOut != NULL)
		*bundlePathOut = bpath;
	Class cls = objc_getClass("HakiosMetalDevice");
	if (cls == Nil) {
		fprintf(stderr, "metal_screen: HakiosMetalDevice not registered\n");
		return nil;
	}
	return [[(id)cls alloc] initWithAcceleratorPort:0];
}

static NSString *
shader_source(void)
{
	return
	@"#include <metal_stdlib>\n"
	@"using namespace metal;\n"
	@"struct VOut { float4 pos [[position]]; float2 uv; };\n"
	@"vertex VOut vs_main(uint vid [[vertex_id]]) {\n"
	@"    float2 p[3] = { float2(-1.0, -3.0), float2(-1.0, 1.0), float2(3.0, 1.0) };\n"
	@"    VOut o;\n"
	@"    o.pos = float4(p[vid], 0.0, 1.0);\n"
	@"    o.uv = (p[vid] * float2(0.5, -0.5)) + 0.5;\n"
	@"    return o;\n"
	@"}\n"
	@"fragment float4 fs_main(VOut in [[stage_in]]) {\n"
	@"    float2 uv = in.uv;\n"
	@"    if (uv.x < 0.02 || uv.x > 0.98 || uv.y < 0.02 || uv.y > 0.98)\n"
	@"        return float4(1.0, 1.0, 1.0, 1.0);\n"
	@"    if (fabs(uv.x - 0.5) < 0.012 || fabs(uv.y - 0.5) < 0.012)\n"
	@"        return float4(0.0, 0.0, 0.0, 1.0);\n"
	@"    int cx = int(uv.x * 4.0);\n"
	@"    int cy = int(uv.y * 4.0);\n"
	@"    int idx = cy * 4 + cx;\n"
	@"    float3 palette[16] = {\n"
	@"        float3(0.90, 0.20, 0.20), float3(0.20, 0.80, 0.20), float3(0.20, 0.40, 0.90), float3(0.95, 0.85, 0.15),\n"
	@"        float3(0.90, 0.45, 0.10), float3(0.55, 0.20, 0.85), float3(0.10, 0.75, 0.80), float3(0.95, 0.55, 0.75),\n"
	@"        float3(0.35, 0.20, 0.10), float3(0.15, 0.55, 0.25), float3(0.10, 0.20, 0.55), float3(0.60, 0.60, 0.60),\n"
	@"        float3(1.00, 1.00, 1.00), float3(0.50, 0.00, 0.00), float3(0.00, 0.50, 0.00), float3(0.00, 0.00, 0.50)\n"
	@"    };\n"
	@"    return float4(palette[idx], 1.0);\n"
	@"}\n";
}

int
main(int argc, char **argv)
{
	const uint32_t WIDTH = 1080;
	const uint32_t HEIGHT = 1080;

	NSString *bpath = nil;
	id<MTLDevice> device = metal_device(&bpath);
	if (device == nil) {
		fprintf(stderr, "metal_screen: no device (metal=1? HakiosMetal.clients?)\n");
		return 1;
	}
	if (bpath != nil)
		printf("metal_screen: bundle %s\n", [bpath UTF8String]);
	printf("metal_screen: device \"%s\"\n", [[device name] UTF8String]);

	NSError *err = nil;
	/*
	 * The bridge forwards MTLCompileOptions.languageVersion to the shader compiler, and its
	 * default is metal3.1, which this iOS (16.5) does not offer: it stops at ios-metal2.1.
	 * Pin the version the device actually supports so the compile happens on its terms.
	 */
	MTLCompileOptions *opts = [MTLCompileOptions new];
#if defined(__IPHONE_16_0) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 160000
	opts.languageVersion = MTLLanguageVersion2_4;
#else
	opts.languageVersion = MTLLanguageVersion2_1;
#endif
	id<MTLLibrary> lib = [device newLibraryWithSource:shader_source() options:opts error:&err];
	if (lib == nil) {
		fprintf(stderr, "metal_screen: newLibraryWithSource: %s\n",
		    err ? [[err localizedDescription] UTF8String] : "?");
		return 2;
	}
	id<MTLFunction> vs = [lib newFunctionWithName:@"vs_main"];
	id<MTLFunction> fs = [lib newFunctionWithName:@"fs_main"];
	if (vs == nil || fs == nil) {
		fprintf(stderr, "metal_screen: shader functions missing\n");
		return 2;
	}

	MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
	pd.vertexFunction = vs;
	pd.fragmentFunction = fs;
	pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
	id<MTLRenderPipelineState> pipe = [device newRenderPipelineStateWithDescriptor:pd error:&err];
	if (pipe == nil) {
		fprintf(stderr, "metal_screen: pipeline: %s\n",
		    err ? [[err localizedDescription] UTF8String] : "?");
		return 3;
	}

	MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	                                                                            width:WIDTH
	                                                                           height:HEIGHT
	                                                                        mipmapped:NO];
	td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	td.storageMode = MTLStorageModeShared;
	id<MTLTexture> tex = [device newTextureWithDescriptor:td];
	if (tex == nil) {
		fprintf(stderr, "metal_screen: newTexture gave nil\n");
		return 3;
	}

	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = tex;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);

	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cmdbuf = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cmdbuf renderCommandEncoderWithDescriptor:pass];
	[enc setRenderPipelineState:pipe];
	[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
	[enc endEncoding];
	[cmdbuf commit];
	[cmdbuf waitUntilCompleted];

	if (cmdbuf.status == MTLCommandBufferStatusError) {
		fprintf(stderr, "metal_screen: command buffer error: %s\n",
		    cmdbuf.error ? [[cmdbuf.error localizedDescription] UTF8String] : "?");
		return 4;
	}
	printf("metal_screen: rendered %ux%u through Metal\n", WIDTH, HEIGHT);

	const NSUInteger row = WIDTH * 4;
	unsigned char *pixels = calloc(HEIGHT, row);
	if (pixels == NULL)
		return 5;
	[tex getBytes:pixels
	 bytesPerRow:row
	  fromRegion:MTLRegionMake2D(0, 0, WIDTH, HEIGHT)
	 mipmapLevel:0];

	const unsigned char *tl = pixels + (HEIGHT / 8) * row + (WIDTH / 8) * 4;
	const unsigned char *ctr = pixels + (HEIGHT / 2) * row + (WIDTH / 2) * 4;
	printf("metal_screen: cell(0,0)=%d,%d,%d,%d  centre=%d,%d,%d,%d\n",
	    tl[2], tl[1], tl[0], tl[3], ctr[2], ctr[1], ctr[0], ctr[3]);

	io_connect_t conn = open_gpu_service();
	if (conn == 0) {
		fprintf(stderr, "metal_screen: cannot reach the panel path\n");
		free(pixels);
		return 6;
	}

	/*
	 * Repaint in a loop. The display compositor redraws at about 10 fps whatever is on
	 * screen, so a single write is overwritten before anyone can look at it. Writing the
	 * same pixels four times a second keeps the picture up without racing: whoever draws
	 * last wins for the next hundred milliseconds, and we are always the last one.
	 *
	 * --seconds N sets how long to hold it; the default holds until the process is killed,
	 * which is what a photograph needs.
	 */
	unsigned seconds = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc)
			seconds = (unsigned)atoi(argv[++i]);
	}

	const uint64_t deadline = seconds ? (uint64_t)seconds * 1000000000ull : 0ull;
	struct timespec t0 = { 0, 0 };
	clock_gettime(CLOCK_MONOTONIC, &t0);
	const uint64_t beginNs = (uint64_t)t0.tv_sec * 1000000000ull + (uint64_t)t0.tv_nsec;

	unsigned painted = 0;
	int last = 0;
	for (;;) {
		last = show_pixels(conn, pixels, WIDTH, HEIGHT, (uint32_t)row);
		if (last != 0)
			break;
		if (++painted == 1)
			printf("metal_screen: the panel now shows what Metal drew; holding it\n");
		if (painted % 300 == 0)
			printf("metal_screen: %u repaints\n", painted);

		struct timespec tn = { 0, 0 };
		clock_gettime(CLOCK_MONOTONIC, &tn);
		const uint64_t nowNs = (uint64_t)tn.tv_sec * 1000000000ull + (uint64_t)tn.tv_nsec;
		if (deadline != 0ull && nowNs - beginNs >= deadline)
			break;
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 33 * 1000 * 1000 };  /* ~30 fps */
		nanosleep(&ts, NULL);
	}

	IOServiceClose(conn);
	free(pixels);
	printf("metal_screen: stopped after %u repaints%s\n", painted,
	    last != 0 ? " (the panel path refused)" : "");
	return last != 0 ? 6 : 0;
}
