#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreVideo/CoreVideo.h>
#import <IOSurface/IOSurfaceRef.h>
#include "hakios_video_metal.h"
int main(){ @autoreleasepool {
  setvbuf(stdout,NULL,_IONBF,0);
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  printf("METAL: device=%s\n", dev ? dev.name.UTF8String : "(null)");
  if(!dev) return 2;
  NSError *e=nil;
  id<MTLComputePipelineState> pl = HKCreateM21SPipeline(dev,&e);
  printf("METAL: pipeline=%p err=%s\n", pl, e?e.localizedDescription.UTF8String:"none");
  if(!pl) return 3;
  CVPixelBufferRef pb=NULL;
  NSDictionary *attrs=@{(NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),(NSString*)kCVPixelBufferWidthKey:@(1280),(NSString*)kCVPixelBufferHeightKey:@(720),(NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{} };
  CVReturn r=CVPixelBufferCreate(kCFAllocatorDefault,1280,720,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,(__bridge CFDictionaryRef)attrs,&pb);
  printf("METAL: pb=%p r=%d surf=%p planes=%zu\n", pb, r, CVPixelBufferGetIOSurface(pb), CVPixelBufferGetPlaneCount(pb));
  if(r||!pb) return 4;
  CVMetalTextureCacheRef cache=NULL;
  r=CVMetalTextureCacheCreate(kCFAllocatorDefault,NULL,dev,NULL,&cache);
  printf("METAL: cache=%p r=%d\n", cache, r);
  id<MTLBuffer> raw=[dev newBufferWithLength:1413120UL options:MTLResourceStorageModeShared];
  NSDictionary *tattrs=@{(NSString*)kCVMetalTextureUsage:@(MTLTextureUsageShaderWrite|MTLTextureUsageShaderRead)};
  for(unsigned i=0;i<2;i++){ CVMetalTextureRef ref=NULL; CVReturn rr=CVMetalTextureCacheCreateTextureFromImage(NULL,cache,pb,(__bridge CFDictionaryRef)tattrs,i?MTLPixelFormatRG8Unorm:MTLPixelFormatR8Unorm,1280>>i,720>>i,i,&ref); id<MTLTexture> t=ref?CVMetalTextureGetTexture(ref):nil; printf("METAL: tex%d rr=%d ref=%p t=%p usage=%lu plane=%lu ios=%p\n", i,rr,ref,t,(unsigned long)t.usage,(unsigned long)t.iosurfacePlane,(void*)t.iosurface); if(ref) CFRelease(ref); }
  id<MTLCommandQueue> q=[dev newCommandQueue];
  id<MTLCommandBuffer> cb=[q commandBuffer];
  HKVideoLayout lay={0x5331324d,1280,736};
  r=HKEncodeM21SToNV12(cb,pl,cache,raw,lay,pb);
  printf("METAL: enc r=%d\n", r);
  [cb commit]; [cb waitUntilCompleted];
  printf("METAL: cb status=%ld err=%s\n", (long)cb.status, cb.error?cb.error.localizedDescription.UTF8String:"none");
  return 0;
}}
