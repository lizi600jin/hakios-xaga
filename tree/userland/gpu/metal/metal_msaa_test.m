/*
 * metal_msaa_test: does a 4x MSAA pass whose resolve target is a linear IOSurface land
 * in that surface's pages?
 *
 * Flutter's Impeller draws its frame into a 4-sample texture and resolves it into the
 * drawable, which on this port is an IOSurface imported as a host-page buffer. A plain
 * clear into such a surface works (metal_test, 1125x2436 rows 4544: 96,64,32,255), and a
 * Runner that submits 2241 draws leaves those same pages at zero -- so the difference
 * between the two has to be one of the things this case adds: the sample count, the
 * resolve, or the storage mode of the multisample texture.
 *
 *   case 3  4 samples, memoryless, clear -> resolve into the surface
 *   case 4  4 samples, private,    clear -> resolve into the surface
 *
 * Each prints what the surface's own pages hold afterwards, read on the CPU, as BGRA.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurfaceRef.h>
#import <IOSurface/IOSurfaceBase.h>
#include <stdio.h>

static int
msaa_case(id<MTLDevice> device, NSUInteger width, NSUInteger height, NSUInteger bytesPerRow,
    MTLStorageMode storage, const char *label)
{
	printf("\n== %s: %lux%lu bytesPerRow=%lu samples=4 storage=%s ==\n", label,
	    (unsigned long)width, (unsigned long)height, (unsigned long)bytesPerRow,
	    storage == MTLStorageModeMemoryless ? "memoryless" :
	    (storage == MTLStorageModePrivate ? "private" : "shared"));

	NSDictionary *props = @{
		(__bridge NSString *) kIOSurfaceWidth: @(width),
		(__bridge NSString *) kIOSurfaceHeight: @(height),
		(__bridge NSString *) kIOSurfaceBytesPerElement: @4,
		(__bridge NSString *) kIOSurfaceBytesPerRow: @(bytesPerRow),
		(__bridge NSString *) kIOSurfacePixelFormat: @(kCVPixelFormatType_32BGRA),
		(__bridge NSString *) kIOSurfaceIsGlobal: @NO,
	};
	IOSurfaceRef surf = IOSurfaceCreate((__bridge CFDictionaryRef) props);
	if (surf == NULL) {
		printf("  IOSurfaceCreate: NULL\n");
		return 1;
	}
	printf("  surface allocSize=%zu bpr=%zu 64-aligned=%s\n",
	    IOSurfaceGetAllocSize(surf), IOSurfaceGetBytesPerRow(surf),
	    (IOSurfaceGetBytesPerRow(surf) % 64 == 0) ? "yes" : "NO");

	/* the resolve target: the surface, as a 1-sample texture */
	MTLTextureDescriptor *rd = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	rd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	rd.storageMode = MTLStorageModeShared;
	id<MTLTexture> resolveTarget = [device newTextureWithDescriptor:rd iosurface:surf plane:0];
	printf("  resolve target (over the surface): %s\n", resolveTarget ? "made" : "NIL");
	if (resolveTarget == nil) {
		CFRelease(surf);
		return 1;
	}

	/* the multisample attachment: the sample count is what the case is about */
	MTLTextureDescriptor *md = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	md.textureType = MTLTextureType2DMultisample;
	md.sampleCount = 4;
	md.usage = MTLTextureUsageRenderTarget;
	md.storageMode = storage;
	id<MTLTexture> msaa = [device newTextureWithDescriptor:md];
	printf("  multisample texture (4 samples, %s): %s\n",
	    storage == MTLStorageModeMemoryless ? "memoryless" : "private", msaa ? "made" : "NIL");
	if (msaa == nil) {
		CFRelease(surf);
		return 1;
	}

	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = msaa;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(32.0 / 255.0, 64.0 / 255.0,
	    96.0 / 255.0, 1.0);
	pass.colorAttachments[0].resolveTexture = resolveTarget;

	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
	if (enc == nil) {
		printf("  renderCommandEncoder: NIL\n");
		CFRelease(surf);
		return 1;
	}
	[enc endEncoding];
	[cb commit];
	[cb waitUntilCompleted];
	printf("  command buffer: %s%s\n",
	    cb.status == MTLCommandBufferStatusCompleted ? "completed" :
	    (cb.status == MTLCommandBufferStatusError ? "ERROR" : "other"),
	    cb.error ? [[NSString stringWithFormat:@" (%@)", [cb.error localizedDescription]] UTF8String] : "");

	IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
	const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(surf);
	const size_t bpr = IOSurfaceGetBytesPerRow(surf);

	unsigned long nonzero = 0, opaque = 0;
	for (size_t y = 0; y < height; y++) {
		const uint32_t *row = (const uint32_t *)(base + y * bpr);
		for (size_t x = 0; x < width; x++) {
			if (row[x]) nonzero++;
			if ((row[x] >> 24) == 0xff) opaque++;
		}
	}
	printf("  readback(0,0)   = B%u G%u R%u A%u   (want B96 G64 R32 A255)\n",
	    base[0], base[1], base[2], base[3]);
	printf("  readback(mid)   = B%u G%u R%u A%u\n",
	    base[(height / 2) * bpr + (width / 2) * 4 + 0],
	    base[(height / 2) * bpr + (width / 2) * 4 + 1],
	    base[(height / 2) * bpr + (width / 2) * 4 + 2],
	    base[(height / 2) * bpr + (width / 2) * 4 + 3]);
	printf("  %lu of %lu pixels non-zero, %lu opaque\n",
	    nonzero, (unsigned long)(width * height), opaque);
	IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);

	const int ok = (base[0] == 96 && base[1] == 64 && base[2] == 32 && base[3] == 255);
	printf("  ==> %s\n", ok ? "PASS (the resolve reached the surface)" : "FAIL (the surface is untouched)");
	CFRelease(surf);
	return ok ? 0 : 1;
}


/* Case 5: the same 4x resolve into an ordinary Private/Shared texture, read back with getBytes.
 * It has no IOSurface under it, so the resolve target is an image of the device's own making.
 * A zero here as well would say the resolve never runs at all on this driver; colour here would
 * say the resolve runs and only a host-imported (linear, external) target is missed. */
static int
msaa_plain_case(id<MTLDevice> device, NSUInteger width, NSUInteger height,
    MTLPixelFormat format, const char *label)
{
	printf("\n== %s: %lux%lu fmt %lu samples=4 -> resolve to an ordinary texture ==\n", label,
	    (unsigned long)width, (unsigned long)height, (unsigned long)format);

	MTLTextureDescriptor *rd = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
	rd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	rd.storageMode = MTLStorageModePrivate;
	id<MTLTexture> resolveTarget = [device newTextureWithDescriptor:rd];
	printf("  resolve target (ordinary private texture): %s\n", resolveTarget ? "made" : "NIL");
	if (resolveTarget == nil)
		return 1;

	MTLTextureDescriptor *md = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
	md.textureType = MTLTextureType2DMultisample;
	md.sampleCount = 4;
	md.usage = MTLTextureUsageRenderTarget;
	md.storageMode = MTLStorageModePrivate;
	id<MTLTexture> msaa = [device newTextureWithDescriptor:md];
	printf("  multisample texture (4 samples, private): %s\n", msaa ? "made" : "NIL");
	if (msaa == nil)
		return 1;

	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = msaa;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
	pass.colorAttachments[0].clearColor = MTLClearColorMake(32.0 / 255.0, 64.0 / 255.0,
	    96.0 / 255.0, 1.0);
	pass.colorAttachments[0].resolveTexture = resolveTarget;

	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
	if (enc == nil) {
		printf("  renderCommandEncoder: NIL\n");
		return 1;
	}
	[enc endEncoding];
	[cb commit];
	[cb waitUntilCompleted];
	printf("  command buffer: %s\n",
	    cb.status == MTLCommandBufferStatusCompleted ? "completed" :
	    (cb.status == MTLCommandBufferStatusError ? "ERROR" : "other"));

	/* read it back the way Metal does, through a staging copy: getBytes needs a Shared texture */
	MTLTextureDescriptor *sd = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
	sd.usage = MTLTextureUsageShaderRead;
	sd.storageMode = MTLStorageModeShared;
	id<MTLTexture> shared = [device newTextureWithDescriptor:sd];
	if (shared == nil) {
		printf("  staging texture: NIL\n");
		return 1;
	}
	id<MTLCommandBuffer> blit = [queue commandBuffer];
	id<MTLBlitCommandEncoder> b = [blit blitCommandEncoder];
	[b copyFromTexture:resolveTarget sourceSlice:0 sourceLevel:0
	        sourceOrigin:MTLOriginMake(0, 0, 0)
	          sourceSize:MTLSizeMake(width, height, 1)
	         toTexture:shared destinationSlice:0 destinationLevel:0
	        destinationOrigin:MTLOriginMake(0, 0, 0)];
	[b endEncoding];
	[blit commit];
	[blit waitUntilCompleted];
	printf("  blit back: %s\n",
	    blit.status == MTLCommandBufferStatusCompleted ? "completed" : "ERROR");

	const NSUInteger bpr = width * 4;
	uint8_t *pixels = calloc(height, bpr);
	[shared getBytes:pixels bytesPerRow:bpr fromRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0];

	unsigned long nonzero = 0;
	for (size_t y = 0; y < height; y++) {
		const uint32_t *row = (const uint32_t *)(pixels + y * bpr);
		for (size_t x = 0; x < width; x++)
			if (row[x]) nonzero++;
	}
	/* BGRA: the clear (32,64,96,255) lands as B=96 G=64 R=32 A=255 */
	printf("  readback(0,0) = B%u G%u R%u A%u   (want B96 G64 R32 A255 for BGRA)\n",
	    pixels[0], pixels[1], pixels[2], pixels[3]);
	printf("  %lu of %lu pixels non-zero\n", nonzero, (unsigned long)(width * height));
	free(pixels);

	const int ok = nonzero > 0;
	printf("  ==> %s\n", ok ? "PASS (the resolve ran)" : "FAIL (the resolve wrote nothing)");
	return ok ? 0 : 1;
}


/* Case 7: does the multisample texture itself hold anything? A 4x texture that is STORED (not
 * resolved) is read back sample by sample with getBytes on a multisample view. If it holds the
 * clear colour, the draws and the clear are fine and only the resolve is broken; if it is zero
 * too, the multisample attachment never received the clear. */
static int
msaa_store_case(id<MTLDevice> device, const char *label)
{
	const NSUInteger width = 64, height = 64;
	printf("\n== %s: 64x64 BGRA8 4 samples, storeAction=Store, read the 4x texture back ==\n", label);

	MTLTextureDescriptor *md = [MTLTextureDescriptor
	    texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	    width:width height:height mipmapped:NO];
	md.textureType = MTLTextureType2DMultisample;
	md.sampleCount = 4;
	md.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
	/* a stored multisample texture has to be backed: private is the only choice beside memoryless */
	md.storageMode = MTLStorageModePrivate;
	id<MTLTexture> msaa = [device newTextureWithDescriptor:md];
	printf("  multisample texture: %s\n", msaa ? "made" : "NIL");
	if (msaa == nil)
		return 1;

	MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
	pass.colorAttachments[0].texture = msaa;
	pass.colorAttachments[0].loadAction = MTLLoadActionClear;
	pass.colorAttachments[0].storeAction = MTLStoreActionStore;   /* keep the samples */
	pass.colorAttachments[0].clearColor = MTLClearColorMake(32.0 / 255.0, 64.0 / 255.0,
	    96.0 / 255.0, 1.0);

	id<MTLCommandQueue> queue = [device newCommandQueue];
	id<MTLCommandBuffer> cb = [queue commandBuffer];
	id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:pass];
	if (enc == nil) {
		printf("  renderCommandEncoder: NIL\n");
		return 1;
	}
	[enc endEncoding];
	[cb commit];
	[cb waitUntilCompleted];
	printf("  command buffer: %s\n",
	    cb.status == MTLCommandBufferStatusCompleted ? "completed" :
	    (cb.status == MTLCommandBufferStatusError ? "ERROR" : "other"));

	/*
	 * Read the samples back: a plain 1-sample view of a 4-sample texture does not exist, so copy
	 * the multisample texture into a staging texture with a blit. Metal's blit cannot copy a
	 * multisample texture to a single-sample one (that is a resolve), so instead read the raw
	 * texels: a 2DArray view with as many slices as samples, which is what a multisample texture
	 * is underneath.
	 */
	MTLTextureDescriptor *vd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
	                                                                             width:width height:height mipmapped:NO];
	vd.textureType = MTLTextureType2DArray;
	vd.arrayLength = 4;
	vd.usage = MTLTextureUsageShaderRead;
	vd.storageMode = MTLStorageModeShared;
	id<MTLTexture> planes = [device newTextureWithDescriptor:vd];
	printf("  sample-planes staging texture: %s\n", planes ? "made" : "NIL");
	if (planes == nil)
		return 1;

	id<MTLCommandBuffer> blit = [queue commandBuffer];
	id<MTLBlitCommandEncoder> b = [blit blitCommandEncoder];
	/* Metal copies a multisample texture's slice s into destinationSlice s one at a time. */
	for (NSUInteger s = 0; s < 4; s++) {
		[b copyFromTexture:msaa sourceSlice:0 sourceLevel:0
		      sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(width, height, 1)
		         toTexture:planes destinationSlice:s destinationLevel:0
		        destinationOrigin:MTLOriginMake(0, 0, 0)];
	}
	[b endEncoding];
	[blit commit];
	[blit waitUntilCompleted];
	printf("  blit (samples -> planes): %s\n",
	    blit.status == MTLCommandBufferStatusCompleted ? "completed" : "ERROR");
	if (blit.error)
		printf("  blit error: %s\n", [[blit.error localizedDescription] UTF8String]);

	const NSUInteger bpr = width * 4;
	uint8_t *pixels = calloc(height, bpr);
	unsigned long totalNonzero = 0;
	for (NSUInteger s = 0; s < 4; s++) {
		memset(pixels, 0, height * bpr);
		[planes getBytes:pixels bytesPerRow:bpr bytesPerImage:bpr * height
		     fromRegion:MTLRegionMake2D(0, 0, width, height)
		    mipmapLevel:0 slice:s];
		unsigned long nz = 0;
		for (size_t y = 0; y < height; y++) {
			const uint32_t *row = (const uint32_t *)(pixels + y * bpr);
			for (size_t x = 0; x < width; x++)
				if (row[x]) nz++;
		}
		totalNonzero += nz;
		printf("  sample %lu: (0,0) = B%u G%u R%u A%u   %lu/%lu non-zero\n",
		    (unsigned long)s, pixels[0], pixels[1], pixels[2], pixels[3],
		    nz, (unsigned long)(width * height));
	}
	free(pixels);

	const int ok = totalNonzero > 0;
	printf("  ==> %s\n", ok ? "PASS (the multisample texture holds the clear: only the RESOLVE is broken)"
	                      : "FAIL (the multisample texture is empty too: the CLEAR itself never landed)");
	return ok ? 0 : 1;
}

int
main(int argc, char **argv)
{
	(void)argc; (void)argv;
	@autoreleasepool {
		setvbuf(stdout, NULL, _IONBF, 0);
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		printf("metal_msaa: device %s\n", device != nil ? [[device name] UTF8String] : "NIL");
		if (device == nil)
			return 2;
		int rc = 0;
		rc |= msaa_case(device, 1125, 2436, 4544, MTLStorageModeMemoryless,
		    "case 3  4x MSAA memoryless -> resolve to surface");
		rc |= msaa_case(device, 1125, 2436, 4544, MTLStorageModePrivate,
		    "case 4  4x MSAA private -> resolve to surface");
		/* Case 5: a 4x resolve into a texture of the device's own making (no IOSurface under
		 * it). Case 6: an RG11B10Float target, a format with no closed resolve rule, so the
		 * runtime falls back to the device's hardware average instead of its own resolve pass. */
		rc |= msaa_plain_case(device, 64, 64, MTLPixelFormatBGRA8Unorm,
		    "case 5  4x private -> resolve to ordinary BGRA8 texture (getBytes)");
		rc |= msaa_plain_case(device, 64, 64, MTLPixelFormatRG11B10Float,
		    "case 6  4x private -> resolve to ordinary RG11B10Float texture (device average)");
		rc |= msaa_store_case(device, "case 7  4x private, Store (no resolve) -> read the samples");
		printf("\nmetal_msaa: %s\n", rc == 0 ? "ALL PASS" : "SOME FAILED");
		return rc;
	}
}
