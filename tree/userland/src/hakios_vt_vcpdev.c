#include "hakios_vt_vcpdev.h"
#include "hakios_vt_bridge.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static int vcpdev_open_dev(const hk_vt_vcpdev_t *d, int flags) {
    if (!d || !d->opened || d->path[0] == '\0') return -1;
    return open(d->path, flags, 0);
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

void hk_vt_vcpdev_close(hk_vt_vcpdev_t *d) {
    if (!d) return;
    memset(d, 0, sizeof(*d));
}