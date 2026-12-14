#import "../../userland/src/hakios_m2cs_cpu.h"
#include <time.h>
// Exercise Metal's planar IOSurface path with a 64x64 I420 reference.
// Keep textures alive while the producer replaces the contents of the surface.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import "../../userland/src/hakios_video_metal.h"
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

enum { W = 64, H = 64, Y = W * H, UV = Y/4, pitch = 256 };
static const NSUInteger offsets[] = {0, pitch * H, pitch * (H + H/2)};
#define KEY(x) ((__bridge NSString *)kIOSurface##x)
#define CHECK(expr) do { if (!(expr)) {printf("FAIL line %d %s\n",__LINE__,#expr);return 1;} } while (0)

static NSDictionary *plane(unsigned w, unsigned h, unsigned bpe, unsigned row, unsigned off) {
    return @{KEY(PlaneWidth):@(w), KEY(PlaneHeight):@(h), KEY(PlaneBytesPerElement):@(bpe),
             KEY(PlaneBytesPerRow):@(row), KEY(PlaneOffset):@(off), KEY(PlaneSize):@(row*h)};
}
static IOSurfaceRef surfaceForVideo(unsigned row) {
    NSArray *planes=@[plane(W,H,1,row,0),plane(W/2,H/2,2,row,row*H)];
    NSDictionary *props=@{KEY(Width):@(W),KEY(Height):@(H),KEY(PixelFormat):@(0x34323076u),
        KEY(PlaneInfo):planes, KEY(AllocSize):@(row*(H+H/2))};
    return IOSurfaceCreate((__bridge CFDictionaryRef)props);
}

static int clip(int n) { return n<0?0:n>255?255:n; }

static int checkVideo(id<MTLDevice> dev,id<MTLCommandQueue> q,id<MTLComputePipelineState> p,
                      IOSurfaceRef surface,IOSurfaceRef target,const uint8_t *i420,unsigned row,unsigned count) {
    CHECK(IOSurfaceGetPlaneCount(surface)==2);
    id<MTLTexture> tex[3]={nil,nil,nil};
    id<MTLTexture> views[2]={nil,nil};
    for (unsigned i=0;i<2;i++) {
        CHECK(IOSurfaceGetBytesPerRowOfPlane(surface,i)==row);
        CHECK(IOSurfaceGetWidthOfPlane(surface,i)==(W>>i));
        CHECK(IOSurfaceGetHeightOfPlane(surface,i)==(H>>i));
        MTLPixelFormat f=i?MTLPixelFormatRG8Unorm:MTLPixelFormatR8Unorm;
        MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:W>>i height:H>>i mipmapped:NO];
        d.usage=MTLTextureUsageShaderRead|MTLTextureUsagePixelFormatView;
        d.storageMode=MTLStorageModeShared;
        tex[i]=[dev newTextureWithDescriptor:d iosurface:surface plane:i];
        CHECK(tex[i]);
        views[i]=[tex[i] newTextureViewWithPixelFormat:f];
        printf("plane %u row=%u texture=%lu view=%lu\n",i,row,(unsigned long)tex[i].iosurfacePlane,(unsigned long)views[i].iosurfacePlane);
        CHECK(tex[i].iosurface==surface && tex[i].iosurfacePlane==i);
        CHECK(views[i] && views[i].iosurface==surface && views[i].iosurfacePlane==i);
    }
    if(p) {
        MTLTextureDescriptor *d=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:W height:H mipmapped:NO];
        d.usage=MTLTextureUsageShaderWrite|MTLTextureUsageShaderRead;
        d.storageMode=MTLStorageModeShared;
        tex[2]=[dev newTextureWithDescriptor:d iosurface:target plane:0];
        CHECK(tex[2]);
    }
    id<MTLBuffer> dst=[dev newBufferWithLength:offsets[2]+pitch*H options:MTLResourceStorageModeShared];
    CHECK(dst && dst.contents);
    uint8_t expected[Y+2*UV];
    for(unsigned iter=0;iter<count;iter++) @autoreleasepool {
        // Alternate the exact decoded picture with a chroma swap and a luma change.
        for(unsigned i=0;i<Y;i++)expected[i]=i420[i]^((iter&1)?63:0);
        for(unsigned i=0;i<UV;i++)for(unsigned c=0;c<2;c++)
            expected[Y+2*i+c]=i420[Y+(c^(iter&1))*UV+i];
        CHECK(IOSurfaceLock(surface,0,NULL)==0);
        for(unsigned i=0;i<2;i++){
            uint8_t *base=IOSurfaceGetBaseAddressOfPlane(surface,i);
            CHECK(base);
            for(unsigned y=0;y<(H>>i);y++) {
                memcpy(base+y*row,expected+Y*i+W*y,W);
                memset(base+y*row+W,0x5a,row-W);
            }
        }
        CHECK(IOSurfaceUnlock(surface,0,NULL)==0);
        memset(dst.contents,0xa5,dst.length);
        id<MTLCommandBuffer> cb=[q commandBuffer];
        CHECK(cb);
        if(p) {
            CHECK(!HKEncodeNV12ToBGRA(cb,p,tex[1],tex[0],tex[2]));
            CHECK(HKEncodeNV12ToBGRA(cb,p,tex[0],tex[1],tex[2]));
        }
        id<MTLBlitCommandEncoder> b=[cb blitCommandEncoder];
        CHECK(b);
        for(unsigned i=0;i<(p?3:2);i++){
            id<MTLTexture> src=(i<2 && (iter&2))?views[i]:tex[i];
            [b copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
                sourceSize:MTLSizeMake(src.width,src.height,1) toBuffer:dst destinationOffset:offsets[i]
                destinationBytesPerRow:pitch destinationBytesPerImage:pitch*src.height];
        }
        [b endEncoding];[cb commit];[cb waitUntilCompleted];
        if(cb.status!=MTLCommandBufferStatusCompleted)printf("status=%lu %s\n",(unsigned long)cb.status,cb.error.description.UTF8String);
        CHECK(cb.status==MTLCommandBufferStatusCompleted && !cb.error);
        const uint8_t *out=dst.contents;
        unsigned bad[3]={0};
        for(unsigned i=0;i<2;i++)for(unsigned y=0;y<(H>>i);y++)for(unsigned x=0;x<W;x++)
            bad[i]+=out[offsets[i]+y*pitch+x]!=expected[Y*i+y*W+x];
        if(p)for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++){
            int l=298*(expected[y*W+x]-16),k=Y+(y/2)*W+(x&~1u),u=expected[k]-128,v=expected[k+1]-128;
            int bgra[]={clip((l+516*u+128)>>8),clip((l-100*u-208*v+128)>>8),clip((l+409*v+128)>>8),255};
            for(unsigned j=0;j<4;j++)bad[2]+=abs(out[offsets[2]+pitch*y+4*x+j]-bgra[j])>1;
        }
        if(p) {
            CHECK(IOSurfaceLock(target,kIOSurfaceLockReadOnly,NULL)==0);
            const uint8_t *cpu=IOSurfaceGetBaseAddress(target);
            size_t stride=IOSurfaceGetBytesPerRow(target);
            unsigned mismatch=0;
            for(unsigned r=0;r<H;r++)mismatch+=memcmp(cpu+r*stride,out+offsets[2]+r*pitch,W*4)!=0;
            CHECK(IOSurfaceUnlock(target,kIOSurfaceLockReadOnly,NULL)==0);
            if(mismatch)printf("surface output differs in %u rows\n",mismatch);
            CHECK(mismatch==0);
        }
        if(iter<4 || bad[0]+bad[1]+bad[2])printf("frame=%u row=%u mismatches Y=%u UV=%u BGRA=%u compute=%d\n",iter,row,bad[0],bad[1],bad[2],p!=nil);
        CHECK(!bad[0] && !bad[1] && !bad[2]);
    }
    return 0;
}
static CVPixelBufferPoolRef videoPool(size_t w, size_t h, OSType fmt) {
    NSDictionary *attrs=@{(__bridge NSString *)kCVPixelBufferWidthKey:@(w),
                          (__bridge NSString *)kCVPixelBufferHeightKey:@(h),
                          (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey:@(fmt),
                          (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey:@{},
                          (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey:@YES};
    CVPixelBufferPoolRef pool=NULL;
    CVReturn rc=CVPixelBufferPoolCreate(NULL,NULL,(__bridge CFDictionaryRef)attrs,&pool);
    if(rc)printf("pool creation failed %d\n",rc);
    return pool;
}

static int checkCV(id<MTLDevice> dev,id<MTLCommandQueue> queue,id<MTLComputePipelineState> pipeline,
                   unsigned w,unsigned h,unsigned count,const uint8_t *i420,BOOL full) {
    CVMetalTextureCacheRef cache=NULL;
    CHECK(CVMetalTextureCacheCreate(NULL,NULL,dev,NULL,&cache)==kCVReturnSuccess && cache);
    CVPixelBufferPoolRef src=videoPool(w,h,full?kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CVPixelBufferPoolRef dst=videoPool(w,h,kCVPixelFormatType_32BGRA);
    CHECK(src && dst);
    enum { depth=3 };
    unsigned maxError=0;
    for (unsigned first=0;first<count;first+=depth) @autoreleasepool {
        unsigned n=MIN(count-first,depth);
        CVPixelBufferRef output[depth]={NULL};
        id<MTLCommandBuffer> work[depth]={nil};
        for(unsigned i=0;i<n;i++) @autoreleasepool {
            unsigned frame=first+i;
            CVPixelBufferRef input=NULL;
            CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL,src,&input)==kCVReturnSuccess);
            CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL,dst,&output[i])==kCVReturnSuccess);
            CHECK(CVPixelBufferLockBaseAddress(input,0)==kCVReturnSuccess);
            for(unsigned p=0;p<2;p++){
                uint8_t *data=CVPixelBufferGetBaseAddressOfPlane(input,p);
                size_t pitchCV=CVPixelBufferGetBytesPerRowOfPlane(input,p);
                CHECK(data && pitchCV>=w);
                for(unsigned y=0;y<(h>>p);y++)for(unsigned x=0;x<w;x++){
                    unsigned k=p?Y+((x&1)^((frame>>1)&1))*UV+(y%32)*32+(x%64)/2:(y%64)*64+(x%64);
                    data[y*pitchCV+x]=i420[k]^(p?(frame&31):(frame&63));
                }
            }
            CHECK(CVPixelBufferUnlockBaseAddress(input,0)==kCVReturnSuccess);
            work[i]=[queue commandBuffer];
            CHECK(work[i]);
            if(!frame) {
                printf("CV %ux%u row=%zu/%zu/%zu\n",w,h,CVPixelBufferGetBytesPerRowOfPlane(input,0),
                    CVPixelBufferGetBytesPerRowOfPlane(input,1),CVPixelBufferGetBytesPerRow(output[i]));
                CHECK(HKEncodeVideoPixelBuffers(work[i],pipeline,cache,input,input)==kCVReturnInvalidArgument);
                CVBufferSetAttachment(input,kCVImageBufferYCbCrMatrixKey,kCVImageBufferYCbCrMatrix_SMPTE_240M_1995,kCVAttachmentMode_ShouldPropagate);
                CHECK(HKEncodeVideoPixelBuffers(work[i],pipeline,cache,input,output[i])==kCVReturnUnsupported);
            }
            CVBufferSetAttachment(input,kCVImageBufferYCbCrMatrixKey,(frame&1)?kCVImageBufferYCbCrMatrix_ITU_R_709_2:kCVImageBufferYCbCrMatrix_ITU_R_601_4,kCVAttachmentMode_ShouldPropagate);
            CVReturn rc=HKEncodeVideoPixelBuffers(work[i],pipeline,cache,input,output[i]);
            if(rc)printf("CV encode returned %d\n",rc);
            CHECK(rc==kCVReturnSuccess);
            [work[i] commit];
            CVPixelBufferRelease(input);
        }
        CVMetalTextureCacheFlush(cache,0);
        for(unsigned i=0;i<n;i++) {
            unsigned frame=first+i;
            [work[i] waitUntilCompleted];
            CHECK(work[i].status==MTLCommandBufferStatusCompleted && !work[i].error);
            CHECK(CVPixelBufferLockBaseAddress(output[i],kCVPixelBufferLock_ReadOnly)==kCVReturnSuccess);
            const uint8_t *data=CVPixelBufferGetBaseAddress(output[i]);
            size_t stride=CVPixelBufferGetBytesPerRow(output[i]);
            CHECK(data && stride>=w*4);
            for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
                unsigned k=((y&63)/2)*32+(x&63)/2;
                double yy=i420[(y&63)*64+(x&63)]^(frame&63);
                double cb=(int)(i420[Y+k+((frame>>1)&1)*UV]^(frame&31))-128;
                double cr=(int)(i420[Y+k+(((frame>>1)&1)^1)*UV]^(frame&31))-128;
                if(!full){yy=(yy-16)*255/219;cb*=255.0/224;cr*=255.0/224;}
                double kr=(frame&1)?.2126:.299, kb=(frame&1)?.0722:.114;
                double b=yy+2*(1-kb)*cb, r=yy+2*(1-kr)*cr;
                double g=(yy-kr*r-kb*b)/(1-kr-kb);
                int ref[]={clip((int)(b+.5)),clip((int)(g+.5)),clip((int)(r+.5)),255};
                for(unsigned c=0;c<4;c++){
                    unsigned diff=abs(data[y*stride+4*x+c]-ref[c]);
                    if(diff>maxError)maxError=diff;
                    if(diff>1){
                        printf("CV mismatch frame=%u x=%u y=%u chan=%u got=%u expected=%d\n",
                            frame,x,y,c,data[y*stride+4*x+c],ref[c]);
                        return 1;
                    }
                }
            }
            CHECK(CVPixelBufferUnlockBaseAddress(output[i],kCVPixelBufferLock_ReadOnly)==kCVReturnSuccess);
            CVPixelBufferRelease(output[i]);
        }
    }
    CFRelease(cache);
    CVPixelBufferPoolRelease(src);
    CVPixelBufferPoolRelease(dst);
    printf("PASS CV %s %ux%u frames=%u depth=%u maxError=%u\n",full?"420f":"420v",w,h,count,depth,maxError);
    return 0;
}

// Actual stock decoder output, before Android's format conversion.
// With no dimensions use the embedded 112-byte AU fixture. Other inputs
// arrive as /tmp/test.m21s and the matching visible /tmp/test.i420.
static int checkM21S(id<MTLDevice> d,id<MTLCommandQueue> q,id<MTLComputePipelineState> rgb,
                     unsigned count,int argc,char **argv) {
    CHECK(argc==2 || argc==3 || argc==7);
    BOOL external=argc==7;
    BOOL compressed= (argc>1 && !strcmp(argv[1],"m2cs"));
    CHECK(!compressed || external);
    unsigned w=external?atoi(argv[3]):64,h=external?atoi(argv[4]):64;
    CHECK(w && h && w<=4096 && h<=4096 && !((w|h)&1));
    HKVideoLayout layout={HKVideoM21S,external?(unsigned)atoi(argv[5]):64,external?(unsigned)atoi(argv[6]):64};
    NSData *raw=[NSData dataWithContentsOfFile:compressed?@"/tmp/test.m2cs":external?@"/tmp/test.m21s":@"/redwood/share/mt6895-64.m21s"];
    NSData *ref=[NSData dataWithContentsOfFile:external?@"/tmp/test.i420":@"/redwood/share/mt6895-64.i420"];
    CHECK(ref.length==w*h*3/2 && raw.length);
    if(compressed) {
        CHECK(layout.pitch==1920 && layout.rows==1088 && raw.length==HKM2CSBytes);
    } else {
        CHECK(raw.length==(uint64_t)layout.pitch*layout.rows*3/2);
    }
    const char *fmt=compressed?"M2CS":"M21S";
    printf("%s %ux%u storage=%ux%u bytes=%lu\n",fmt,w,h,layout.pitch,layout.rows,(unsigned long)raw.length);
    NSError *err=nil;
    id<MTLComputePipelineState> unpack=HKCreateM21SPipeline(d,&err);
    if(!unpack)printf("pipeline failed %s\n",err.description.UTF8String);
    CHECK(unpack);
    id<MTLBuffer> bs=[d newBufferWithLength:raw.length options:MTLResourceStorageModeShared];
    CHECK(bs && bs.contents);
    id<MTLBuffer> src=bs;
    uint64_t elapsed=0;
    if(compressed) {
        src=[d newBufferWithLength:HKM2CSTiledBytes options:MTLResourceStorageModeShared];
        CHECK(src.contents);
    }
    CVMetalTextureCacheRef cache=NULL;
    CHECK(CVMetalTextureCacheCreate(NULL,NULL,d,NULL,&cache)==kCVReturnSuccess && cache);
    CVPixelBufferPoolRef yp=videoPool(w,h,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CVPixelBufferPoolRef bp=videoPool(w,h,kCVPixelFormatType_32BGRA);
    CHECK(yp && bp);
    const uint8_t *reference=ref.bytes;
    unsigned maxError=0;
    for(unsigned f=0;f<count;f++) @autoreleasepool {
        CVPixelBufferRef nv=NULL,bgra=NULL;
        CHECK(!CVPixelBufferPoolCreatePixelBuffer(NULL,yp,&nv));
        CHECK(!CVPixelBufferPoolCreatePixelBuffer(NULL,bp,&bgra));
        // The first frame is unmodified. Vary the other frames to detect stale reads.
        uint8_t mask=compressed?0:f%16;
        uint8_t *input=bs.contents;
        const uint8_t *samples=raw.bytes;
        if(!mask)memcpy(input,samples,raw.length);
        else for(size_t k=0;k<raw.length;k++)input[k]=samples[k]^mask;
        id<MTLCommandBuffer> cb=[q commandBuffer];
        CHECK(cb);
        if(!f) {
            HKVideoLayout bad=layout;
            bad.fourcc=0x5343324d; // M2CS uses a different decoder output layout.
            CHECK(HKEncodeM21SToNV12(cb,unpack,cache,bs,bad,nv)==kCVReturnUnsupported);
            bad=layout; bad.pitch--;
            CHECK(HKEncodeM21SToNV12(cb,unpack,cache,bs,bad,nv)==kCVReturnInvalidArgument);
            bad=layout; bad.rows+=32;
            CHECK(HKEncodeM21SToNV12(cb,unpack,cache,bs,bad,nv)==kCVReturnInvalidArgument);
            bad.pitch=0xfffffff0u; bad.rows=0xffffffe0u;
            CHECK(HKEncodeM21SToNV12(cb,unpack,cache,bs,bad,nv)==kCVReturnInvalidArgument);
            CHECK(HKEncodeM21SToNV12(cb,unpack,cache,bs,layout,bgra)==kCVReturnInvalidArgument);
        }
        if(compressed) {
            memset(src.contents,0xa5,src.length);
            uint64_t start=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
            CHECK(!HKExpandM2CS(bs.contents,bs.length,layout.pitch,layout.rows,src.contents,src.length));
            elapsed+=clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)-start;
        }
        CVReturn rc=HKEncodeM21SToNV12(cb,unpack,cache,src,layout,nv);
        if(rc)printf("detile rc=%d\n",rc);
        CHECK(rc==kCVReturnSuccess);
        CHECK(HKEncodeVideoPixelBuffers(cb,rgb,cache,nv,bgra)==kCVReturnSuccess);
        [cb commit];
        CVMetalTextureCacheFlush(cache,0);
        [cb waitUntilCompleted];
        if(cb.error)printf("CB error %s\n",cb.error.description.UTF8String);
        CHECK(cb.status==MTLCommandBufferStatusCompleted && !cb.error);
        CHECK(!CVPixelBufferLockBaseAddress(nv,kCVPixelBufferLock_ReadOnly));
        CHECK(!CVPixelBufferLockBaseAddress(bgra,kCVPixelBufferLock_ReadOnly));
        const uint8_t *b=CVPixelBufferGetBaseAddress(bgra);
        const uint8_t *luma=CVPixelBufferGetBaseAddressOfPlane(nv,0);
        const uint8_t *chroma=CVPixelBufferGetBaseAddressOfPlane(nv,1);
        size_t stride=CVPixelBufferGetBytesPerRow(bgra),yr=CVPixelBufferGetBytesPerRowOfPlane(nv,0);
        size_t cr=CVPixelBufferGetBytesPerRowOfPlane(nv,1);
        CHECK(luma && chroma && b && yr>=w && cr>=w && stride>=4*w);
        unsigned badY=0,badUV=0,badRGB=0;
        for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++){
            unsigned k=y/2*(w/2)+x/2;
            int yy=reference[y*w+x]^mask;
            int u=reference[w*h+k]^mask,v=reference[w*h*5/4+k]^mask;
            badY+=luma[y*yr+x]!=yy;
            if(!(y&1))badUV+=chroma[(y/2)*cr+x]!=((x&1)?v:u);
            int l=298*(yy-16);
            u-=128; v-=128;
            int pix[]={clip((l+516*u+128)>>8),clip((l-100*u-208*v+128)>>8),clip((l+409*v+128)>>8),255};
            for(unsigned c=0;c<4;c++){
                unsigned e=abs(b[y*stride+4*x+c]-pix[c]);
                if(e>maxError)maxError=e;
                badRGB+=e>1;
            }
        }
        if(!f || badY || badUV || badRGB)
            printf("frame=%u mismatches Y=%u UV=%u BGRA=%u first=%u,%u,%u\n",f,badY,badUV,badRGB,luma[0],chroma[0],chroma[1]);
        CHECK(!CVPixelBufferUnlockBaseAddress(bgra,kCVPixelBufferLock_ReadOnly));
        CHECK(!CVPixelBufferUnlockBaseAddress(nv,kCVPixelBufferLock_ReadOnly));
        CVPixelBufferRelease(nv);
        CVPixelBufferRelease(bgra);
        CHECK(!badY && !badUV && !badRGB);
    }
    if(compressed) {
        // The first subblock cannot fit into the 16 bytes declared in its footer.
        memset(bs.contents,0xff,16);
        ((uint8_t *)bs.contents)[15]=0x1f;
        ((uint8_t *)bs.contents)[HKM2CSTiledBytes]=0;
        CHECK(HKExpandM2CS(bs.contents,bs.length,1920,1088,src.contents,src.length)==-2);
        CHECK(HKExpandM2CS(bs.contents,bs.length-1,1920,1088,src.contents,src.length)==-1);
        CHECK(HKExpandM2CS(bs.contents,bs.length,1920,1088,bs.contents,bs.length)==-1);
        printf("M2CS CPU expansion mean=%llu us, Metal detile + RGB\n",(unsigned long long)(elapsed/count/1000));
        puts("M2CS truncated subblock detected");
    }
    CVPixelBufferPoolRelease(yp);
    CVPixelBufferPoolRelease(bp);
    CFRelease(cache);
    printf("PASS %s %ux%u frames=%u maxBGRAError=%u\n",fmt,w,h,count,maxError);
    return 0;
}

#include "metal_vt.inc"

/* ------------------------------------------------------------------ live VCP + HDR10 + M2CS */

static uint32_t hk_crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    static uint32_t tbl[256];
    static int init = 0;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
            tbl[i] = c;
        }
        init = 1;
    }
    crc = ~crc;
    for (size_t i = 0; i < len; i++) crc = tbl[(crc ^ buf[i]) & 0xffu] ^ (crc >> 8);
    return ~crc;
}

static int readVcpFb(unsigned idx, uint8_t *dst, size_t expected) {
    char cmd[32];
    int ncmd = snprintf(cmd, sizeof(cmd), "read-fb%u", idx);
    int wfd = open("/dev/hakios-vcp", O_WRONLY);
    if (wfd < 0) { perror("open /dev/hakios-vcp write"); return -1; }
    ssize_t wn = write(wfd, cmd, (size_t)ncmd);
    close(wfd);
    if (wn != ncmd) { printf("readVcpFb: write '%s' failed (%zd)\n", cmd, wn); return -1; }
    int rfd = open("/dev/hakios-vcp", O_RDONLY);
    if (rfd < 0) { perror("open /dev/hakios-vcp read"); return -1; }
    size_t got = 0;
    while (got < expected) {
        ssize_t r = read(rfd, dst + got, expected - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(rfd);
    if (got != expected) {
        printf("readVcpFb: fb%u short read got=%zu expected=%zu\n", idx, got, expected);
        return -1;
    }
    return 0;
}

struct hk_show_req {
    uint64_t pixels;
    uint32_t width;
    uint32_t height;
    uint32_t rowBytes;
    uint32_t pad;
};

static int presentBGRA(const uint8_t *src, uint32_t srcW, uint32_t srcH, size_t srcStride,
                       unsigned holdMs, const char *tag) {
    uint32_t dstW = srcW > 1080u ? 1080u : srcW;
    uint32_t dstH = (uint32_t)(((uint64_t)dstW * srcH + srcW / 2u) / srcW);
    if (dstH > 2460u) dstH = 2460u;
    uint32_t rowBytes = dstW * 4u;
    uint8_t *scaled = malloc((size_t)rowBytes * dstH);
    if (!scaled) return -1;
    for (uint32_t y = 0; y < dstH; y++) {
        uint32_t sy = (uint32_t)(((uint64_t)y * srcH) / dstH);
        const uint8_t *srow = src + (size_t)sy * srcStride;
        uint8_t *drow = scaled + (size_t)y * rowBytes;
        for (uint32_t x = 0; x < dstW; x++) {
            uint32_t sx = (uint32_t)(((uint64_t)x * srcW) / dstW);
            memcpy(drow + (size_t)x * 4u, srow + (size_t)sx * 4u, 4u);
        }
    }
    io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("HakiosMali610"));
    if (!svc) {
        printf("%s: present FAIL: HakiosMali610 not found\n", tag);
        free(scaled);
        return -1;
    }
    io_connect_t conn = 0;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        printf("%s: present FAIL: IOServiceOpen kr=%#x\n", tag, (unsigned)kr);
        free(scaled);
        return -1;
    }
    struct hk_show_req req = {
        .pixels = (uint64_t)(uintptr_t)scaled,
        .width = dstW,
        .height = dstH,
        .rowBytes = rowBytes,
        .pad = 0,
    };
    unsigned flips = holdMs >= 50u ? (holdMs / 50u) : 1u;
    for (unsigned i = 0; i < flips; i++) {
        kr = IOConnectCallStructMethod(conn, 0x7fu, &req, sizeof(req), NULL, NULL);
        if (kr != KERN_SUCCESS) {
            printf("%s: present FAIL: kHakiosShow(0x7f) flip=%u kr=%#x\n", tag, i, (unsigned)kr);
            IOServiceClose(conn);
            free(scaled);
            return -1;
        }
        if (i + 1u < flips) usleep(50000);
    }
    IOServiceClose(conn);
    free(scaled);
    printf("%s: present PASS %ux%u (from %ux%u) via kHakiosShow(0x7f) (%u flips, %u ms)\n",
           tag, dstW, dstH, srcW, srcH, flips, holdMs);
    return 0;
}

static float hk_f16_to_f32(uint16_t h) {
    uint32_t s = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t e = (h >> 10) & 0x1fu;
    uint32_t m = h & 0x3ffu;
    uint32_t f;
    if (e == 0u) {
        if (m == 0u) {
            f = s;
        } else {
            e = 127u - 14u;
            while ((m & 0x400u) == 0u) { m <<= 1; e--; }
            m &= 0x3ffu;
            f = s | (e << 23) | (m << 13);
        }
    } else if (e == 31u) {
        f = s | 0x7f800000u | (m << 13);
    } else {
        f = s | ((e + (127u - 15u)) << 23) | (m << 13);
    }
    float out;
    memcpy(&out, &f, sizeof(out));
    return out;
}

static double cpu_safe_pow(double x, double y) { return (x <= 0.0) ? 0.0 : pow(x, y); }
static double cpu_clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double cpu_pq_eotf(double e) {
    double ep = cpu_safe_pow(cpu_clamp(e, 0.0, 1.0), 1.0 / 78.84375);
    double num = ep > 0.8359375 ? (ep - 0.8359375) : 0.0;
    double den = 18.8515625 - 18.6875 * ep;
    if (den < 1e-6) den = 1e-6;
    return 10000.0 * cpu_safe_pow(num / den, 1.0 / 0.1593017578125);
}
static double cpu_pq_oetf(double nits) {
    double ym = cpu_safe_pow(cpu_clamp(nits / 10000.0, 0.0, 1.0), 0.1593017578125);
    return cpu_safe_pow((0.8359375 + 18.8515625 * ym) / (1.0 + 18.6875 * ym), 78.84375);
}
static double cpu_bt2390(double lin_nits, double src_max, double dst_max) {
    if (src_max <= dst_max) return lin_nits < dst_max ? lin_nits : dst_max;
    double max_e = cpu_pq_oetf(src_max);
    if (max_e < 1e-4) max_e = 1e-4;
    double dst_e = cpu_pq_oetf(dst_max) / max_e;
    double e1 = cpu_clamp(cpu_pq_oetf(lin_nits) / max_e, 0.0, 1.0);
    double ks = 1.5 * dst_e - 0.5;
    double m = e1;
    if (e1 >= ks && ks < 1.0) {
        double den = (1.0 - ks) > 1e-5 ? (1.0 - ks) : 1e-5;
        double t = cpu_clamp((e1 - ks) / den, 0.0, 1.0);
        double t2 = t * t, t3 = t2 * t;
        m = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) +
            (-2.0 * t3 + 3.0 * t2) * dst_e;
    }
    return cpu_pq_eotf(m * max_e);
}
static double cpu_p3_oetf(double c) {
    c = cpu_clamp(c, 0.0, 1.0);
    return (c <= 0.0031308) ? (12.92 * c) : (1.055 * cpu_safe_pow(c, 1.0 / 2.4) - 0.055);
}

static int checkHDR10VCP(id<MTLDevice> d, id<MTLCommandQueue> q, BOOL doPresent) {
    static const uint32_t goldenP010[4] = { 0xc2b4b15cu, 0xcc1f095cu, 0xb1756893u, 0xb595c689u };
    const unsigned picW = 1280, picH = 720, bufW = 1280, bufH = 768;
    const size_t rawBytes = ((size_t)bufW * bufH * 15u) / 8u; /* 1,843,200 B */
    NSError *err = nil;
    id<MTLComputePipelineState> mtstPipe = HKCreateMTSTPipeline(d, &err);
    if (!mtstPipe) { printf("HKCreateMTSTPipeline FAIL: %s\n", err.description.UTF8String); return 1; }
    id<MTLComputePipelineState> hdrPipe = HKCreateHDR10Pipeline(d, &err);
    if (!hdrPipe) { printf("HKCreateHDR10Pipeline FAIL: %s\n", err.description.UTF8String); return 1; }
    id<MTLBuffer> rawBuf = [d newBufferWithLength:rawBytes options:MTLResourceStorageModeShared];
    CHECK(rawBuf && rawBuf.contents);
    CVMetalTextureCacheRef cache = NULL;
    CHECK(CVMetalTextureCacheCreate(NULL, NULL, d, NULL, &cache) == kCVReturnSuccess && cache);
    CVPixelBufferPoolRef p010Pool = videoPool(picW, picH, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange);
    CVPixelBufferPoolRef bgraPool = videoPool(picW, picH, kCVPixelFormatType_32BGRA);
    CVPixelBufferPoolRef edrPool  = videoPool(picW, picH, kCVPixelFormatType_64RGBAHalf);
    CHECK(p010Pool && bgraPool && edrPool);

    const HKVideoLayout layout = { HKVideoMTST, bufW, bufH };
    const HKHDR10Params hdrParams = {
        .max_content_nits = 4000.0f,
        .panel_peak_nits = 650.0f,
        .sdr_ref_nits = 320.0f,
        .full_range = 0u,
        .output_edr_linear = 0u,
    };

    unsigned maxBGRAErr = 0;
    double maxEDRErr = 0.0, peakEDR = 0.0;
    uint64_t totalGpuNs = 0;
    for (unsigned f = 0; f < 4; f++) @autoreleasepool {
        CHECK(readVcpFb(f, rawBuf.contents, rawBytes) == 0);
        CVPixelBufferRef p010 = NULL, bgra = NULL, edr = NULL;
        CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, p010Pool, &p010) == kCVReturnSuccess);
        CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, bgraPool, &bgra) == kCVReturnSuccess);
        CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, edrPool, &edr) == kCVReturnSuccess);

        id<MTLCommandBuffer> cb = [q commandBuffer];
        CHECK(cb);
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        CVReturn rc = HKEncodeMTSTToP010(cb, mtstPipe, cache, rawBuf, layout, p010);
        if (rc) { printf("HKEncodeMTSTToP010 rc=%d\n", rc); return 1; }
        rc = HKEncodeHDR10P010ToP3(cb, hdrPipe, cache, p010, bgra, &hdrParams);
        if (rc) { printf("HKEncodeHDR10P010ToP3(BGRA) rc=%d\n", rc); return 1; }
        rc = HKEncodeHDR10P010ToP3(cb, hdrPipe, cache, p010, edr, &hdrParams);
        if (rc) { printf("HKEncodeHDR10P010ToP3(EDR) rc=%d\n", rc); return 1; }
        [cb commit];
        CVMetalTextureCacheFlush(cache, 0);
        [cb waitUntilCompleted];
        totalGpuNs += clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - t0;
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            printf("HDR10 CB error status=%lu %s\n", (unsigned long)cb.status,
                   cb.error ? cb.error.description.UTF8String : "none");
            return 1;
        }

        CHECK(CVPixelBufferLockBaseAddress(p010, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferLockBaseAddress(bgra, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferLockBaseAddress(edr,  kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        const uint8_t *yBase  = CVPixelBufferGetBaseAddressOfPlane(p010, 0);
        const uint8_t *uvBase = CVPixelBufferGetBaseAddressOfPlane(p010, 1);
        size_t yStride  = CVPixelBufferGetBytesPerRowOfPlane(p010, 0);
        size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(p010, 1);
        const uint8_t *bBase  = CVPixelBufferGetBaseAddress(bgra);
        size_t bStride  = CVPixelBufferGetBytesPerRow(bgra);
        const uint8_t *eBase  = CVPixelBufferGetBaseAddress(edr);
        size_t eStride  = CVPixelBufferGetBytesPerRow(edr);
        CHECK(yBase && uvBase && bBase && eBase);

        uint32_t crc = 0;
        for (unsigned y = 0; y < picH; y++)
            crc = hk_crc32_update(crc, yBase + (size_t)y * yStride, (size_t)picW * 2u);
        for (unsigned y = 0; y < picH / 2; y++)
            crc = hk_crc32_update(crc, uvBase + (size_t)y * uvStride, (size_t)picW * 2u);

        unsigned badBGRA = 0, badEDR = 0, nanEDR = 0;
        unsigned fMaxBGRA = 0;
        double fMaxEDR = 0.0, fMaxEDRRel = 0.0, fPeakEDR = 0.0;
        for (unsigned y = 0; y < picH; y++) {
            const uint16_t *yRow  = (const uint16_t *)(yBase  + (size_t)y * yStride);
            const uint16_t *uvRow = (const uint16_t *)(uvBase + (size_t)(y >> 1) * uvStride);
            const uint8_t  *bRow  = bBase + (size_t)y * bStride;
            const uint16_t *eRow  = (const uint16_t *)(eBase + (size_t)y * eStride);
            for (unsigned x = 0; x < picW; x++) {
                double yy = (((double)yRow[x] / 65535.0) - (4096.0 / 65535.0)) * (65535.0 / 56064.0);
                double cb = (((double)uvRow[(x & ~1u)] / 65535.0) - (32768.0 / 65535.0)) * (65535.0 / 57344.0);
                double cr = (((double)uvRow[(x & ~1u) + 1u] / 65535.0) - (32768.0 / 65535.0)) * (65535.0 / 57344.0);
                double pr = cpu_clamp(yy + 1.47460 * cr, 0.0, 1.0);
                double pg = cpu_clamp(yy - 0.16455 * cb - 0.57135 * cr, 0.0, 1.0);
                double pb = cpu_clamp(yy + 1.88140 * cb, 0.0, 1.0);
                double lr = cpu_pq_eotf(pr), lg = cpu_pq_eotf(pg), lb = cpu_pq_eotf(pb);
                double lum = 0.2627 * lr + 0.6780 * lg + 0.0593 * lb;
                if (lum < 1e-4) lum = 1e-4;
                double mapped = cpu_bt2390(lum, 4000.0, 650.0);
                double sc = mapped / lum;
                double mr = lr * sc, mg = lg * sc, mb = lb * sc;
                double p3r =  1.34357825 * mr - 0.28217967 * mg - 0.06139858 * mb;
                double p3g = -0.06529745 * mr + 1.07578792 * mg - 0.01049046 * mb;
                double p3b =  0.00282179 * mr - 0.01959849 * mg + 1.01677671 * mb;
                if (p3r < 0.0) p3r = 0.0;
                if (p3g < 0.0) p3g = 0.0;
                if (p3b < 0.0) p3b = 0.0;
                int refBGRA[4] = {
                    clip((int)llround(cpu_p3_oetf(p3b / 650.0) * 255.0)),
                    clip((int)llround(cpu_p3_oetf(p3g / 650.0) * 255.0)),
                    clip((int)llround(cpu_p3_oetf(p3r / 650.0) * 255.0)),
                    255
                };
                for (unsigned c = 0; c < 4; c++) {
                    unsigned e = (unsigned)abs((int)bRow[4 * x + c] - refBGRA[c]);
                    if (e > fMaxBGRA) fMaxBGRA = e;
                    if (e > 2u) badBGRA++;
                }
                double refEDR[4] = { p3r / 320.0, p3g / 320.0, p3b / 320.0, 1.0 };
                for (unsigned c = 0; c < 4; c++) {
                    float got = hk_f16_to_f32(eRow[4 * x + c]);
                    if (!isfinite(got)) { nanEDR++; continue; }
                    if (c < 3 && (double)got > fPeakEDR) fPeakEDR = (double)got;
                    double de = fabs((double)got - refEDR[c]);
                    double rel = de / fmax(1.0, fabs(refEDR[c]));
                    if (de > fMaxEDR) fMaxEDR = de;
                    if (rel > fMaxEDRRel) fMaxEDRRel = rel;
                    if (de > fmax(0.005, 0.003 * fabs(refEDR[c]))) badEDR++;
                }
            }
        }
        if (fMaxBGRA > maxBGRAErr) maxBGRAErr = fMaxBGRA;
        if (fMaxEDR > maxEDRErr) maxEDRErr = fMaxEDR;
        if (fPeakEDR > peakEDR) peakEDR = fPeakEDR;
        printf("HDR10 frame=%u p010_crc=0x%08x (want 0x%08x) maxBGRAErr=%u badBGRA=%u maxEDRErr=%.4f(rel=%.4f) peakEDR=%.3f badEDR=%u nan=%u\n",
               f, crc, goldenP010[f], fMaxBGRA, badBGRA, fMaxEDR, fMaxEDRRel, fPeakEDR, badEDR, nanEDR);
        if (doPresent) {
            CHECK(presentBGRA(bBase, picW, picH, bStride, 400u, "hdr10-vcp") == 0);
        }
        CHECK(CVPixelBufferUnlockBaseAddress(edr,  kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferUnlockBaseAddress(bgra, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferUnlockBaseAddress(p010, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CVPixelBufferRelease(edr);
        CVPixelBufferRelease(bgra);
        CVPixelBufferRelease(p010);
        CHECK(crc == goldenP010[f] && badBGRA == 0 && badEDR == 0 && nanEDR == 0);
    }
    CVPixelBufferPoolRelease(edrPool);
    CVPixelBufferPoolRelease(bgraPool);
    CVPixelBufferPoolRelease(p010Pool);
    CFRelease(cache);
    printf("PASS HDR10-VCP 1280x720 4/4 MTST->P010->P3+EDR meanGpu=%.2fms maxBGRAErr=%u maxEDRErr=%.4f peakEDR=%.3fx\n",
           (double)totalGpuNs / 4.0 / 1e6, maxBGRAErr, maxEDRErr, peakEDR);
    return 0;
}

static int checkM2CSVCP(id<MTLDevice> d, id<MTLCommandQueue> q, id<MTLComputePipelineState> rgb, BOOL doPresent) {
    static const uint32_t goldenI420[4] = { 0xcfcc130eu, 0x2608b214u, 0x4532b37fu, 0x61f9ed87u };
    const unsigned picW = 1920, picH = 1080, bufW = 1920, bufH = 1088;
    NSError *err = nil;
    id<MTLComputePipelineState> m2csPipe = HKCreateM2CSPipeline(d, &err);
    if (!m2csPipe) { printf("HKCreateM2CSPipeline FAIL: %s\n", err.description.UTF8String); return 1; }
    id<MTLComputePipelineState> m21sPipe = HKCreateM21SPipeline(d, &err);
    if (!m21sPipe) { printf("HKCreateM21SPipeline FAIL: %s\n", err.description.UTF8String); return 1; }
    id<MTLBuffer> rawBuf   = [d newBufferWithLength:HKM2CSBytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> tiledBuf = [d newBufferWithLength:HKM2CSTiledBytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> errBuf   = [d newBufferWithLength:HKM2CSBlocks * sizeof(uint32_t) options:MTLResourceStorageModeShared];
    CHECK(rawBuf && tiledBuf && errBuf && rawBuf.contents && tiledBuf.contents && errBuf.contents);
    CVMetalTextureCacheRef cache = NULL;
    CHECK(CVMetalTextureCacheCreate(NULL, NULL, d, NULL, &cache) == kCVReturnSuccess && cache);
    CVPixelBufferPoolRef nv12Pool = videoPool(picW, picH, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    CVPixelBufferPoolRef bgraPool = videoPool(picW, picH, kCVPixelFormatType_32BGRA);
    CHECK(nv12Pool && bgraPool);

    const HKVideoLayout m2csLayout = { HKVideoM2CS, bufW, bufH };
    const HKVideoLayout m21sLayout = { HKVideoM21S, bufW, bufH };
    uint8_t *uPlane = malloc((size_t)(picW / 2) * (picH / 2));
    uint8_t *vPlane = malloc((size_t)(picW / 2) * (picH / 2));
    CHECK(uPlane && vPlane);

    unsigned maxBGRAErr = 0;
    uint64_t totalGpuNs = 0;
    for (unsigned f = 0; f < 4; f++) @autoreleasepool {
        CHECK(readVcpFb(f, rawBuf.contents, HKM2CSBytes) == 0);
        memset(errBuf.contents, 0xff, HKM2CSBlocks * sizeof(uint32_t));
        CVPixelBufferRef nv12 = NULL, bgra = NULL;
        CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, nv12Pool, &nv12) == kCVReturnSuccess);
        CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, bgraPool, &bgra) == kCVReturnSuccess);
        CVBufferSetAttachment(nv12, kCVImageBufferYCbCrMatrixKey,
                              kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);

        id<MTLCommandBuffer> cb = [q commandBuffer];
        CHECK(cb);
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        CVReturn rc = HKEncodeM2CSToM21S(cb, m2csPipe, rawBuf, m2csLayout, tiledBuf, errBuf);
        if (rc) { printf("HKEncodeM2CSToM21S rc=%d\n", rc); return 1; }
        rc = HKEncodeM21SToNV12(cb, m21sPipe, cache, tiledBuf, m21sLayout, nv12);
        if (rc) { printf("HKEncodeM21SToNV12 rc=%d\n", rc); return 1; }
        rc = HKEncodeVideoPixelBuffers(cb, rgb, cache, nv12, bgra);
        if (rc) { printf("HKEncodeVideoPixelBuffers rc=%d\n", rc); return 1; }
        [cb commit];
        CVMetalTextureCacheFlush(cache, 0);
        [cb waitUntilCompleted];
        totalGpuNs += clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - t0;
        if (cb.status != MTLCommandBufferStatusCompleted || cb.error) {
            printf("M2CS-VCP CB error status=%lu %s\n", (unsigned long)cb.status,
                   cb.error ? cb.error.description.UTF8String : "none");
            return 1;
        }
        const uint32_t *blkErr = (const uint32_t *)errBuf.contents;
        unsigned m2csErrs = 0;
        for (unsigned i = 0; i < HKM2CSBlocks; i++) if (blkErr[i] != 0u) m2csErrs++;

        CHECK(CVPixelBufferLockBaseAddress(nv12, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferLockBaseAddress(bgra, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        const uint8_t *yBase  = CVPixelBufferGetBaseAddressOfPlane(nv12, 0);
        const uint8_t *uvBase = CVPixelBufferGetBaseAddressOfPlane(nv12, 1);
        size_t yStride  = CVPixelBufferGetBytesPerRowOfPlane(nv12, 0);
        size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(nv12, 1);
        const uint8_t *bBase  = CVPixelBufferGetBaseAddress(bgra);
        size_t bStride  = CVPixelBufferGetBytesPerRow(bgra);
        CHECK(yBase && uvBase && bBase);

        uint32_t crc = 0;
        for (unsigned y = 0; y < picH; y++)
            crc = hk_crc32_update(crc, yBase + (size_t)y * yStride, picW);
        for (unsigned y = 0; y < picH / 2; y++) {
            const uint8_t *uv = uvBase + (size_t)y * uvStride;
            uint8_t *ur = uPlane + (size_t)y * (picW / 2);
            uint8_t *vr = vPlane + (size_t)y * (picW / 2);
            for (unsigned x = 0; x < picW / 2; x++) { ur[x] = uv[2 * x]; vr[x] = uv[2 * x + 1]; }
        }
        crc = hk_crc32_update(crc, uPlane, (size_t)(picW / 2) * (picH / 2));
        crc = hk_crc32_update(crc, vPlane, (size_t)(picW / 2) * (picH / 2));

        unsigned badBGRA = 0, fMaxBGRA = 0;
        for (unsigned y = 0; y < picH; y++) {
            const uint8_t *yRow  = yBase  + (size_t)y * yStride;
            const uint8_t *uvRow = uvBase + (size_t)(y >> 1) * uvStride;
            const uint8_t *bRow  = bBase  + (size_t)y * bStride;
            for (unsigned x = 0; x < picW; x++) {
                double yy = ((double)yRow[x] - 16.0) * 255.0 / 219.0;
                double cb = ((double)uvRow[(x & ~1u)] - 128.0) * 255.0 / 224.0;
                double cr = ((double)uvRow[(x & ~1u) + 1u] - 128.0) * 255.0 / 224.0;
                double b = yy + 2.0 * (1.0 - 0.0722) * cb;
                double r = yy + 2.0 * (1.0 - 0.2126) * cr;
                double g = (yy - 0.2126 * r - 0.0722 * b) / (1.0 - 0.2126 - 0.0722);
                int ref[4] = { clip((int)(b + 0.5)), clip((int)(g + 0.5)), clip((int)(r + 0.5)), 255 };
                for (unsigned c = 0; c < 4; c++) {
                    unsigned e = (unsigned)abs((int)bRow[4 * x + c] - ref[c]);
                    if (e > fMaxBGRA) fMaxBGRA = e;
                    if (e > 1u) badBGRA++;
                }
            }
        }
        if (fMaxBGRA > maxBGRAErr) maxBGRAErr = fMaxBGRA;
        printf("M2CS-1080p frame=%u m2csErrs=%u i420_crc=0x%08x (want 0x%08x) maxBGRAErr=%u badBGRA=%u\n",
               f, m2csErrs, crc, goldenI420[f], fMaxBGRA, badBGRA);
        if (doPresent) {
            CHECK(presentBGRA(bBase, picW, picH, bStride, 400u, "m2cs-vcp") == 0);
        }
        CHECK(CVPixelBufferUnlockBaseAddress(bgra, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CHECK(CVPixelBufferUnlockBaseAddress(nv12, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
        CVPixelBufferRelease(bgra);
        CVPixelBufferRelease(nv12);
        CHECK(m2csErrs == 0 && crc == goldenI420[f] && badBGRA == 0);
    }
    free(uPlane);
    free(vPlane);
    CVPixelBufferPoolRelease(bgraPool);
    CVPixelBufferPoolRelease(nv12Pool);
    CFRelease(cache);
    printf("PASS M2CS-VCP 1920x1080 4/4 M2CS->M21S->NV12->BT709 meanGpu=%.2fms maxBGRAErr=%u\n",
           (double)totalGpuNs / 4.0 / 1e6, maxBGRAErr);
    return 0;
}

int main(int argc,char **argv) {
    setbuf(stdout,NULL);
    @autoreleasepool {
        CHECK(argc<=1 || strcmp(argv[1],"m2split"));
        BOOL hdr10vcp = argc>1 && !strcmp(argv[1],"hdr10-vcp");
        BOOL m2csvcp  = argc>1 && !strcmp(argv[1],"m2cs-vcp");
        BOOL cv=argc>1 && !strcmp(argv[1],"cv");
        BOOL tiled=argc>1 && (!strcmp(argv[1],"m21s") || !strcmp(argv[1],"m2cs"));
        BOOL vt=argc>1 && !strcmp(argv[1],"vt");
        BOOL ipb=argc>1 && !strcmp(argv[1],"ipb");
        BOOL compute=m2csvcp || ipb || vt || tiled || cv || (argc>1 && !strcmp(argv[1],"rgb"));
        if (hdr10vcp || m2csvcp) {
            BOOL doPresent = (argc > 2 && !strcmp(argv[2], "present"));
            id<MTLDevice> d = MTLCreateSystemDefaultDevice();
            CHECK(d);
            printf("system device=%s mode=%s present=%d\n", d.name.UTF8String, argv[1], doPresent);
            id<MTLCommandQueue> q = [d newCommandQueueWithMaxCommandBufferCount:4];
            CHECK(q);
            if (hdr10vcp) return checkHDR10VCP(d, q, doPresent);
            NSError *error = nil;
            id<MTLComputePipelineState> p = HKCreateNV12Pipeline(d, &error);
            if (!p) printf("pipeline failed %s\n", error.description.UTF8String);
            CHECK(p);
            return checkM2CSVCP(d, q, p, doPresent);
        }
        unsigned count=argc>2?(unsigned)strtoul(argv[2],NULL,10):4;
        CHECK(count && count<=1000);
        NSData *source=[NSData dataWithContentsOfFile:@"/redwood/share/mt6895-64.i420"];
        CHECK(source.length==Y+2*UV);
        id<MTLDevice> d=MTLCreateSystemDefaultDevice();
        CHECK(d);
        printf("system device=%s compute=%d\n",d.name.UTF8String,compute);
        id<MTLCommandQueue> q=[d newCommandQueueWithMaxCommandBufferCount:4];
        CHECK(q);
        NSError *error=nil;
        id<MTLComputePipelineState> p=compute?HKCreateNV12Pipeline(d,&error):nil;
        if(compute && !p)printf("pipeline failed %s\n",error.description.UTF8String);
        CHECK(!compute || p);
        if(ipb)return checkIPB(d,q,p);
        if(vt)return checkVT(d,q,p,source.bytes);
        if(tiled)return checkM21S(d,q,p,count,argc,argv);
        if(cv) {
            for(int full=0;full<2;full++) CHECK(!checkCV(d,q,p,64,64,count,source.bytes,full));
            for(int full=0;full<2;full++) CHECK(!checkCV(d,q,p,130,74,count,source.bytes,full));
            for(int full=0;full<2;full++) CHECK(!checkCV(d,q,p,640,360,count,source.bytes,full));
            return 0;
        }
        for(unsigned row=64;row<=128;row*=2) {
            IOSurfaceRef s=surfaceForVideo(row);
            CHECK(s);
            NSDictionary *desc=@{KEY(Width):@(W),KEY(Height):@(H),KEY(PixelFormat):@(0x42475241u),
                                 KEY(BytesPerElement):@4,KEY(BytesPerRow):@(W*4+64)};
            IOSurfaceRef target=IOSurfaceCreate((__bridge CFDictionaryRef)desc);
            CHECK(target);
            int result=checkVideo(d,q,p,s,target,source.bytes,row,count);
            CFRelease(target);
            CFRelease(s);
            if(result)return result;
        }
        printf("PASS %u frames NV12%s\n",count*2,compute?" + BGRA":"");
        return 0;
    }
}
