#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#import <Metal/Metal.h>
#include "hakios_vt_bridge_vt.h"
#include "hakios_video_metal.h"
#include "hakios_vt_bridge.h"
#include <signal.h>
#include <unistd.h>
static void on_alarm(int sig){ (void)sig; const char m[]="VCP: ALARM watchdog exit\n"; write(1,m,sizeof(m)-1); _exit(77); }

typedef OSStatus (*CreateCB)(uint32_t, CFAllocatorRef, void **);
static CreateCB g_orig;
extern void *g_orig_fn[256];
extern void *g_wrap_tab[256];
static uint8_t g_vtable[0x1000] __attribute__((aligned(4096)));
static int g_fac_calls;

static hk_vt_vt_session_t *g_vcp;
static id<MTLDevice> g_mdev;
static id<MTLComputePipelineState> g_pipe;
static id<MTLCommandQueue> g_queue;
static CVMetalTextureCacheRef g_mcache;
static id<MTLBuffer> g_rawbuf;
static uint32_t g_pitch, g_rows, g_rawbytes;
static int g_vcp_ready, g_vcp_frames, g_vcp_good, g_emit_ok;
static void *g_sessionRef;
static void *g_curFrameRefCon;
static int (*g_get_pool_missing);
static CVPixelBufferPoolRef (*p_getpool)(void *);
static OSStatus (*p_emit)(void*, void*, OSStatus, uint32_t, CVPixelBufferRef);

static void on_vcp_frame(void *refcon, int32_t status, uint32_t info, IOSurfaceRef surf, uint64_t pts) {
    (void)refcon; (void)info;
    g_vcp_frames++;
    if (status != 0 || !surf) { printf("VCP: cb ERR st=%d surf=%p\n", status, surf); return; }
    IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
    uint8_t *base = (uint8_t*)IOSurfaceGetBaseAddress(surf);
    size_t alloc = IOSurfaceGetAllocSize(surf);
    if (base && g_rawbuf) memcpy(g_rawbuf.contents, base, alloc < g_rawbytes ? alloc : g_rawbytes);
    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
    hk_vt_vt_surface_release(g_vcp, surf, HK_VT_HOLD_CLIENT);
    CVPixelBufferPoolRef pool = p_getpool ? p_getpool(g_sessionRef) : NULL;
    CVPixelBufferRef dst = NULL;
    NSDictionary *dattrs = @{ (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                              (NSString*)kCVPixelBufferWidthKey : @(1280), (NSString*)kCVPixelBufferHeightKey : @(720),
                              (NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{} };
    CVReturn cr = CVPixelBufferCreate(kCFAllocatorDefault, 1280, 720, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, (__bridge CFDictionaryRef)dattrs, &dst);
    CVPixelBufferRef pb2 = NULL;
    if (pool) CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb2);
    if (g_vcp_frames <= 2) printf("VCP: pool=%p poolpb=%p poolfmt=%u | ownpb=%p cr=%d\n", pool, pb2, pb2?(unsigned)CVPixelBufferGetPixelFormatType(pb2):0, dst, cr);
    if (pb2) CFRelease(pb2);
    if (cr || !dst) { printf("VCP: create pb fail cr=%d dst=%p\n", cr, dst); return; }
    if (g_vcp_frames <= 3) {
        size_t np = CVPixelBufferGetPlaneCount(dst);
        printf("VCP: dst planes=%zu ios=%p p0=%zux%zu p1=%zux%zu keys=%u rawlen=%lu pipe=%p cache=%p\n", np,
               CVPixelBufferGetIOSurface(dst), np>0?CVPixelBufferGetWidthOfPlane(dst,0):0, np>0?CVPixelBufferGetHeightOfPlane(dst,0):0,
               np>1?CVPixelBufferGetWidthOfPlane(dst,1):0, np>1?CVPixelBufferGetHeightOfPlane(dst,1):0,
               (unsigned)CVPixelBufferGetPixelFormatType(dst), (unsigned long)g_rawbuf.length, g_pipe, g_mcache);
    }
    id<MTLCommandBuffer> cb = [g_queue commandBuffer];
    HKVideoLayout lay = { HKVideoM21S, g_pitch, g_rows };
    CVReturn mr = HKEncodeM21SToNV12(cb, g_pipe, g_mcache, g_rawbuf, lay, dst);
    [cb commit]; [cb waitUntilCompleted];
    if (g_vcp_frames <= 4)
        printf("VCP: f%d pts=%llu poolfmt=%u %zux%zu metal=%d cb=%ld emitfn=%p\n", g_vcp_frames,
               (unsigned long long)pts, (unsigned)CVPixelBufferGetPixelFormatType(dst),
               CVPixelBufferGetWidth(dst), CVPixelBufferGetHeight(dst), mr, (long)cb.status, p_emit);
    if (mr == 0 && cb.status == MTLCommandBufferStatusCompleted && p_emit) {
        OSStatus es = p_emit(g_sessionRef, g_curFrameRefCon, 0, 0, dst);
        if (es == 0) { g_vcp_good++; g_emit_ok++; }
        else printf("VCP: emit st=%d\n", (int)es);
    }
    CFRelease(dst);
}

static int vcp_init_once(void) {
    if (g_vcp_ready) return 0;
    g_mdev = MTLCreateSystemDefaultDevice();
    NSError *e = nil;
    g_pipe = g_mdev ? HKCreateM21SPipeline(g_mdev, &e) : nil;
    g_queue = [g_mdev newCommandQueue];
    CVReturn cr = CVMetalTextureCacheCreate(kCFAllocatorDefault, NULL, g_mdev, NULL, &g_mcache);
    printf("VCP: metal dev=%s pipe=%p q=%p cache=%d err=%s\n", g_mdev ? g_mdev.name.UTF8String : "nil",
           g_pipe, g_queue, cr, e ? e.localizedDescription.UTF8String : "none");
    if (!g_mdev || !g_pipe || !g_queue || cr) return -1;
    hk_vt_format_t f = { HK_VT_CODEC_H264, 1280, 720, 8, 65536 };
    int32_t rc = hk_vt_vt_create(&g_vcp, &f, on_vcp_frame, NULL);
    const hk_vt_plan_t *pl = rc == 0 ? hk_vt_vt_plan(g_vcp) : NULL;
    if (rc || !pl) { printf("VCP: create rc=%d\n", rc); return -1; }
    g_rows = pl->rows;
    g_rawbytes = pl->raw_bytes;
    g_pitch = (pl->raw_bytes / 3u * 2u) / pl->rows;
    printf("VCP: bridge plan pixfmt=%#x layout=%#x pitch=%u rows=%u raw=%u -> m21s pitch=%u rows=%u\n",
           pl->pixfmt, pl->layout, pl->pitch, pl->rows, pl->raw_bytes, g_pitch, g_rows);
    g_rawbuf = [g_mdev newBufferWithLength:g_rawbytes options:MTLResourceStorageModeShared];
    if (!g_rawbuf) return -1;
    g_vcp_ready = 1;
    return 0;
}

static OSStatus my_decode80(void *obj, uint64_t x1, CMSampleBufferRef sb, uint64_t x3, void *x4, void *x5) {
    (void)x3; (void)x5;
    static int ncall;
    ncall++;
    if (vcp_init_once()) return -12911;
    void *(*getst)(void*) = (void*(*)(void*))dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
    void *st = getst ? getst(obj) : ((char*)obj + 0x20);
    g_sessionRef = st ? *(void**)st : NULL;
    g_curFrameRefCon = (void*)x1;
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t blen = bb ? CMBlockBufferGetDataLength(bb) : 0;
    static uint8_t raw[262144]; static uint8_t au[262144];
    if (!bb || blen == 0 || blen > sizeof(raw)) { printf("VCP: bad bb blen=%zu\n", blen); return -12909; }
    if (CMBlockBufferCopyDataBytes(bb, 0, blen, raw) != noErr) return -12909;
    size_t w = 0, o = 0; int is_idr = 0;
    while (o + 4 <= blen) {
        uint32_t nl = ((uint32_t)raw[o]<<24)|((uint32_t)raw[o+1]<<16)|((uint32_t)raw[o+2]<<8)|raw[o+3];
        if (nl == 0 || o + 4 + nl > blen) break;
        uint8_t nt = raw[o+4] & 0x1f;
        if (nt == 5) is_idr = 1;
        if (nt == 1 || nt == 5) {
            if (w + 4 + nl > sizeof(au)) { printf("VCP: au overflow\n"); return -12909; }
            au[w]=0; au[w+1]=0; au[w+2]=0; au[w+3]=1; w += 4;
            memcpy(au + w, raw + o + 4, nl); w += nl;
        }
        o += 4 + nl;
    }
    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
    uint64_t pts_ms = (uint64_t)(CMTimeGetSeconds(pts) * 1000.0 + 0.5);
    int32_t rc = hk_vt_vt_decode_au(g_vcp, au, w, pts_ms);
    int32_t frc = rc == 0 ? hk_vt_vt_finish(g_vcp) : rc;
    if (ncall <= 4)
        printf("VCP: dec#%d idr=%d blen=%zu au=%zu pts=%llu rc=%d fin=%d frames=%d good=%d emit=%d\n",
               ncall, is_idr, blen, w, (unsigned long long)pts_ms, rc, frc, g_vcp_frames, g_vcp_good, g_emit_ok);
    return rc ? rc : (g_vcp_frames > 0 ? 0 : -12909);
}


void vt_log_wrap(int n, uint64_t *r) {
    static int cnt[256];
    if (cnt[n]++ < 8)
        printf("WRAP: vtable+%#x x0=%#llx x1=%#llx x2=%#llx x3=%#llx x4=%#llx x5=%#llx\n",
               n*8, (unsigned long long)r[0], (unsigned long long)r[1], (unsigned long long)r[2], (unsigned long long)r[3], (unsigned long long)r[4], (unsigned long long)r[5]);
}

static OSStatus my_factory(uint32_t codec, CFAllocatorRef alloc, void **out) {
    g_fac_calls++;
    printf("WRAP: factory #%d codec=%#x alloc=%p out=%p\n", g_fac_calls, codec, alloc, out);
    OSStatus st = g_orig(codec, alloc, out);
    printf("WRAP: origCB st=%d obj=%p\n", (int)st, out ? *out : NULL);
    if (st == 0 && out && *out) {
        void **obj = (void**)*out;
        void **orig_vt = (void**)obj[3];
        printf("WRAP: obj=%p class=%p vt=%p\n", *out, obj[2], orig_vt);
        memcpy(g_vtable, orig_vt, 0x1000);
        uintptr_t delta = (uintptr_t)g_vtable - (uintptr_t)orig_vt;
        for (int i = 1; i <= 2; i++) {
            uintptr_t v = ((uintptr_t*)g_vtable)[i];
            if (v >= (uintptr_t)orig_vt && v < (uintptr_t)orig_vt + 0x1000)
                ((uintptr_t*)g_vtable)[i] = v + delta;
        }
        for (int i = 0; i < 256; i++) if (g_wrap_tab[i]) {
            g_orig_fn[i] = ((void**)g_vtable)[i];
            ((void**)g_vtable)[i] = g_wrap_tab[i];
        }
        ((void**)g_vtable)[0x80/8] = (void*)my_decode80;
        obj[3] = g_vtable;
        printf("WRAP: installed vtable copy %p; slot+0x78 orig=%p new=%p dec80=%p\n", g_vtable, g_orig_fn[0x78/8], ((void**)g_vtable)[0x78/8], ((void**)g_vtable)[0x80/8]);
    }
    return st;
}

static void *g_cb; static int g_calls, g_good, g_status;
static void on_frame(void *decompressionOutputRefCon, void *sourceFrameRefCon,
    OSStatus status, VTDecodeInfoFlags info, CVImageBufferRef image, CMTime pts, CMTime dur) {
    g_calls++; g_status = (int)status;
    if (image) { g_good++; if (g_good == 1) printf("WRAP: cb frame=%g status=%d %zux%zu fmt=%u\n", CMTimeGetSeconds(pts), (int)status, CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image), (unsigned)CVPixelBufferGetPixelFormatType(image)); }
    else if (g_calls <= 3) printf("WRAP: cb no image status=%d\n", (int)status);
}

#include "vdec_vectors_720p.h"

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IONBF, 0); signal(SIGALRM, on_alarm); alarm(25);
  @autoreleasepool {
    void *h = dlopen("/System/Library/VideoCodecs/H264SW.videocodec", RTLD_NOW | RTLD_GLOBAL);
    void *regsym = dlsym(h, "VCPAVCRegisterDecoder");
    uintptr_t base = (uintptr_t)regsym - 0xffc0;
    g_orig = (CreateCB)(base + 0xfee4);
    printf("WRAP: base=%p origCB=%p\n", (void*)base, g_orig);
    void *apfn = dlsym(RTLD_DEFAULT, "VTApplyRestrictions");
    if (apfn) ((int(*)(uint32_t))apfn)(1);
    void *regfn = dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo");
    void *ksym = dlsym(RTLD_DEFAULT, "kVTVideoDecoder_IsHardwareAccelerated");
    CFStringRef key = ksym ? *(CFStringRef*)ksym : NULL;
    NSDictionary *info = key ? @{ (__bridge NSString*)key : @YES } : @{};
    ((OSStatus(*)(uint32_t, CFDictionaryRef, CreateCB))regfn)(0x61766331, (__bridge CFDictionaryRef)info, my_factory);

    const uint8_t *au0 = kVcpMulti720Au0; size_t len0 = sizeof(kVcpMulti720Au0);
    size_t st0[8], hd0[8]; int ns = 0;
    for (size_t i = 0; i + 2 < len0 && ns < 8; i++) if (!au0[i] && !au0[i+1] && au0[i+2] == 1) { size_t pre = (i > 0 && !au0[i-1]) ? 1 : 0; st0[ns] = i - pre; hd0[ns] = pre + 3; ns++; i += 2; }
    const uint8_t *sps = au0 + st0[0] + hd0[0]; size_t spslen = st0[1] - st0[0] - hd0[0];
    const uint8_t *pps = au0 + st0[1] + hd0[1]; size_t ppslen = st0[2] - st0[1] - hd0[1];
    const uint8_t *idr = au0 + st0[2] + hd0[2]; size_t idrlen = len0 - st0[2] - hd0[2];
    const uint8_t *ps[2] = { sps, pps }; size_t psl[2] = { spslen, ppslen };
    CMVideoFormatDescriptionRef fmt = NULL;
    OSStatus st = CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, 2, ps, psl, 4, &fmt);
    printf("WRAP: fmtdesc st=%d\n", (int)st);
    NSDictionary *attrs = @{ (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                             (NSString*)kCVPixelBufferWidthKey : @(1280), (NSString*)kCVPixelBufferHeightKey : @(720) };
    p_getpool = (CVPixelBufferPoolRef(*)(void*))dlsym(RTLD_DEFAULT, "VTDecoderSessionGetPixelBufferPool");
    p_emit = (OSStatus(*)(void*,void*,OSStatus,uint32_t,CVPixelBufferRef))dlsym(RTLD_DEFAULT, "VTDecoderSessionEmitDecodedFrame");
    printf("WRAP: syms getpool=%p emit=%p\n", p_getpool, p_emit);
    VTDecompressionOutputCallbackRecord rec = { on_frame, &g_cb };
    VTDecompressionSessionRef ses = NULL;
    st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, NULL, (__bridge CFDictionaryRef)attrs, &rec, &ses);
    printf("WRAP: session create st=%d ses=%p fac=%d\n", (int)st, ses, g_fac_calls);
    if (st == 0) {
      int n = argc > 1 ? atoi(argv[1]) : 2;
      const uint8_t *au1 = kVcpMulti720Au1; size_t len1 = sizeof(kVcpMulti720Au1);
      uint8_t *buf = malloc(idrlen + 65536);
      for (int i = 0; i < n; i++) {
        const uint8_t *src = i ? au1 : idr; size_t sl = i ? len1 : idrlen;
        size_t off = (src[0]==0 && src[1]==0 && src[2]==0 && src[3]==1) ? 4 : (src[0]==0&&src[1]==0&&src[2]==1 ? 3 : 0);
        uint32_t nl = htonl((uint32_t)(sl - off)); memcpy(buf, &nl, 4); memcpy(buf + 4, src + off, sl - off); size_t bl = sl - off + 4;
        CMBlockBufferRef bb = NULL; st = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, bl, kCFAllocatorDefault, NULL, 0, bl, 0, &bb);
        if (st == 0) st = CMBlockBufferReplaceDataBytes(buf, bb, 0, bl);
        CMSampleBufferRef sb = NULL;
        if (st == 0) { CMSampleTimingInfo t = { CMTimeMake(1, 30), CMTimeMake(i, 30), CMTimeMake(1, 30) }; size_t ssz = bl; st = CMSampleBufferCreate(kCFAllocatorDefault, bb, true, NULL, NULL, fmt, 1, 1, &t, 1, &ssz, &sb); }
        if (st != 0) { printf("WRAP: sample build st=%d\n", (int)st); break; }
        st = VTDecompressionSessionDecodeFrame(ses, sb, 0, NULL, NULL);
        printf("WRAP: decode %d st=%d\n", i, (int)st);
        CFRelease(sb); CFRelease(bb); if (st != 0) break;
      }
      printf("WRAP: wait...\n");
      if (g_calls > 0) VTDecompressionSessionWaitForAsynchronousFrames(ses);
      printf("WRAP: done calls=%d good=%d last=%d vcp_frames=%d vcp_good=%d emit=%d\n", g_calls, g_good, g_status, g_vcp_frames, g_vcp_good, g_emit_ok);
      VTDecompressionSessionInvalidate(ses); CFRelease(ses);
      if (g_vcp) { hk_vt_vt_invalidate(g_vcp); g_vcp = NULL; printf("WRAP: vcp closed\n"); }
    }
    if (fmt) CFRelease(fmt);
  }
  return 0;
}
