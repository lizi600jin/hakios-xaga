#include "hakios_vt_vcpdev.h"
#include "hakios_vt_bridge.h"
#include "hakios.mt6895_vcp_ioctl.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int vcpdev_open_dev(const hk_vt_vcpdev_t *d, int flags) {
    if (!d || !d->opened || d->path[0] == '\0') return -1;
    return open(d->path, flags, 0);
}

static int vcpdev_ioctl(const hk_vt_vcpdev_t *d, unsigned long req, void *arg) {
    if (!d || !arg) return -EINVAL;
    int fd = vcpdev_open_dev(d, O_RDWR);
    if (fd < 0) return -errno;
    int rc = ioctl(fd, req, arg);
    int e = errno;
    close(fd);
    return rc < 0 ? -e : 0;
}

int hk_vt_vcpdev_init(hk_vt_vcpdev_t *d, const char *path) {
    if (!d) return -EINVAL;
    memset(d, 0, sizeof(*d));
    const char *p = (path && path[0]) ? path : "/dev/hakios-vcp";
    size_t n = strlen(p);
    if (n == 0u || n >= sizeof(d->path)) return -ENAMETOOLONG;
    memcpy(d->path, p, n + 1u);
    int fd = open(d->path, O_RDWR);
    if (fd < 0) return -errno;
    close(fd);
    d->opened = 1;
    return 0;
}

static int vcpdev_send(const hk_vt_vcpdev_t *d, const char *cmd) {
    if (!d || !d->opened) return -EINVAL;
    if (!hk_vt_cmd_allowed(cmd)) return -EPERM;
    int fd = vcpdev_open_dev(d, O_RDWR);
    if (fd < 0) return -errno;
    size_t n = strlen(cmd);
    ssize_t w = write(fd, cmd, n);
    int e = errno;
    close(fd);
    if (w < 0) return -e;
    if ((size_t)w != n) return -EIO;
    return 0;
}

int hk_vt_vcpdev_command(void *ctx, const char *cmd, char *reply, size_t reply_cap) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d) return -EINVAL;
    int rc = vcpdev_send(d, cmd);
    if (rc != 0) return rc;
    if (!reply || reply_cap == 0u) return 0;
    reply[0] = '\0';
    int fd = vcpdev_open_dev(d, O_RDONLY);
    if (fd < 0) return -errno;
    size_t used = 0u;
    while (used + 1u < reply_cap) {
        ssize_t got = read(fd, reply + used, reply_cap - 1u - used);
        if (got < 0) {
            int e = errno;
            if (e == EINTR) continue;
            close(fd);
            return -e;
        }
        if (got == 0) break;
        used += (size_t)got;
    }
    close(fd);
    reply[used] = '\0';
    return used >= 1u ? 0 : -EIO;
}

long hk_vt_vcpdev_read_bin(void *ctx, const char *cmd, uint8_t *dst, size_t cap) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !dst || cap == 0u) return -EINVAL;
    int rc = vcpdev_send(d, cmd);
    if (rc != 0) return rc;
    int fd = vcpdev_open_dev(d, O_RDONLY);
    if (fd < 0) return -errno;
    size_t used = 0u;
    while (used < cap) {
        ssize_t got = read(fd, dst + used, cap - used);
        if (got < 0) {
            int e = errno;
            if (e == EINTR) continue;
            close(fd);
            return -e;
        }
        if (got == 0) break;
        used += (size_t)got;
    }
    close(fd);
    return (long)used;
}

int hk_vt_vcpdev_stream_cap(void *ctx) {
    char reply[128];
    if (hk_vt_vcpdev_command(ctx, "stream-cap", reply, sizeof(reply)) != 0)
        return 0;
    return strstr(reply, "stream=1") != NULL ? 1 : 0;
}

int hk_vt_vcpdev_stream_open(void *ctx, uint32_t codec, uint32_t width,
                             uint32_t height, uint32_t bitdepth) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened) return -EINVAL;
    struct hakios_vcp_stream_open req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.codec = codec;
    req.width = width;
    req.height = height;
    req.bitdepth = bitdepth;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_OPEN, &req);
    if (rc != 0) return rc;
    if (req.session_id == 0u || req.state != HK_VCP_STREAM_STATE_READY) {
        return req.status < 0 ? req.status : -EIO;
    }
    d->session_id = req.session_id;
    return 0;
}

int hk_vt_vcpdev_stream_open_ext(void *ctx, uint32_t codec, uint32_t width,
                                  uint32_t height, uint32_t bitdepth,
                                  const uint8_t *extradata, size_t ext_len) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened) return -EINVAL;
    if (!extradata || ext_len == 0u || ext_len > (size_t)HK_VCP_STREAM_MAX_AU_BYTES)
        return -EINVAL;
    struct hakios_vcp_stream_open_ext req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.codec = codec;
    req.width = width;
    req.height = height;
    req.bitdepth = bitdepth;
    req.extradata_ptr = (uint64_t)(uintptr_t)extradata;
    req.extradata_len = (uint32_t)ext_len;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_OPEN_EXT, &req);
    if (rc != 0) return rc;
    if (req.session_id == 0u || req.state != HK_VCP_STREAM_STATE_READY) {
        return req.status < 0 ? req.status : -EIO;
    }
    d->session_id = req.session_id;
    return 0;
}

int hk_vt_vcpdev_stream_open_v2(void *ctx, uint32_t codec, uint32_t width,
                                 uint32_t height, uint32_t bitdepth,
                                 const uint8_t *extradata, size_t ext_len,
                                 hk_vt_open_info_t *info_out) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened) return -EINVAL;
    if (!extradata || ext_len == 0u || ext_len > (size_t)HK_VCP_STREAM_MAX_AU_BYTES)
        return -EINVAL;
    struct hakios_vcp_stream_open_v2 req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_OPEN_V2_ABI;
    req.codec = codec;
    req.width = width;
    req.height = height;
    req.bitdepth = bitdepth;
    req.extradata_ptr = (uint64_t)(uintptr_t)extradata;
    req.extradata_len = (uint32_t)ext_len;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_OPEN_V2, &req);
    if (rc != 0) return rc;
    if (req.session_id == 0u || req.state != HK_VCP_STREAM_STATE_READY)
        return req.status < 0 ? req.status : -EIO;
    if (req.fourcc == 0u || req.pic_w == 0u || req.pic_h == 0u ||
        req.buf_w == 0u || req.buf_h == 0u || req.raw_bytes == 0u) {
        d->session_id = req.session_id;
        (void)hk_vt_vcpdev_stream_close(d);
        return -EIO;
    }
    d->session_id = req.session_id;
    if (info_out) {
        info_out->fourcc = req.fourcc;
        info_out->pic_w = req.pic_w; info_out->pic_h = req.pic_h;
        info_out->buf_w = req.buf_w; info_out->buf_h = req.buf_h;
        info_out->raw_bytes = req.raw_bytes;
    }
    return 0;
}

int hk_vt_vcpdev_stream_submit(void *ctx, const uint8_t *au, size_t len, uint64_t pts) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened || d->session_id == 0u) return -ENOTCONN;
    if (!au || len == 0u || len > (size_t)HK_VCP_STREAM_MAX_AU_BYTES) return -EINVAL;
    struct hakios_vcp_stream_submit req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.session_id = d->session_id;
    req.au_len = (uint32_t)len;
    req.au_ptr = (uint64_t)(uintptr_t)au;
    req.pts = pts;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_SUBMIT, &req);
    if (rc != 0) return rc;
    if (req.result != 0) return req.result < 0 ? req.result : -EIO;
    return 0;
}

int hk_vt_vcpdev_submit_au(void *ctx, const uint8_t *au, size_t len, uint64_t pts) {
    return hk_vt_vcpdev_stream_submit(ctx, au, len, pts);
}

long hk_vt_vcpdev_stream_read_frame_meta(void *ctx, uint8_t *dst, size_t cap,
                                         hk_vt_frame_meta_t *meta) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened || d->session_id == 0u) return -ENOTCONN;
    if (!dst || cap == 0u) return -EINVAL;
    if (cap > 0xffffffffu) return -EOVERFLOW;
    struct hakios_vcp_stream_read_frame req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.session_id = d->session_id;
    req.dst_len = (uint32_t)cap;
    req.dst_ptr = (uint64_t)(uintptr_t)dst;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_READ_FRAME, &req);
    if (meta) {
        meta->bytes = req.bytes;
        meta->fb_index = req.fb_index;
        meta->fb_display = req.fb_display;
        meta->fourcc = req.fourcc;
        meta->pic_w = req.pic_w; meta->pic_h = req.pic_h;
        meta->buf_w = req.buf_w; meta->buf_h = req.buf_h;
    }
    if (rc != 0) return (req.bytes > 0u && rc == -EOVERFLOW) ? -(long)req.bytes : rc;
    if (req.bytes == 0u) return -EIO;
    if (req.bytes > cap) return -EOVERFLOW;
    return (long)req.bytes;
}

long hk_vt_vcpdev_stream_read_frame(void *ctx, uint8_t *dst, size_t cap, uint32_t *fb_index) {
    hk_vt_frame_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    long got = hk_vt_vcpdev_stream_read_frame_meta(ctx, dst, cap, &meta);
    if (fb_index) *fb_index = meta.fb_index;
    return got;
}

/* Send A004 EOS/DRAIN (VCPIOC_STREAM_DRAIN). Returns 0 on a status-0
 * DRAIN_ACK, negative errno/VCP_ERR_* otherwise. A kernel without the ioctl
 * answers -ENOTTY, which callers treat as "no drain available". */
int hk_vt_vcpdev_stream_drain(void *ctx) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened) return -EINVAL;
    if (d->session_id == 0u) return -ENOTCONN;
    struct hakios_vcp_stream_drain req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.session_id = d->session_id;
    req.deadline_ms = 2000u;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_DRAIN, &req);
    if (rc != 0) return rc;
    if (req.status != 0) return req.status;
    return 0;
}

int hk_vt_vcpdev_stream_close(void *ctx) {
    hk_vt_vcpdev_t *d = (hk_vt_vcpdev_t *)ctx;
    if (!d || !d->opened) return -EINVAL;
    if (d->session_id == 0u) return 0;
    struct hakios_vcp_stream_close req;
    memset(&req, 0, sizeof(req));
    req.abi_version = HAKIOS_VCP_STREAM_ABI_VERSION;
    req.session_id = d->session_id;
    int rc = vcpdev_ioctl(d, VCPIOC_STREAM_CLOSE, &req);
    if (rc != 0) return rc;
    d->session_id = 0u;
    if (req.status != 0) return req.status < 0 ? req.status : -EIO;
    return 0;
}

void hk_vt_vcpdev_close(hk_vt_vcpdev_t *d) {
    if (!d) return;
    if (d->opened && d->session_id != 0u) (void)hk_vt_vcpdev_stream_close(d);
    memset(d, 0, sizeof(*d));
}