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
#include "hakios_vt_bridge_vt.h"

typedef OSStatus (*CreateCB)(uint32_t codec, CFAllocatorRef alloc, void **out);
static CreateCB g_orig;
static uint8_t g_vtable[0x1000] __attribute__((aligned(4096)));

static hk_vt_vt_session_t *g_vcp;
static uint32_t g_pitch, g_rows, g_rawbytes;
static hk_vt_plan_t g_plan;
static int g_vcp_failed, g_vcp_ready, g_fac_calls, g_vcp_frames, g_vcp_good, g_emit_ok, g_dec_calls;
static void *g_sessionRef;
static void *g_frameRefCon;
static CVPixelBufferPoolRef (*p_getpool)(void *);
static OSStatus (*p_emit)(void *, void *, OSStatus, uint32_t, CVPixelBufferRef);

static void vlog(const char *fmt, ...) {
    char line[512]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    if (n <= 0) return; if (n > (int)sizeof(line)-1) n = sizeof(line)-1;
    write(2, line, n);
    int fd = open("/private/var/hakios/vcpvt.log", O_WRONLY|O_CREAT|O_APPEND, 0644);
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
    return -10;
}

static void on_vcp_frame(void *refcon, int32_t status, uint32_t info, IOSurfaceRef surf, uint64_t pts) {
    (void)refcon; (void)info;
    g_vcp_frames++;
    if (status != 0 || !surf) { vlog("VCPVT: cb ERR st=%d surf=%p\n", status, surf); return; }
    CVPixelBufferPoolRef pool = p_getpool ? p_getpool(g_sessionRef) : NULL;
    CVPixelBufferRef dst = NULL;
    CVReturn cr = pool ? CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &dst) : -1;
    if (cr || !dst) { vlog("VCPVT: pool=%p cr=%d dst=%p\n", pool, cr, dst); hk_vt_vt_surface_release(g_vcp, surf, HK_VT_HOLD_CLIENT); return; }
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

static int vcp_init_once(const uint8_t *ext, uint32_t ext_len, uint32_t w, uint32_t h, int dynamic) {
    if (g_vcp_ready) return 0;
    if (g_vcp_failed) return -1;
    hk_vt_format_t f;
    memset(&f, 0, sizeof(f));
    f.codec = HK_VT_CODEC_H264;
    f.width = w; f.height = h; f.bitdepth = 8; f.max_au_bytes = 65536;
    if (dynamic && ext && ext_len) { f.extradata = ext; f.extradata_len = ext_len; }
    int32_t rc = hk_vt_vt_create(&g_vcp, &f, on_vcp_frame, NULL);
    vlog("VCPVT: create %s %ux%u ext=%u rc=%d\n", dynamic ? "dyn" : "fixture", w, h, ext_len, rc);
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
    void *(*getst)(void*) = (void*(*)(void*))dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
    void *st = getst ? getst(obj) : ((char*)obj + 0x20);
    g_sessionRef = st ? *(void**)st : NULL;
    g_frameRefCon = (void*)x1;
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t blen = bb ? CMBlockBufferGetDataLength(bb) : 0;
    static uint8_t raw[262144]; static uint8_t au[262144];
    if (!bb || blen == 0 || blen > sizeof(raw)) { vlog("VCPVT: bad bb blen=%zu\n", blen); return -12909; }
    if (CMBlockBufferCopyDataBytes(bb, 0, blen, raw) != noErr) return -12909;
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    int lenb = 4;
    if (fd) {
        const uint8_t *ps = NULL; size_t pn = 0, pc = 0; int nh = 0;
        if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fd, 0, &ps, &pn, &pc, &nh) == noErr &&
            nh >= 1 && nh <= 4)
            lenb = nh;
    }
    size_t w = 0, o = 0; int is_idr = 0;
    while (o + (size_t)lenb <= blen) {
        uint32_t nl = 0;
        for (int k = 0; k < lenb; k++) nl = (nl << 8) | raw[o + (size_t)k];
        if (nl == 0u || o + (size_t)lenb + nl > blen) break;
        uint8_t nt = raw[o + (size_t)lenb] & 0x1f;
        if (nt == 5) is_idr = 1;
        if (nt == 1 || nt == 5) {
            if (w + 4u + nl > sizeof(au)) { vlog("VCPVT: au overflow\n"); return -12909; }
            au[w]=0; au[w+1]=0; au[w+2]=0; au[w+3]=1; w += 4;
            memcpy(au + w, raw + o + (size_t)lenb, nl); w += nl;
        }
        o += (size_t)lenb + nl;
    }
    if (!g_vcp_ready) {
        CMVideoDimensions dim = fd ? CMVideoFormatDescriptionGetDimensions(fd) : (CMVideoDimensions){0,0};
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
            /* 1080p is always dynamic: the 720p baseline fixture SPS/PPS
             * cannot describe a 1920x1080 stream. */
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
        if (vcp_init_once(g_extbuf, elen, (uint32_t)dim.width, (uint32_t)dim.height, dynamic))
            return -12911;
    }
    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
    uint64_t pts_ms = (uint64_t)(CMTimeGetSeconds(pts) * 1000.0 + 0.5);
    int32_t rc = hk_vt_vt_decode_au(g_vcp, au, w, pts_ms);
    int32_t frc = rc == 0 ? hk_vt_vt_finish(g_vcp) : rc;
    if (g_dec_calls <= 4 || (g_dec_calls % 30) == 0)
        vlog("VCPVT: dec#%d idr=%d blen=%zu au=%zu pts=%llu rc=%d fin=%d frames=%d good=%d emit=%d\n",
             g_dec_calls, is_idr, blen, w, (unsigned long long)pts_ms, rc, frc, g_vcp_frames, g_vcp_good, g_emit_ok);
    return rc ? rc : (g_vcp_frames > 0 ? 0 : -12909);
}

static OSStatus my_decode80(void *obj, uint64_t x1, CMSampleBufferRef sb, uint64_t x3, void *x4, void *x5) {
    pthread_mutex_lock(&g_dec_lock);
    OSStatus st = my_decode80_locked(obj, x1, sb, x3, x4, x5);
    pthread_mutex_unlock(&g_dec_lock);
    return st;
}

static OSStatus my_factory(uint32_t codec, CFAllocatorRef alloc, void **out) {
    g_fac_calls++;
    OSStatus st = g_orig(codec, alloc, out);
    vlog("VCPVT: factory#%d codec=%#x st=%d obj=%p\n", g_fac_calls, codec, (int)st, out ? *out : NULL);
    if (st == 0 && out && *out) {
        void **obj = (void**)*out;
        void **orig_vt = (void**)obj[3];
        memcpy(g_vtable, orig_vt, 0x1000);
        uintptr_t delta = (uintptr_t)g_vtable - (uintptr_t)orig_vt;
        for (int i = 1; i <= 2; i++) {
            uintptr_t v = ((uintptr_t*)g_vtable)[i];
            if (v >= (uintptr_t)orig_vt && v < (uintptr_t)orig_vt + 0x1000)
                ((uintptr_t*)g_vtable)[i] = v + delta;
        }
        ((void**)g_vtable)[0x80/8] = (void*)my_decode80;
        obj[3] = g_vtable;
        vlog("VCPVT: patched vtable orig=%p copy=%p delta=%ld\n", orig_vt, g_vtable, (long)delta);
    }
    return st;
}

__attribute__((constructor))
static void vcpvt_init(void) {
    const char *name = getprogname();
    if (!name || strcmp(name, "mediaserverd") != 0) return;
    vlog("\nVCPVT: ctor in mediaserverd pid=%d\n", getpid());
    void *h = dlopen("/System/Library/VideoCodecs/H264SW.videocodec", RTLD_NOW | RTLD_GLOBAL);
    void *regsym = h ? dlsym(h, "VCPAVCRegisterDecoder") : NULL;
    if (!regsym) { vlog("VCPVT: H264SW dlopen=%p regsym=%p err=%s\n", h, regsym, dlerror()); return; }
    uintptr_t base = (uintptr_t)regsym - 0xffc0;
    g_orig = (CreateCB)(base + 0xfee4);
    p_getpool = (CVPixelBufferPoolRef(*)(void*))dlsym(RTLD_DEFAULT, "VTDecoderSessionGetPixelBufferPool");
    p_emit = (OSStatus(*)(void*,void*,OSStatus,uint32_t,CVPixelBufferRef))dlsym(RTLD_DEFAULT, "VTDecoderSessionEmitDecodedFrame");
    vlog("VCPVT: base=%p origCB=%p getpool=%p emit=%p\n", (void*)base, (void*)g_orig, p_getpool, p_emit);
    void *apfn = dlsym(RTLD_DEFAULT, "VTApplyRestrictions");
    if (apfn) ((int(*)(uint32_t))apfn)(1);
    void *regfn = dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo");
    void *ksym = dlsym(RTLD_DEFAULT, "kVTVideoDecoder_IsHardwareAccelerated");
    CFStringRef key = ksym ? *(CFStringRef*)ksym : NULL;
    NSDictionary *info = key ? @{ (__bridge NSString*)key : @YES } : @{};
    OSStatus rs = regfn ? ((OSStatus(*)(uint32_t, CFDictionaryRef, CreateCB))regfn)(0x61766331, (__bridge CFDictionaryRef)info, my_factory) : -1;
    vlog("VCPVT: VTApplyRestrictions=%p regfn=%p key=%p regst=%d\n", apfn, regfn, key, (int)rs);
}
