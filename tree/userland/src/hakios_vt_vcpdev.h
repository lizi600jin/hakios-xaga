#ifndef HAKIOS_VT_VCPDEV_H
#define HAKIOS_VT_VCPDEV_H

#include <stddef.h>
#include <stdint.h>

/*
 * POSIX transport for /dev/hakios-vcp used by hakios_vt_bridge.
 *
 * The kernel device takes a short command word with write(2), then the next
 * read(2) returns either a text reply or the pending binary frame.  Every
 * command passes through hk_vt_cmd_allowed() before it can reach the device.
 */

typedef struct {
    char path[64];
    int  opened;
} hk_vt_vcpdev_t;

int  hk_vt_vcpdev_init(hk_vt_vcpdev_t *d, const char *path);
int  hk_vt_vcpdev_command(void *ctx, const char *cmd, char *reply, size_t reply_cap);
long hk_vt_vcpdev_read_bin(void *ctx, const char *cmd, uint8_t *dst, size_t cap);
int  hk_vt_vcpdev_stream_cap(void *ctx);   /* 1 only when kernel replies stream=1 */
void hk_vt_vcpdev_close(hk_vt_vcpdev_t *d);

#endif