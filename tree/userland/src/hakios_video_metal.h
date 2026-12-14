// BT.601 NV12 (420v or 420f) to BGRA8. Import the two input planes
// with newTextureWithDescriptor:iosurface:plane: and bind them as R8/RG8.
// Cache the pipeline per device. The caller owns submission and fences,
// including waiting for a decoder or compositor before reusing a surface.
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>

id<MTLComputePipelineState> HKCreateNV12Pipeline(id<MTLDevice> device, NSError **error);
BOOL HKEncodeNV12ToBGRA(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                        id<MTLTexture> y, id<MTLTexture> uv, id<MTLTexture> bgra);

#import <CoreVideo/CoreVideo.h>

// For IOSurface-backed 420v/420f and BGRA pixel buffers on the same Metal device.
// Reads BT.601 or BT.709 attachments, defaulting to BT.601 when absent. The caller must commit the command buffer and wait for
// completion before writing to the source or consuming the destination.
CVReturn HKEncodeVideoPixelBuffers(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                                   CVMetalTextureCacheRef cache, CVPixelBufferRef source,
                                   CVPixelBufferRef destination);

// V4L2 little-endian M21S, single allocation, uncompressed 8-bit 4:2:0.
// pitch and rows are the stored dimensions returned after parsing the SPS.
// The destination dimensions select a top-left crop. Only even crops work.
// Wait for the decoder to finish before submitting. Do not recycle the raw
// allocation until the command buffer has completed.
typedef struct {
    uint32_t fourcc, pitch, rows;
} HKVideoLayout;
enum { HKVideoM21S = 0x5331324d };
id<MTLComputePipelineState> HKCreateM21SPipeline(id<MTLDevice> device, NSError **error);
CVReturn HKEncodeM21SToNV12(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             CVMetalTextureCacheRef cache, id<MTLBuffer> raw,
                             HKVideoLayout layout, CVPixelBufferRef destination);

// xaga M2CS with 1920x1088 storage. After encoding, the tiled buffer can
// feed HKEncodeM21SToNV12 in the same command buffer. Check all block errors
// after completion before handing off the frame. Use distinct allocations.
enum { HKVideoM2CS = 0x5343324d, HKM2CSBytes = 3146048, HKM2CSTiledBytes = 3133440,
       HKM2CSBlocks = 48960 };
id<MTLComputePipelineState> HKCreateM2CSPipeline(id<MTLDevice> device, NSError **error);
CVReturn HKEncodeM2CSToM21S(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             id<MTLBuffer> raw, HKVideoLayout layout, id<MTLBuffer> tiled,
                             id<MTLBuffer> blockErrors);

// MT6895 10-bit HEVC Main10 tiled single-plane output (fourcc 'MTST' = 0x5453544d).
// 16x32 Y tiles (640 B = 8x80B 16x4 sub-blocks) + 16x16 UV tiles (320 B = 4x80B sub-blocks).
// Each 80B sub-block: bytes [0..15] col-major 2-bit LSBs (lsb_r0), [16..79] 4x16 8-bit MSBs.
enum { HKVideoMTST = 0x5453544du };
id<MTLComputePipelineState> HKCreateMTSTPipeline(id<MTLDevice> device, NSError **error);
CVReturn HKEncodeMTSTToP010(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             CVMetalTextureCacheRef cache, id<MTLBuffer> raw,
                             HKVideoLayout layout, CVPixelBufferRef destination);

// HDR10 P010 (BT.2020 ST.2084 PQ) -> DCI-P3 BGRA8 or Linear EDR RGBA16Float
// via BT.2390 Hermite roll-off (e.g. 4000 nit -> 650 nit xaga panel peak).
typedef struct {
    float max_content_nits;
    float panel_peak_nits;
    float sdr_ref_nits;
    uint32_t full_range;
    uint32_t output_edr_linear;
} HKHDR10Params;

id<MTLComputePipelineState> HKCreateHDR10Pipeline(id<MTLDevice> device, NSError **error);
CVReturn HKEncodeHDR10P010ToP3(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                                CVMetalTextureCacheRef cache, CVPixelBufferRef sourceP010,
                                CVPixelBufferRef destination, const HKHDR10Params *params);
