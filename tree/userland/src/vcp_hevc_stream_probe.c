/* Single-session HEVC 720p Main10 persistent STREAM probe (Phase 3).
 * Opens /dev/hakios-vcp with STREAM_OPEN_V2 using the built-in HDR10 AU0
 * as extradata, reads the initial frame, submits AU1..AU3, reads each frame,
 * then closes the session.  Never touches AVPlayer/VT. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "hakios.mt6895_vcp_ioctl.h"
#include "vdec_vectors_hevc_720p_hdr10.h"

static uint32_t crc32_le(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

static int do_read(int fd, uint32_t sid, uint8_t *buf, size_t cap, const char *tag) {
    struct hakios_vcp_stream_read_frame r;
    memset(&r, 0, sizeof(r));
    r.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    r.session_id = sid;
    r.dst_len = (uint32_t)cap;
    r.dst_ptr = (uint64_t)(uintptr_t)buf;
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_READ_FRAME, &r);
    int e = errno;
    printf("%s readf rc=%d errno=%d bytes=%u idx=%u disp=%u fcc=%#x pic=%ux%u buf=%ux%u",
           tag, rc, e, r.bytes, r.fb_index, r.fb_display, r.fourcc,
           r.pic_w, r.pic_h, r.buf_w, r.buf_h);
    if (rc == 0 && r.bytes > 0 && r.bytes <= cap) {
        printf(" crc=%08x head=", crc32_le(buf, r.bytes));
        for (uint32_t i = 0; i < 16u; i++) printf("%02x", buf[i]);
    }
    printf("\n");
    return rc == 0 ? (int)r.bytes : -1;
}

int main(void) {
    int fd = open("/dev/hakios-vcp", O_RDWR);
    if (fd < 0) { printf("open /dev/hakios-vcp failed errno=%d\n", errno); return 1; }
    struct hakios_vcp_stream_open_v2 o;
    memset(&o, 0, sizeof(o));
    o.abi_version = HAKIOS_VCP_STREAM_OPEN_V2_ABI;
    o.codec = HK_VCP_CODEC_HEVC;
    o.width = 1280; o.height = 720; o.bitdepth = 10;
    o.extradata_ptr = (uint64_t)(uintptr_t)vdec_hevc_720p_hdr10_au0;
    o.extradata_len = (uint32_t)sizeof(vdec_hevc_720p_hdr10_au0);
    errno = 0;
    int rc = ioctl(fd, VCPIOC_STREAM_OPEN_V2, &o);
    printf("open_v2 rc=%d errno=%d session=%u state=%u status=%d fcc=%#x pic=%ux%u buf=%ux%u raw=%u\n",
           rc, errno, o.session_id, o.state, o.status, o.fourcc,
           o.pic_w, o.pic_h, o.buf_w, o.buf_h, o.raw_bytes);
    if (rc != 0 || o.session_id == 0u) { close(fd); return 2; }
    size_t cap = 4u * 1024u * 1024u;
    uint8_t *fb = (uint8_t *)malloc(cap);
    if (!fb) { close(fd); return 4; }
    int ok = 1;
    if (do_read(fd, o.session_id, fb, cap, "au0") < 0) ok = 0;
    const uint8_t *aus[3] = { vdec_hevc_720p_hdr10_au1, vdec_hevc_720p_hdr10_au2, vdec_hevc_720p_hdr10_au3 };
    uint32_t lens[3] = { (uint32_t)sizeof(vdec_hevc_720p_hdr10_au1), (uint32_t)sizeof(vdec_hevc_720p_hdr10_au2), (uint32_t)sizeof(vdec_hevc_720p_hdr10_au3) };
    for (int i = 0; i < 3 && ok; i++) {
        struct hakios_vcp_stream_submit s;
        memset(&s, 0, sizeof(s));
        s.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
        s.session_id = o.session_id;
        s.au_ptr = (uint64_t)(uintptr_t)aus[i];
        s.au_len = lens[i];
        s.pts = 33ull * (uint64_t)(i + 1);
        errno = 0;
        int sr = ioctl(fd, VCPIOC_STREAM_SUBMIT, &s);
        printf("au%d submit rc=%d errno=%d result=%d len=%u fb_disp=%u stage=%u errmap=%#x\n",
               i + 1, sr, errno, s.result, s.au_len, s.fb_display, s.stage, s.error_map);
        if (sr != 0 || s.result != 0) { ok = 0; break; }
        char tag[8]; snprintf(tag, sizeof(tag), "au%d", i + 1);
        if (do_read(fd, o.session_id, fb, cap, tag) < 0) ok = 0;
    }
    struct hakios_vcp_stream_close c;
    memset(&c, 0, sizeof(c));
    c.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    c.session_id = o.session_id;
    errno = 0;
    int cr = ioctl(fd, VCPIOC_STREAM_CLOSE, &c);
    printf("close rc=%d errno=%d was=%u deinit=%d stop=%d status=%d state=%u\n",
           cr, errno, c.was_open, c.deinit_rc, c.stop_rc, c.status, c.state);
    free(fb); close(fd);
    return (ok && cr == 0 && c.status == 0) ? 0 : 3;
}
