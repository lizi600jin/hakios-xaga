/*
 * peek_surf: what the pages of a live IOSurface hold, read from the CPU.
 *
 * The bridge logs that the GPU imported a surface as a host-page buffer and that the pass
 * completed, and the frame counters say 2241 draws went through. What none of that says is
 * whether the pixels arrived: a surface whose pages are all zero is "the GPU drew nothing",
 * a surface with colour in it is "the GPU drew and nobody composited it". That is the whole
 * difference between the two causes left, and this reads it.
 *
 *   peek_surf <id> [<id> ...]
 *
 * IOSurfaceLookup opens the surface by id, which needs the same access the importing process
 * has; run as root it asks for nothing else. The scan covers every pixel, on the surface's own
 * bytesPerRow, and prints the count of non-zero words, of opaque words, the first distinct
 * values, and one sample from the middle of the picture.
 */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#import <IOSurface/IOSurfaceBase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int
peek(unsigned long sid)
{
	IOSurfaceRef surface = IOSurfaceLookup((IOSurfaceID)sid);
	if (surface == NULL) {
		printf("surface %lu: IOSurfaceLookup gave NULL\n", sid);
		return 1;
	}

	const size_t width = IOSurfaceGetWidth(surface);
	const size_t height = IOSurfaceGetHeight(surface);
	const size_t bpr = IOSurfaceGetBytesPerRow(surface);
	const size_t alloc = IOSurfaceGetAllocSize(surface);
	const uint32_t fmt = IOSurfaceGetPixelFormat(surface);

	printf("surface %lu: %zux%zu rows %zu alloc %zu fmt %08x (%c%c%c%c)\n",
	    sid, width, height, bpr, alloc, fmt,
	    (int)(fmt >> 24 & 0xff), (int)(fmt >> 16 & 0xff), (int)(fmt >> 8 & 0xff), (int)(fmt & 0xff));

	if (IOSurfaceLock(surface, kIOSurfaceLockReadOnly, NULL) != 0) {
		printf("  lock refused\n");
		CFRelease(surface);
		return 1;
	}
	const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(surface);
	if (base == NULL) {
		printf("  no base address\n");
		IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
		CFRelease(surface);
		return 1;
	}

	/* every pixel: a full scan is 2704 pages, milliseconds */
	unsigned long nonzero = 0, opaque = 0, opaque_nonzero = 0;
	uint32_t distinct[8] = { 0 };
	unsigned ndistinct = 0;
	for (size_t y = 0; y < height; y++) {
		const uint32_t *row = (const uint32_t *)(base + y * bpr);
		for (size_t x = 0; x < width; x++) {
			const uint32_t v = row[x];
			if (v != 0) {
				nonzero++;
				if ((v >> 24) != 0)
					opaque_nonzero++;
				bool known = false;
				for (unsigned k = 0; k < ndistinct; k++)
					if (distinct[k] == v) { known = true; break; }
				if (!known && ndistinct < 8)
					distinct[ndistinct++] = v;
			}
			if ((v >> 24) == 0xff)
				opaque++;
		}
	}

	const size_t total = width * height;
	printf("  %zu pixels: %lu non-zero (%.2f%%), %lu opaque, %lu non-zero-and-opaque\n",
	    total, nonzero, total ? 100.0 * (double)nonzero / (double)total : 0.0, opaque, opaque_nonzero);
	printf("  first distinct non-zero values:");
	for (unsigned k = 0; k < ndistinct; k++)
		printf(" %08x", distinct[k]);
	if (ndistinct == 0)
		printf(" (none: every pixel is 0x00000000)");
	printf("\n");

	/* a few probes, in B,G,R,A order, because the format is BGRA */
	const size_t probes[5][2] = {
		{ width / 2, height / 2 }, { width / 4, height / 4 },
		{ 3 * width / 4, 3 * height / 4 }, { width / 2, height / 8 },
		{ width / 2, 7 * height / 8 },
	};
	for (unsigned i = 0; i < 5; i++) {
		const size_t x = probes[i][0], y = probes[i][1];
		const uint8_t *p = base + y * bpr + x * 4;
		printf("  (%zu,%zu) = B%u G%u R%u A%u   [%02x %02x %02x %02x]\n",
		    x, y, p[0], p[1], p[2], p[3], p[0], p[1], p[2], p[3]);
	}

	IOSurfaceUnlock(surface, kIOSurfaceLockReadOnly, NULL);
	CFRelease(surface);
	return nonzero ? 0 : 2;
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		setvbuf(stdout, NULL, _IONBF, 0);
		if (argc < 2) {
			fprintf(stderr, "usage: peek_surf <surface-id> [<surface-id> ...]\n");
			return 1;
		}
		int worst = 0;
		for (int i = 1; i < argc; i++) {
			const unsigned long sid = strtoul(argv[i], NULL, 10);
			const int rc = peek(sid);
			if (rc != 0)
				worst = rc;
			printf("\n");
		}
		return worst;
	}
}
