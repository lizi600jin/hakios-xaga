/*
 * What Mesa's freedreno and panfrost take from libdrm's xf86drm.h, for a system without Linux's
 * DRM: the declarations here, the functions in hakios.drm.c, which carry the requests to the
 * kernel's GPU driver (the service HakiosGPU; drivers/gpu/hakios.gpu.cpp or
 * mtk/mt6895/drivers/gpu/hakios.mali610.cpp) as calls of its user client. tools/mk-mesa.sh puts
 * both into Mesa's tree, where they are the "libdrm" the Gallium drivers are built against.
 * The request numbers and their structures are Linux's (Mesa's include/drm-uapi).
 */
#ifndef HAKIOS_XF86DRM_H
#define HAKIOS_XF86DRM_H

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "drm-uapi/drm.h"

#define DRM_NODE_PRIMARY                0
#define DRM_NODE_RENDER                 2
#define DRM_CLOEXEC                     O_CLOEXEC
#define DRM_RDWR                        O_RDWR

/* clientMemoryForType selector for Panthor's read-only LATEST_FLUSH_ID page */
#define HAKIOS_DRM_FLUSH_ID_HANDLE      0x7fff0000u

typedef struct _drmVersion {
	int version_major, version_minor, version_patchlevel;
	int name_len;
	char *name;
	int date_len;
	char *date;
	int desc_len;
	char *desc;
} drmVersion, *drmVersionPtr;

int drmOpenWithType(const char *name, const char *busid, int type);
int drmIoctl(int fd, unsigned long request, void *arg);
int drmCommandWrite(int fd, unsigned long index, const void *data, unsigned long size);
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size);
drmVersionPtr drmGetVersion(int fd);
void drmFreeVersion(drmVersionPtr version);
int drmGetCap(int fd, uint64_t capability, uint64_t *value);
int drmCloseBufferHandle(int fd, uint32_t handle);

/*
 * Buffers as file descriptors: an IOSurface comes in by its ID where Linux passes a dmabuf fd
 * (see hakios_drm_surface() below). Syncobjs and exported sync_file handles (0x4000 + slot on
 * Panthor) are carried directly to the kernel's user client.
 */
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd);
int drmPrimeFDToHandle(int fd, int surface, uint32_t *handle);
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
int drmSyncobjDestroy(int fd, uint32_t handle);
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count);
int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count);
int drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count);
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle);
int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd);
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd);
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd);
int drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec,
    unsigned flags, uint32_t *first_signaled);
int drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
    int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled);
int drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count);
int drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count,
    uint32_t flags);
int drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle,
    uint64_t src_point, uint32_t flags);

/* Not libdrm's: a buffer's memory in this process, in place of mmap() on the device. */
void *hakios_drm_map(int fd, uint32_t handle, uint64_t size);
void hakios_drm_unmap(int fd, uint32_t handle, void *address);

/*
 * Not libdrm's either: what the memory of an IOSurface would be like as a buffer (the kernel's
 * request and its answer: struct hakios_surface in drivers/gpu/hakios.gpu.cpp and
 * mtk/mt6895/drivers/gpu/hakios.mali610.cpp); 0, or -1 with errno.
 */
struct hakios_drm_surface {
	uint32_t surface;                       /* the IOSurface's ID */
	uint32_t handle;                        /* (the kernel's: which of the two is asked) */
	uint64_t size;                          /* back: how big the buffer is, */
	uint32_t offset, row_bytes;             /* where the pixels start in it and how long a row of them is, */
	uint32_t width, height, pixel_format, planes;   /* and what they are */
};
int hakios_drm_surface(int fd, struct hakios_drm_surface *surface);

#endif
