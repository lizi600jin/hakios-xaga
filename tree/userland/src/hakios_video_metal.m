#import "hakios_video_metal.h"

id<MTLComputePipelineState> HKCreateNV12Pipeline(id<MTLDevice> device, NSError **error)
{
    NSString *src=@"#include <metal_stdlib>\nusing namespace metal;\n"
    "kernel void nv12_to_rgb(texture2d<float,access::read> l [[texture(0)]],"
    "texture2d<float,access::read> c [[texture(1)]],texture2d<float,access::write> rgb [[texture(2)]],"
    "constant float4 *params [[buffer(0)]],uint2 pos [[thread_position_in_grid]]) {"
    "if(pos.x>=rgb.get_width() || pos.y>=rgb.get_height()) return;"
    "float4 k=params[0]; float y=(l.read(pos).x*255.f-params[1].x)*params[1].y; float2 uv=c.read(pos/2u).xy*255.f-128.f;"
    "float3 v=y+float3(k.x*uv.y,k.y*uv.x+k.z*uv.y,k.w*uv.x);"
    "rgb.write(float4(clamp(v/65280.f,0.f,1.f),1.f),pos);}";
    id<MTLLibrary> lib=[device newLibraryWithSource:src options:nil error:error];
    if(!lib)return nil;
    id<MTLFunction> fn=[lib newFunctionWithName:@"nv12_to_rgb"];
    if(!fn)return nil;
    return [device newComputePipelineStateWithFunction:fn error:error];
}

static BOOL encodeNV12(id<MTLCommandBuffer> cb,id<MTLComputePipelineState> pipeline,
                        id<MTLTexture> y,id<MTLTexture> uv,id<MTLTexture> bgra, int matrixIdx)
{
    IOSurfaceRef source=y.iosurface;
    OSType format=source ? IOSurfaceGetPixelFormat(source) : 0;
    BOOL is10=(format==kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || format==kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);
    BOOL full=(format==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange || format==kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);
    MTLPixelFormat expY=is10 ? MTLPixelFormatR16Unorm : MTLPixelFormatR8Unorm;
    MTLPixelFormat expUV=is10 ? MTLPixelFormatRG16Unorm : MTLPixelFormatRG8Unorm;
    BOOL dstOk=(bgra.pixelFormat==MTLPixelFormatBGRA8Unorm || bgra.pixelFormat==MTLPixelFormatRGBA16Float);
    if(!cb || !pipeline || !source || (!full && !is10 && format!=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) ||
       IOSurfaceGetPlaneCount(source)!=2 || source!=uv.iosurface ||
       y.iosurfacePlane!=0 || uv.iosurfacePlane!=1 ||
       y.pixelFormat!=expY || uv.pixelFormat!=expUV || !dstOk ||
       (bgra.iosurface && IOSurfaceGetID(bgra.iosurface)==IOSurfaceGetID(source)) ||
       y.width!=bgra.width || y.height!=bgra.height ||
       uv.width!=(y.width+1)/2 || uv.height!=(y.height+1)/2 ||
       y.width!=IOSurfaceGetWidthOfPlane(source,0) || y.height!=IOSurfaceGetHeightOfPlane(source,0) ||
       uv.width!=IOSurfaceGetWidthOfPlane(source,1) || uv.height!=IOSurfaceGetHeightOfPlane(source,1) ||
       y.textureType!=MTLTextureType2D || uv.textureType!=MTLTextureType2D ||
       bgra.textureType!=MTLTextureType2D || (bgra.usage && !(bgra.usage&MTLTextureUsageShaderWrite)))
        return NO;
    id<MTLComputeCommandEncoder> enc=[cb computeCommandEncoder];
    if(!enc)return NO;
    [enc setComputePipelineState:pipeline];
    // Chroma coefficients, luma offset and scale in units of 1/256.
    static const float coeff[6][8]={
        {409,-100,-208,516,16,298}, {459,-55,-136,541,16,298}, {430,-48,-167,548,16,298},
        {358.912f,-88.099f,-182.819f,453.632f,0,256},
        {403.149f,-47.955f,-119.84f,475.034f,0,256},
        {377.498f,-42.125f,-146.266f,481.638f,0,256}
    };
    int m=(matrixIdx>=0 && matrixIdx<=2) ? matrixIdx : 0;
    [enc setBytes:coeff[(full?3:0)+m] length:sizeof(coeff[0]) atIndex:0];
    [enc setTexture:y atIndex:0];
    [enc setTexture:uv atIndex:1];
    [enc setTexture:bgra atIndex:2];
    [enc dispatchThreadgroups:MTLSizeMake((y.width+7)/8,(y.height+7)/8,1)
        threadsPerThreadgroup:MTLSizeMake(8,8,1)];
    [enc endEncoding];
    return YES;
}

BOOL HKEncodeNV12ToBGRA(id<MTLCommandBuffer> cb,id<MTLComputePipelineState> pipeline,
                        id<MTLTexture> y,id<MTLTexture> uv,id<MTLTexture> bgra)
{
    return encodeNV12(cb,pipeline,y,uv,bgra,0);
}

CVReturn HKEncodeVideoPixelBuffers(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                                   CVMetalTextureCacheRef cache, CVPixelBufferRef source,
                                   CVPixelBufferRef destination)
{
    if (!cb || !pipeline || !cache || !source || !destination || source == destination ||
        (CVPixelBufferGetPixelFormatType(source) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
         CVPixelBufferGetPixelFormatType(source) != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange &&
         CVPixelBufferGetPixelFormatType(source) != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
         CVPixelBufferGetPixelFormatType(source) != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) ||
        (CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_32BGRA &&
         CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_64RGBAHalf) ||
        CVPixelBufferGetPlaneCount(source) != 2 ||
        CVPixelBufferGetWidth(source) != CVPixelBufferGetWidth(destination) ||
        CVPixelBufferGetHeight(source) != CVPixelBufferGetHeight(destination) ||
        !CVPixelBufferGetIOSurface(source) || !CVPixelBufferGetIOSurface(destination))
        return kCVReturnInvalidArgument;

    CFTypeRef matrix = CVBufferCopyAttachment(source, kCVImageBufferYCbCrMatrixKey, NULL);
    BOOL use709 = matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
    BOOL use2020 = matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_2020);
    if (matrix) {
        BOOL supported = use709 || use2020 || CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
        CFRelease(matrix);
        if (!supported) return kCVReturnUnsupported;
    }
    int matrixIdx = use2020 ? 2 : (use709 ? 1 : 0);
    OSType sf = CVPixelBufferGetPixelFormatType(source), df = CVPixelBufferGetPixelFormatType(destination);
    BOOL is10 = (sf == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || sf == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);
    const MTLPixelFormat formats[] = {
        is10 ? MTLPixelFormatR16Unorm : MTLPixelFormatR8Unorm,
        is10 ? MTLPixelFormatRG16Unorm : MTLPixelFormatRG8Unorm,
        (df == kCVPixelFormatType_64RGBAHalf) ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm
    };
    NSMutableArray *owners = [NSMutableArray arrayWithObjects:(__bridge id)source, (__bridge id)destination, nil];
    id<MTLTexture> textures[3] = { nil, nil, nil };
    for (unsigned i = 0; i < 3; ++i) {
        BOOL out = i == 2;
        size_t w = out ? CVPixelBufferGetWidth(destination) : CVPixelBufferGetWidthOfPlane(source, i);
        size_t h = out ? CVPixelBufferGetHeight(destination) : CVPixelBufferGetHeightOfPlane(source, i);
        NSDictionary *attrs = @{ (__bridge NSString *)kCVMetalTextureUsage:
                                 @(out ? MTLTextureUsageShaderWrite : MTLTextureUsageShaderRead) };
        CVMetalTextureRef ref = NULL;
        CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, out ? destination : source,
            (__bridge CFDictionaryRef)attrs, formats[i], w, h, out ? 0 : i, &ref);
        if (rc != kCVReturnSuccess) return rc;
        if (!ref) return kCVReturnError;
        [owners addObject:CFBridgingRelease(ref)];
        textures[i] = CVMetalTextureGetTexture(ref);
        if (!textures[i]) return kCVReturnPixelBufferNotMetalCompatible;
    }
    if (!encodeNV12(cb, pipeline, textures[0], textures[1], textures[2], matrixIdx))
        return kCVReturnPixelBufferNotMetalCompatible;
    // Keep the cache entries as well as both pool allocations until GPU completion.
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)owners.count; }];
    return kCVReturnSuccess;
}

id<MTLComputePipelineState> HKCreateM21SPipeline(id<MTLDevice> device, NSError **error)
{
    // A group of 16 by 32 Y bytes and the matching 16 by 16 UV bytes
    // share a tile index. Assign each 2x2 luma quad to one thread.
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "kernel void detile_m21s(device const uchar *raw [[buffer(0)]],"
    "constant uint2 &shape [[buffer(1)]],"
    "texture2d<float,access::write> y [[texture(0)]],"
    "texture2d<float,access::write> uv [[texture(1)]],"
    "uint2 p [[thread_position_in_grid]]) {"
    "if(p.x>=uv.get_width() || p.y>=uv.get_height()) return;"
    "uint tile=(p.y/16u)*(shape.x/16u)+(p.x/8u);"
    "uint off=tile*512u+(p.y%16u)*32u+(p.x%8u)*2u;"
    "uint c=shape.x*shape.y+tile*256u+(p.y%16u)*16u+(p.x%8u)*2u;"
    "uint2 q=p*2u;"
    "y.write(float4(float(raw[off])/255.f),q);"
    "y.write(float4(float(raw[off+1u])/255.f),q+uint2(1,0));"
    "y.write(float4(float(raw[off+16u])/255.f),q+uint2(0,1));"
    "y.write(float4(float(raw[off+17u])/255.f),q+uint2(1,1));"
    "uv.write(float4(float(raw[c]),float(raw[c+1u]),0.f,0.f)/255.f,p);}";
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:error];
    if (!lib) return nil;
    id<MTLFunction> fn = [lib newFunctionWithName:@"detile_m21s"];
    return fn ? [device newComputePipelineStateWithFunction:fn error:error] : nil;
}

CVReturn HKEncodeM21SToNV12(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             CVMetalTextureCacheRef cache, id<MTLBuffer> raw,
                             HKVideoLayout layout, CVPixelBufferRef destination)
{
    if (layout.fourcc != HKVideoM21S) return kCVReturnUnsupported;
    if (!cb || !pipeline || !cache || !raw || !destination ||
        CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        CVPixelBufferGetPlaneCount(destination) != 2 || !CVPixelBufferGetIOSurface(destination))
        return kCVReturnInvalidArgument;
    size_t w = CVPixelBufferGetWidth(destination), h = CVPixelBufferGetHeight(destination);
    uint64_t yBytes = (uint64_t)layout.pitch * layout.rows;
    if (!w || !h || ((w | h) & 1) || layout.pitch % 16 || layout.rows % 32 ||
        w > layout.pitch || h > layout.rows || yBytes > UINT32_MAX * 2ull / 3 ||
        yBytes + yBytes / 2 > raw.length)
        return kCVReturnInvalidArgument;

    NSMutableArray *owners = [NSMutableArray arrayWithObjects:raw, (__bridge id)destination, nil];
    id<MTLTexture> planes[2] = { nil, nil };
    NSDictionary *attrs = @{ (__bridge NSString *)kCVMetalTextureUsage:
                             @(MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead) };
    for (unsigned i = 0; i < 2; ++i) {
        if (CVPixelBufferGetWidthOfPlane(destination, i) != (w >> i) ||
            CVPixelBufferGetHeightOfPlane(destination, i) != (h >> i))
            return kCVReturnInvalidArgument;
        CVMetalTextureRef ref = NULL;
        MTLPixelFormat fmt = i ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm;
        CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, destination,
            (__bridge CFDictionaryRef)attrs, fmt, w >> i, h >> i, i, &ref);
        if (rc != kCVReturnSuccess) return rc;
        if (!ref) return kCVReturnError;
        planes[i] = CVMetalTextureGetTexture(ref);
        [owners addObject:CFBridgingRelease(ref)];
        if (!planes[i] || planes[i].iosurfacePlane != i ||
            (planes[i].usage && !(planes[i].usage & MTLTextureUsageShaderWrite)))
            return kCVReturnPixelBufferNotMetalCompatible;
    }

    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) return kCVReturnError;
    const uint32_t shape[] = { layout.pitch, layout.rows };
    [enc setComputePipelineState:pipeline];
    [enc setBuffer:raw offset:0 atIndex:0];
    [enc setBytes:shape length:sizeof(shape) atIndex:1];
    [enc setTexture:planes[0] atIndex:0];
    [enc setTexture:planes[1] atIndex:1];
    [enc dispatchThreadgroups:MTLSizeMake((w/2 + 7)/8, (h/2 + 7)/8, 1)
        threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [enc endEncoding];
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)owners.count; }];
    return kCVReturnSuccess;
}

id<MTLComputePipelineState> HKCreateM2CSPipeline(id<MTLDevice> device, NSError **error)
{
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "#define HK_DEVICE device\n#define HK_THREAD thread\n"
#define HK_M2_CODE(...) #__VA_ARGS__
#include "hakios_m2cs.inc"
#undef HK_M2_CODE
    "\nkernel void expand_m2cs(device const uchar *raw [[buffer(0)]],"
    "device uchar *tiled [[buffer(1)]],device uint *errors [[buffer(2)]],"
    "uint2 tid [[thread_position_in_grid]]) {"
    "uint idx=tid.x; if(idx<48960u) errors[idx]=hk_expand(raw,tiled,idx);}";
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:error];
    if (!lib) return nil;
    id<MTLFunction> fn = [lib newFunctionWithName:@"expand_m2cs"];
    return fn ? [device newComputePipelineStateWithFunction:fn error:error] : nil;
}

CVReturn HKEncodeM2CSToM21S(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             id<MTLBuffer> raw, HKVideoLayout layout, id<MTLBuffer> tiled,
                             id<MTLBuffer> blockErrors)
{
    if (layout.fourcc != HKVideoM2CS || layout.pitch != 1920 || layout.rows != 1088)
        return kCVReturnUnsupported;
    if (!cb || !pipeline || raw.length < HKM2CSBytes || tiled.length < HKM2CSTiledBytes ||
        blockErrors.length < HKM2CSBlocks*sizeof(uint32_t) ||
        raw == tiled || raw == blockErrors || blockErrors == tiled)
        return kCVReturnInvalidArgument;
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) return kCVReturnError;
    [enc setComputePipelineState:pipeline];
    [enc setBuffer:raw offset:0 atIndex:0];
    [enc setBuffer:tiled offset:0 atIndex:1];
    [enc setBuffer:blockErrors offset:0 atIndex:2];
    [enc dispatchThreadgroups:MTLSizeMake((HKM2CSBlocks + 63)/64, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
    [enc endEncoding];
    return kCVReturnSuccess;
}

id<MTLComputePipelineState> HKCreateMTSTPipeline(id<MTLDevice> device, NSError **error)
{
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "static inline float mtst_sample(device const uchar *sub, uint r4, uint c) {\n"
    "    uint msb = uint(sub[16u + r4 * 16u + c]);\n"
    "    uint lsb = (uint(sub[c]) >> (r4 * 2u)) & 3u;\n"
    "    uint p010 = ((msb << 2) | lsb) << 6;\n"
    "    return float(p010) / 65535.0f;\n"
    "}\n"
    "kernel void detile_mtst(device const uchar *raw [[buffer(0)]],\n"
    "    constant uint2 &shape [[buffer(1)]],\n"
    "    texture2d<float,access::write> yTex [[texture(0)]],\n"
    "    texture2d<float,access::write> uvTex [[texture(1)]],\n"
    "    uint2 p [[thread_position_in_grid]]) {\n"
    "    if (p.x >= uvTex.get_width() || p.y >= uvTex.get_height()) return;\n"
    "    uint txCnt = shape.x / 16u;\n"
    "    uint tx = p.x / 8u;\n"
    "    uint col2 = (p.x % 8u) * 2u;\n"
    "    uint ty = p.y / 16u;\n"
    "    uint ry2 = (p.y % 16u) * 2u;\n"
    "    uint ySub = ry2 >> 2;\n"
    "    uint yr4 = ry2 & 3u;\n"
    "    device const uchar *ys = raw + ((ty * txCnt + tx) * 640u) + ySub * 80u;\n"
    "    uint2 q = p * 2u;\n"
    "    yTex.write(float4(mtst_sample(ys, yr4, col2), 0.f, 0.f, 1.f), q);\n"
    "    yTex.write(float4(mtst_sample(ys, yr4, col2 + 1u), 0.f, 0.f, 1.f), q + uint2(1, 0));\n"
    "    yTex.write(float4(mtst_sample(ys, yr4 + 1u, col2), 0.f, 0.f, 1.f), q + uint2(0, 1));\n"
    "    yTex.write(float4(mtst_sample(ys, yr4 + 1u, col2 + 1u), 0.f, 0.f, 1.f), q + uint2(1, 1));\n"
    "    uint yPlane = (shape.x * shape.y * 5u) / 4u;\n"
    "    uint cry = p.y % 16u;\n"
    "    uint cSub = cry >> 2;\n"
    "    uint cr4 = cry & 3u;\n"
    "    device const uchar *cs = raw + yPlane + ((ty * txCnt + tx) * 320u) + cSub * 80u;\n"
    "    uvTex.write(float4(mtst_sample(cs, cr4, col2), mtst_sample(cs, cr4, col2 + 1u), 0.f, 1.f), p);\n"
    "}\n";
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:error];
    if (!lib) return nil;
    id<MTLFunction> fn = [lib newFunctionWithName:@"detile_mtst"];
    return fn ? [device newComputePipelineStateWithFunction:fn error:error] : nil;
}

CVReturn HKEncodeMTSTToP010(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                             CVMetalTextureCacheRef cache, id<MTLBuffer> raw,
                             HKVideoLayout layout, CVPixelBufferRef destination)
{
    if (layout.fourcc != HKVideoMTST) return kCVReturnUnsupported;
    if (!cb || !pipeline || !cache || !raw || !destination ||
        (CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
         CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) ||
        CVPixelBufferGetPlaneCount(destination) != 2 || !CVPixelBufferGetIOSurface(destination))
        return kCVReturnInvalidArgument;
    size_t w = CVPixelBufferGetWidth(destination), h = CVPixelBufferGetHeight(destination);
    uint64_t totalBytes = ((uint64_t)layout.pitch * layout.rows * 15ull) / 8ull;
    if (!w || !h || ((w | h) & 1) || layout.pitch % 16 || layout.rows % 32 ||
        w > layout.pitch || h > layout.rows || totalBytes > raw.length)
        return kCVReturnInvalidArgument;

    NSMutableArray *owners = [NSMutableArray arrayWithObjects:raw, (__bridge id)destination, nil];
    id<MTLTexture> planes[2] = { nil, nil };
    NSDictionary *attrs = @{ (__bridge NSString *)kCVMetalTextureUsage:
                             @(MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead) };
    for (unsigned i = 0; i < 2; ++i) {
        if (CVPixelBufferGetWidthOfPlane(destination, i) != (w >> i) ||
            CVPixelBufferGetHeightOfPlane(destination, i) != (h >> i))
            return kCVReturnInvalidArgument;
        CVMetalTextureRef ref = NULL;
        MTLPixelFormat fmt = i ? MTLPixelFormatRG16Unorm : MTLPixelFormatR16Unorm;
        CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, destination,
            (__bridge CFDictionaryRef)attrs, fmt, w >> i, h >> i, i, &ref);
        if (rc != kCVReturnSuccess) return rc;
        if (!ref) return kCVReturnError;
        planes[i] = CVMetalTextureGetTexture(ref);
        [owners addObject:CFBridgingRelease(ref)];
        if (!planes[i] || planes[i].iosurfacePlane != i ||
            (planes[i].usage && !(planes[i].usage & MTLTextureUsageShaderWrite)))
            return kCVReturnPixelBufferNotMetalCompatible;
    }

    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) return kCVReturnError;
    const uint32_t shape[] = { layout.pitch, layout.rows };
    [enc setComputePipelineState:pipeline];
    [enc setBuffer:raw offset:0 atIndex:0];
    [enc setBytes:shape length:sizeof(shape) atIndex:1];
    [enc setTexture:planes[0] atIndex:0];
    [enc setTexture:planes[1] atIndex:1];
    [enc dispatchThreadgroups:MTLSizeMake((w/2 + 7)/8, (h/2 + 7)/8, 1)
        threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [enc endEncoding];
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)owners.count; }];
    return kCVReturnSuccess;
}

id<MTLComputePipelineState> HKCreateHDR10Pipeline(id<MTLDevice> device, NSError **error)
{
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct HdrUniforms {\n"
    "    float max_content_nits;\n"
    "    float panel_peak_nits;\n"
    "    float sdr_ref_nits;\n"
    "    uint  full_range;\n"
    "    uint  output_edr_linear;\n"
    "};\n"
    "static inline float safe_pow(float x, float y) {\n"
    "    return (x <= 0.0f) ? 0.0f : pow(x, y);\n"
    "}\n"
    "static inline float pq_eotf(float e) {\n"
    "    float ep = safe_pow(clamp(e, 0.0f, 1.0f), 1.0f / 78.84375f);\n"
    "    float num = max(ep - 0.8359375f, 0.0f);\n"
    "    float den = max(18.8515625f - 18.6875f * ep, 1e-6f);\n"
    "    return 10000.0f * safe_pow(num / den, 1.0f / 0.1593017578125f);\n"
    "}\n"
    "static inline float pq_oetf(float nits) {\n"
    "    float ym = safe_pow(clamp(nits / 10000.0f, 0.0f, 1.0f), 0.1593017578125f);\n"
    "    return safe_pow((0.8359375f + 18.8515625f * ym) / (1.0f + 18.6875f * ym), 78.84375f);\n"
    "}\n"
    "static inline float bt2390_rolloff_nits(float lin_nits, float src_max, float dst_max) {\n"
    "    if (src_max <= dst_max) return min(lin_nits, dst_max);\n"
    "    float max_e = max(pq_oetf(src_max), 1e-4f);\n"
    "    float dst_e = pq_oetf(dst_max) / max_e;\n"
    "    float e1 = clamp(pq_oetf(lin_nits) / max_e, 0.0f, 1.0f);\n"
    "    float ks = 1.5f * dst_e - 0.5f;\n"
    "    float m = e1;\n"
    "    if (e1 >= ks && ks < 1.0f) {\n"
    "        float t = clamp((e1 - ks) / max(1.0f - ks, 1e-5f), 0.0f, 1.0f);\n"
    "        float t2 = t * t, t3 = t2 * t;\n"
    "        m = (2.0f*t3 - 3.0f*t2 + 1.0f)*ks + (t3 - 2.0f*t2 + t)*(1.0f - ks) + (-2.0f*t3 + 3.0f*t2)*dst_e;\n"
    "    }\n"
    "    return pq_eotf(m * max_e);\n"
    "}\n"
    "static inline float3 bt2020_to_p3(float3 r) {\n"
    "    return float3(\n"
    "         1.34357825f * r.r - 0.28217967f * r.g - 0.06139858f * r.b,\n"
    "        -0.06529745f * r.r + 1.07578792f * r.g - 0.01049046f * r.b,\n"
    "         0.00282179f * r.r - 0.01959849f * r.g + 1.01677671f * r.b);\n"
    "}\n"
    "static inline float p3_oetf(float c) {\n"
    "    c = clamp(c, 0.0f, 1.0f);\n"
    "    return (c <= 0.0031308f) ? (12.92f * c) : (1.055f * safe_pow(c, 1.0f / 2.4f) - 0.055f);\n"
    "}\n"
    "kernel void hdr10_p010_to_p3(\n"
    "    texture2d<float, access::read>  texY   [[texture(0)]],\n"
    "    texture2d<float, access::read>  texUV  [[texture(1)]],\n"
    "    texture2d<float, access::write> texOut [[texture(2)]],\n"
    "    constant HdrUniforms &u [[buffer(0)]],\n"
    "    uint2 gid [[thread_position_in_grid]]) {\n"
    "    if (gid.x >= texOut.get_width() || gid.y >= texOut.get_height()) return;\n"
    "    float y = texY.read(gid).r;\n"
    "    float2 uv = texUV.read(gid >> 1).rg;\n"
    "    if (!u.full_range) {\n"
    "        y  = (y - (4096.0f / 65535.0f)) * (65535.0f / 56064.0f);\n"
    "        uv = (uv - (32768.0f / 65535.0f)) * (65535.0f / 57344.0f);\n"
    "    } else {\n"
    "        uv = uv - (32768.0f / 65535.0f);\n"
    "    }\n"
    "    float3 pq_rgb = clamp(float3(\n"
    "        y + 1.47460f * uv.y,\n"
    "        y - 0.16455f * uv.x - 0.57135f * uv.y,\n"
    "        y + 1.88140f * uv.x), 0.0f, 1.0f);\n"
    "    float3 lin = float3(pq_eotf(pq_rgb.r), pq_eotf(pq_rgb.g), pq_eotf(pq_rgb.b));\n"
    "    float lum = max(0.2627f * lin.r + 0.6780f * lin.g + 0.0593f * lin.b, 1e-4f);\n"
    "    float mapped = bt2390_rolloff_nits(lum, u.max_content_nits, u.panel_peak_nits);\n"
    "    float3 p3 = max(bt2020_to_p3(lin * (mapped / lum)), 0.0f);\n"
    "    if (u.output_edr_linear) {\n"
    "        texOut.write(float4(p3 / max(u.sdr_ref_nits, 1.0f), 1.0f), gid);\n"
    "    } else {\n"
    "        float3 n = p3 / max(u.panel_peak_nits, 1.0f);\n"
    "        texOut.write(float4(p3_oetf(n.r), p3_oetf(n.g), p3_oetf(n.b), 1.0f), gid);\n"
    "    }\n"
    "}\n";
    id<MTLLibrary> lib = [device newLibraryWithSource:src options:nil error:error];
    if (!lib) return nil;
    id<MTLFunction> fn = [lib newFunctionWithName:@"hdr10_p010_to_p3"];
    return fn ? [device newComputePipelineStateWithFunction:fn error:error] : nil;
}

CVReturn HKEncodeHDR10P010ToP3(id<MTLCommandBuffer> cb, id<MTLComputePipelineState> pipeline,
                                CVMetalTextureCacheRef cache, CVPixelBufferRef sourceP010,
                                CVPixelBufferRef destination, const HKHDR10Params *params)
{
    if (!cb || !pipeline || !cache || !sourceP010 || !destination || !params || sourceP010 == destination)
        return kCVReturnInvalidArgument;
    OSType sf = CVPixelBufferGetPixelFormatType(sourceP010);
    OSType df = CVPixelBufferGetPixelFormatType(destination);
    if ((sf != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
         sf != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) ||
        (df != kCVPixelFormatType_32BGRA && df != kCVPixelFormatType_64RGBAHalf) ||
        CVPixelBufferGetPlaneCount(sourceP010) != 2 ||
        CVPixelBufferGetWidth(sourceP010) != CVPixelBufferGetWidth(destination) ||
        CVPixelBufferGetHeight(sourceP010) != CVPixelBufferGetHeight(destination) ||
        !CVPixelBufferGetIOSurface(sourceP010) || !CVPixelBufferGetIOSurface(destination))
        return kCVReturnInvalidArgument;

    const MTLPixelFormat formats[3] = {
        MTLPixelFormatR16Unorm,
        MTLPixelFormatRG16Unorm,
        (df == kCVPixelFormatType_64RGBAHalf) ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm
    };
    NSMutableArray *owners = [NSMutableArray arrayWithObjects:(__bridge id)sourceP010, (__bridge id)destination, nil];
    id<MTLTexture> tex[3] = { nil, nil, nil };
    for (unsigned i = 0; i < 3; ++i) {
        BOOL out = (i == 2);
        size_t w = out ? CVPixelBufferGetWidth(destination) : CVPixelBufferGetWidthOfPlane(sourceP010, i);
        size_t h = out ? CVPixelBufferGetHeight(destination) : CVPixelBufferGetHeightOfPlane(sourceP010, i);
        NSDictionary *attrs = @{ (__bridge NSString *)kCVMetalTextureUsage:
                                 @(out ? MTLTextureUsageShaderWrite : MTLTextureUsageShaderRead) };
        CVMetalTextureRef ref = NULL;
        CVReturn rc = CVMetalTextureCacheCreateTextureFromImage(NULL, cache, out ? destination : sourceP010,
            (__bridge CFDictionaryRef)attrs, formats[i], w, h, out ? 0 : i, &ref);
        if (rc != kCVReturnSuccess) return rc;
        if (!ref) return kCVReturnError;
        [owners addObject:CFBridgingRelease(ref)];
        tex[i] = CVMetalTextureGetTexture(ref);
        if (!tex[i]) return kCVReturnPixelBufferNotMetalCompatible;
    }

    HKHDR10Params u = *params;
    u.full_range = (sf == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) ? 1u : 0u;
    u.output_edr_linear = (df == kCVPixelFormatType_64RGBAHalf) ? 1u : 0u;
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
    if (!enc) return kCVReturnError;
    [enc setComputePipelineState:pipeline];
    [enc setTexture:tex[0] atIndex:0];
    [enc setTexture:tex[1] atIndex:1];
    [enc setTexture:tex[2] atIndex:2];
    [enc setBytes:&u length:sizeof(u) atIndex:0];
    [enc dispatchThreadgroups:MTLSizeMake((tex[2].width + 7)/8, (tex[2].height + 7)/8, 1)
        threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [enc endEncoding];
    [cb addCompletedHandler:^(id<MTLCommandBuffer> done) { (void)owners.count; }];
    return kCVReturnSuccess;
}
