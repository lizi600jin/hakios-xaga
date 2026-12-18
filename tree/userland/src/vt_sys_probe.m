/*
 * vt_sys_probe: ask the system's own VideoToolbox (in mediaserverd) to decode
 * the 720p H.264 vectors, and list what codecs the running system carries.
 */
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dirent.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

static void list_dir(const char *p) {
    DIR *d = opendir(p);
    printf("ls %s: %s\n", p, d ? "ok" : strerror(errno));
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) if (e->d_name[0] != '.') printf("  %s\n", e->d_name);
    closedir(d);
}

static void *g_cb; static int g_calls, g_good; static int g_status;

static void on_frame(void *decompressionOutputRefCon, void *sourceFrameRefCon,
    OSStatus status, VTDecodeInfoFlags info, CVImageBufferRef image, CMTime pts, CMTime dur) {
    g_calls++; g_status = (int)status;
    if (image) {
        g_good++;
        if (g_good == 1)
            printf("vt_sys: cb frame=%g status=%d %zux%zu fmt=%u\n", CMTimeGetSeconds(pts), (int)status,
                CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image),
                (unsigned)CVPixelBufferGetPixelFormatType(image));
    } else if (g_calls <= 3)
        printf("vt_sys: cb no image status=%d info=%x\n", (int)status, (unsigned)info);
}

#include "vdec_vectors_720p.h"

int main(int argc, char **argv) {
    @autoreleasepool {
        int n = argc > 1 ? atoi(argv[1]) : 30;
        list_dir("/System/Library/VideoCodecs");
        list_dir("/System/Library/VideoDecoders");
        printf("vt_sys: dlopen VCPHEVC=%p err=%s\n",
            dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_LOCAL), dlerror() ?: "-");

        const uint8_t *au0 = kVcpMulti720Au0; size_t len0 = sizeof(kVcpMulti720Au0);
        /* first three NALs: SPS, PPS, IDR */
        size_t st0[8], hd0[8]; int ns = 0;
        for (size_t i = 0; i + 2 < len0 && ns < 8; i++)
            if (!au0[i] && !au0[i+1] && au0[i+2] == 1) {
                size_t pre = (i > 0 && !au0[i-1]) ? 1 : 0;
                st0[ns] = i - pre; hd0[ns] = pre + 3; ns++; i += 2;
            }
        if (ns < 3) { printf("vt_sys: found %d NALs\n", ns); return 1; }
        const uint8_t *sps = au0 + st0[0] + hd0[0]; size_t spslen = st0[1] - st0[0] - hd0[0];
        const uint8_t *pps = au0 + st0[1] + hd0[1]; size_t ppslen = st0[2] - st0[1] - hd0[1];
        const uint8_t *idr = au0 + st0[2] + hd0[2]; size_t idrlen = len0 - st0[2] - hd0[2];
        printf("vt_sys: sps=%zu pps=%zu idr=%zu au1=%zu\n", spslen, ppslen, idrlen, sizeof(kVcpMulti720Au1));

        const uint8_t *ps[2] = { sps, pps }; size_t psl[2] = { spslen, ppslen };
        CMVideoFormatDescriptionRef fmt = NULL;
        OSStatus st = CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, 2, ps, psl, 4, &fmt);
        printf("vt_sys: fmtdesc st=%d\n", (int)st);
        if (st != noErr) return 1;

        NSDictionary *attrs = @{ (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                                 (NSString*)kCVPixelBufferWidthKey : @(1280),
                                 (NSString*)kCVPixelBufferHeightKey : @(720) };
        VTDecompressionOutputCallbackRecord rec = { on_frame, &g_cb };
        VTDecompressionSessionRef ses = NULL;
        st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, NULL, (__bridge CFDictionaryRef)attrs, &rec, &ses);
        printf("vt_sys: session create st=%d ses=%p\n", (int)st, ses);
        if (st != noErr) return 2;

        const uint8_t *au1 = kVcpMulti720Au1; size_t len1 = sizeof(kVcpMulti720Au1);
        const uint8_t *au2 = kVcpMulti720Au2; size_t len2 = sizeof(kVcpMulti720Au2);
        const uint8_t *au3 = kVcpMulti720Au3; size_t len3 = sizeof(kVcpMulti720Au3);
        int mode = argc > 2 ? atoi(argv[2]) : 0; /* 0: proper sequence, 1: repeat Au1 */
        uint8_t *buf = malloc(idrlen + 65536);
        uint64_t t0 = mach_absolute_time();
        for (int i = 0; i < n; i++) {
            const uint8_t *src; size_t sl;
            if (mode == 1) { src = (i == 0) ? idr : au1; sl = (i == 0) ? idrlen : len1; }
            else switch (i & 3) {
                case 0: src = idr; sl = idrlen; break;
                case 1: src = au1; sl = len1; break;
                case 2: src = au2; sl = len2; break;
                default: src = au3; sl = len3; break;
            }
            /* input already Annex-B? turn leading startcode into 4-byte length; only one NAL each */
            size_t off = (src[0]==0 && src[1]==0 && src[2]==0 && src[3]==1) ? 4 : (src[0]==0&&src[1]==0&&src[2]==1 ? 3 : 0);
            uint32_t nl = htonl((uint32_t)(sl - off));
            memcpy(buf, &nl, 4); memcpy(buf + 4, src + off, sl - off);
            size_t bl = sl - off + 4;
            CMBlockBufferRef bb = NULL;
            st = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, bl, kCFAllocatorDefault, NULL, 0, bl, 0, &bb);
            if (st == noErr) { st = CMBlockBufferReplaceDataBytes(buf, bb, 0, bl); }
            CMSampleBufferRef sb = NULL;
            if (st == noErr) {
                CMSampleTimingInfo t = { CMTimeMake(1, 30), CMTimeMake(i, 30), CMTimeMake(1, 30) };
                size_t ssz = bl;
                st = CMSampleBufferCreate(kCFAllocatorDefault, bb, true, NULL, NULL, fmt, 1, 1, &t, 1, &ssz, &sb);
            }
            if (st != noErr) { printf("vt_sys: sample %d build st=%d\n", i, (int)st); break; }
            st = VTDecompressionSessionDecodeFrame(ses, sb, 0, NULL, NULL);
            if (st != noErr) printf("vt_sys: decodeframe %d st=%d\n", i, (int)st);
            CFRelease(sb); CFRelease(bb);
            if (st != noErr) break;
        }
        VTDecompressionSessionWaitForAsynchronousFrames(ses);
        uint64_t t1 = mach_absolute_time(); mach_timebase_info_data_t tb; mach_timebase_info(&tb);
        double ms = (double)(t1 - t0) * tb.numer / tb.denom / 1e6;
        printf("vt_sys: done sent=%d calls=%d good=%d last_status=%d ms=%.1f\n", n, n, g_good, g_status, ms);
        VTDecompressionSessionInvalidate(ses); CFRelease(ses); CFRelease(fmt); free(buf);
    }
    return 0;
}
