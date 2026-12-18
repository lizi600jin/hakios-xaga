#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#include <mach/mach_time.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) { printf("usage: %s file.mp4 [reader|player]\n", argv[0]); return 1; }
        NSString *path = [NSString stringWithUTF8String:argv[1]];
        NSURL *url = [NSURL fileURLWithPath:path];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
        printf("avf: asset=%s playable=%d dur=%.2f\n", path.UTF8String, asset.playable, CMTimeGetSeconds(asset.duration));
        NSArray *tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
        printf("avf: video tracks=%lu\n", (unsigned long)tracks.count);
        if (tracks.count == 0) return 2;
        AVAssetTrack *track = tracks[0];
        printf("avf: track %dx%d fps=%.2f\n", (int)track.naturalSize.width, (int)track.naturalSize.height, track.nominalFrameRate);

        NSError *err = nil;
        AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:&err];
        if (!reader) { printf("avf: reader create failed %s\n", err.description.UTF8String); return 3; }
        NSDictionary *out = @{ (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA) };
        AVAssetReaderTrackOutput *to = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:out];
        to.alwaysCopiesSampleData = NO;
        [reader addOutput:to];
        if (![reader startReading]) { printf("avf: startReading failed %s\n", reader.error.description.UTF8String); return 4; }
        uint64_t t0 = mach_absolute_time();
        int n = 0, good = 0;
        while (reader.status == AVAssetReaderStatusReading) {
            CMSampleBufferRef sb = [to copyNextSampleBuffer];
            if (!sb) break;
            n++;
            CVImageBufferRef img = CMSampleBufferGetImageBuffer(sb);
            if (img && CVPixelBufferGetWidth(img) == 1280 && CVPixelBufferGetHeight(img) == 720) good++;
            if (n == 1 && img) printf("avf: first %zux%zu fmt=%u pts=%.3f\n", CVPixelBufferGetWidth(img), CVPixelBufferGetHeight(img), (unsigned)CVPixelBufferGetPixelFormatType(img), CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sb)));
            CFRelease(sb);
        }
        mach_timebase_info_data_t tb; mach_timebase_info(&tb);
        double ms = (double)(mach_absolute_time()-t0)*tb.numer/tb.denom/1e6;
        printf("avf: reader samples=%d good=%d status=%d err=%s ms=%.1f\n", n, good, (int)reader.status,
            reader.error ? reader.error.description.UTF8String : "-", ms);

        if (argc > 2 && strcmp(argv[2], "player") == 0) {
            AVPlayerItem *item = [AVPlayerItem playerItemWithAsset:asset];
            AVPlayer *player = [[AVPlayer alloc] initWithPlayerItem:item];
            [player play];
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:2.0]];
            printf("avf: player status=%d time=%.2f rate=%.2f err=%s\n", (int)item.status,
                CMTimeGetSeconds(item.currentTime), player.rate,
                item.error ? item.error.description.UTF8String : "-");
        }
    }
    return 0;
}
