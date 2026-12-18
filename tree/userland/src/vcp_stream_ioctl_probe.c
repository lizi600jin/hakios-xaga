#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdlib.h>

#include "hakios.mt6895_vcp_ioctl.h"
#include "vdec_vectors_720p.h"

static int do_open(int fd, uint32_t w, uint32_t h) {
    struct hakios_vcp_stream_open o;
    memset(&o, 0, sizeof(o));
    o.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    o.codec = HK_VCP_CODEC_H264;
    o.width = w;
    o.height = h;
    o.bitdepth = 8;
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_OPEN, &o);
    printf("open rc=%d errno=%d session=%u state=%u status=%d\n",
           rc, errno, o.session_id, o.state, o.status);
    return rc == 0 && o.session_id != 0 ? (int)o.session_id : -1;
}

static int do_submit(int fd, uint32_t sid, const uint8_t *au, uint32_t len, uint64_t pts) {
    struct hakios_vcp_stream_submit s;
    memset(&s, 44, sizeof(s));
    s.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    s.session_id = sid;
    s.au_len = len;
    s.flags = 0;
    s.au_ptr = (uint64_t)(uintptr_t)au;
    s.pts = pts;
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_SUBMIT, &s);
    printf("submit rc=%d errno=%d result=%d len=%u fb_disp=%u stage=%u errmap=%#x unexp=%#x out=%#x\n",
           rc, errno, s.result, len, s.fb_display, s.stage, s.error_map, s.unexpected_msg, s.out_flags);
    return rc == 0 ? s.result : -1;
}

static uint64_t fnv1a(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static int do_read_frame(int fd, uint32_t sid, uint8_t *buf, size_t cap) {
    struct hakios_vcp_stream_read_frame r;
    memset(&r, 0x5a, sizeof(r));
    r.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    r.session_id = sid;
    r.flags = 0;
    r.dst_len = (uint32_t)cap;
    r.dst_ptr = (uint64_t)(uintptr_t)buf;
    memset(buf, 0xCC, cap);
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_READ_FRAME, &r);
    int e = errno;
    uint64_t h = (rc == 0 && r.bytes > 0) ? fnv1a(buf, r.bytes < 4096 ? r.bytes : 4096) : 0;
    printf("readf rc=%d errno=%d bytes=%u need=%u idx=%u disp=%u fcc=%#x pic=%ux%u buf=%ux%u fh=%016llx data=",
           rc, e, r.bytes, (uint32_t)cap, r.fb_index, r.fb_display, r.fourcc, r.pic_w, r.pic_h,
           r.buf_w, r.buf_h, (unsigned long long)h);
    for (int i = 0; i < 16 && (uint32_t)i < r.bytes; i++) printf("%02x", buf[i]);
    printf("\n");
    return rc;
}

static int do_close(int fd, uint32_t sid) {
    struct hakios_vcp_stream_close c;
    memset(&c, 0xa5, sizeof(c));
    c.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    c.session_id = sid;
    c.flags = 0;
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_CLOSE, &c);
    printf("close rc=%d errno=%d was=%u deinit=%d stop=%d status=%d state=%u\n",
           rc, errno, c.was_open, c.deinit_rc, c.stop_rc, c.status, c.state);
    return rc == 0 ? c.status : -1;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    int use720 = 1;
    int fd = open("/dev/hakios-vcp", O_RDWR);
    if (fd < 0) { printf("open dev failed errno=%d\n", errno); return 1; }
    (void)use720;
    int sid = do_open(fd, 1280, 720);
    if (sid <= 0) { close(fd); return 2; }
    size_t fcap = 2u * 1024u * 1024u;
    uint8_t *fbuf = (uint8_t *)malloc(fcap);
    int rf0 = -1;
    if (!fbuf) { printf("malloc failed\n"); do_close(fd, (uint32_t)sid); close(fd); return 4; }
    rf0 = do_read_frame(fd, (uint32_t)sid, fbuf, fcap);
    const uint8_t *au = kVcpMulti720Au1;
    uint32_t len = (uint32_t)sizeof(kVcpMulti720Au1);
    int r = do_submit(fd, (uint32_t)sid, au, len, 1000);
    int rf1 = do_read_frame(fd, (uint32_t)sid, fbuf, fcap);
    free(fbuf);
    int c = do_close(fd, (uint32_t)sid);
    close(fd);
    printf("done submit_result=%d rf0=%d rf1=%d close_status=%d\n", r, rf0, rf1, c);
    return (r == 0 && rf0 == 0 && rf1 == 0 && c == 0) ? 0 : 3;
}