// Android xaga, single non-secure H.264 access unit through the stock V4L2 node.
// Only read buffers allocated by this process, after DQBUF and DMA_BUF_SYNC_START.
#include <linux/videodev2.h>
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <poll.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s (%s)\n",__LINE__,#x,strerror(errno)); exit(1); } } while (0)
#define CALL(name,ptr) CHECK(ioctl(device,VIDIOC_##name,ptr)==0)
enum { IN=V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, OUT=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, MAXFB=32, BS=0x201000 };
static const uint32_t m21s=v4l2_fourcc('M','2','1','S');
static int device,heap;
struct mem { int fd; unsigned len; uint8_t *data; };
static void sync_mem(struct mem m,unsigned flags) {
    struct dma_buf_sync s={.flags=flags};
    CHECK(ioctl(m.fd,DMA_BUF_IOCTL_SYNC,&s)==0);
}
static struct mem alloc_mem(unsigned n) {
    struct dma_heap_allocation_data a={.len=(n+4095u)&~4095u,.fd_flags=O_CLOEXEC|O_RDWR};
    CHECK(ioctl(heap,DMA_HEAP_IOCTL_ALLOC,&a)==0);
    struct mem m={a.fd,a.len,mmap(NULL,a.len,PROT_READ|PROT_WRITE,MAP_SHARED,a.fd,0)};
    CHECK(m.data!=MAP_FAILED);
    sync_mem(m,DMA_BUF_SYNC_START|DMA_BUF_SYNC_WRITE);
    memset(m.data,0,m.len);
    sync_mem(m,DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE);
    return m;
}
static void show(const char *what,struct v4l2_format *fmt) {
    struct v4l2_pix_format_mplane *p=&fmt->fmt.pix_mp;
    printf("%s %.4s %ux%u planes=%u pitch=%u,%u bytes=%u,%u\n",what,(const char *)&p->pixelformat,
           p->width,p->height,p->num_planes,p->plane_fmt[0].bytesperline,p->plane_fmt[1].bytesperline,
           p->plane_fmt[0].sizeimage,p->plane_fmt[1].sizeimage);
}
static unsigned request(unsigned type,unsigned n) {
    struct v4l2_requestbuffers r={.count=n,.type=type,.memory=V4L2_MEMORY_DMABUF};
    CALL(REQBUFS,&r);
    printf("requested type=%u count=%u returned=%u\n",type,n,r.count);
    CHECK(r.count>=n && r.count<=MAXFB);
    return r.count;
}
static void queue(unsigned type,unsigned index,struct mem m,unsigned bytes) {
    struct v4l2_plane p={.bytesused=bytes,.length=m.len,.m.fd=m.fd};
    struct v4l2_buffer b={.index=index,.type=type,.memory=V4L2_MEMORY_DMABUF,
        .length=1,.m.planes=&p,.reserved=UINT32_MAX,.field=V4L2_FIELD_NONE};
    if(type==IN)b.timestamp.tv_usec=(index+1)*40000;
    CALL(QBUF,&b);
}
int main(int argc,char **argv) {
    setbuf(stdout,NULL);
    device=open("/dev/video2",O_RDWR|O_NONBLOCK|O_CLOEXEC);
    CHECK(device>=0);
    struct v4l2_capability caps={0};
    CALL(QUERYCAP,&caps);
    printf("driver=%s card=%s caps=%x\n",caps.driver,caps.card,caps.capabilities);
    for(int t=IN;t>=OUT;t--){
        printf("formats %d",t);
        for(int i=0;i<100;i++){
            struct v4l2_fmtdesc d={.index=i,.type=t};
            if(ioctl(device,VIDIOC_ENUM_FMT,&d)<0) break;
            printf(" %.4s",(char *)&d.pixelformat);
        }
        puts("");
    }
    if(argc<2)return 0;
    heap=open("/dev/dma_heap/mtk_mm",O_RDONLY|O_CLOEXEC);
    CHECK(heap>=0);
    unsigned width=argc>2?atoi(argv[2]):64,height=argc>3?atoi(argv[3]):64;
    CHECK(width>0 && height>0 && width<=1920 && height<=1080);
    struct v4l2_format in={.type=IN,.fmt.pix_mp={.width=width,.height=height,
        .pixelformat=V4L2_PIX_FMT_H264,.field=V4L2_FIELD_NONE,.num_planes=1,.plane_fmt[0].sizeimage=BS}};
    CALL(S_FMT,&in);
    show("input",&in);
    CHECK(in.fmt.pix_mp.pixelformat==V4L2_PIX_FMT_H264);
    struct v4l2_format out={.type=OUT,.fmt.pix_mp={.width=width,.height=height,
        .pixelformat=m21s,.field=V4L2_FIELD_NONE,.num_planes=1}};
    CALL(S_FMT,&out);
    show("requested",&out);
    struct v4l2_event_subscription sub={.type=V4L2_EVENT_SOURCE_CHANGE};
    CALL(SUBSCRIBE_EVENT,&sub);
    request(IN,3);
    struct mem bs=alloc_mem(BS),eos=alloc_mem(BS);
    FILE *src=fopen(argv[1],"rb");
    CHECK(src);
    sync_mem(bs,DMA_BUF_SYNC_START|DMA_BUF_SYNC_WRITE);
    size_t len=fread(bs.data,1,BS,src);
    CHECK(len && len<BS && feof(src));
    fclose(src);
    sync_mem(bs,DMA_BUF_SYNC_END|DMA_BUF_SYNC_WRITE);
    int in_type=IN,out_type=OUT;
    CALL(STREAMON,&in_type);
    printf("input bytes=%zu\n",len);
    queue(IN,0,bs,len);
    struct pollfd event={device,POLLPRI,0};
    CHECK(poll(&event,1,3000)>0);
    struct v4l2_event ev={0};
    CALL(DQEVENT,&ev);
    printf("event type=%u changes=%u\n",ev.type,ev.u.src_change.changes);
    CHECK(ev.type==V4L2_EVENT_SOURCE_CHANGE);
    CALL(G_FMT,&out);
    show("actual",&out);
    struct v4l2_selection sel={.type=V4L2_BUF_TYPE_VIDEO_CAPTURE,.target=V4L2_SEL_TGT_COMPOSE};
    CALL(G_SELECTION,&sel);
    printf("compose x=%d y=%d w=%u h=%u\n",sel.r.left,sel.r.top,sel.r.width,sel.r.height);
    CHECK(sel.r.left==0 && sel.r.top==0 && sel.r.width==width && sel.r.height==height);
    struct v4l2_control dpb={.id=V4L2_CID_MIN_BUFFERS_FOR_CAPTURE};
    CALL(G_CTRL,&dpb);
    printf("dpb=%d\n",dpb.value);
    CHECK(dpb.value>0 && dpb.value<MAXFB);
    unsigned size=out.fmt.pix_mp.plane_fmt[0].sizeimage;
    CHECK(size && size<=8*1024*1024 && out.fmt.pix_mp.num_planes==1);
    CHECK(out.fmt.pix_mp.pixelformat==m21s ||
          out.fmt.pix_mp.pixelformat==v4l2_fourcc('M','2','C','S'));
    unsigned count=request(OUT,dpb.value+1);
    struct mem frames[MAXFB];
    for(unsigned i=0;i<count;i++){
        frames[i]=alloc_mem(size);
        queue(OUT,i,frames[i],0);
    }
    CALL(STREAMON,&out_type);
    puts("capture started");
    queue(IN,1,eos,0);
    struct pollfd ready={device,POLLIN|POLLPRI,0};
    CHECK(poll(&ready,1,4000)>0);
    printf("ready=%x\n",ready.revents);
    struct v4l2_plane plane={0};
    struct v4l2_buffer frame={.type=OUT,.memory=V4L2_MEMORY_DMABUF,.length=1,.m.planes=&plane};
    CALL(DQBUF,&frame);
    printf("frame index=%u flags=%x used=%u offset=%u timestamp=%ld.%06ld\n",frame.index,frame.flags,
           plane.bytesused,plane.data_offset,frame.timestamp.tv_sec,frame.timestamp.tv_usec);
    CHECK(frame.index<count && !(frame.flags&V4L2_BUF_FLAG_ERROR) && plane.bytesused==size && !plane.data_offset);
    struct mem fb=frames[frame.index];
    sync_mem(fb,DMA_BUF_SYNC_START|DMA_BUF_SYNC_READ);
    FILE *dst=fopen("frame.raw","wb");
    CHECK(dst && fwrite(fb.data,1,size,dst)==size && fclose(dst)==0);
    sync_mem(fb,DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ);
    CALL(STREAMOFF,&in_type);
    CALL(STREAMOFF,&out_type);
    CHECK(close(device)==0);
    puts("captured");
    return 0;
}
