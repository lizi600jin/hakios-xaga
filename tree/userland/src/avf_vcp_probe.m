/*
 * avf_vcp_probe: demux an H.264 MP4 with AVFoundation AVAssetReader and decode
 * each compressed sample through HakiOS VCP STREAM (hardware), verifying
 * real bitstream -> hardware frames without system VideoToolbox in the path.
 */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <IOSurface/IOSurfaceRef.h>
#include "hakios_vt_bridge_vt.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
static double now_ms(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec*1000.0 + ts.tv_nsec/1e6; }

static FILE *glog;
#define L(...) do { printf(__VA_ARGS__); if (glog) { fprintf(glog, __VA_ARGS__); fflush(glog); } } while (0)

static uint64_t fnv1a(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

typedef struct {
    int ok, err, distinct;
    uint64_t last_hash, first_hash;
    uint64_t last_pts;
    uint32_t bytes;
    hk_vt_vt_session_t *v;
} cb_t;

static void on_vt(void *refcon, int32_t status, uint32_t info, IOSurfaceRef surf, uint64_t pts) {
    cb_t *c = (cb_t *)refcon;
    (void)info;
    if (status != HK_VT_OK || !surf) {
        c->err++;
        L("avfvcp: cb ERR st=%d surf=%p pts=%llu\n", status, surf, (unsigned long long)pts);
        return;
    }
    IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
    size_t alloc = IOSurfaceGetAllocSize(surf);
    uint64_t h = base && alloc ? fnv1a(base, alloc < 4096 ? alloc : 4096) : 0;
    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
    if (c->ok == 0) c->first_hash = h;
    if (c->ok == 0 || h != c->last_hash) c->distinct++;
    c->last_hash = h; c->last_pts = pts; c->bytes = (uint32_t)alloc;
    c->ok++;
    if (c->ok <= 3 || (c->ok % 15) == 0)
        L("avfvcp: cb ok[%d] pts=%llu alloc=%zu hash=%016llx first=%02x%02x%02x%02x\n",
               c->ok, (unsigned long long)pts, alloc, (unsigned long long)h,
               base ? base[0] : 0, base ? base[1] : 0, base ? base[2] : 0, base ? base[3] : 0);
    if (c->v) {
        int32_t rrc = hk_vt_vt_surface_release(c->v, surf, HK_VT_HOLD_CLIENT);
        if (rrc != HK_VT_OK) { c->err++; L("avfvcp: release rc=%d\n", rrc); }
    }
}

static void put_sc(uint8_t *p, uint32_t sc) {
    if (sc == 4) { p[0]=0; p[1]=0; p[2]=0; p[3]=1; }
    else { p[0]=0; p[1]=0; p[2]=1; }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setvbuf(stdout, NULL, _IONBF, 0);
        glog = fopen("/private/var/hakios/avf_vcp.log", "w");
        const char *path = argc > 1 ? argv[1] : "/private/var/hakios/test720.mp4";
        int max_frames = argc > 2 ? atoi(argv[2]) : 90;
        if (max_frames < 1) max_frames = 90;
        double trf0 = now_ms();
        { FILE *rf = fopen(path, "rb"); size_t tot = 0; if (rf) { unsigned char buf[65536]; size_t n; while ((n = fread(buf, 1, sizeof(buf), rf)) > 0) tot += n; fclose(rf); } L("avfvcp: raw_read %zus in %.1fms\n", tot, now_ms() - trf0); }
        double tsetup0 = now_ms();
        NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        AVAssetTrack *track = [[asset tracksWithMediaType:AVMediaTypeVideo] firstObject];
        if (!track) { L("avfvcp: no video track\n"); return 2; }
        L("avfvcp: asset_tracks %.1fms\n", now_ms() - tsetup0);
        L("avfvcp: asset dur=%.2f track=%zux%zu fps=%.2f\n",
               CMTimeGetSeconds(asset.duration), (size_t)track.naturalSize.width,
               (size_t)track.naturalSize.height, track.nominalFrameRate);
        NSError *err = nil;
        AVAssetReader *reader = [[AVAssetReader alloc] initWithAsset:asset error:&err];
        if (!reader || err) { L("avfvcp: reader err=%s\n", err.localizedDescription.UTF8String); return 2; }
        AVAssetReaderTrackOutput *out =
            [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil];
        out.alwaysCopiesSampleData = NO;
        if (![reader canAddOutput:out]) { L("avfvcp: cannot add output\n"); return 2; }
        [reader addOutput:out];
        if (![reader startReading]) { L("avfvcp: startReading failed %s\n", reader.error.localizedDescription.UTF8String); return 2; }

        L("avfvcp: reader_setup %.1fms\n", now_ms() - tsetup0);
        cb_t c = {0};
        hk_vt_vt_session_t *v = NULL;
        hk_vt_format_t f = { HK_VT_CODEC_H264, 1280, 720, 8, 65536 };
        int32_t rc = hk_vt_vt_create(&v, &f, on_vt, &c);
        L("avfvcp: vcp create rc=%d v=%p\n", rc, v);
        if (rc != HK_VT_OK) return 3;
        c.v = v;

        struct { const uint8_t *p; size_t n; } ps[2] = {{0,0},{0,0}};
        int have_ps = 0;
        uint8_t *au = malloc(262144);
        if (!au) return 4;
        int sent = 0, keyframes = 0, samples = 0, bad = 0;
        double t0 = now_ms(), t_reader = 0, t_decode = 0, t_max = 0;
        while (sent < max_frames) {
            double tr0 = now_ms();
            CMSampleBufferRef sb = [out copyNextSampleBuffer];
            t_reader += now_ms() - tr0;
            if (!sb) break;
            samples++;
            CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(sb);
            if (fmt && !have_ps) {
                const uint8_t *setp[2] = {0,0}; size_t setl[2] = {0,0}; size_t count = 0;
                if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 0, &setp[0], &setl[0], &count, NULL) == noErr &&
                    count >= 2 &&
                    CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, 1, &setp[1], &setl[1], NULL, NULL) == noErr) {
                    ps[0].p = setp[0]; ps[0].n = setl[0]; ps[1].p = setp[1]; ps[1].n = setl[1];
                    have_ps = 1;
                    L("avfvcp: h264 ps sps=%zu pps=%zu count=%zu\n", setl[0], setl[1], count);
                }
            }
            CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
            size_t blen = bb ? CMBlockBufferGetDataLength(bb) : 0;
            if (!bb || blen == 0) { CFRelease(sb); continue; }
            if (blen > 200000) {
                L("avfvcp: sample %d bad bb len=%zu\n", sent, blen); bad++; CFRelease(sb); continue;
            }
            uint8_t *raw = malloc(blen);
            if (CMBlockBufferCopyDataBytes(bb, 0, blen, raw) != noErr) {
                L("avfvcp: sample %d copy fail\n", sent); bad++; free(raw); CFRelease(sb); continue;
            }
            /* inspect NAL types */
            int is_idr = 0;
            for (size_t o = 0; o + 4 <= blen; ) {
                uint32_t nl = ((uint32_t)raw[o]<<24)|((uint32_t)raw[o+1]<<16)|((uint32_t)raw[o+2]<<8)|raw[o+3];
                if (nl == 0 || o + 4 + nl > blen) break;
                uint8_t nt = raw[o+4] & 0x1f;
                if (nt == 5) is_idr = 1;
                o += 4 + nl;
            }
            /* Annex-B AU: optional SPS/PPS before IDR, then each NAL with 4-byte start code */
            size_t w = 0;
            size_t o = 0;
            while (o + 4 <= blen) {
                uint32_t nl = ((uint32_t)raw[o]<<24)|((uint32_t)raw[o+1]<<16)|((uint32_t)raw[o+2]<<8)|raw[o+3];
                if (nl == 0 || o + 4 + nl > blen) break;
                uint8_t nt = raw[o + 4] & 0x1f;
                if (nt == 1 || nt == 5) {
                    if (w + 4 + nl > 262144) { bad++; break; }
                    put_sc(au + w, 4); w += 4;
                    memcpy(au + w, raw + o + 4, nl); w += nl;
                }
                o += 4 + nl;
            }
            free(raw);
            if (is_idr) keyframes++;
            CMTime pts = CMSampleBufferGetPresentationTimeStamp(sb);
            uint64_t pts_ms = (uint64_t)(CMTimeGetSeconds(pts) * 1000.0 + 0.5);
            double td0 = now_ms();
            rc = hk_vt_vt_decode_au(v, au, w, pts_ms);
            double dtd = now_ms() - td0; t_decode += dtd; if (dtd > t_max) t_max = dtd;
            if (sent < 3 || is_idr || rc != HK_VT_OK || (sent % 15) == 0)
                L("avfvcp: submit[%d] idr=%d len=%zu pts_ms=%llu rc=%d\n", sent, is_idr, w,
                       (unsigned long long)pts_ms, rc);
            CFRelease(sb);
            if (rc != HK_VT_OK) { L("avfvcp: submit failed at %d rc=%d\n", sent, rc); bad++; break; }
            sent++;
        }
        int32_t frc = hk_vt_vt_finish(v);
        L("avfvcp: samples=%d sent=%d keyframes=%d cb_ok=%d cb_err=%d distinct=%llu finish=%d last_pts=%llu last_hash=%016llx bytes=%u\n",
               samples, sent, keyframes, c.ok, c.err, (unsigned long long)c.distinct, frc,
               (unsigned long long)c.last_pts, (unsigned long long)c.last_hash, c.bytes);
        hk_vt_vt_invalidate(v);
        free(au);
        L("avfvcp: timing total=%.1fms reader=%.1fms decode=%.1fms avg=%.1fms max=%.1fms\n", now_ms()-t0, t_reader, t_decode, sent?t_decode/sent:0, t_max);
        L("avfvcp: result %s\n", (sent > 0 && bad == 0 && c.ok == sent && c.err == 0 && frc == 0) ? "PASS" : "FAIL");
        return (sent > 0 && bad == 0 && c.ok == sent && c.err == 0 && frc == 0) ? 0 : 5;
    }
}
