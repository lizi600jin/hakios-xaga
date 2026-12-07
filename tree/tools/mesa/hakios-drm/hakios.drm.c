/*
 * The libdrm of xf86drm.h (see there): Linux's DRM requests to the kernel's GPU driver as calls
 * of its IOKit user client. A request's number (the low byte of the ioctl code) is the call's
 * selector, its structure goes in and comes back as it is; a buffer's memory is the client
 * memory of the type that is the buffer's handle.
 *
 * freedreno ("msm") and panfrost ("panthor") know their device by a file descriptor. They get
 * one that means nothing (/dev/null): there is one GPU and one connection to it in a process.
 */
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>

#include "xf86drm.h"

#define HAKIOS_GPU_SERVICE      "HakiosGPU"
#define HAKIOS_GPU_SURFACE      0x7e            /* the request that is not Linux's */
#define HAKIOS_GPU_DESCRIBE     0xffffffffu     /* ... asked only what the buffer would be like */

static io_connect_t connection;
static int connection_fd = -1;
static const char *opened_driver;

struct panthor_dev_query_probe {
	uint32_t type;
	uint32_t size;
	uint64_t pointer;
};

int
drmOpenWithType(const char *name, const char *busid, int type)
{
	struct panthor_dev_query_probe probe = { 0, 0, 0 };
	size_t probe_out = sizeof(probe);
	io_connect_t conn = 0;
	io_service_t service;
	bool want_panthor, is_panthor;
	int fd;

	(void)busid;
	(void)type;
	if (name == NULL) {
		return -1;
	}
	if (strcmp(name, "panthor") == 0) {
		want_panthor = true;
	} else if (strcmp(name, "msm") == 0) {
		want_panthor = false;
	} else {
		return -1;
	}

	if (connection_fd >= 0) {
		if (opened_driver != NULL && strcmp(opened_driver, name) == 0) {
			return dup(connection_fd);
		}
		return -1;
	}

	service = IOServiceGetMatchingService(0, IOServiceNameMatching(HAKIOS_GPU_SERVICE));
	if (service == 0) {
		return -1;
	}
	if (IOServiceOpen(service, mach_task_self(), 0, &conn) != 0) {
		IOObjectRelease(service);
		return -1;
	}
	IOObjectRelease(service);

	/*
	 * Distinguish Panthor (selector 0x40 = DEV_QUERY, 16-byte struct returning GPU_INFO size)
	 * from Adreno msm (selector 0x40 = kMsmGetParam, 24-byte struct) so a multi-driver build
	 * never binds the wrong Gallium driver to HakiosGPU.
	 */
	is_panthor = IOConnectCallStructMethod(conn, 0x40, &probe, sizeof(probe),
	    &probe, &probe_out) == 0 && probe.size >= 64;
	if (want_panthor != is_panthor) {
		IOServiceClose(conn);
		return -1;
	}

	fd = open("/dev/null", O_RDWR);
	if (fd < 0) {
		IOServiceClose(conn);
		return -1;
	}
	connection = conn;
	connection_fd = fd;
	opened_driver = want_panthor ? "panthor" : "msm";
	return dup(connection_fd);
}

static int
call(unsigned number, void *data, size_t size)
{
	size_t returned = size;
	kern_return_t result = IOConnectCallStructMethod(connection, number, data, size, data, &returned);

	switch (result) {
	case 0:
		return 0;
	case kIOReturnNoMemory:
		return ENOMEM;
	case kIOReturnBadArgument:
		return EINVAL;
	case kIOReturnTimeout:
		return ETIMEDOUT;
	case kIOReturnBusy:
	case kIOReturnNoResources:
		return EBUSY;
	case kIOReturnNotFound:
		return ENOENT;
	case kIOReturnNotReady:
		return ENXIO;
	case kIOReturnVMError:
		return EFAULT;
	case kIOReturnUnsupported:
		return ENOSYS;
	default:
		return EIO;
	}
}

int
drmIoctl(int fd, unsigned long request, void *arg)
{
	int error = call((unsigned)(request & 0xff), arg, IOCPARM_LEN(request));

	(void)fd;
	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}

int
drmCommandWrite(int fd, unsigned long index, const void *data, unsigned long size)
{
	(void)fd;
	return -call((unsigned)(DRM_COMMAND_BASE + index), (void *)(uintptr_t)data, size);
}

int
drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size)
{
	(void)fd;
	return -call((unsigned)(DRM_COMMAND_BASE + index), data, size);
}

int
drmCloseBufferHandle(int fd, uint32_t handle)
{
	struct drm_gem_close args = {
		.handle = handle,
		.pad = 0,
	};

	return drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &args);
}

drmVersionPtr
drmGetVersion(int fd)
{
	drmVersionPtr version = calloc(1, sizeof(*version));

	(void)fd;
	if (version == NULL) {
		return NULL;
	}
	if (opened_driver != NULL && strcmp(opened_driver, "panthor") == 0) {
		version->version_major = 1;
		version->version_minor = 3;
		version->version_patchlevel = 0;
		version->name = strdup("panthor");
		version->name_len = 7;
		version->date = strdup("");
		version->desc = strdup("Mali-G610 Panthor on Darwin");
		version->desc_len = (int)strlen(version->desc);
	} else {
		version->version_major = 1;
		version->version_minor = 7;
		version->version_patchlevel = 0;
		version->name = strdup("msm");
		version->name_len = 3;
		version->date = strdup("");
		version->desc = strdup("Adreno on Darwin");
		version->desc_len = (int)strlen(version->desc);
	}
	return version;
}

void
drmFreeVersion(drmVersionPtr version)
{
	if (version != NULL) {
		free(version->name);
		free(version->date);
		free(version->desc);
		free(version);
	}
}

int
drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
	(void)fd;
	(void)capability;
	*value = 0;
	return 0;
}

void *
hakios_drm_map(int fd, uint32_t handle, uint64_t size)
{
	mach_vm_address_t address = 0;
	mach_vm_size_t mapped = 0;

	(void)fd;
	(void)size;
	if (IOConnectMapMemory64(connection, handle, mach_task_self(), &address, &mapped, kIOMapAnywhere) != 0) {
		return (void *)-1;              /* mmap()'s MAP_FAILED */
	}
	return (void *)(uintptr_t)address;
}

void
hakios_drm_unmap(int fd, uint32_t handle, void *address)
{
	(void)fd;
	IOConnectUnmapMemory64(connection, handle, mach_task_self(), (mach_vm_address_t)(uintptr_t)address);
}

int
hakios_drm_surface(int fd, struct hakios_drm_surface *surface)
{
	int error;

	(void)fd;
	surface->handle = HAKIOS_GPU_DESCRIBE;
	error = call(HAKIOS_GPU_SURFACE, surface, sizeof(*surface));
	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}

int
drmPrimeFDToHandle(int fd, int surface, uint32_t *handle)
{
	struct hakios_drm_surface request = { .surface = (uint32_t)surface };
	int error = call(HAKIOS_GPU_SURFACE, &request, sizeof(request));

	(void)fd;
	if (error != 0) {
		errno = error;
		return -1;
	}
	*handle = request.handle;
	return 0;
}

int
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
	(void)fd;
	(void)handle;
	(void)flags;
	(void)prime_fd;
	errno = ENOSYS;
	return -1;
}

/*
 * Mesa computes syncobj absolute deadlines with os_time_get_nano() (CLOCK_MONOTONIC on Darwin),
 * whereas HakiosMali610UserClient compares deadlines against mach_absolute_time() nanoseconds.
 * Translate finite positive deadlines from CLOCK_MONOTONIC into the kernel's mach_absolute_time
 * domain so finite waits never expire prematurely.
 */
static int64_t
convert_monotonic_timeout(int64_t timeout_nsec)
{
	static mach_timebase_info_data_t tb;
	struct timespec ts;
	int64_t now_mono, rel;
	uint64_t ticks, now_mach, target;

	if (timeout_nsec <= 0) {
		return 0;
	}
	if (timeout_nsec >= INT64_MAX / 2) {
		return INT64_MAX;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
		return timeout_nsec;
	}
	now_mono = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
	rel = timeout_nsec - now_mono;
	if (rel <= 0) {
		return 0;
	}
	if (tb.denom == 0) {
		mach_timebase_info(&tb);
	}
	ticks = mach_absolute_time();
	now_mach = (ticks / tb.denom) * tb.numer + ((ticks % tb.denom) * tb.numer) / tb.denom;
	target = now_mach + (uint64_t)rel;
	if (target > (uint64_t)INT64_MAX) {
		return INT64_MAX;
	}
	return (int64_t)target;
}

static int
syncobj_ret(int err, bool wait_op)
{
	if (wait_op && err == ETIMEDOUT) {
		err = ETIME;
	}
	if (err != 0) {
		errno = err;
		return -err;
	}
	return 0;
}

int
drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
	struct drm_syncobj_create args = {
		.handle = 0,
		.flags = flags,
	};
	int err = call(0xbf, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, false);
	}
	*handle = args.handle;
	return 0;
}

int
drmSyncobjDestroy(int fd, uint32_t handle)
{
	struct drm_syncobj_destroy args = {
		.handle = handle,
		.pad = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xc0, &args, sizeof(args)), false);
}

int
drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
	struct drm_syncobj_handle args = {
		.handle = handle,
		.flags = 0,
		.fd = -1,
		.pad = 0,
	};
	int err = call(0xc1, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, false);
	}
	*obj_fd = args.fd;
	return 0;
}

int
drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
	struct drm_syncobj_handle args = {
		.handle = handle,
		.flags = DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE,
		.fd = -1,
		.pad = 0,
	};
	int err = call(0xc1, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, false);
	}
	*sync_file_fd = args.fd;
	return 0;
}

int
drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
	struct drm_syncobj_handle args = {
		.handle = 0,
		.flags = 0,
		.fd = obj_fd,
		.pad = 0,
	};
	int err = call(0xc2, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, false);
	}
	*handle = args.handle;
	return 0;
}

int
drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
	struct drm_syncobj_handle args = {
		.handle = handle,
		.flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
		.fd = sync_file_fd,
		.pad = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xc2, &args, sizeof(args)), false);
}

int
drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles, int64_t timeout_nsec,
    unsigned flags, uint32_t *first_signaled)
{
	struct drm_syncobj_wait args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.timeout_nsec = convert_monotonic_timeout(timeout_nsec),
		.count_handles = num_handles,
		.flags = flags,
		.first_signaled = 0,
		.pad = 0,
		.deadline_nsec = 0,
	};
	int err = call(0xc3, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, true);
	}
	if (first_signaled != NULL) {
		*first_signaled = args.first_signaled;
	}
	return 0;
}

int
drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
    int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
	struct drm_syncobj_timeline_wait args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.points = (uint64_t)(uintptr_t)points,
		.timeout_nsec = convert_monotonic_timeout(timeout_nsec),
		.count_handles = num_handles,
		.flags = flags,
		.first_signaled = 0,
		.pad = 0,
		.deadline_nsec = 0,
	};
	int err = call(0xca, &args, sizeof(args));

	(void)fd;
	if (err != 0) {
		return syncobj_ret(err, true);
	}
	if (first_signaled != NULL) {
		*first_signaled = args.first_signaled;
	}
	return 0;
}

int
drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count)
{
	struct drm_syncobj_array args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.count_handles = count,
		.pad = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xc4, &args, sizeof(args)), false);
}

int
drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
	struct drm_syncobj_array args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.count_handles = handle_count,
		.pad = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xc5, &args, sizeof(args)), false);
}

int
drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
	struct drm_syncobj_timeline_array args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.points = (uint64_t)(uintptr_t)points,
		.count_handles = handle_count,
		.flags = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xcd, &args, sizeof(args)), false);
}

int
drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count,
    uint32_t flags)
{
	struct drm_syncobj_timeline_array args = {
		.handles = (uint64_t)(uintptr_t)handles,
		.points = (uint64_t)(uintptr_t)points,
		.count_handles = handle_count,
		.flags = flags,
	};

	(void)fd;
	return syncobj_ret(call(0xcb, &args, sizeof(args)), false);
}

int
drmSyncobjQuery(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
	return drmSyncobjQuery2(fd, handles, points, handle_count, 0);
}

int
drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point, uint32_t src_handle,
    uint64_t src_point, uint32_t flags)
{
	struct drm_syncobj_transfer args = {
		.src_handle = src_handle,
		.dst_handle = dst_handle,
		.src_point = src_point,
		.dst_point = dst_point,
		.flags = flags,
		.pad = 0,
	};

	(void)fd;
	return syncobj_ret(call(0xcc, &args, sizeof(args)), false);
}
