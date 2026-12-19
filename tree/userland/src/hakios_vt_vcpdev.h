#ifndef HAKIOS_VT_VCPDEV_H
#define HAKIOS_VT_VCPDEV_H

#include <stddef.h>
#include <stdint.h>

/*
 * POSIX transport for /dev/hakios-vcp used by hakios_vt_bridge.
 *
 * Legacy commands use write(2) with a short command word and read(2) for
 * either a text reply or the pending binary frame; every command passes
 * through hk_vt_cmd_allowed() first.
 *
 * Generic STREAM traffic uses typed VCPIOC_STREAM_OPEN/SUBMIT/CLOSE ioctls
 * so arbitrary AU bytes never pass through the text command parser.  Kernel
 * stream-cap stays fail-closed (stream=0) until the bridge/AVPlayer path is
 * enabled end-to-end.
 */

typedef struct {
    char     path[64];
    int      opened;
    uint32_t session_id;
} hk_vt_vcpdev_t;

int  hk_vt_vcpdev_init(hk_vt_vcpdev_t *d, const char *path);
int  hk_vt_vcpdev_command(void *ctx, const char *cmd, char *reply, size_t reply_cap);
long hk_vt_vcpdev_read_bin(void *ctx, const char *cmd, uint8_t *dst, size_t cap);
int  hk_vt_vcpdev_stream_cap(void *ctx);   /* 1 only when kernel replies stream=1 */

/* Typed STREAM ioctl wrappers. Return 0 or -errno / negative VCP_ERR_*. */
int  hk_vt_vcpdev_stream_open(void *ctx, uint32_t codec, uint32_t width,
                              uint32_t height, uint32_t bitdepth);
int  hk_vt_vcpdev_stream_open_ext(void *ctx, uint32_t codec, uint32_t width,
                                  uint32_t height, uint32_t bitdepth,
                                  const uint8_t *extradata, size_t ext_len);
int  hk_vt_vcpdev_stream_submit(void *ctx, const uint8_t *au, size_t len, uint64_t pts);
int  hk_vt_vcpdev_submit_au(void *ctx, const uint8_t *au, size_t len, uint64_t pts);
int  hk_vt_vcpdev_stream_close(void *ctx);
/* Returns raw frame bytes copied, or negative errno/VCP_ERR_*. */
long hk_vt_vcpdev_stream_read_frame(void *ctx, uint8_t *dst, size_t cap, uint32_t *fb_index);

void hk_vt_vcpdev_close(hk_vt_vcpdev_t *d);

#endif