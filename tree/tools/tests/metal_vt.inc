#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>

static int checkDecodedSurface(id<MTLCommandQueue> queue,id<MTLComputePipelineState> pipeline,
                               CVMetalTextureCacheRef cache,CVPixelBufferPoolRef pool,
                               CVPixelBufferRef input,const uint8_t *ref) {
    CHECK(CVPixelBufferGetWidth(input)==W && CVPixelBufferGetHeight(input)==H);
    CHECK(CVPixelBufferGetPixelFormatType(input)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CHECK(CVPixelBufferGetIOSurface(input) && CVPixelBufferGetPlaneCount(input)==2);
    CHECK(!CVPixelBufferLockBaseAddress(input,kCVPixelBufferLock_ReadOnly));
    unsigned bad=0;
    for(unsigned p=0;p<2;p++){
        const uint8_t *data=CVPixelBufferGetBaseAddressOfPlane(input,p);
        size_t stride=CVPixelBufferGetBytesPerRowOfPlane(input,p);
        CHECK(data && stride>=W);
        for(unsigned y=0;y<(H>>p);y++)for(unsigned x=0;x<W;x++)
            bad+=data[y*stride+x]!=ref[p?Y+(x&1)*UV+y*32+x/2:y*W+x];
    }
    CHECK(!CVPixelBufferUnlockBaseAddress(input,kCVPixelBufferLock_ReadOnly));
    printf("VT NV12 mismatches=%u\n",bad);
    CHECK(!bad);
    CVPixelBufferRef output=NULL;
    CHECK(pool && !CVPixelBufferPoolCreatePixelBuffer(NULL,pool,&output));
    id<MTLCommandBuffer> cb=[queue commandBuffer];
    CHECK(cb && !HKEncodeVideoPixelBuffers(cb,pipeline,cache,input,output));
    [cb commit];[cb waitUntilCompleted];
    CHECK(cb.status==MTLCommandBufferStatusCompleted && !cb.error);
    CHECK(!CVPixelBufferLockBaseAddress(output,kCVPixelBufferLock_ReadOnly));
    const uint8_t *data=CVPixelBufferGetBaseAddress(output);
    size_t stride=CVPixelBufferGetBytesPerRow(output);
    CHECK(data && stride>=W*4);
    int worst=0;
    for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){
        int k=Y+y/2*32+x/2,l=298*(ref[y*W+x]-16),u=ref[k]-128,v=ref[k+UV]-128;
        int rgb[]={clip((l+516*u+128)>>8),clip((l-100*u-208*v+128)>>8),clip((l+409*v+128)>>8),255};
        for(unsigned c=0;c<4;c++)worst=MAX(worst,abs(rgb[c]-data[y*stride+4*x+c]));
    }
    CHECK(!CVPixelBufferUnlockBaseAddress(output,kCVPixelBufferLock_ReadOnly));
    CVPixelBufferRelease(output);
    CHECK(worst<=1);
    printf("VT H264 -> 420v -> Metal BGRA maxError=%d\n",worst);
    return 0;
}

// One 64x64 Annex B fixture with four-byte prefixes at 0, 27 and 36.
// Retain the decoder's own 420v surface through the GPU completion fence.
static int checkVT(id<MTLDevice> dev,id<MTLCommandQueue> queue,
                   id<MTLComputePipelineState> pipeline,const uint8_t *ref) {
    NSData *au=[NSData dataWithContentsOfFile:@"/tmp/mt6895-64.h264"];
    const uint8_t *a=au.bytes;
    CHECK(au.length==112 && a[4]==0x67 && a[31]==0x68 && a[40]==0x65);
    const uint8_t *params[]={a+4,a+31};
    size_t sizes[]={23,5};
    CMVideoFormatDescriptionRef fmt=NULL;
    CHECK(!CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL,2,params,sizes,4,&fmt));
    NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                          (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{},
                          (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey:@YES};
    VTDecompressionSessionRef session=NULL;
    OSStatus rc=VTDecompressionSessionCreate(NULL,fmt,NULL,(__bridge CFDictionaryRef)attrs,NULL,&session);
    printf("VT session=%d\n",(int)rc);
    CHECK(!rc && session);
    uint8_t avcc[76]={0,0,0,72};
    memcpy(avcc+4,a+40,72);
    CMBlockBufferRef block=NULL;
    CHECK(!CMBlockBufferCreateWithMemoryBlock(NULL,avcc,sizeof(avcc),kCFAllocatorNull,NULL,0,sizeof(avcc),0,&block));
    CMSampleBufferRef sample=NULL;
    size_t len=sizeof(avcc);
    CMSampleTimingInfo ts={CMTimeMake(1,30),kCMTimeZero,kCMTimeInvalid};
    CHECK(!CMSampleBufferCreateReady(NULL,block,fmt,1,1,&ts,1,&len,&sample));
    __block CVPixelBufferRef input=NULL;
    rc=VTDecompressionSessionDecodeFrameWithOutputHandler(session,sample,0,NULL,
        ^(OSStatus status,VTDecodeInfoFlags flags,CVImageBufferRef image,CMTime pts,CMTime duration){
            printf("VT output=%d flags=%u image=%d\n",(int)status,(unsigned)flags,image!=NULL);
            if(!status && image)input=CVPixelBufferRetain(image);
        });
    printf("VT decode=%d\n",(int)rc);
    VTDecompressionSessionFinishDelayedFrames(session);
    VTDecompressionSessionWaitForAsynchronousFrames(session);
    CFTypeRef hw=NULL;
    const CFStringRef *key=dlsym(RTLD_DEFAULT,"kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder");
    OSStatus prop=key && *key?VTSessionCopyProperty(session,*key,NULL,&hw):kVTPropertyNotSupportedErr;
    printf("VT hardware=%s property=%d\n",hw==kCFBooleanTrue?"yes":hw==kCFBooleanFalse?"no":"unknown",(int)prop);
    if(hw)CFRelease(hw);
    VTDecompressionSessionInvalidate(session);
    CFRelease(session);CFRelease(sample);CFRelease(block);CFRelease(fmt);
    CHECK(!rc && input);
    CVMetalTextureCacheRef cache=NULL;
    CHECK(!CVMetalTextureCacheCreate(NULL,NULL,dev,NULL,&cache));
    CVPixelBufferPoolRef pool=videoPool(W,H,kCVPixelFormatType_32BGRA);
    int result=checkDecodedSurface(queue,pipeline,cache,pool,input,ref);
    CVPixelBufferRelease(input);CFRelease(pool);CFRelease(cache);
    if(!result)printf("PASS VT H264 single frame\n");
    return result;
}

// Synchronous decode with a bounded presentation queue. Each output is held
// until its PTS is due and the GPU has finished reading its IOSurface.
static int checkIPB(id<MTLDevice> dev,id<MTLCommandQueue> queue,id<MTLComputePipelineState> pipeline) {
    NSDictionary *fixture=[NSDictionary dictionaryWithContentsOfFile:@"/tmp/ipb.plist"];
    NSData *sps=fixture[@"sps"], *pps=fixture[@"pps"], *ref=fixture[@"ref"];
    NSArray *packets=fixture[@"packets"];
    CHECK(sps.length && pps.length && packets.count==24 && ref.length==24*6144);
    const uint8_t *params[]={sps.bytes,pps.bytes};
    size_t sizes[]={sps.length,pps.length};
    CMVideoFormatDescriptionRef fmt=NULL;
    CHECK(!CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL,2,params,sizes,4,&fmt));
    NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                          (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{},
                          (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey:@YES};
    VTDecompressionSessionRef session=NULL;
    CHECK(!VTDecompressionSessionCreate(NULL,fmt,NULL,(__bridge CFDictionaryRef)attrs,NULL,&session));
    CVMetalTextureCacheRef cache=NULL;
    CHECK(!CVMetalTextureCacheCreate(NULL,NULL,dev,NULL,&cache));
    CVPixelBufferPoolRef pool=videoPool(W,H,kCVPixelFormatType_32BGRA);
    CHECK(pool);
    NSMutableDictionary *ready=[NSMutableDictionary dictionary];
    unsigned next=0,peak=0;
    for(NSDictionary *packet in packets) @autoreleasepool {
        NSData *data=packet[@"data"];
        size_t len=data.length;
        CMBlockBufferRef block=NULL;
        CHECK(len && !CMBlockBufferCreateWithMemoryBlock(NULL,NULL,len,NULL,NULL,0,len,kCMBlockBufferAssureMemoryNowFlag,&block));
        CHECK(!CMBlockBufferReplaceDataBytes(data.bytes,block,0,len));
        int pts=[packet[@"pts"] intValue], dts=[packet[@"dts"] intValue];
        CMSampleTimingInfo ts={CMTimeMake(1,30),CMTimeMake(pts,30000),CMTimeMake(dts,30000)};
        CMSampleBufferRef sample=NULL;
        CHECK(!CMSampleBufferCreateReady(NULL,block,fmt,1,1,&ts,1,&len,&sample));
        __block unsigned received=0;
        OSStatus rc=VTDecompressionSessionDecodeFrameWithOutputHandler(session,sample,0,NULL,
            ^(OSStatus status,VTDecodeInfoFlags flags,CVImageBufferRef image,CMTime stamp,CMTime duration){
                if(status || !image || !CMTIME_IS_NUMERIC(stamp) || CMTimeCompare(stamp,ts.presentationTimeStamp))return;
                ready[@(pts)]=(__bridge id)image;
                received++;
            });
        CFRelease(sample);CFRelease(block);
        printf("IPB pts=%d dts=%d rc=%d received=%u pending=%lu\n",pts,dts,(int)rc,received,(unsigned long)ready.count);
        CHECK(!rc && received==1 && ready.count<=3);
        if(ready.count>peak)peak=(unsigned)ready.count;
        while(ready[@(next*1000)]) {
            CHECK(next<24);
            CVPixelBufferRef input=(__bridge CVPixelBufferRef)ready[@(next*1000)];
            CHECK(!checkDecodedSurface(queue,pipeline,cache,pool,input,(const uint8_t *)ref.bytes+6144*next));
            [ready removeObjectForKey:@(next*1000)];
            next++;
        }
    }
    CHECK(!VTDecompressionSessionFinishDelayedFrames(session));
    CHECK(!VTDecompressionSessionWaitForAsynchronousFrames(session));
    VTDecompressionSessionInvalidate(session);
    CFRelease(session);CFRelease(fmt);CFRelease(pool);CFRelease(cache);
    CHECK(next==24 && !ready.count && peak>1);
    printf("PASS IPB frames=%u peak=%u\n",next,peak);
    return 0;
}
