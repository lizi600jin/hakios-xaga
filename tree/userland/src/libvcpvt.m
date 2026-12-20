#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#import <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <mach/mach.h>
#include <mach/arm/thread_status.h>
#include "hakios_vt_bridge_vt.h"

typedef OSStatus (*CreateCB)(uint32_t codec, CFAllocatorRef alloc, void **out);
static CreateCB g_orig;
static CreateCB g_hevc_orig;
static uint8_t g_vtable[0x1000] __attribute__((aligned(4096)));
static uint8_t g_hevc_vtable[0x1000] __attribute__((aligned(4096)));
static int g_hevc_fac_calls;

static hk_vt_vt_session_t *g_vcp;
static uint32_t g_pitch, g_rows, g_rawbytes;
static hk_vt_plan_t g_plan;
static CFDataRef g_hdr_mastering, g_hdr_cll;
static int g_vcp_failed, g_vcp_ready, g_fac_calls, g_vcp_frames, g_vcp_good, g_emit_ok, g_dec_calls;
static void *g_sessionRef;
static void *g_frameRefCon;
static CVPixelBufferPoolRef (*p_getpool)(void *);
static OSStatus (*p_emit)(void *, void *, OSStatus, uint32_t, CVPixelBufferRef);
static void vlog(const char *fmt, ...);
static volatile uint64_t g_last_act_ms;
static uint64_t nowms_mono(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return (uint64_t)ts.tv_sec*1000ull+(uint64_t)ts.tv_nsec/1000000ull; }
static void touch_activity(void){ g_last_act_ms = nowms_mono(); }
static void dump_threads_wd(int tag){
    thread_act_array_t th; mach_msg_type_number_t n=0;
    kern_return_t kr = task_threads(mach_task_self(), &th, &n);
    vlog("VCPVT-WD%d: task_threads kr=%d n=%u now=%llu last=%llu\n", tag, kr, n, (unsigned long long)nowms_mono(), (unsigned long long)g_last_act_ms);
    if (kr) return;
    for (unsigned i=0;i<n;i++){
        arm_thread_state64_t st; mach_msg_type_number_t sc=ARM_THREAD_STATE64_COUNT;
        if (thread_get_state(th[i], ARM_THREAD_STATE64, (thread_state_t)&st, &sc)!=0) continue;
        uint64_t pc=(uint64_t)st.__pc, lr=(uint64_t)st.__lr;
        Dl_info di={0}, li={0}; const char *fn="?", *ln="?", *fs="?";
        if (dladdr((void*)pc,&di)) { fn=di.dli_sname?di.dli_sname:"-"; fs=di.dli_fname?di.dli_fname:"-"; }
        if (dladdr((void*)lr,&li)) ln=li.dli_sname?li.dli_sname:"-";
        vlog("VCPVT-WD%d: th%u pc=%#llx %s(%s)+%#llx lr=%#llx %s\n", tag, i, (unsigned long long)pc, fn, fs, di.dli_fbase?(unsigned long long)(pc-(uintptr_t)di.dli_fbase):0ull, (unsigned long long)lr, ln);
    }
}
static void *wd_thread(void *arg){ (void)arg; int dumps=0; for(int s=0;s<60 && dumps<2;s++){ sleep(1); if(!g_vcp_ready || g_dec_calls<=0) continue; uint64_t now=nowms_mono(); if(now-g_last_act_ms>5000ull){ dump_threads_wd(++dumps); g_last_act_ms=now; } } return NULL; }

static void vlog(const char *fmt, ...) {
    char line[512]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    if (n <= 0) return; if (n > (int)sizeof(line)-1) n = sizeof(line)-1;
    write(2, line, n);
    int fd = open("/private/var/hakios/vcpvt1414.log", O_WRONLY|O_CREAT|O_APPEND, 0644);
    if (fd >= 0) { write(fd, line, n); close(fd); }
}

static int detile_m21s(const uint8_t *raw, size_t raw_len, uint32_t sw, uint32_t sh, CVPixelBufferRef dst) {
    OSType fmt = CVPixelBufferGetPixelFormatType(dst);
    if (fmt != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange && fmt != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange) return -1;
    if (CVPixelBufferGetPlaneCount(dst) != 2) return -2;
    if (!raw || sw == 0u || sh == 0u || (sw & 15u) || (sh & 31u)) return -3;
    size_t w = CVPixelBufferGetWidth(dst), h = CVPixelBufferGetHeight(dst);
    if (!w || !h || (w & 1) || (h & 1) || w > sw || h > sh) return -3;
    size_t yplane_need = (size_t)sw * (size_t)sh;
    if (raw_len < yplane_need + yplane_need / 2u) return -3;
    if (CVPixelBufferLockBaseAddress(dst, 0) != kCVReturnSuccess) return -4;
    uint8_t *yp = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(dst, 0);
    uint8_t *uvp = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(dst, 1);
    size_t ys = CVPixelBufferGetBytesPerRowOfPlane(dst, 0);
    size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(dst, 1);
    if (!yp || !uvp) { CVPixelBufferUnlockBaseAddress(dst, 0); return -5; }
    size_t yplane = (size_t)sw * sh;
    uint32_t tilesPerRow = sw >> 4;
    uint32_t halfw = (uint32_t)(w >> 1), halfh = (uint32_t)(h >> 1);
    for (uint32_t py = 0; py < halfh; py++) {
        uint32_t rowBase = (py >> 4) * tilesPerRow;
        uint32_t py16 = py & 15;
        uint8_t *yrow0 = yp + (size_t)(py * 2) * ys;
        uint8_t *yrow1 = yrow0 + ys;
        uint8_t *uvrow = uvp + (size_t)py * uvs;
        for (uint32_t px = 0; px < halfw; px++) {
            uint32_t tile = rowBase + (px >> 3);
            uint32_t px8 = px & 7;
            size_t off = (size_t)tile * 512 + py16 * 32 + px8 * 2;
            size_t c = yplane + (size_t)tile * 256 + py16 * 16 + px8 * 2;
            uint32_t dx = px * 2;
            yrow0[dx] = raw[off]; yrow0[dx+1] = raw[off+1];
            yrow1[dx] = raw[off+16]; yrow1[dx+1] = raw[off+17];
            uvrow[dx] = raw[c]; uvrow[dx+1] = raw[c+1];
        }
    }
    CVPixelBufferUnlockBaseAddress(dst, 0);
    return 0;
}

/* CPU expansion of the kernel M2CS (1920x1088) block layout into M21S, ported
 * from hakios_m2cs.inc (same codeword/predictor math, C instead of C++). */
static uint32_t m2_take(const uint8_t *raw, uint32_t *pos, uint32_t end, uint32_t bits) {
    uint32_t cursor = *pos;
    if (cursor + bits > end) { *pos = end + 1u; return 0u; }
    *pos = cursor + bits;
    uint32_t b = cursor >> 3;
    uint32_t pair = (uint32_t)raw[b ^ 15u] << 8;
    uint32_t offset = cursor & 7u;
    if (offset + bits > 8u) pair |= raw[(b + 1u) ^ 15u];
    return (pair >> (16u - offset - bits)) & ((1u << bits) - 1u);
}

static int m2_delta(const uint8_t *raw, uint32_t *pos, uint32_t end, uint32_t k) {
    uint32_t q = 0u;
    while (q < k + 7u && m2_take(raw, pos, end, 1u)) ++q;
    if (!q) {
        int m = (int)m2_take(raw, pos, end, k - 1u);
        return (m && m2_take(raw, pos, end, 1u)) ? -m : m;
    }
    uint32_t rest = q == k + 7u ? (k >= 4u ? 7u : 8u) : k;
    uint32_t n = (q << k) + m2_take(raw, pos, end, rest);
    int magnitude = (int)(n >> 1);
    return (n & 1u) ? -magnitude : magnitude;
}

static uint32_t m2_component(const uint8_t *raw, uint8_t *dst, uint32_t pos, uint32_t end,
                             uint32_t base, uint32_t step) {
    uint32_t k = 1u + m2_take(raw, &pos, end, 3u);
    int seed = (int)m2_take(raw, &pos, end, 8u);
    uint32_t a = 0u, b = 0u, c = 0u, d = 0u;
    uint32_t width = 16u / step;
    for (uint32_t row = 0u; row < 4u; ++row) {
        int upperRight = 0, right = 0;
        for (uint32_t j = 0u; j < width; ++j) {
            uint32_t prev = step == 1u ? d : b;
            int up = (int)(prev >> 24);
            int value = seed;
            if (k != 8u && (row || j)) {
                int pred = row ? up : right;
                if (row && j) {
                    int low = up < right ? up : right;
                    int high = up + right - low;
                    int corner = upperRight;
                    if (j + 1u < width && (corner < low || corner > high))
                        corner = (int)((prev >> 16) & 255u);
                    pred = corner < low ? low : (corner > high ? high : up + right - corner);
                }
                value = (pred + m2_delta(raw, &pos, end, k)) & 255;
            }
            dst[base + row * 16u + (width - 1u - j) * step] = (uint8_t)value;
            upperRight = up;
            right = value;
            d = (d << 8) | (c >> 24);
            c = (c << 8) | (b >> 24);
            b = (b << 8) | (a >> 24);
            a = (a << 8) | (uint32_t)value;
        }
    }
    return pos;
}

static int m2_expand(const uint8_t *raw, uint8_t *dst, uint32_t idx) {
    bool chroma = idx >= 32640u;
    uint32_t table = chroma ? 3141760u : 3133440u;
    uint32_t n = chroma ? idx - 32640u : idx;
    uint32_t code = (uint32_t)raw[table + n / 4u] >> ((n & 2u) * 2u);
    uint32_t first = 16u + 16u * (code & 3u);
    uint32_t len = (idx & 1u) ? 16u + 16u * ((code >> 2u) & 3u) : first;
    uint32_t src = (idx / 2u) * 128u + ((idx & 1u) ? first : 0u);
    uint32_t base = idx * 64u;
    if (len == 64u) {
        memcpy(dst + base, raw + src, 64u);
        return 0;
    }
    uint32_t bit = src * 8u, end = bit + len * 8u;
    if (chroma) bit = m2_component(raw, dst, bit, end, base + 1u, 2u);
    bit = m2_component(raw, dst, bit, end, base, chroma ? 2u : 1u);
    return bit > end ? 1 : 0;
}

/* CPU expansion of MTST 10-bit tiled output (1280x768/720p Main10) into
 * bi-planar P010 (x420) using the exact layout from the Metal detile_mtst
 * shader in hakios_video_metal.m.  Keeps the full 10-bit left-justified
 * sample so EDR/HDR10 conversion remains lossless. */
static int detile_mtst_p010(const uint8_t *raw, size_t raw_len, uint32_t pitch,
                            uint32_t rows, CVPixelBufferRef dst) {
    OSType fmt = CVPixelBufferGetPixelFormatType(dst);
    if (fmt != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
        fmt != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) return -1;
    if (CVPixelBufferGetPlaneCount(dst) != 2) return -2;
    if (!raw || pitch == 0u || rows == 0u || (pitch & 15u) || (rows & 31u)) return -3;
    uint64_t need = ((uint64_t)pitch * (uint64_t)rows * 15ull) / 8ull;
    if (raw_len < need) return -3;
    size_t w = CVPixelBufferGetWidth(dst), h = CVPixelBufferGetHeight(dst);
    if (!w || !h || ((w | h) & 1u) || w > pitch || h > rows) return -3;
    if (CVPixelBufferLockBaseAddress(dst, 0) != kCVReturnSuccess) return -4;
    uint8_t *yp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(dst, 0);
    uint8_t *uvp = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(dst, 1);
    size_t ys = CVPixelBufferGetBytesPerRowOfPlane(dst, 0);
    size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(dst, 1);
    if (!yp || !uvp) { CVPixelBufferUnlockBaseAddress(dst, 0); return -5; }
    uint32_t wc = (uint32_t)(w >> 1), hc = (uint32_t)(h >> 1);
    uint32_t txCnt = pitch >> 4;
    size_t yPlane = (size_t)pitch * rows * 5u / 4u;
    for (uint32_t py = 0; py < hc; py++) {
        uint32_t ty = py >> 4;
        uint32_t ry2 = (py & 15u) * 2u;
        uint32_t ySub = ry2 >> 2;
        uint32_t yr4 = ry2 & 3u;
        uint32_t cry = py & 15u;
        uint32_t cSub = cry >> 2;
        uint32_t cr4 = cry & 3u;
        size_t tileRow = (size_t)ty * txCnt;
        for (uint32_t px = 0; px < wc; px++) {
            uint32_t tx = px >> 3;
            uint32_t col2 = (px & 7u) * 2u;
            const uint8_t *yssub = raw + (tileRow + tx) * 640u + (size_t)ySub * 80u;
            const uint8_t *cssub = raw + yPlane + (tileRow + tx) * 320u + (size_t)cSub * 80u;
            uint32_t yx = px * 2u, yy = py * 2u;
            uint16_t *yr0 = (uint16_t *)(yp + (size_t)yy * ys);
            uint16_t *yr1 = (uint16_t *)(yp + (size_t)(yy + 1u) * ys);
            uint16_t *uvrow = (uint16_t *)(uvp + (size_t)py * uvs);
            #define MTST_SAMPLE(sub, r4, c) ({ \
                uint32_t _msb = (sub)[16u + (r4) * 16u + (c)]; \
                uint32_t _lsb = ((sub)[(c)] >> ((r4) * 2u)) & 3u; \
                (uint16_t)(((_msb << 2) | _lsb) << 6); })
            yr0[yx]     = MTST_SAMPLE(yssub, yr4, col2);
            yr0[yx + 1] = MTST_SAMPLE(yssub, yr4, col2 + 1u);
            yr1[yx]     = MTST_SAMPLE(yssub, yr4 + 1u, col2);
            yr1[yx + 1] = MTST_SAMPLE(yssub, yr4 + 1u, col2 + 1u);
            uvrow[px * 2u]     = MTST_SAMPLE(cssub, cr4, col2);
            uvrow[px * 2u + 1u] = MTST_SAMPLE(cssub, cr4, col2 + 1u);
            #undef MTST_SAMPLE
        }
    }
    CVPixelBufferUnlockBaseAddress(dst, 0);
    return 0;
}

#define VCPVT_M2CS_PITCH 1920u
#define VCPVT_M2CS_ROWS  1088u
#define VCPVT_M2CS_RAW   3146048u
static uint8_t g_m2cs_yuv[VCPVT_M2CS_PITCH * VCPVT_M2CS_ROWS * 3u / 2u];

static const char *vcpvt_layout_name(uint32_t layout) {
    if (layout == HK_VT_LAYOUT_M21S) return "M21S";
    if (layout == HK_VT_LAYOUT_M2CS) return "M2CS";
    if (layout == HK_VT_LAYOUT_MTST) return "MTST";
    return "UNKNOWN";
}

/* Detile using the exact pitch/rows/raw_bytes reported by the kernel plan
 * (never a hard-coded 1280x720 layout). */
static int detile_dispatch(const uint8_t *raw, size_t raw_len, const hk_vt_plan_t *pl,
                           CVPixelBufferRef dst) {
    if (!raw || !pl) return -1;
    if (pl->layout == HK_VT_LAYOUT_M21S)
        return detile_m21s(raw, raw_len, pl->pitch, pl->rows, dst);
    if (pl->layout == HK_VT_LAYOUT_M2CS) {
        if (pl->pitch != VCPVT_M2CS_PITCH || pl->rows != VCPVT_M2CS_ROWS ||
            raw_len < VCPVT_M2CS_RAW)
            return -7;
        for (uint32_t idx = 0u; idx < 48960u; ++idx) {
            if (m2_expand(raw, g_m2cs_yuv, idx)) return -9;
        }
        return detile_m21s(g_m2cs_yuv, sizeof(g_m2cs_yuv),
                           VCPVT_M2CS_PITCH, VCPVT_M2CS_ROWS, dst);
    }
    if (pl->layout == HK_VT_LAYOUT_MTST)
        return detile_mtst_p010(raw, raw_len, pl->pitch, pl->rows, dst);
    return -10;
}

static int g_hdr_logged;
static void on_vcp_frame(void *refcon, int32_t status, uint32_t info, IOSurfaceRef surf, uint64_t pts) {
    (void)refcon; (void)info;
    touch_activity();
    g_vcp_frames++;
    if (status != 0 || !surf) { vlog("VCPVT: cb ERR st=%d surf=%p\n", status, surf); return; }
    CVPixelBufferPoolRef pool = p_getpool ? p_getpool(g_sessionRef) : NULL;
    CVPixelBufferRef dst = NULL;
    CVReturn cr = pool ? CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &dst) : -1;
    if (cr || !dst) { vlog("VCPVT: pool=%p cr=%d dst=%p\n", pool, cr, dst); hk_vt_vt_surface_release(g_vcp, surf, HK_VT_HOLD_CLIENT); return; }
    if (g_plan.layout == HK_VT_LAYOUT_MTST) {
        OSType pf = CVPixelBufferGetPixelFormatType(dst);
        if (pf != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
            pf != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) {
            CFRelease(dst); dst = NULL;
            NSDictionary *attrs = @{ (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{} };
            CVReturn cr2 = CVPixelBufferCreate(kCFAllocatorDefault, g_plan.pic_w, g_plan.pic_h,
                kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
                (__bridge CFDictionaryRef)attrs, &dst);
            if (cr2 || !dst) {
                vlog("VCPVT: 10b fallback poolfmt=%#x cr2=%d dst=%p\n", (unsigned)pf, cr2, dst);
                hk_vt_vt_surface_release(g_vcp, surf, HK_VT_HOLD_CLIENT); return;
            }
            vlog("VCPVT: 10b fallback poolfmt=%#x -> x420 %ux%u\n", (unsigned)pf,
                 CVPixelBufferGetWidth(dst), CVPixelBufferGetHeight(dst));
        }
        CVBufferSetAttachment(dst, kCVImageBufferColorPrimariesKey,
            kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(dst, kCVImageBufferTransferFunctionKey,
            kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(dst, kCVImageBufferYCbCrMatrixKey,
            kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
        if (g_hdr_mastering)
            CVBufferSetAttachment(dst, kCVImageBufferMasteringDisplayColorVolumeKey,
                g_hdr_mastering, kCVAttachmentMode_ShouldPropagate);
        if (g_hdr_cll)
            CVBufferSetAttachment(dst, kCVImageBufferContentLightLevelInfoKey,
                g_hdr_cll, kCVAttachmentMode_ShouldPropagate);
        if (!g_hdr_logged) {
            g_hdr_logged = 1;
            vlog("VCPVT: hdr10 dstfmt=%#x md=%ld cll=%ld\n",
                 (unsigned)CVPixelBufferGetPixelFormatType(dst),
                 g_hdr_mastering ? (long)CFDataGetLength(g_hdr_mastering) : 0L,
                 g_hdr_cll ? (long)CFDataGetLength(g_hdr_cll) : 0L);
        }
    }
    IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
    const uint8_t *base = (const uint8_t*)IOSurfaceGetBaseAddress(surf);
    int dr = base ? detile_dispatch(base, g_rawbytes, &g_plan, dst) : -6;
    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
    hk_vt_vt_surface_release(g_vcp, surf, HK_VT_HOLD_CLIENT);
    if (g_vcp_frames <= 3 || (g_vcp_frames % 30) == 0)
        vlog("VCPVT: frame#%d pts=%llu dr=%d fmt=%#x %zux%zu pool=%p\n", g_vcp_frames, (unsigned long long)pts, dr,
             (unsigned)CVPixelBufferGetPixelFormatType(dst), CVPixelBufferGetWidth(dst), CVPixelBufferGetHeight(dst), pool);
    if (dr == 0 && p_emit) {
        OSStatus es = p_emit(g_sessionRef, g_frameRefCon, 0, 0, dst);
        if (es == 0) { g_vcp_good++; g_emit_ok++; }
        else vlog("VCPVT: emit st=%d\n", (int)es);
    }
    CFRelease(dst);
}

/* Built-in 720p baseline fixture header (Annex-B SPS 23B + PPS 5B = 36B).
 * When the container's SPS/PPS match byte-for-byte we keep the already
 * validated fixture stream-open path; otherwise pass SPS+PPS+IDR through
 * VCPIOC_STREAM_OPEN_EXT so arbitrary H.264 720p streams can open. */
#define VCPVT_FIX_SPS_OFF 4u      /* NAL bytes [4..26] */
#define VCPVT_FIX_SPS_LEN 23u
#define VCPVT_FIX_PPS_OFF 31u     /* NAL bytes [31..35] */
#define VCPVT_FIX_PPS_LEN 5u
static const uint8_t g_fix_hdr[36] = {
    0x00,0x00,0x00,0x01,0x67,0x42,0xc0,0x1f,0xda,0x01,0x40,0x16,0xec,0x04,0x40,0x00,
    0x00,0x03,0x00,0x40,0x00,0x00,0x0f,0x03,0xc6,0x0c,0xa8,0x00,0x00,0x00,0x01,0x68,
    0xce,0x09,0x2c,0x80
};
static uint8_t g_extbuf[65536];
/* Decode callbacks share one kernel session and the static AU/ext scratch
 * buffers; serialize them (also makes the once-only init race-free). */
static pthread_mutex_t g_dec_lock = PTHREAD_MUTEX_INITIALIZER;

/* Build Annex-B SPS+PPS+AU extradata.  *kind_out: -1 = no parameter sets
 * (caller keeps legacy fixture open), 1 = matches built-in fixture SPS/PPS,
 * 0 = dynamic stream that must use STREAM_OPEN_EXT. */
static uint32_t build_ext(CMSampleBufferRef sb, const uint8_t *raw, size_t blen, int lenb,
                          const uint8_t *au, size_t au_len, int *kind_out) {
    *kind_out = -1;
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    if (!fd) return 0;
    const uint8_t *sps = NULL, *pps = NULL;
    size_t sps_n = 0, pps_n = 0, count = 0;
    int nal_hdr = 0;
    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, 0, &sps, &sps_n, &count, &nal_hdr) != noErr ||
        CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, 1, &pps, &pps_n, &count, &nal_hdr) != noErr)
        return 0;
    if (!sps || !pps || sps_n == 0 || pps_n == 0) return 0;
    *kind_out = (sps_n == VCPVT_FIX_SPS_LEN && pps_n == VCPVT_FIX_PPS_LEN &&
                 memcmp(sps, g_fix_hdr + VCPVT_FIX_SPS_OFF, VCPVT_FIX_SPS_LEN) == 0 &&
                 memcmp(pps, g_fix_hdr + VCPVT_FIX_PPS_OFF, VCPVT_FIX_PPS_LEN) == 0) ? 1 : 0;
    if (!au || au_len == 0) return 0;
    if (sps_n > sizeof(g_extbuf) - 8u ||
        pps_n > sizeof(g_extbuf) - 8u - sps_n ||
        au_len > sizeof(g_extbuf) - 8u - sps_n - pps_n) {
        vlog("VCPVT: ext overflow sps=%zu pps=%zu au=%zu\n", sps_n, pps_n, au_len);
        return 0;
    }
    /* Keep leading SEI(6)/AUD(9) NALs that precede the first VCL NAL: the
     * verified 1080p au0 order is SPS(7)+PPS(8)+SEI(6)+IDR(5), and the
     * kernel validator accepts (but does not require) that sequence. */
    size_t pre_total = 0;
    if (raw && lenb >= 1 && lenb <= 4) {
        size_t o = 0; int stop = 0;
        while (!stop && o + (size_t)lenb <= blen) {
            uint32_t nl = 0;
            for (int k = 0; k < lenb; k++) nl = (nl << 8) | raw[o + (size_t)k];
            if (nl == 0u || o + (size_t)lenb + nl > blen) break;
            uint8_t nt = raw[o + (size_t)lenb] & 0x1f;
            if (nt == 1 || nt == 5 || nt == 7 || nt == 8) stop = 1;
            else if (nt == 6 || nt == 9) pre_total += 4u + nl;
            o += (size_t)lenb + nl;
        }
        if (pre_total > sizeof(g_extbuf) - 8u - sps_n - pps_n - au_len) {
            vlog("VCPVT: ext SEI skipped (overflow %zu)\n", pre_total);
            pre_total = 0;
        }
    }
    size_t o = 0;
    g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=1;
    memcpy(g_extbuf + o, sps, sps_n); o += sps_n;
    g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=1;
    memcpy(g_extbuf + o, pps, pps_n); o += pps_n;
    if (pre_total > 0u) {
        size_t r = 0; int stop = 0;
        while (!stop && r + (size_t)lenb <= blen) {
            uint32_t nl = 0;
            for (int k = 0; k < lenb; k++) nl = (nl << 8) | raw[r + (size_t)k];
            if (nl == 0u || r + (size_t)lenb + nl > blen) break;
            uint8_t nt = raw[r + (size_t)lenb] & 0x1f;
            if (nt == 1 || nt == 5 || nt == 7 || nt == 8) stop = 1;
            else if (nt == 6 || nt == 9) {
                g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=0; g_extbuf[o++]=1;
                memcpy(g_extbuf + o, raw + r + (size_t)lenb, nl); o += nl;
            }
            r += (size_t)lenb + nl;
        }
    }
    memcpy(g_extbuf + o, au, au_len); o += au_len;
    return (uint32_t)o;
}

static uint32_t build_ext_hevc(CMSampleBufferRef sb, const uint8_t *raw, size_t blen,
                               int lenb, const uint8_t *au, size_t au_len) {
    (void)raw; (void)blen; (void)lenb;
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    if (!fd || !au || au_len == 0u) return 0;
    const uint8_t *ps[8]; size_t pn[8]; size_t np = 0; unsigned seen = 0;
    size_t count = 0; int nh = 0;
    const uint8_t *p0 = NULL; size_t n0 = 0;
    if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, 0, &p0, &n0, &count, &nh) != noErr ||
        count < 3u) return 0;
    for (size_t i = 0; i < count && np < 8u; i++) {
        const uint8_t *pp = NULL; size_t nn = 0; size_t cc = 0; int hh = 0;
        if (CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, i, &pp, &nn, &cc, &hh) != noErr ||
            !pp || nn == 0u) return 0;
        uint8_t nt = (uint8_t)((pp[0] >> 1) & 0x3fu);
        if (nt == 32u) seen |= 1u;
        else if (nt == 33u) seen |= 2u;
        else if (nt == 34u) seen |= 4u;
        else if (nt != 39u && nt != 40u) continue;
        ps[np] = pp; pn[np] = nn; np++;
    }
    if ((seen & 7u) != 7u) return 0;
    size_t o = 0;
    for (size_t i = 0; i < np; i++) {
        if (pn[i] > sizeof(g_extbuf) - o - 4u) { vlog("VCPVT: hevc ext overflow ps=%zu\n", pn[i]); return 0; }
        g_extbuf[o++] = 0; g_extbuf[o++] = 0; g_extbuf[o++] = 0; g_extbuf[o++] = 1;
        memcpy(g_extbuf + o, ps[i], pn[i]); o += pn[i];
    }
    if (au_len > sizeof(g_extbuf) - o) { vlog("VCPVT: hevc ext overflow au=%zu\n", au_len); return 0; }
    memcpy(g_extbuf + o, au, au_len); o += au_len;
    vlog("VCPVT: hevc ext count=%zu used=%zu len=%zu\n", count, np, o);
    return (uint32_t)o;
}

static int vcp_init_once(const uint8_t *ext, uint32_t ext_len, uint32_t w, uint32_t h,
                         hk_vt_codec_t codec, uint32_t bitdepth, int dynamic) {
    if (g_vcp_ready) return 0;
    if (g_vcp_failed) return -1;
    hk_vt_format_t f;
    memset(&f, 0, sizeof(f));
    f.codec = codec;
    f.width = w; f.height = h; f.bitdepth = bitdepth; f.max_au_bytes = 65536;
    if (dynamic && ext && ext_len) { f.extradata = ext; f.extradata_len = ext_len; }
    int32_t rc = hk_vt_vt_create(&g_vcp, &f, on_vcp_frame, NULL);
    vlog("VCPVT: create %s %s %ux%u@%u ext=%u rc=%d\n", dynamic ? "dyn" : "fixture",
         codec == HK_VT_CODEC_HEVC ? "hevc" : "h264", w, h, bitdepth, ext_len, rc);
    const hk_vt_plan_t *pl = rc == 0 ? hk_vt_vt_plan(g_vcp) : NULL;
    if (rc || !pl) {
        g_vcp_failed = 1; return -1;
    }
    if (pl->pitch == 0u || pl->rows == 0u || pl->raw_bytes == 0u) {
        vlog("VCPVT: bad plan pitch=%u rows=%u raw=%u\n", pl->pitch, pl->rows, pl->raw_bytes);
        g_vcp_failed = 1; return -1;
    }
    uint64_t need = (uint64_t)pl->pitch * (uint64_t)pl->rows * 3ull / 2ull;
    if ((uint64_t)pl->raw_bytes < need) {
        vlog("VCPVT: plan raw=%u smaller than pitch*rows*3/2=%llu\n",
             pl->raw_bytes, (unsigned long long)need);
        g_vcp_failed = 1; return -1;
    }
    if (pl->layout == HK_VT_LAYOUT_M2CS &&
        (pl->pitch != VCPVT_M2CS_PITCH || pl->rows != VCPVT_M2CS_ROWS ||
         pl->raw_bytes != VCPVT_M2CS_RAW)) {
        vlog("VCPVT: M2CS plan mismatch pitch=%u rows=%u raw=%u\n",
             pl->pitch, pl->rows, pl->raw_bytes);
        g_vcp_failed = 1; return -1;
    }
    if (pl->layout == HK_VT_LAYOUT_MTST &&
        (pl->pitch != 1280u || pl->rows != 768u || pl->raw_bytes != 1843200u)) {
        vlog("VCPVT: MTST plan mismatch pitch=%u rows=%u raw=%u\n",
             pl->pitch, pl->rows, pl->raw_bytes);
        g_vcp_failed = 1; return -1;
    }
    g_plan = *pl;
    g_rows = pl->rows; g_rawbytes = pl->raw_bytes; g_pitch = pl->pitch;
    vlog("VCPVT: plan %s fcc=%#x pixfmt=%#x layout=%#x pitch=%u rows=%u raw=%u pic=%ux%u buf=%ux%u\n",
         vcpvt_layout_name(pl->layout), pl->fourcc, pl->pixfmt, pl->layout,
         g_pitch, g_rows, g_rawbytes, pl->pic_w, pl->pic_h, pl->buf_w, pl->buf_h);
    g_vcp_ready = 1;
    return 0;
}

static OSStatus my_decode80_locked(void *obj, uint64_t x1, CMSampleBufferRef sb, uint64_t x3, void *x4, void *x5) {
    (void)x3; (void)x4; (void)x5;
    g_dec_calls++;
    vlog("VCPVT: d#%d enter-locked\n", g_dec_calls);
    void *(*getst)(void*) = (void*(*)(void*))dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
    void *st = getst ? getst(obj) : ((char*)obj + 0x20);
    g_sessionRef = st ? *(void**)st : NULL;
    g_frameRefCon = (void*)x1;
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t blen = bb ? CMBlockBufferGetDataLength(bb) : 0;
    static uint8_t raw[262144]; static uint8_t au[262144];
    if (!bb || blen == 0 || blen > sizeof(raw)) { vlog("VCPVT: bad bb blen=%zu\n", blen); return -12909; }
    vlog("VCPVT: d#%d blen=%zu\n", g_dec_calls, blen);
    if (CMBlockBufferCopyDataBytes(bb, 0, blen, raw) != noErr) return -12909;
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    uint32_t subtype = fd ? CMFormatDescriptionGetMediaSubType(fd) : 0u;
    bool hevc = (subtype == 0x68766331u || subtype == 0x68657631u); /* 'hvc1' / 'hev1' */
    if (hevc && fd) {
        CFDictionaryRef ext = CMFormatDescriptionGetExtensions(fd);
        CFDataRef md = ext ? (CFDataRef)CFDictionaryGetValue(ext, kCMFormatDescriptionExtension_MasteringDisplayColorVolume) : NULL;
        CFDataRef cll = ext ? (CFDataRef)CFDictionaryGetValue(ext, kCMFormatDescriptionExtension_ContentLightLevelInfo) : NULL;
        if (md && CFGetTypeID(md) == CFDataGetTypeID() && CFDataGetLength(md) == 24) {
            if (g_hdr_mastering) CFRelease(g_hdr_mastering);
            g_hdr_mastering = (CFDataRef)CFRetain(md);
        }
        if (cll && CFGetTypeID(cll) == CFDataGetTypeID() && CFDataGetLength(cll) == 4) {
            if (g_hdr_cll) CFRelease(g_hdr_cll);
            g_hdr_cll = (CFDataRef)CFRetain(cll);
        }
    }
    int lenb = 4;
    if (fd) {
        const uint8_t *ps = NULL; size_t pn = 0, pc = 0; int nh = 0;
        OSStatus psst = hevc
            ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, 0, &ps, &pn, &pc, &nh)
            : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, 0, &ps, &pn, &pc, &nh);
        if (psst == noErr && nh >= 1 && nh <= 4)
            lenb = nh;
    }
    size_t w = 0, o = 0; int is_idr = 0, is_rasl = 0;
    while (o + (size_t)lenb <= blen) {
        uint32_t nl = 0;
        for (int k = 0; k < lenb; k++) nl = (nl << 8) | raw[o + (size_t)k];
        if (nl == 0u || o + (size_t)lenb + nl > blen) break;
        if (hevc) {
            uint8_t nt = (uint8_t)((raw[o + (size_t)lenb] >> 1) & 0x3fu);
            if (nt >= 16u && nt <= 23u) is_idr = 1; /* IRAP */
            if (nt == 8u || nt == 9u) is_rasl = 1; /* RASL leading picture */
            if (nt < 32u) { /* VCL only: drop VPS/SPS/PPS/SEI/AUD */
                if (w + 4u + nl > sizeof(au)) { vlog("VCPVT: hevc au overflow\n"); return -12909; }
                au[w]=0; au[w+1]=0; au[w+2]=0; au[w+3]=1; w += 4;
                memcpy(au + w, raw + o + (size_t)lenb, nl); w += nl;
            }
        } else {
            uint8_t nt = raw[o + (size_t)lenb] & 0x1f;
            if (nt == 5) is_idr = 1;
            if (nt == 1 || nt == 5) {
                if (w + 4u + nl > sizeof(au)) { vlog("VCPVT: au overflow\n"); return -12909; }
                au[w]=0; au[w+1]=0; au[w+2]=0; au[w+3]=1; w += 4;
                memcpy(au + w, raw + o + (size_t)lenb, nl); w += nl;
            }
        }
        o += (size_t)lenb + nl;
    }
    if (!g_vcp_ready) {
        CMVideoDimensions dim = fd ? CMVideoFormatDescriptionGetDimensions(fd) : (CMVideoDimensions){0,0};
        if (hevc) {
            if (dim.width != 1280 || dim.height != 720) {
                vlog("VCPVT: unsupported HEVC dims %dx%d\n", (int)dim.width, (int)dim.height);
                return -12911;
            }
            if (!is_idr) { vlog("VCPVT: waiting for first HEVC IRAP (non-IDR sample)\n"); return -12909; }
            if (w == 0u) { vlog("VCPVT: HEVC sample has no VCL NALs\n"); return -12909; }
            uint32_t elen = build_ext_hevc(sb, raw, blen, lenb, au, w);
            if (elen == 0u) { vlog("VCPVT: HEVC missing VPS/SPS/PPS/IRAP ext\n"); return -12909; }
            if (vcp_init_once(g_extbuf, elen, (uint32_t)dim.width, (uint32_t)dim.height,
                              HK_VT_CODEC_HEVC, 10u, 1))
                return -12911;
        } else {
            bool is720 = (dim.width == 1280 && dim.height == 720);
            bool is1080 = (dim.width == 1920 && dim.height == 1080);
            if (!is720 && !is1080) {
                vlog("VCPVT: unsupported dims %dx%d\n", (int)dim.width, (int)dim.height);
                return -12911;
            }
            if (!is_idr) { vlog("VCPVT: waiting for first IDR (non-idr sample)\n"); return -12909; }
            int kind = -1;
            uint32_t elen = build_ext(sb, raw, blen, lenb, au, w, &kind);
            int dynamic = 0;
            if (is1080) {
                if (kind < 0 || elen == 0u) {
                    vlog("VCPVT: 1080p missing SPS/PPS/IDR ext kind=%d elen=%u\n", kind, elen);
                    return -12909;
                }
                dynamic = 1;
            } else if (kind == 0) {
                if (elen == 0u) { vlog("VCPVT: dynamic ext build failed sps/pps/au overflow\n"); return -12909; }
                dynamic = 1;
            } else if (kind < 0) {
                vlog("VCPVT: format desc has no SPS/PPS; using fixture open\n");
            }
            if (vcp_init_once(g_extbuf, elen, (uint32_t)dim.width, (uint32_t)dim.height,
                              HK_VT_CODEC_H264, 8u, dynamic))
                return -12911;
        }
    }
    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
    uint64_t pts_ms = (uint64_t)(CMTimeGetSeconds(pts) * 1000.0 + 0.5);
    if (hevc && is_rasl) {
        vlog("VCPVT: dec#%d skip RASL leading AU pts=%llu blen=%zu au=%zu\n",
             g_dec_calls, (unsigned long long)pts_ms, blen, w);
        return 0;
    }
    vlog("VCPVT: d#%d pre-decode w=%zu pts=%llu\n", g_dec_calls, w, (unsigned long long)pts_ms);
    int32_t rc = hk_vt_vt_decode_au(g_vcp, au, w, pts_ms);
    vlog("VCPVT: d#%d post-decode rc=%d frames=%d\n", g_dec_calls, rc, g_vcp_frames);
    int32_t frc = rc == 0 ? hk_vt_vt_finish(g_vcp) : rc;
    vlog("VCPVT: d#%d post-finish frc=%d frames=%d\n", g_dec_calls, frc, g_vcp_frames);
    if (g_dec_calls <= 40 || (g_dec_calls % 30) == 0)
        vlog("VCPVT: dec#%d %s idr=%d blen=%zu au=%zu pts=%llu rc=%d fin=%d frames=%d good=%d emit=%d\n",
             g_dec_calls, hevc ? "hevc" : "h264", is_idr, blen, w, (unsigned long long)pts_ms,
             rc, frc, g_vcp_frames, g_vcp_good, g_emit_ok);
    return rc ? rc : (g_vcp_frames > 0 ? 0 : -12909);
}

static OSStatus my_decode80(void *obj, uint64_t x1, CMSampleBufferRef sb, uint64_t x3, void *x4, void *x5) {
    touch_activity();
    pthread_mutex_lock(&g_dec_lock);
    OSStatus st = my_decode80_locked(obj, x1, sb, x3, x4, x5);
    pthread_mutex_unlock(&g_dec_lock);
    touch_activity();
    return st;
}

static int g_vt_dumped_h264, g_vt_dumped_hevc;
static void patch_vt_vtable(void *objptr, uint8_t *vtbuf, const char *tag, size_t decode_off) {
    if (!objptr || !vtbuf) return;
    void **obj = (void **)objptr;
    void **orig_vt = (void **)obj[3];
    int *dump_flag = (strcmp(tag, "hevc") == 0) ? &g_vt_dumped_hevc : &g_vt_dumped_h264;
    if (!*dump_flag) {
        *dump_flag = 1;
        vlog("VCPVT: %s obj[0..5]=%p %p %p %p %p %p vt=%p\n", tag, obj[0], obj[1], obj[2], obj[3], obj[4], obj[5], orig_vt);
        for (int di = 0; di <= 0x100; di += 8)
            vlog("VCPVT: %s vt[%#x]=%p\n", tag, di, orig_vt[di / 8]);
    }
    memcpy(vtbuf, orig_vt, 0x1000);
    uintptr_t delta = (uintptr_t)vtbuf - (uintptr_t)orig_vt;
    for (int i = 1; i <= 2; i++) {
        uintptr_t v = ((uintptr_t *)vtbuf)[i];
        if (v >= (uintptr_t)orig_vt && v < (uintptr_t)orig_vt + 0x1000)
            ((uintptr_t *)vtbuf)[i] = v + delta;
    }
    ((void **)vtbuf)[decode_off / 8] = (void *)my_decode80;
    obj[3] = vtbuf;
    vlog("VCPVT: %s patched vtable off=%#zx orig=%p copy=%p delta=%ld\n", tag, decode_off, orig_vt, vtbuf, (long)delta);
}

static OSStatus my_factory(uint32_t codec, CFAllocatorRef alloc, void **out) {
    g_fac_calls++;
    OSStatus st = g_orig(codec, alloc, out);
    vlog("VCPVT: factory#%d codec=%#x st=%d obj=%p\n", g_fac_calls, codec, (int)st, out ? *out : NULL);
    if (st == 0 && out && *out) patch_vt_vtable(*out, g_vtable, "h264", 0x80);
    return st;
}

static OSStatus my_hevc_factory(uint32_t codec, CFAllocatorRef alloc, void **out) {
    g_hevc_fac_calls++;
    OSStatus st = g_hevc_orig ? g_hevc_orig(codec, alloc, out) : -1;
    vlog("VCPVT: hevc factory#%d codec=%#x st=%d obj=%p\n", g_hevc_fac_calls, codec, (int)st, out ? *out : NULL);
    if (st == 0 && out && *out) patch_vt_vtable(*out, g_hevc_vtable, "hevc", 0xf0);
    return st;
}

__attribute__((constructor))
static void vcpvt_init(void) {
    const char *name = getprogname();
    if (!name || strcmp(name, "mediaserverd") != 0) return;
    vlog("\nVCPVT: ctor in mediaserverd pid=%d\n", getpid());
    touch_activity();
    pthread_t wd; pthread_attr_t wa; pthread_attr_init(&wa); pthread_attr_setdetachstate(&wa, PTHREAD_CREATE_DETACHED); pthread_create(&wd, &wa, wd_thread, NULL); pthread_attr_destroy(&wa);
    p_getpool = (CVPixelBufferPoolRef(*)(void*))dlsym(RTLD_DEFAULT, "VTDecoderSessionGetPixelBufferPool");
    p_emit = (OSStatus(*)(void*,void*,OSStatus,uint32_t,CVPixelBufferRef))dlsym(RTLD_DEFAULT, "VTDecoderSessionEmitDecodedFrame");
    void *apfn = dlsym(RTLD_DEFAULT, "VTApplyRestrictions");
    if (apfn) ((int(*)(uint32_t))apfn)(1);
    void *regfn = dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo");
    void *ksym = dlsym(RTLD_DEFAULT, "kVTVideoDecoder_IsHardwareAccelerated");
    CFStringRef key = ksym ? *(CFStringRef*)ksym : NULL;
    NSDictionary *info = key ? @{ (__bridge NSString*)key : @YES } : @{};

    void *h = dlopen("/System/Library/VideoCodecs/H264SW.videocodec", RTLD_NOW | RTLD_GLOBAL);
    void *avc_reg = h ? dlsym(h, "VCPAVCRegisterDecoder") : NULL;
    if (avc_reg) {
        uintptr_t base = (uintptr_t)avc_reg - 0xffc0;
        g_orig = (CreateCB)(base + 0xfee4);
        vlog("VCPVT: h264 base=%p origCB=%p getpool=%p emit=%p\n", (void*)base, (void*)g_orig, p_getpool, p_emit);
        OSStatus rs = regfn ? ((OSStatus(*)(uint32_t, CFDictionaryRef, CreateCB))regfn)(
            0x61766331, (__bridge CFDictionaryRef)info, my_factory) : -1;
        vlog("VCPVT: VTApplyRestrictions=%p regfn=%p key=%p avc_regst=%d\n", apfn, regfn, key, (int)rs);
    } else {
        vlog("VCPVT: H264SW dlopen=%p regsym=%p err=%s\n", h, avc_reg, dlerror());
    }

    void *h2 = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_GLOBAL);
    void *hevc_reg = h2 ? dlsym(h2, "VCPHEVCRegisterDecoder") : NULL;
    if (hevc_reg && regfn) {
        Dl_info di;
        if (dladdr(hevc_reg, &di) && di.dli_fbase) {
            g_hevc_orig = (CreateCB)((uintptr_t)di.dli_fbase + 0x32ec);
            OSStatus r1 = ((OSStatus(*)(uint32_t, CFDictionaryRef, CreateCB))regfn)(
                0x68766331, (__bridge CFDictionaryRef)info, my_hevc_factory); /* 'hvc1' */
            OSStatus r2 = ((OSStatus(*)(uint32_t, CFDictionaryRef, CreateCB))regfn)(
                0x68657631, (__bridge CFDictionaryRef)info, my_hevc_factory); /* 'hev1' */
            vlog("VCPVT: hevc fbase=%p origCB=%p hvc1=%d hev1=%d\n",
                 di.dli_fbase, (void*)g_hevc_orig, (int)r1, (int)r2);
        } else {
            vlog("VCPVT: hevc dladdr failed reg=%p\n", hevc_reg);
        }
    } else {
        vlog("VCPVT: VCPHEVC dlopen=%p regsym=%p\n", h2, hevc_reg);
    }
}
