/*
 * HakiosMali610 (registered as "HakiosGPU"): the Redmi Note 11T Pro (MT6895 / xaga)
 * Mali-G610 MC6 Panthor DRM UAPI service for Mesa 25.0.7 panfrost/panthor and standalone
 * userland tests.
 *
 * Activated only when boot-arg mali_gpu=1 is set and bsd/dev/hakios.mali610.c has brought
 * up the CSF MCU firmware and global interface. Selector numbers are the low 8 bits of the
 * Linux drm.h and panthor_drm.h ioctl numbers so drmIoctl() maps 1:1 with zero translation.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <mach/mach_time.h>
#include <mach/vm_param.h>
#include <machine/machine_routines.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/proc.h>

#include "MiniIOSurface.h"

/*
 * Mapping a physical range, for the kHakiosMmio selector: the display engine's
 * registers live in blocks this driver does not otherwise touch (LARB, MMSYS,
 * OVL0/1, DSI0), and reading one of them is how the scanout layout gets worked
 * out without a kernel build per register.
 */
#include <vm/memory_types.h> /* VM_WIMG_IO */
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
extern "C" void ml_io_unmap(vm_offset_t address, vm_size_t size);

extern "C" {
struct mali610_gpu_info {
	uint32_t gpu_id;
	uint32_t gpu_rev;
	uint32_t csf_id;
	uint32_t l2_features;
	uint32_t tiler_features;
	uint32_t mem_features;
	uint32_t mmu_features;
	uint32_t thread_features;
	uint32_t max_threads;
	uint32_t thread_max_workgroup_size;
	uint32_t thread_max_barrier_size;
	uint32_t coherency_features;
	uint32_t texture_features[4];
	uint32_t as_present;
	uint32_t selected_coherency;
	uint64_t shader_present;
	uint64_t l2_present;
	uint64_t tiler_present;
	uint32_t core_features;
	uint32_t pad;
	uint64_t gpu_features;
};

struct mali610_csif_info {
	uint32_t csg_slot_count;
	uint32_t cs_slot_count;
	uint32_t cs_reg_count;
	uint32_t scoreboard_slot_count;
	uint32_t unpreserved_cs_reg_count;
	uint32_t pad;
};

struct mali610_timestamp_info {
	uint64_t timestamp_frequency;
	uint64_t current_timestamp;
	uint64_t timestamp_offset;
	uint32_t flags;
	uint32_t duration_nsec;
	uint64_t cycle_count;
	uint64_t cpu_timestamp_sec;
	uint64_t cpu_timestamp_nsec;
};

struct mali610_queue_spec {
	uint8_t priority;
	uint8_t pad[3];
	uint32_t ringbuf_size;
};

struct mali610_group_create_args {
	uint32_t vm_id;
	uint8_t max_compute;
	uint8_t max_fragment;
	uint8_t max_tiler;
	uint8_t priority;
	uint64_t compute_mask;
	uint64_t fragment_mask;
	uint64_t tiler_mask;
	uint32_t queue_count;
	const struct mali610_queue_spec *queues;
};

bool hakios_mali610_ready(void);
uint32_t hakios_mali610_bump_flush_id(void);
bool hakios_mali610_query_gpu_info(struct mali610_gpu_info *out);
bool hakios_mali610_query_csif_info(struct mali610_csif_info *out);
bool hakios_mali610_query_timestamp_info(struct mali610_timestamp_info *inout);
void hakios_mali610_flush_dcache(void *kva, size_t size);
void hakios_mali610_report_fault(const char *why);
void hakios_mali610_ledger(const char *, const void *, int, uint32_t, uint32_t, uint32_t, int);
int hakios_mali610_vm_create(uint64_t *inout_user_va_range, uint32_t *out_vm_id);
int hakios_mali610_vm_destroy(uint32_t vm_id);
int hakios_mali610_vm_get_state(uint32_t vm_id, uint32_t *out_state);
int hakios_mali610_vm_map_pas(uint32_t vm_id, uint64_t va, const uint64_t *pas,
    uint32_t count_4k, uint32_t map_flags);
int hakios_mali610_vm_unmap(uint32_t vm_id, uint64_t va, uint64_t size);
int hakios_mali610_vm_alloc_kernel_va(uint32_t vm_id, uint64_t size, uint64_t align,
    uint64_t *out_va);
void hakios_mali610_vm_free_kernel_va(uint32_t vm_id, uint64_t va, uint64_t size);
int hakios_mali610_group_create(const struct mali610_group_create_args *args,
    uint32_t *out_hw_group);
int hakios_mali610_group_destroy(uint32_t hw_group);
int hakios_mali610_group_get_state(uint32_t hw_group, uint32_t *out_state,
    uint32_t *out_fatal_queues);
int hakios_mali610_queue_submit(uint32_t hw_group, uint32_t queue_idx,
    uint64_t stream_addr, uint32_t stream_size, uint32_t latest_flush, uint64_t *out_seq);
int hakios_mali610_queue_submit_tl(uint32_t hw_group, uint32_t queue_idx,
    uint64_t stream_addr, uint32_t stream_size, uint32_t latest_flush,
    uint64_t *out_seq, struct mali_fence_timeline **out_tl);
int hakios_mali610_queue_submit_tl_flags(uint32_t hw_group, uint32_t queue_idx,
    uint64_t stream_addr, uint32_t stream_size, uint32_t latest_flush,
    uint32_t submit_flags, uint64_t *out_seq, struct mali_fence_timeline **out_tl);
void hakios_mali610_queue_flush_db(uint32_t hw_group, uint32_t q_mask);
uint64_t hakios_mali610_get_db_rings(void);
int hakios_mali610_queue_poll(uint32_t hw_group, uint32_t queue_idx,
    uint64_t target_seq, bool *out_done);
void hakios_mali610_timeline_retain(struct mali_fence_timeline *tl);
void hakios_mali610_timeline_release(struct mali_fence_timeline *tl);
uint64_t hakios_mali610_timeline_epoch(const struct mali_fence_timeline *tl);
int hakios_mali610_timeline_poll_status(struct mali_fence_timeline *tl, uint64_t expected_epoch,
    uint32_t queue_idx, uint64_t target_seq);
int hakios_mali610_timeline_query_terminal_status(struct mali_fence_timeline *tl,
    uint64_t expected_epoch, uint32_t queue_idx, uint64_t target_seq);
void hakios_mali610_group_mark_timedout(uint32_t hw_group);
void hakios_mali610_hw_prof_snapshot(uint64_t out[26]);
void hakios_mali610_get_top_commit_status(int *rc_out, int *ack_out);

void HakiosMali610Start(void);
void MiniIOMobileFramebufferShow(const uint8_t *pixels, uint32_t width, uint32_t height,
    uint32_t rowBytes);
bool hakios_mali610_tiler_oom_grow(uint32_t vm_id, uint64_t heap_ctx_va,
    uint64_t *out_encoded_va, uint32_t *out_chunk_count);
}

/* ------------------------------------------------------------------ Linux drm.h & panthor_drm.h ABI */

enum {
	kDrmGemClose                    = 0x09,

	kPanthorDevQuery                = 0x40,
	kPanthorVmCreate                = 0x41,
	kPanthorVmDestroy               = 0x42,
	kPanthorVmBind                  = 0x43,
	kPanthorVmGetState              = 0x44,
	kPanthorBoCreate                = 0x45,
	kPanthorBoMmapOffset            = 0x46,
	kPanthorGroupCreate             = 0x47,
	kPanthorGroupDestroy            = 0x48,
	kPanthorGroupSubmit             = 0x49,
	kPanthorGroupGetState           = 0x4a,
	kPanthorTilerHeapCreate         = 0x4b,
	kPanthorTilerHeapDestroy        = 0x4c,
	kPanthorBoSetLabel              = 0x4d,
	kPanthorSetUserMmioOffset       = 0x4e,
	kPanthorBoSync                  = 0x4f,
	kPanthorBoQueryInfo             = 0x50,

	kHakiosSurface                  = 0x7e,
	kHakiosShow                     = 0x7f,
	/*
	 * Read or write one 32-bit register of a mapped block.
	 *
	 * Working out where the display engine reads its picture from means reading
	 * registers in blocks the driver does not otherwise touch: LARB's port 9
	 * NONSEC_CON (whether this path goes through the display IOMMU), MMSYS_OVL_CON
	 * (whether OVL0/1 feed 4/6 through the cascade), OVL0/1's own l1 address, and
	 * DSI0's frame timing. Each of those is one 32-bit read at an absolute
	 * physical address, and the alternative was a new kernel build for every one.
	 *
	 * The block is ml_io_map()ed, read (or written), and unmapped again, so this
	 * does not keep a mapping alive and cannot be handed a different address
	 * between the read and the write.
	 *
	 *   in:  addr (uint64), value (uint32), write (uint32)
	 *   out: value (uint32), read back after a write
	 *
	 * Only blocks that are already powered are meant to be probed: reading a
	 * register of a block whose clock is off is not a diagnostic, whatever it
	 * returns.
	 */
	kHakiosMmio                    = 0x80,
	kHakiosBoCreateHost            = 0x81,

	kDrmSyncobjCreate               = 0xbf,
	kDrmSyncobjDestroy              = 0xc0,
	kDrmSyncobjHandleToFd           = 0xc1,
	kDrmSyncobjFdToHandle           = 0xc2,
	kDrmSyncobjWait                 = 0xc3,
	kDrmSyncobjReset                = 0xc4,
	kDrmSyncobjSignal               = 0xc5,
	kDrmSyncobjTimelineWait         = 0xca,
	kDrmSyncobjQuery                = 0xcb,
	kDrmSyncobjTransfer             = 0xcc,
	kDrmSyncobjTimelineSignal       = 0xcd,
};

#define kHakiosFlushIdMemoryType                0x7fff0000u
#define kHakiosMmapBaseOffset                   0x100000ull
#define kHakiosDescribe                         0xffffffffu

#define DRM_PANTHOR_USER_MMIO_OFFSET_32BIT      (1ull << 43)
#define DRM_PANTHOR_USER_MMIO_OFFSET_64BIT      (1ull << 56)

#define DRM_PANTHOR_DEV_QUERY_GPU_INFO                  0u
#define DRM_PANTHOR_DEV_QUERY_CSIF_INFO                 1u
#define DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO            2u
#define DRM_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO     3u
#define DRM_PANTHOR_DEV_QUERY_MMU_INFO                  4u

#define DRM_PANTHOR_BO_NO_MMAP                  (1u << 0)
#define DRM_PANTHOR_BO_WB_MMAP                  (1u << 1)
#define DRM_PANTHOR_BO_IS_IMPORTED              (1u << 0)

#define DRM_PANTHOR_VM_BIND_ASYNC               (1u << 0)
#define DRM_PANTHOR_VM_BIND_OP_MAP_READONLY     (1u << 0)
#define DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC       (1u << 1)
#define DRM_PANTHOR_VM_BIND_OP_MAP_UNCACHED     (1u << 2)
#define DRM_PANTHOR_VM_BIND_OP_MAP_SPARSE       (1u << 3)
#define DRM_PANTHOR_VM_BIND_OP_FLAGS_VALID      0x7u
#define DRM_PANTHOR_VM_BIND_OP_TYPE_MASK        (0xfu << 28)
#define DRM_PANTHOR_VM_BIND_OP_TYPE_MAP         (0u << 28)
#define DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP       (1u << 28)
#define DRM_PANTHOR_VM_BIND_OP_TYPE_SYNC_ONLY   (2u << 28)

#define DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK            0xffu
#define DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ         0u
#define DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ 1u
#define DRM_PANTHOR_SYNC_OP_SIGNAL                      (1u << 31)

#define DRM_SYNCOBJ_CREATE_SIGNALED             (1u << 0)
#define DRM_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNC    (1u << 0)
#define DRM_SYNCOBJ_HANDLE_TO_FD_EXPORT_SYNC    (1u << 0)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL         (1u << 0)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT  (1u << 1)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE   (1u << 2)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_DEADLINE    (1u << 3)
#define DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED  (1u << 0)

struct drm_gem_close {
	uint32_t handle;
	uint32_t pad;
};

struct drm_panthor_obj_array {
	uint32_t stride;
	uint32_t count;
	uint64_t array;
};

struct drm_panthor_sync_op {
	uint32_t flags;
	uint32_t handle;
	uint64_t timeline_value;
};

struct drm_panthor_dev_query {
	uint32_t type;
	uint32_t size;
	uint64_t pointer;
};

struct drm_panthor_group_priorities_info {
	uint8_t allowed_mask;
	uint8_t pad[3];
};

struct drm_panthor_mmu_info {
	uint64_t page_size_bitmap;
};

struct drm_panthor_vm_create {
	uint32_t flags;
	uint32_t id;
	uint64_t user_va_range;
};

struct drm_panthor_vm_destroy {
	uint32_t id;
	uint32_t pad;
};

struct drm_panthor_vm_bind_op {
	uint32_t flags;
	uint32_t bo_handle;
	uint64_t bo_offset;
	uint64_t va;
	uint64_t size;
	struct drm_panthor_obj_array syncs;
};

struct drm_panthor_vm_bind {
	uint32_t vm_id;
	uint32_t flags;
	struct drm_panthor_obj_array ops;
};

struct drm_panthor_vm_get_state {
	uint32_t vm_id;
	uint32_t state;
};

struct drm_panthor_bo_create {
	uint64_t size;
	uint32_t flags;
	uint32_t exclusive_vm_id;
	uint32_t handle;
	uint32_t pad;
};

struct drm_panthor_bo_mmap_offset {
	uint32_t handle;
	uint32_t pad;
	uint64_t offset;
};

struct drm_panthor_group_create {
	struct drm_panthor_obj_array queues;
	uint8_t max_compute_cores;
	uint8_t max_fragment_cores;
	uint8_t max_tiler_cores;
	uint8_t priority;
	uint32_t pad;
	uint64_t compute_core_mask;
	uint64_t fragment_core_mask;
	uint64_t tiler_core_mask;
	uint32_t vm_id;
	uint32_t group_handle;
};

struct drm_panthor_group_destroy {
	uint32_t group_handle;
	uint32_t pad;
};

struct drm_panthor_queue_submit {
	uint32_t queue_index;
	uint32_t stream_size;
	uint64_t stream_addr;
	uint32_t latest_flush;
	uint32_t pad;
	struct drm_panthor_obj_array syncs;
};

struct drm_panthor_group_submit {
	uint32_t group_handle;
	uint32_t pad;
	struct drm_panthor_obj_array queue_submits;
};

struct drm_panthor_group_get_state {
	uint32_t group_handle;
	uint32_t state;
	uint32_t fatal_queues;
	uint32_t pad;
};

struct drm_panthor_tiler_heap_create {
	uint32_t vm_id;
	uint32_t initial_chunk_count;
	uint32_t chunk_size;
	uint32_t max_chunks;
	uint32_t target_in_flight;
	uint32_t handle;
	uint64_t tiler_heap_ctx_gpu_va;
	uint64_t first_heap_chunk_gpu_va;
};

struct drm_panthor_tiler_heap_destroy {
	uint32_t handle;
	uint32_t pad;
};

struct drm_panthor_bo_set_label {
	uint32_t handle;
	uint32_t pad;
	uint64_t label;
};

struct drm_panthor_set_user_mmio_offset {
	uint64_t offset;
};

struct drm_panthor_bo_sync_op {
	uint32_t handle;
	uint32_t type;
	uint64_t offset;
	uint64_t size;
};

struct drm_panthor_bo_sync {
	struct drm_panthor_obj_array ops;
};

struct drm_panthor_bo_query_info {
	uint32_t handle;
	uint32_t extra_flags;
	uint32_t create_flags;
	uint32_t pad;
};

struct drm_syncobj_create {
	uint32_t handle;
	uint32_t flags;
};

struct drm_syncobj_destroy {
	uint32_t handle;
	uint32_t pad;
};

struct drm_syncobj_handle {
	uint32_t handle;
	uint32_t flags;
	int32_t fd;
	uint32_t pad;
};

struct drm_syncobj_transfer {
	uint32_t src_handle;
	uint32_t dst_handle;
	uint64_t src_point;
	uint64_t dst_point;
	uint32_t flags;
	uint32_t pad;
};

struct drm_syncobj_wait {
	uint64_t handles;
	int64_t timeout_nsec;
	uint32_t count_handles;
	uint32_t flags;
	uint32_t first_signaled;
	uint32_t pad;
	uint64_t deadline_nsec;
};

struct drm_syncobj_timeline_wait {
	uint64_t handles;
	uint64_t points;
	int64_t timeout_nsec;
	uint32_t count_handles;
	uint32_t flags;
	uint32_t first_signaled;
	uint32_t pad;
	uint64_t deadline_nsec;
};

struct drm_syncobj_array {
	uint64_t handles;
	uint32_t count_handles;
	uint32_t pad;
};

struct drm_syncobj_timeline_array {
	uint64_t handles;
	uint64_t points;
	uint32_t count_handles;
	uint32_t flags;
};

struct hakios_surface {
	uint32_t surface;
	uint32_t handle;
	uint64_t size;
	uint32_t offset;
	uint32_t rowBytes;
	uint32_t width;
	uint32_t height;
	uint32_t pixelFormat;
	uint32_t planes;
};

struct hakios_show {
	uint64_t pixels;
	uint32_t width;
	uint32_t height;
	uint32_t rowBytes;
	uint32_t pad;
};

struct hakios_mmio {
	uint64_t addr;          /* absolute physical address, 4-byte aligned */
	uint32_t value;         /* the value read, or the value written */
	uint32_t write;         /* 0: read; 1: write, and read back */
};

struct hakios_bo_create_host {
	uint64_t addr;          /* user virtual address, 4 KiB aligned */
	uint64_t size;          /* byte length, non-zero, 4 KiB aligned */
	uint32_t handle;        /* out: BO handle (1..PANTHOR_MAX_BOS) */
	uint32_t pad;           /* must be 0 */
};
static_assert(sizeof(struct hakios_bo_create_host) == 24, "hakios_bo_create_host size");

static_assert(sizeof(struct mali610_gpu_info) == 112, "drm_panthor_gpu_info size");
static_assert(sizeof(struct mali610_csif_info) == 24, "drm_panthor_csif_info size");
static_assert(sizeof(struct mali610_timestamp_info) == 56, "drm_panthor_timestamp_info size");
static_assert(sizeof(struct drm_panthor_vm_bind_op) == 48, "drm_panthor_vm_bind_op size");
static_assert(sizeof(struct drm_panthor_bo_create) == 24, "drm_panthor_bo_create size");
static_assert(sizeof(struct drm_panthor_group_create) == 56, "drm_panthor_group_create size");
static_assert(sizeof(struct drm_panthor_queue_submit) == 40, "drm_panthor_queue_submit size");
static_assert(sizeof(struct drm_panthor_tiler_heap_create) == 40, "tiler_heap_create size");
static_assert(sizeof(struct drm_syncobj_transfer) == 32, "drm_syncobj_transfer size");
static_assert(sizeof(struct drm_syncobj_timeline_wait) == 48, "drm_syncobj_timeline_wait size");

/* ------------------------------------------------------------------ Per-client resource tables */

#define PANTHOR_MAX_BOS                 4096u
#define PANTHOR_MAX_BO_SIZE             (256ull << 20)
#define PANTHOR_MAX_CLIENT_VMS          8u
#define PANTHOR_MAX_CLIENT_GROUPS       4u
#define PANTHOR_MAX_HEAPS               32u
#define PANTHOR_MAX_HEAP_CHUNKS         128u
#define PANTHOR_MAX_HEAP_BYTES          (256ull << 20)
#define PANTHOR_MAX_SURFACE_TRACK       64u
#define PANTHOR_MAX_SYNCOBJS            1024u
#define PANTHOR_MAX_SYNC_FILES          64u
#define PANTHOR_SYNCOBJ_POINTS          8u
#define PANTHOR_MAX_BIND_OPS            256u
#define PANTHOR_MAX_QUEUE_SUBMITS       1024u
#define PANTHOR_MAX_SYNC_OPS            128u
#define PANTHOR_MAX_WAIT_HANDLES        64u
#define PANTHOR_WAIT_CAP_NS             (5ull * NSEC_PER_SEC)

struct panthor_bo_ref;
struct panthor_binding;

struct panthor_bo {
	struct panthor_bo_ref *backing;
	IOMemoryDescriptor *memory;
	IOMemoryMap *cpuMap;
	void *kva;
	MiniIOSurface *surface;
	uint64_t size;
	uint32_t create_flags;
	uint32_t exclusive_vm_id;
	uint32_t last_clean_seed;
	bool seed_valid;
	bool imported;
	bool prepared;
	bool host_import;
};

/* Stable backing ownership is separate from a reusable userspace handle slot.
 * All refcounts/binding lists are under gPanthorLock; final IOKit releases are not. */
struct panthor_bo_ref {
 uint32_t refs;
 struct panthor_bo value;
 struct panthor_bo_ref *next;
};
struct panthor_binding {
 uint64_t va, size;
 struct panthor_bo_ref *backing;
 struct panthor_binding *next;
};
struct panthor_client_vm {
	bool active;
	bool closing;
	uint32_t vm_id;
	uint64_t user_va_range;
	struct panthor_binding *bindings;
};

struct panthor_heap_chunk {
	uint32_t vm_id;
	struct panthor_heap_chunk *next;
	IOBufferMemoryDescriptor *mem;
	uint64_t gpu_va;
	uint64_t alloc_size;
};

struct panthor_tiler_heap {
	bool active;
	uint32_t vm_id;
	uint32_t chunk_size;
	uint32_t chunk_count;
	IOBufferMemoryDescriptor *ctx_mem;
	uint64_t ctx_gpu_va;
	struct panthor_tiler_heap *global_next;
	struct panthor_heap_chunk *chunk_head;
	struct panthor_heap_chunk *chunk_tail;
};

struct panthor_sync_fence {
	uint32_t hw_group;              /* 0 = immediate / CPU-signaled */
	uint32_t queue_idx;
	uint64_t target_seq;
};

struct panthor_syncobj {
	bool in_use;
	bool binary_signaled;
	bool has_binary_fence;
	struct panthor_sync_fence binary_fence;
	uint64_t signaled_point;
	uint64_t max_point;
	struct {
		uint64_t point;
		struct panthor_sync_fence fence;
	} pending[PANTHOR_SYNCOBJ_POINTS];
};

struct panthor_sync_file {
	bool in_use;
	bool signaled;
	bool has_fence;
	struct panthor_sync_fence fence;
};

static IOLock *gPanthorLock;
static IOBufferMemoryDescriptor *gFlushIdMem;
static volatile uint32_t *gFlushIdPtr;
static struct panthor_tiler_heap *gActiveHeapList;

static inline uint64_t
panthor_pack_surface_seq(uint32_t hw_group, uint32_t queue_idx, uint64_t gpu_seq)
{
	if (hw_group == 0u || gpu_seq == 0ull) {
		return 0ull;
	}
	return ((uint64_t)(hw_group & 0xffu) << 56) |
	    ((uint64_t)(queue_idx & 0xffu) << 48) |
	    (gpu_seq & 0x0000ffffffffffffull);
}

static void
panthor_publish_flush_id(void)
{
	uint32_t id = hakios_mali610_bump_flush_id();
	if (gFlushIdPtr != NULL) {
		__atomic_store_n(&gFlushIdPtr[0], id ? id : 1u, __ATOMIC_RELEASE);
	}
}

static uint64_t
panthor_now_ns(void)
{
	uint64_t ns = 0ull;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

enum {
	kMaliPollPending   = 0,
	kMaliPollComplete  = 1,
	kMaliPollCancelled = 2,
	kMaliPollError     = 3,
};

struct mali_xwait_snap {
	struct mali_fence_timeline *tl;
	uint64_t epoch;
	uint64_t target_seq;
	uint32_t slot;
	uint32_t queue;
	bool done;
};

static uint32_t gMaliSurfXwait = 1u;
static uint32_t gMaliXwaitStrict = 1u; /* Sol R17-8 §5.4: fail-closed on timeout/error (mali_xwait_strict=0 to bypass) */
static uint64_t gMaliXwaitHits = 0ull;
static uint64_t gMaliXwaitTotalUs = 0ull;
static uint64_t gMaliXwaitMaxUs = 0ull;
static uint64_t gMaliXwaitHist[5] = { 0ull, 0ull, 0ull, 0ull, 0ull }; /* <1ms, <4ms, <16ms, <100ms, >=100ms */
static uint64_t gMaliXwaitCancelled = 0ull;
static uint64_t gMaliXwaitErrors = 0ull;
static uint64_t gMaliXwaitTimeouts = 0ull;
static uint64_t gMaliXwaitSamplesUs[64] = {0};
static uint64_t gMaliXwaitSampleIdx = 0ull;
static uint64_t gMaliGroupCreateOk = 0ull;
static uint64_t gMaliGroupEnospc = 0ull;
static uint64_t gMaliGroupOtherErr = 0ull;
static uint64_t gMaliCsgPeak = 0ull;
static uint64_t gMaliQueueCountMax = 0ull;

static void
mali_atomic_max_u64(uint64_t *slot, uint64_t val)
{
	uint64_t cur = __atomic_load_n(slot, __ATOMIC_RELAXED);
	while (val > cur &&
	    !__atomic_compare_exchange_n(slot, &cur, val, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

static void
mali_xwait_record_latency(uint64_t waited_us)
{
	uint32_t b = (waited_us < 1000ull) ? 0u
	    : (waited_us < 4000ull) ? 1u
	    : (waited_us < 16000ull) ? 2u
	    : (waited_us < 100000ull) ? 3u : 4u;
	__atomic_add_fetch(&gMaliXwaitHist[b], 1ull, __ATOMIC_RELAXED);
	uint64_t idx = __atomic_fetch_add(&gMaliXwaitSampleIdx, 1ull, __ATOMIC_RELAXED);
	__atomic_store_n(&gMaliXwaitSamplesUs[idx & 63ull], waited_us, __ATOMIC_RELAXED);
	mali_atomic_max_u64(&gMaliXwaitMaxUs, waited_us);
}

void
hakios_mali_surface_release_fences(MiniIOSurface *surface)
{
	if (surface == NULL) {
		return;
	}
	/* Called from MiniIOSurface::free() when holders == 0 (unreachable): no lock needed. */
	for (uint32_t s = 0; s < MINISURF_MALI_SLOTS; s++) {
		for (uint32_t q = 0; q < MINISURF_MALI_QUEUES; q++) {
			struct mali_fence_timeline *tl = surface->maliPending[s][q].timeline;
			surface->maliPending[s][q].timeline = NULL;
			surface->maliPending[s][q].epoch = 0ull;
			surface->maliPending[s][q].target_seq = 0ull;
			if (tl != NULL) {
				hakios_mali610_timeline_release(tl);
			}
		}
	}
}

static uint64_t gMaliDrawnCalls, gMaliDrawnRetries, gMaliDrawnLong, gMaliDrawnMaxUs;
static uint64_t gMaliDrawnLastSid, gMaliDrawnLastUs, gMaliDrawnLastSnap, gMaliDrawnLastLoops;
static uint64_t gMaliProfSubBatches, gMaliProfSubRecs, gMaliProfSubLastCnt, gMaliProfSubTotUs, gMaliProfSubLastUs;
static uint64_t gMaliProfSyncWaits, gMaliProfSyncWaitUs, gMaliProfXwaitCnt, gMaliProfXwaitUs;
static uint64_t gMaliProfPreflushCalls, gMaliProfPreflushDcHits, gMaliProfPreflushUs, gMaliProfHwSubUs;
static int gMaliL2Cache = -1;
static uint64_t gMaliProfVmBindCached, gMaliProfVmBindUncached;
static uint64_t gMaliProfSnapPollUs, gMaliProfSnapPostDcUs, gMaliProfSnapLastQU[3], gMaliProfSnapLastPolls;
static uint64_t gMaliProfFbReadSkips, gMaliProfSnap0ForceDc;
static uint64_t gMaliProfFfCoal, gMaliProfFfLast, gMaliProfFfSig, gMaliProfFfEmp;
static uint64_t gMaliProfHostNsCreated, gMaliProfHostNsFlushes;
static uint32_t gMaliFastFlush = 3u;

extern "C" uint32_t
hakios_mali_get_fast_flush(void)
{
	return __atomic_load_n(&gMaliFastFlush, __ATOMIC_RELAXED);
}

extern "C" void
hakios_mali_set_fast_flush(uint32_t mode)
{
	if (mode > 3u) {
		mode = 3u;
	}
	__atomic_store_n(&gMaliFastFlush, mode, __ATOMIC_RELAXED);
}

extern "C" size_t
hakios_mali_prof_format(char *buf, size_t sz)
{
	if (buf == NULL || sz == 0) return 0;
	uint64_t hw[26] = {0};
	int top_rc = -999, top_ack = -999;
	hakios_mali610_hw_prof_snapshot(hw);
	hakios_mali610_get_top_commit_status(&top_rc, &top_ack);
	uint64_t batches = __atomic_load_n(&gMaliProfSubBatches, __ATOMIC_RELAXED);
	uint64_t calls = __atomic_load_n(&gMaliDrawnCalls, __ATOMIC_RELAXED);
	uint64_t db_rings = hakios_mali610_get_db_rings();
	uint32_t ff_mode = __atomic_load_n(&gMaliFastFlush, __ATOMIC_RELAXED);
	return (size_t)snprintf(buf, sz,
	    "mali_prof:\n"
	    "  submit: batches=%llu recs=%llu last_cnt=%llu avg=%lluus last=%lluus hw_avg=%lluus ring_spins=%llu db_rings=%llu ff=%u(coal=%llu last=%llu sig=%llu emp=%llu)\n"
	    "  sub_wait: sync_waits=%llu(%lluus) xwaits=%llu(%lluus) preflush=%llu(dc_hits=%llu,hns=%llu/%llu,%lluus) fbr_skip=%llu sn0_dc=%llu\n"
	    "  snap_wait: calls=%llu poll_avg=%lluus post_dc_avg=%lluus last_q_us=(%llu,%llu,%llu) last_polls=%llu\n"
	    "  hw: sh_pres=0x%llx sh_rdy=0x%llx l2_rdy=0x%llx til_rdy=0x%llx csgs=%llu l2_vm=%d(c=%llu,nc=%llu)\n"
	    "  gpueb: opp=(top=%llu,stk=%llu) freq=(top=%llukHz,stk=%llukHz) pll=(gpu=%llukHz,stk=%llukHz) top_commit=(rc=%d,ack=%d)\n"
	    "  csg0: q=%llu ring=%lluB allow_f=0x%llx ep_req=0x%llx ep_cur=0x%llx\n"
	    "        q0(s=%llu,c=%llu,inf=%lluB) q1(s=%llu,c=%llu,inf=%lluB) q2(s=%llu,c=%llu,inf=%lluB)",
	    (unsigned long long)batches,
	    (unsigned long long)__atomic_load_n(&gMaliProfSubRecs, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSubLastCnt, __ATOMIC_RELAXED),
	    (unsigned long long)(batches ? __atomic_load_n(&gMaliProfSubTotUs, __ATOMIC_RELAXED) / batches : 0ull),
	    (unsigned long long)__atomic_load_n(&gMaliProfSubLastUs, __ATOMIC_RELAXED),
	    (unsigned long long)(batches ? __atomic_load_n(&gMaliProfHwSubUs, __ATOMIC_RELAXED) / batches : 0ull),
	    (unsigned long long)hw[4],
	    (unsigned long long)db_rings,
	    ff_mode,
	    (unsigned long long)__atomic_load_n(&gMaliProfFfCoal, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfFfLast, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfFfSig, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfFfEmp, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSyncWaits, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSyncWaitUs, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfXwaitCnt, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfXwaitUs, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfPreflushCalls, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfPreflushDcHits, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfHostNsFlushes, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfHostNsCreated, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfPreflushUs, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfFbReadSkips, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSnap0ForceDc, __ATOMIC_RELAXED),
	    (unsigned long long)calls,
	    (unsigned long long)(calls ? __atomic_load_n(&gMaliProfSnapPollUs, __ATOMIC_RELAXED) / calls : 0ull),
	    (unsigned long long)(calls ? __atomic_load_n(&gMaliProfSnapPostDcUs, __ATOMIC_RELAXED) / calls : 0ull),
	    (unsigned long long)__atomic_load_n(&gMaliProfSnapLastQU[0], __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSnapLastQU[1], __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSnapLastQU[2], __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfSnapLastPolls, __ATOMIC_RELAXED),
	    (unsigned long long)hw[0], (unsigned long long)hw[1], (unsigned long long)hw[2],
	    (unsigned long long)hw[3], (unsigned long long)hw[5],
	    gMaliL2Cache,
	    (unsigned long long)__atomic_load_n(&gMaliProfVmBindCached, __ATOMIC_RELAXED),
	    (unsigned long long)__atomic_load_n(&gMaliProfVmBindUncached, __ATOMIC_RELAXED),
	    (unsigned long long)hw[18], (unsigned long long)hw[19],
	    (unsigned long long)hw[20], (unsigned long long)hw[21],
	    (unsigned long long)hw[24], (unsigned long long)hw[25],
	    top_rc, top_ack,
	    (unsigned long long)hw[22], (unsigned long long)hw[6], (unsigned long long)hw[23],
	    (unsigned long long)hw[7], (unsigned long long)hw[8],
	    (unsigned long long)hw[9], (unsigned long long)hw[12], (unsigned long long)hw[15],
	    (unsigned long long)hw[10], (unsigned long long)hw[13], (unsigned long long)hw[16],
	    (unsigned long long)hw[11], (unsigned long long)hw[14], (unsigned long long)hw[17]);
}

extern "C" void
hakios_mali610_get_xwait_stats(uint64_t out[16])
{
	if (!out) return;
	uint64_t hw[26] = {0};
	hakios_mali610_hw_prof_snapshot(hw);
	out[0]  = (uint64_t)gMaliSurfXwait;
	out[1]  = (uint64_t)gMaliXwaitStrict;
	out[2]  = __atomic_load_n(&gMaliXwaitHits, __ATOMIC_RELAXED);
	out[3]  = __atomic_load_n(&gMaliXwaitTotalUs, __ATOMIC_RELAXED);
	out[4]  = __atomic_load_n(&gMaliXwaitMaxUs, __ATOMIC_RELAXED);
	out[5]  = __atomic_load_n(&gMaliXwaitErrors, __ATOMIC_RELAXED);
	out[6]  = __atomic_load_n(&gMaliXwaitTimeouts, __ATOMIC_RELAXED);
	out[7]  = __atomic_load_n(&gMaliXwaitCancelled, __ATOMIC_RELAXED);
	for (unsigned i = 0; i < 5u; i++) {
		out[8u + i] = __atomic_load_n(&gMaliXwaitHist[i], __ATOMIC_RELAXED);
	}
	out[13] = hw[5];
	out[14] = __atomic_load_n(&gMaliProfSubBatches, __ATOMIC_RELAXED);
	out[15] = __atomic_load_n(&gMaliProfSyncWaits, __ATOMIC_RELAXED);
}

extern "C" void
hakios_mali610_get_rollout_telemetry(uint64_t extra[8], uint64_t samples_us[64], uint32_t *sample_count)
{
	uint64_t hw[26] = {0};
	hakios_mali610_hw_prof_snapshot(hw);
	mali_atomic_max_u64(&gMaliCsgPeak, hw[5]);
	if (extra) {
		extra[0] = hw[5];
		extra[1] = __atomic_load_n(&gMaliCsgPeak, __ATOMIC_RELAXED);
		extra[2] = __atomic_load_n(&gMaliGroupCreateOk, __ATOMIC_RELAXED);
		extra[3] = __atomic_load_n(&gMaliGroupEnospc, __ATOMIC_RELAXED);
		extra[4] = __atomic_load_n(&gMaliGroupOtherErr, __ATOMIC_RELAXED);
		extra[5] = __atomic_load_n(&gMaliQueueCountMax, __ATOMIC_RELAXED);
		extra[6] = __atomic_load_n(&gMaliXwaitSampleIdx, __ATOMIC_RELAXED);
		extra[7] = 0ull;
	}
	uint64_t total = __atomic_load_n(&gMaliXwaitSampleIdx, __ATOMIC_RELAXED);
	uint32_t n = (total >= 64ull) ? 64u : (uint32_t)total;
	if (samples_us) {
		for (uint32_t i = 0; i < n; i++) {
			samples_us[i] = __atomic_load_n(&gMaliXwaitSamplesUs[i], __ATOMIC_RELAXED);
		}
	}
	if (sample_count) {
		*sample_count = n;
	}
}

extern "C" void
hakios_mali_drawn_stats(uint64_t out[8])
{
	if (!out) return;
	out[0] = __atomic_load_n(&gMaliDrawnCalls, __ATOMIC_RELAXED);
	out[1] = __atomic_load_n(&gMaliDrawnRetries, __ATOMIC_RELAXED);
	out[2] = __atomic_load_n(&gMaliDrawnLong, __ATOMIC_RELAXED);
	out[3] = __atomic_load_n(&gMaliDrawnMaxUs, __ATOMIC_RELAXED);
	out[4] = __atomic_load_n(&gMaliDrawnLastSid, __ATOMIC_RELAXED);
	out[5] = __atomic_load_n(&gMaliDrawnLastUs, __ATOMIC_RELAXED);
	out[6] = __atomic_load_n(&gMaliDrawnLastSnap, __ATOMIC_RELAXED);
	out[7] = __atomic_load_n(&gMaliDrawnLastLoops, __ATOMIC_RELAXED);
}

bool
hakios_mali_surface_drawn(MiniIOSurface *surface, uint64_t milliseconds)
{
	if (surface == NULL || gPanthorLock == NULL) {
		return true;
	}

	uint64_t start_ns = panthor_now_ns();
	uint64_t budget_ns = milliseconds * 1000000ull;
	if (budget_ns > PANTHOR_WAIT_CAP_NS) {
		budget_ns = PANTHOR_WAIT_CAP_NS;
	}
	uint64_t deadline_ns = start_ns + budget_ns;
	uint64_t loops = 0ull;
	uint64_t total_snaps = 0ull;

	for (;;) {
		loops++;
		struct {
			struct mali_fence_timeline *tl;
			uint64_t epoch;
			uint64_t target_seq;
			uint32_t slot;
			uint32_t queue;
			bool done;
		} snap[MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES];
		uint32_t snap_count = 0u;
		uint64_t snap_ver = 0ull;
		bool content_err = false;

		IOLockLock(gPanthorLock);
		content_err = surface->maliContentError;
		snap_ver = surface->maliFenceVersion;
		void *idle_flush_kva = NULL;
		size_t idle_flush_sz = 0;
		if (!content_err) {
			for (uint32_t s = 0; s < MINISURF_MALI_SLOTS; s++) {
				for (uint32_t q = 0; q < MINISURF_MALI_QUEUES; q++) {
					struct minisurf_mali_pending *p = &surface->maliPending[s][q];
					if (p->timeline != NULL && p->target_seq != 0ull) {
						hakios_mali610_timeline_retain(p->timeline);
						snap[snap_count].tl = p->timeline;
						snap[snap_count].epoch = p->epoch;
						snap[snap_count].target_seq = p->target_seq;
						snap[snap_count].slot = s;
						snap[snap_count].queue = q;
						snap[snap_count].done = false;
						snap_count++;
					}
				}
			}
			if (snap_count == 0u && snap_ver != surface->maliLastFlushedVersion &&
			    surface->kpixels != NULL && surface->info.allocSize != 0u) {
				idle_flush_kva = surface->kpixels;
				idle_flush_sz = (size_t)round_page_64(surface->info.allocSize);
			}
		}
		IOLockUnlock(gPanthorLock);

		if (content_err) {
			return false;
		}
		if (snap_count == 0u) {
			if (idle_flush_kva != NULL && idle_flush_sz != 0) {
				hakios_mali610_flush_dcache(idle_flush_kva, idle_flush_sz);
				IOLockLock(gPanthorLock);
				if (surface->maliLastFlushedVersion < snap_ver) {
					surface->maliLastFlushedVersion = snap_ver;
				}
				IOLockUnlock(gPanthorLock);
			}
			return true;
		}
		if (loops == 1ull) {
			__atomic_add_fetch(&gMaliDrawnCalls, 1ull, __ATOMIC_RELAXED);
		}
		total_snaps += snap_count;

		bool failed = false;
		bool timed_out = false;
		for (uint32_t spin = 0u; ; spin++) {
			bool any_pending = false;
			for (uint32_t i = 0; i < snap_count; i++) {
				if (snap[i].done) {
					continue;
				}
				int st = hakios_mali610_timeline_poll_status(
				    snap[i].tl, snap[i].epoch, snap[i].queue, snap[i].target_seq);
				if (st == kMaliPollComplete) {
					snap[i].done = true;
				} else if (st == kMaliPollPending) {
					any_pending = true;
				} else {
					failed = true;
					break;
				}
			}
			if (failed || !any_pending) {
				break;
			}
			if (panthor_now_ns() >= deadline_ns) {
				timed_out = true;
				break;
			}
			if (spin < 8u) {
				delay(25);
			} else if (spin < 24u) {
				delay(50);
			} else if (spin < 48u) {
				IOSleep(1);
			} else {
				IOSleep(2);
			}
		}

		if (failed || timed_out) {
			struct mali_fence_timeline *drop[MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES];
			uint32_t drop_count = 0u;
			if (failed) {
				IOLockLock(gPanthorLock);
				surface->maliContentError = true;
				for (uint32_t i = 0; i < snap_count; i++) {
					if (snap[i].done) {
						struct minisurf_mali_pending *p =
						    &surface->maliPending[snap[i].slot][snap[i].queue];
						if (p->timeline == snap[i].tl &&
						    p->epoch == snap[i].epoch &&
						    p->target_seq == snap[i].target_seq) {
							drop[drop_count++] = p->timeline;
							p->timeline = NULL;
							p->epoch = 0ull;
							p->target_seq = 0ull;
						}
					}
				}
				IOLockUnlock(gPanthorLock);
			}
			for (uint32_t i = 0; i < drop_count; i++) {
				hakios_mali610_timeline_release(drop[i]);
			}
			for (uint32_t i = 0; i < snap_count; i++) {
				hakios_mali610_timeline_release(snap[i].tl);
			}
			return false;
		}

		struct mali_fence_timeline *retired[MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES];
		uint32_t retired_count = 0u;
		bool stable_ok = false;

		IOLockLock(gPanthorLock);
		for (uint32_t i = 0; i < snap_count; i++) {
			struct minisurf_mali_pending *p =
			    &surface->maliPending[snap[i].slot][snap[i].queue];
			if (p->timeline == snap[i].tl &&
			    p->epoch == snap[i].epoch &&
			    p->target_seq == snap[i].target_seq) {
				retired[retired_count++] = p->timeline;
				p->timeline = NULL;
				p->epoch = 0ull;
				p->target_seq = 0ull;
			}
		}
		if (!surface->maliContentError && surface->maliFenceVersion == snap_ver) {
			if (surface->kpixels != NULL && surface->info.allocSize != 0u) {
				hakios_mali610_flush_dcache(surface->kpixels,
				    (size_t)round_page_64(surface->info.allocSize));
				if (surface->maliLastFlushedVersion < snap_ver) {
					surface->maliLastFlushedVersion = snap_ver;
				}
			}
			stable_ok = true;
		}
		bool retry_err = surface->maliContentError;
		IOLockUnlock(gPanthorLock);

		for (uint32_t i = 0; i < retired_count; i++) {
			hakios_mali610_timeline_release(retired[i]);
		}
		for (uint32_t i = 0; i < snap_count; i++) {
			hakios_mali610_timeline_release(snap[i].tl);
		}
		if (stable_ok) {
			uint64_t dt_us = (panthor_now_ns() - start_ns) / 1000ull;
			if (loops > 1ull) {
				__atomic_add_fetch(&gMaliDrawnRetries, loops - 1ull, __ATOMIC_RELAXED);
			}
			if (dt_us >= 20000ull) {
				__atomic_add_fetch(&gMaliDrawnLong, 1ull, __ATOMIC_RELAXED);
				__atomic_store_n(&gMaliDrawnLastSid, (uint64_t)surface->sid, __ATOMIC_RELAXED);
				__atomic_store_n(&gMaliDrawnLastUs, dt_us, __ATOMIC_RELAXED);
				__atomic_store_n(&gMaliDrawnLastSnap, total_snaps, __ATOMIC_RELAXED);
				__atomic_store_n(&gMaliDrawnLastLoops, loops, __ATOMIC_RELAXED);
			}
			uint64_t prev = __atomic_load_n(&gMaliDrawnMaxUs, __ATOMIC_RELAXED);
			while (dt_us > prev && !__atomic_compare_exchange_n(&gMaliDrawnMaxUs, &prev, dt_us, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
			}
			return true;
		}
		if (retry_err || panthor_now_ns() >= deadline_ns) {
			return false;
		}
	}
}

void
hakios_mali_surface_snapshot_fences(MiniIOSurface *surface, struct minisurf_mali_snap *snap)
{
	if (snap == NULL) {
		return;
	}
	memset(snap, 0, sizeof(*snap));
	if (surface == NULL || gPanthorLock == NULL) {
		return;
	}
	IOLockLock(gPanthorLock);
	snap->content_error = surface->maliContentError;
	if (!snap->content_error) {
		for (uint32_t s = 0; s < MINISURF_MALI_SLOTS; s++) {
			for (uint32_t q = 0; q < MINISURF_MALI_QUEUES; q++) {
				struct minisurf_mali_pending *p = &surface->maliPending[s][q];
				if (p->timeline != NULL && p->target_seq != 0ull) {
					hakios_mali610_timeline_retain(p->timeline);
					struct minisurf_mali_snap_entry *e = &snap->entries[snap->count++];
					e->timeline = p->timeline;
					e->epoch = p->epoch;
					e->target_seq = p->target_seq;
					e->slot = s;
					e->queue = q;
				}
			}
		}
	}
	IOLockUnlock(gPanthorLock);
}

void
hakios_mali_surface_drop_snapshot(struct minisurf_mali_snap *snap)
{
	if (snap == NULL) {
		return;
	}
	uint32_t n = snap->count;
	if (n > MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES) {
		n = MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES;
	}
	for (uint32_t i = 0; i < n; i++) {
		if (snap->entries[i].timeline != NULL) {
			hakios_mali610_timeline_release(snap->entries[i].timeline);
			snap->entries[i].timeline = NULL;
		}
	}
	snap->count = 0u;
	snap->content_error = false;
}

bool
hakios_mali_surface_wait_snapshot(MiniIOSurface *surface, struct minisurf_mali_snap *snap,
    uint64_t milliseconds)
{
	if (snap == NULL) {
		return hakios_mali_surface_drawn(surface, milliseconds);
	}
	if (surface == NULL || gPanthorLock == NULL) {
		hakios_mali_surface_drop_snapshot(snap);
		return true;
	}
	if (snap->content_error) {
		hakios_mali_surface_drop_snapshot(snap);
		return false;
	}
	uint32_t snap_count = snap->count;
	if (snap_count == 0u) {
		bool content_err = false;
		void *idle_flush_kva = NULL;
		size_t idle_flush_sz = 0;
		uint64_t idle_ver = 0ull;
		uint32_t skipped = __atomic_exchange_n(&surface->maliSkippedWhileReading, 0u, __ATOMIC_ACQ_REL);
		IOLockLock(gPanthorLock);
		content_err = surface->maliContentError;
		if (!content_err &&
		    (surface->maliFenceVersion != surface->maliLastFlushedVersion || skipped != 0u) &&
		    surface->kpixels != NULL && surface->info.allocSize != 0u) {
			idle_flush_kva = surface->kpixels;
			idle_flush_sz = (size_t)round_page_64(surface->info.allocSize);
			idle_ver = surface->maliFenceVersion;
		}
		IOLockUnlock(gPanthorLock);
		if (!content_err && idle_flush_kva != NULL && idle_flush_sz != 0) {
			if (skipped != 0u) {
				__atomic_add_fetch(&gMaliProfSnap0ForceDc, 1ull, __ATOMIC_RELAXED);
			}
			uint64_t dc0 = panthor_now_ns();
			hakios_mali610_flush_dcache(idle_flush_kva, idle_flush_sz);
			__atomic_add_fetch(&gMaliProfSnapPostDcUs, (panthor_now_ns() - dc0) / 1000ull, __ATOMIC_RELAXED);
			IOLockLock(gPanthorLock);
			if (surface->maliLastFlushedVersion < idle_ver) {
				surface->maliLastFlushedVersion = idle_ver;
			}
			IOLockUnlock(gPanthorLock);
		}
		hakios_mali_surface_drop_snapshot(snap);
		return !content_err;
	}
	if (snap_count > MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES) {
		snap_count = MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES;
	}

	uint64_t start_ns = panthor_now_ns();
	uint64_t budget_ns = milliseconds * 1000000ull;
	if (budget_ns > PANTHOR_WAIT_CAP_NS) {
		budget_ns = PANTHOR_WAIT_CAP_NS;
	}
	uint64_t deadline_ns = start_ns + budget_ns;
	__atomic_add_fetch(&gMaliDrawnCalls, 1ull, __ATOMIC_RELAXED);

	bool done[MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES];
	memset(done, 0, sizeof(done));
	uint64_t q_us[3] = { 0ull, 0ull, 0ull };
	uint64_t poll_iters = 0ull;
	bool failed = false;
	bool timed_out = false;
	for (uint32_t spin = 0u; ; spin++) {
		poll_iters++;
		bool any_pending = false;
		for (uint32_t i = 0; i < snap_count; i++) {
			if (done[i]) {
				continue;
			}
			int st = hakios_mali610_timeline_poll_status(
			    snap->entries[i].timeline, snap->entries[i].epoch,
			    snap->entries[i].queue, snap->entries[i].target_seq);
			if (st == kMaliPollComplete) {
				done[i] = true;
				if (snap->entries[i].queue < 3u) {
					q_us[snap->entries[i].queue] = (panthor_now_ns() - start_ns) / 1000ull;
				}
			} else if (st == kMaliPollPending) {
				any_pending = true;
			} else {
				failed = true;
				break;
			}
		}
		if (failed || !any_pending) {
			break;
		}
		if (panthor_now_ns() >= deadline_ns) {
			timed_out = true;
			break;
		}
		if (spin < 12u) {
			delay(25);
		} else if (spin < 44u) {
			delay(50);
		} else if (spin < 64u) {
			delay(100);
		} else {
			IOSleep(1);
		}
	}
	uint64_t poll_done_ns = panthor_now_ns();
	__atomic_add_fetch(&gMaliProfSnapPollUs, (poll_done_ns - start_ns) / 1000ull, __ATOMIC_RELAXED);
	__atomic_store_n(&gMaliProfSnapLastPolls, poll_iters, __ATOMIC_RELAXED);
	for (uint32_t qi = 0; qi < 3u; qi++) {
		__atomic_store_n(&gMaliProfSnapLastQU[qi], q_us[qi], __ATOMIC_RELAXED);
	}

	struct mali_fence_timeline *retired[MINISURF_MALI_SLOTS * MINISURF_MALI_QUEUES];
	uint32_t retired_count = 0u;
	bool ok = false;
	void *flush_kva = NULL;
	size_t flush_sz = 0;
	uint64_t flush_ver = 0ull;

	IOLockLock(gPanthorLock);
	if (failed) {
		surface->maliContentError = true;
	}
	for (uint32_t i = 0; i < snap_count; i++) {
		if (!done[i]) {
			continue;
		}
		struct minisurf_mali_pending *p =
		    &surface->maliPending[snap->entries[i].slot][snap->entries[i].queue];
		if (p->timeline == snap->entries[i].timeline &&
		    p->epoch == snap->entries[i].epoch &&
		    p->target_seq == snap->entries[i].target_seq) {
			retired[retired_count++] = p->timeline;
			p->timeline = NULL;
			p->epoch = 0ull;
			p->target_seq = 0ull;
		}
	}
	if (!failed && !timed_out && !surface->maliContentError) {
		if (surface->kpixels != NULL && surface->info.allocSize != 0u) {
			flush_kva = surface->kpixels;
			flush_sz = (size_t)round_page_64(surface->info.allocSize);
			flush_ver = surface->maliFenceVersion;
		}
		ok = true;
	}
	IOLockUnlock(gPanthorLock);

	if (ok && flush_kva != NULL && flush_sz != 0) {
		uint64_t dc0 = panthor_now_ns();
		hakios_mali610_flush_dcache(flush_kva, flush_sz);
		__atomic_add_fetch(&gMaliProfSnapPostDcUs, (panthor_now_ns() - dc0) / 1000ull, __ATOMIC_RELAXED);
		IOLockLock(gPanthorLock);
		if (surface->maliLastFlushedVersion < flush_ver) {
			surface->maliLastFlushedVersion = flush_ver;
		}
		IOLockUnlock(gPanthorLock);
	}

	for (uint32_t i = 0; i < retired_count; i++) {
		hakios_mali610_timeline_release(retired[i]);
	}
	hakios_mali_surface_drop_snapshot(snap);

	if (ok) {
		uint64_t dt_us = (panthor_now_ns() - start_ns) / 1000ull;
		if (dt_us >= 20000ull) {
			__atomic_add_fetch(&gMaliDrawnLong, 1ull, __ATOMIC_RELAXED);
			__atomic_store_n(&gMaliDrawnLastSid, (uint64_t)surface->sid, __ATOMIC_RELAXED);
			__atomic_store_n(&gMaliDrawnLastUs, dt_us, __ATOMIC_RELAXED);
			__atomic_store_n(&gMaliDrawnLastSnap, (uint64_t)snap_count, __ATOMIC_RELAXED);
			__atomic_store_n(&gMaliDrawnLastLoops, 1ull, __ATOMIC_RELAXED);
		}
		uint64_t prev = __atomic_load_n(&gMaliDrawnMaxUs, __ATOMIC_RELAXED);
		while (dt_us > prev && !__atomic_compare_exchange_n(&gMaliDrawnMaxUs, &prev, dt_us, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
		}
	}
	return ok;
}

/* Must be called with gPanthorLock held; internally calls VM helpers (gMaliApiLock). */

static struct panthor_heap_chunk *gOrphanChunks;
static void
panthor_failed_chunk_locked(uint32_t vm_id, struct panthor_heap_chunk *chunk, uint64_t size)
{
 if (hakios_mali610_vm_unmap(vm_id, chunk->gpu_va, size) != 0) {
  chunk->vm_id = vm_id;
  chunk->next = gOrphanChunks;
  gOrphanChunks = chunk;
  return;
 }
 hakios_mali610_vm_free_kernel_va(vm_id, chunk->gpu_va, size);
 chunk->mem->release();
 IODelete(chunk, struct panthor_heap_chunk, 1);
}

static bool
panthor_alloc_heap_chunk_locked(uint32_t vm_id, uint32_t chunk_size,
    struct panthor_heap_chunk **out_chunk)
{
	struct panthor_heap_chunk *chunk = IONewZero(struct panthor_heap_chunk, 1);
	if (chunk == NULL) {
		return false;
	}
	uint64_t alloc_sz = round_page_64(chunk_size);
	IOBufferMemoryDescriptor *cmem = IOBufferMemoryDescriptor::inTaskWithOptions(
	    kernel_task, kIODirectionInOut, (vm_size_t)alloc_sz, PAGE_SIZE);
	if (cmem == NULL) {
		IODelete(chunk, struct panthor_heap_chunk, 1);
		return false;
	}
	chunk->mem = cmem;
	chunk->alloc_size = alloc_sz;
	void *ckva = cmem->getBytesNoCopy();
	memset(ckva, 0, 64u);
	hakios_mali610_flush_dcache(ckva, 64u);

	uint64_t cva = 0ull;
	if (hakios_mali610_vm_alloc_kernel_va(vm_id, chunk_size, 0x1000ull, &cva) != 0) {
		cmem->release();
		IODelete(chunk, struct panthor_heap_chunk, 1);
		return false;
	}
	chunk->gpu_va = cva;

	uint64_t pas[64];
	uint32_t total_4k = chunk_size >> 12;
	uint32_t done_4k = 0u;
	while (done_4k < total_4k) {
		uint32_t batch = (total_4k - done_4k) > 64u ? 64u : (total_4k - done_4k);
		for (uint32_t p = 0; p < batch; p++) {
			IOByteCount slen = 0;
			pas[p] = (uint64_t)cmem->getPhysicalSegment(
			    (IOByteCount)((done_4k + p) << 12), &slen, kIOMemoryMapperNone);
			if (pas[p] == 0ull) {
				panthor_failed_chunk_locked(vm_id, chunk, chunk_size);
				return false;
			}
		}
		if (hakios_mali610_vm_map_pas(vm_id, cva + ((uint64_t)done_4k << 12),
		    pas, batch, DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC) != 0) {
			panthor_failed_chunk_locked(vm_id, chunk, chunk_size);
			return false;
		}
		done_4k += batch;
	}
	*out_chunk = chunk;
	return true;
}

extern "C" bool
hakios_mali610_tiler_oom_grow(uint32_t vm_id, uint64_t heap_ctx_va,
    uint64_t *out_encoded_va, uint32_t *out_chunk_count)
{
	if (gPanthorLock == NULL || vm_id == 0u || heap_ctx_va == 0ull ||
	    out_encoded_va == NULL || !hakios_mali610_ready()) {
		return false;
	}

	IOLockLock(gPanthorLock);
	struct panthor_tiler_heap *h = NULL;
	for (struct panthor_tiler_heap *cur = gActiveHeapList; cur != NULL; cur = cur->global_next) {
		if (cur->active && cur->vm_id == vm_id && cur->ctx_gpu_va == heap_ctx_va) {
			h = cur;
			break;
		}
	}
	if (h == NULL || h->chunk_count >= PANTHOR_MAX_HEAP_CHUNKS ||
	    (uint64_t)(h->chunk_count + 1u) * h->chunk_size > PANTHOR_MAX_HEAP_BYTES) {
		IOLockUnlock(gPanthorLock);
		return false;
	}

	struct panthor_heap_chunk *chunk = NULL;
	if (!panthor_alloc_heap_chunk_locked(vm_id, h->chunk_size, &chunk)) {
		IOLockUnlock(gPanthorLock);
		return false;
	}
	if (h->chunk_tail != NULL) {
		h->chunk_tail->next = chunk;
	} else {
		h->chunk_head = chunk;
	}
	h->chunk_tail = chunk;
	h->chunk_count++;
	panthor_publish_flush_id();

	*out_encoded_va = (chunk->gpu_va & ~0xfffull) | ((uint64_t)h->chunk_size >> 12);
	if (out_chunk_count != NULL) {
		*out_chunk_count = h->chunk_count;
	}
	IOLockUnlock(gPanthorLock);
	return true;
}

static IOReturn
panthor_errno_to_ior(int err)
{
	switch (err) {
	case 0:
		return kIOReturnSuccess;
	case EINVAL:
		return kIOReturnBadArgument;
	case ENOMEM:
		return kIOReturnNoMemory;
	case ENOSPC:
		return kIOReturnNoSpace;
	case EBUSY:
		return kIOReturnBusy;
	case ENOENT:
		return kIOReturnNotFound;
	case ENXIO:
		return kIOReturnNotReady;
	default:
		return kIOReturnError;
	}
}

static int
panthor_copyin_stride(uint64_t base_addr, uint32_t stride, uint32_t index,
    void *dst, size_t kern_size)
{
	memset(dst, 0, kern_size);
	size_t take = stride < kern_size ? (size_t)stride : kern_size;
	uint64_t elem_addr = base_addr + (uint64_t)index * (uint64_t)stride;
	if (take > 0 && copyin((user_addr_t)elem_addr, dst, take) != 0) {
		return EFAULT;
	}
	if ((size_t)stride > kern_size) {
		uint8_t zero_chk[64];
		size_t rem = (size_t)stride - kern_size;
		size_t off = kern_size;
		if (rem > 4096u) {
			return EINVAL;
		}
		while (rem > 0) {
			size_t chunk = rem > sizeof(zero_chk) ? sizeof(zero_chk) : rem;
			if (copyin((user_addr_t)(elem_addr + off), zero_chk, chunk) != 0) {
				return EFAULT;
			}
			for (size_t b = 0; b < chunk; b++) {
				if (zero_chk[b] != 0u) {
					return EINVAL;
				}
			}
			off += chunk;
			rem -= chunk;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ HakiosMali610 IOService */

class HakiosMali610 : public IOService
{
	OSDeclareDefaultStructors(HakiosMali610);

public:
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosMali610, IOService);

#define MALI_SUBMIT_F_PRE_INV           (1u << 0)
#define MALI_SUBMIT_F_POST_L2_CLEAN     (1u << 1)
#define MALI_SUBMIT_F_POST_LSC_CLEAN    (1u << 2)
#define MALI_SUBMIT_F_POST_FULL_INV     (1u << 3)
#define MALI_SUBMIT_F_BUMP_FLUSH        (1u << 4)
#define MALI_SUBMIT_F_EMIT_SYNC         (1u << 5)
#define MALI_SUBMIT_F_RING_DB           (1u << 6)
#define MALI_SUBMIT_F_SKIP_POST_BAR     (1u << 7)
#define MALI_SUBMIT_F_LEGACY            (MALI_SUBMIT_F_PRE_INV | MALI_SUBMIT_F_POST_FULL_INV | MALI_SUBMIT_F_BUMP_FLUSH | MALI_SUBMIT_F_EMIT_SYNC | MALI_SUBMIT_F_RING_DB)

bool
HakiosMali610::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setProperty(kIOUserClientClassKey, "HakiosMali610UserClient");
	setName("HakiosGPU");
	(void)PE_parse_boot_argn("mali_surf_xwait", &gMaliSurfXwait, sizeof(gMaliSurfXwait));
	(void)PE_parse_boot_argn("mali_xwait_strict", &gMaliXwaitStrict, sizeof(gMaliXwaitStrict));
	(void)PE_parse_boot_argn("mali_fast_flush", &gMaliFastFlush, sizeof(gMaliFastFlush));
	registerService();
	return true;
}

void
HakiosMali610Start(void)
{
	IOService *provider = IOService::getPlatform();
	HakiosMali610 *gpu;

	if (gPanthorLock == NULL) {
		gPanthorLock = IOLockAlloc();
	}
	if (gFlushIdMem == NULL) {
		/* Cached mapping on both kernel and user side; initial value MUST be >= 1. */
		gFlushIdMem = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
		    kIODirectionInOut | kIOMemoryKernelUserShared, PAGE_SIZE, PAGE_SIZE);
		if (gFlushIdMem != NULL) {
			gFlushIdPtr = (volatile uint32_t *)gFlushIdMem->getBytesNoCopy();
			memset((void *)gFlushIdPtr, 0, PAGE_SIZE);
			__atomic_store_n(&gFlushIdPtr[0], 1u, __ATOMIC_RELEASE);
		}
	}
	gpu = OSTypeAlloc(HakiosMali610);
	if (gpu == NULL || gPanthorLock == NULL || gFlushIdMem == NULL || provider == NULL ||
	    !gpu->init() || !gpu->attach(provider)) {
		OSSafeReleaseNULL(gpu);
		IOLog("HakiosGPU: cannot create Mali-G610 service\n");
		return;
	}
	if (!gpu->start(provider)) {
		gpu->detach(provider);
		gpu->release();
		IOLog("HakiosGPU: Mali-G610 service did not start\n");
		return;
	}
	gpu->release();
	IOLog("HakiosGPU: Mali-G610 panthor service started\n");
}

/* ------------------------------------------------------------------ HakiosMali610UserClient */

class HakiosMali610UserClient : public IOUserClient
{
	OSDeclareDefaultStructors(HakiosMali610UserClient);

	task_t                          fTask;
 int fPid;
 bool fClosing, fOnQuarantine;
 HakiosMali610UserClient *fQuarantineNext;
 struct panthor_bo_ref *fRetiredBos;
	struct panthor_bo *             fBos;
	uint32_t                        fNextBo;
	struct panthor_client_vm        fVms[PANTHOR_MAX_CLIENT_VMS];
	uint32_t                        fGroups[PANTHOR_MAX_CLIENT_GROUPS];
	uint32_t                        fGroupVms[PANTHOR_MAX_CLIENT_GROUPS];
	struct panthor_tiler_heap *     fHeaps;
	struct panthor_syncobj *        fSyncobjs;
	uint32_t                        fNextSyncobj;
	struct panthor_sync_file        fSyncFiles[PANTHOR_MAX_SYNC_FILES];
	uint32_t                        fSurfaceBoHandles[PANTHOR_MAX_SURFACE_TRACK];
	uint32_t                        fSurfaceBoCount;
	bool                            fSurfaceBoOverflow;
	uint32_t                        fHostNsBoHandles[PANTHOR_MAX_SURFACE_TRACK];
	uint32_t                        fHostNsBoCount;
	bool                            fHostNsBoOverflow;
	uint64_t                        fUserMmioOffset;

	struct panthor_bo *bo(uint32_t handle);
	void detachBoLocked(struct panthor_bo *b, struct panthor_bo *retired);
 struct panthor_bo_ref *backingLocked(struct panthor_bo *b);
 void putBackingLocked(struct panthor_bo_ref *b);
 IOReturn mapBindingLocked(struct panthor_client_vm *vm, struct panthor_bo *b,
     uint64_t va, uint64_t size, uint64_t offset, uint32_t flags);
 IOReturn unmapBindingsLocked(struct panthor_client_vm *vm, uint64_t va, uint64_t size);
 bool teardownLocked(void);
 void ledger(const char *event, uint32_t vm, uint32_t group, uint32_t hw, int error);
	void flushImportedSurfacesPreSubmitLocked(struct panthor_client_vm *vm);
	uint32_t collectCrossSlotSurfaceFencesLocked(struct panthor_client_vm *vm,
	    uint32_t my_slot, struct mali_xwait_snap *snap, uint32_t cap);
	void tagImportedSurfacesPostSubmitLocked(struct panthor_client_vm *vm,
	    uint32_t hw_group, uint32_t queue_idx, uint64_t gpu_seq,
	    struct mali_fence_timeline *tl,
	    struct mali_fence_timeline **deferred_tls, uint32_t *deferred_count,
	    uint32_t deferred_cap);
	struct panthor_client_vm *findClientVmLocked(uint32_t vm_id);
	struct panthor_syncobj *syncobjLocked(uint32_t handle);
	void recordTimelineFenceLocked(struct panthor_syncobj *so, uint64_t point,
	    struct panthor_sync_fence fence);
	bool lookupSyncFenceLocked(uint32_t handle, uint64_t point, bool wait_avail,
	    bool *out_ready, bool *out_unsubmitted, struct panthor_sync_fence *out_fence);
	void markSyncCompletedLocked(uint32_t handle, uint64_t point,
	    struct panthor_sync_fence fence);
	IOReturn waitSyncTargetsUnlocked(const uint32_t *handles, const uint64_t *points,
	    uint32_t count, uint32_t flags, int64_t timeout_nsec, uint32_t *out_first);

	IOReturn devQuery(struct drm_panthor_dev_query *q);
	IOReturn vmCreate(struct drm_panthor_vm_create *req);
	IOReturn vmDestroy(struct drm_panthor_vm_destroy *req);
	IOReturn vmBind(struct drm_panthor_vm_bind *req);
	IOReturn vmGetState(struct drm_panthor_vm_get_state *req);
	IOReturn boCreate(struct drm_panthor_bo_create *req);
	IOReturn boCreateHost(struct hakios_bo_create_host *req);
	IOReturn boMmapOffset(struct drm_panthor_bo_mmap_offset *req);
	IOReturn boSync(struct drm_panthor_bo_sync *req);
	IOReturn boQueryInfo(struct drm_panthor_bo_query_info *req);
	IOReturn groupCreate(struct drm_panthor_group_create *req);
	IOReturn groupDestroy(struct drm_panthor_group_destroy *req);
	IOReturn groupSubmit(struct drm_panthor_group_submit *req);
	IOReturn groupGetState(struct drm_panthor_group_get_state *req);
	IOReturn tilerHeapCreate(struct drm_panthor_tiler_heap_create *req);
	IOReturn tilerHeapDestroy(struct drm_panthor_tiler_heap_destroy *req);
	bool freeHeapLocked(struct panthor_tiler_heap *h, bool vm_retired = false);
	IOReturn surfaceBuffer(struct hakios_surface *req);

	IOReturn syncobjCreate(struct drm_syncobj_create *req);
	IOReturn syncobjDestroy(struct drm_syncobj_destroy *req);
	IOReturn syncobjHandleToFd(struct drm_syncobj_handle *req);
	IOReturn syncobjFdToHandle(struct drm_syncobj_handle *req);
	IOReturn syncobjResetOrSignal(struct drm_syncobj_array *req, bool signal);
	IOReturn syncobjQueryOrTimelineSignal(struct drm_syncobj_timeline_array *req, bool signal);
	IOReturn syncobjTransfer(struct drm_syncobj_transfer *req);

public:
 void drainRetiredBos(void);
 void drainClosedHandles(void);
 static void reapQuarantine(void);
 static HakiosMali610UserClient *quarantinedClients;
 virtual bool initWithTask(task_t owningTask, void *securityToken, UInt32 type,
	    OSDictionary *properties) APPLE_KEXT_OVERRIDE;
	virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	virtual void free(void) APPLE_KEXT_OVERRIDE;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference)
	    APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(HakiosMali610UserClient, IOUserClient);
HakiosMali610UserClient *HakiosMali610UserClient::quarantinedClients;

bool
HakiosMali610UserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type,
    OSDictionary *properties)
{
	if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties)) {
		return false;
	}
	fTask = owningTask;
	fPid = proc_selfpid();
	return true;
}

bool
HakiosMali610UserClient::start(IOService *provider)
{
	reapQuarantine();
	if (!hakios_mali610_ready() || !IOUserClient::start(provider)) {
		return false;
	}
	fUserMmioOffset = DRM_PANTHOR_USER_MMIO_OFFSET_64BIT;
	fBos = IONewZero(struct panthor_bo, PANTHOR_MAX_BOS);
	fHeaps = IONewZero(struct panthor_tiler_heap, PANTHOR_MAX_HEAPS);
	fSyncobjs = IONewZero(struct panthor_syncobj, PANTHOR_MAX_SYNCOBJS);
	if (fBos == NULL || fHeaps == NULL || fSyncobjs == NULL) {
		return false;
	}
	return true;
}

void
HakiosMali610UserClient::free(void)
{
	if (fBos != NULL) {
		IODelete(fBos, struct panthor_bo, PANTHOR_MAX_BOS);
		fBos = NULL;
	}
	if (fHeaps != NULL) {
		IODelete(fHeaps, struct panthor_tiler_heap, PANTHOR_MAX_HEAPS);
		fHeaps = NULL;
	}
	if (fSyncobjs != NULL) {
		IODelete(fSyncobjs, struct panthor_syncobj, PANTHOR_MAX_SYNCOBJS);
		fSyncobjs = NULL;
	}
	IOUserClient::free();
}

struct panthor_bo *
HakiosMali610UserClient::bo(uint32_t handle)
{
	if (fBos == NULL || handle == 0u || handle > PANTHOR_MAX_BOS ||
	    fBos[handle - 1u].memory == NULL) {
		return NULL;
	}
	return &fBos[handle - 1u];
}

void
HakiosMali610UserClient::detachBoLocked(struct panthor_bo *b, struct panthor_bo *retired)
{
	if (b->imported && fBos != NULL) {
		uint32_t handle = (uint32_t)(b - fBos) + 1u;
		for (uint32_t i = 0; i < fSurfaceBoCount; i++) {
			if (fSurfaceBoHandles[i] == handle) {
				fSurfaceBoHandles[i] = fSurfaceBoHandles[--fSurfaceBoCount];
				break;
			}
		}
		for (uint32_t i = 0; i < fHostNsBoCount; i++) {
			if (fHostNsBoHandles[i] == handle) {
				fHostNsBoHandles[i] = fHostNsBoHandles[--fHostNsBoCount];
				break;
			}
		}
	}
	/* Transfer ownership before making the handle reusable. Never release through
	 * b after unlocking: another thread can already have filled that slot. */
	if (b->backing) putBackingLocked(b->backing);
	else *retired = *b;
	memset(b, 0, sizeof(*b));
}

/* No gPanthorLock: complete() may fault, acquire VM locks and unwind a UPL;
 * descriptor/surface destruction can enter IOKit and IOSurface locks as well. */
static void
releaseRetiredBo(struct panthor_bo *b)
{
	if (b->cpuMap != NULL) {
		b->cpuMap->release();
		b->cpuMap = NULL;
	}
	if (b->memory != NULL) {
		if (b->prepared) {
			(void)b->memory->complete(kIODirectionInOut);
		}
		b->memory->release();
	}
	if (b->surface != NULL) {
		MiniIOSurfaceDrop(b->surface);
	}
	memset(b, 0, sizeof(*b));
}


struct panthor_bo_ref *
HakiosMali610UserClient::backingLocked(struct panthor_bo *b)
{
 if (!b->backing) {
  struct panthor_bo_ref *r = IONewZero(struct panthor_bo_ref, 1);
  if (!r) return NULL;
  r->refs = 1; /* The current handle transfers its ownership, no second prepare. */
  r->value = *b;
  r->value.backing = NULL;
  b->backing = r;
 }
 return b->backing;
}

void
HakiosMali610UserClient::putBackingLocked(struct panthor_bo_ref *b)
{
 assert(b->refs != 0);
 if (--b->refs == 0) {
  b->next = fRetiredBos;
  fRetiredBos = b;
 }
}

void
HakiosMali610UserClient::drainRetiredBos(void)
{
 for (;;) {
  IOLockLock(gPanthorLock);
  struct panthor_bo_ref *b = fRetiredBos;
  if (b) fRetiredBos = b->next;
  IOLockUnlock(gPanthorLock);
  if (!b) break;
  releaseRetiredBo(&b->value);
  IODelete(b, struct panthor_bo_ref, 1);
 }
}

void
HakiosMali610UserClient::drainClosedHandles(void)
{
 for (uint32_t i = 0; fBos && i < PANTHOR_MAX_BOS; ++i) {
  struct panthor_bo retired = {};
  IOLockLock(gPanthorLock);
  if (fBos[i].memory) detachBoLocked(&fBos[i], &retired);
  IOLockUnlock(gPanthorLock);
  releaseRetiredBo(&retired);
 }
 drainRetiredBos();
}

void
HakiosMali610UserClient::ledger(const char *event, uint32_t vm, uint32_t group,
    uint32_t hw, int error)
{
 hakios_mali610_ledger(event, this, fPid, vm, group, hw, error);
}

IOReturn
HakiosMali610UserClient::mapBindingLocked(struct panthor_client_vm *vm,
    struct panthor_bo *b, uint64_t va, uint64_t size, uint64_t offset, uint32_t flags)
{
 if (vm->closing) return kIOReturnNotReady;
 for (struct panthor_binding *n = vm->bindings; n; n = n->next) {
  if (va < n->va + n->size && n->va < va + size) return kIOReturnBusy;
 }
 struct panthor_binding *n = IONewZero(struct panthor_binding, 1);
 if (!n) return kIOReturnNoMemory;
 struct panthor_bo_ref *owner = backingLocked(b);
 if (!owner) { IODelete(n, struct panthor_binding, 1); return kIOReturnNoMemory; }
 n->va = va; n->size = size; n->backing = owner;
 owner->refs++; /* Pin before the very first PTE can become visible. */
 n->next = vm->bindings; vm->bindings = n;
 uint64_t done = 0;
 int err = 0;
 while (done < size) {
  uint64_t pas[64];
  uint32_t count = (uint32_t)(((size - done) >> 12) > 64 ? 64 : ((size - done) >> 12));
  for (uint32_t i = 0; i < count; ++i) {
   IOByteCount bytes = 0;
   pas[i] = owner->value.memory->getPhysicalSegment(offset + done + ((uint64_t)i << 12),
       &bytes, kIOMemoryMapperNone);
   if (!pas[i] || (pas[i] & 0xfff) || bytes < 0x1000) { err = EFAULT; break; }
  }
  if (err) break;
  err = hakios_mali610_vm_map_pas(vm->vm_id, va + done, pas, count, flags);
  if (err) break;
  done += (uint64_t)count << 12;
 }
 if (err) {
  /* A failing map may already have installed some entries of its last batch. */
  if (hakios_mali610_vm_unmap(vm->vm_id, va, size) == 0) {
   vm->bindings = n->next;
   putBackingLocked(owner);
   IODelete(n, struct panthor_binding, 1);
  } else {
   vm->closing = true; /* Keep the entire attempted range pinned until AS teardown. */
  }
  return panthor_errno_to_ior(err);
 }
 return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::unmapBindingsLocked(struct panthor_client_vm *vm,
    uint64_t va, uint64_t size)
{
 if (vm->closing) return kIOReturnNotReady;
 uint64_t end = va + size;
 struct panthor_binding *split = NULL;
 /* At most one interval can contain both ends; allocate before touching PTEs. */
 for (struct panthor_binding *n = vm->bindings; n; n = n->next) {
  if (n->va < va && end < n->va + n->size) {
   split = IONewZero(struct panthor_binding, 1);
   if (!split) return kIOReturnNoMemory;
   break;
  }
 }
 int err = hakios_mali610_vm_unmap(vm->vm_id, va, size);
 if (err) {
  if (split) IODelete(split, struct panthor_binding, 1);
  vm->closing = true;
  return panthor_errno_to_ior(err); /* No release before confirmed TLB/cache flush. */
 }
 struct panthor_binding **link = &vm->bindings;
 while (*link) {
  struct panthor_binding *n = *link;
  uint64_t hi = n->va + n->size;
  if (end <= n->va || hi <= va) { link = &n->next; continue; }
  if (va <= n->va && hi <= end) {
   *link = n->next;
   putBackingLocked(n->backing);
   IODelete(n, struct panthor_binding, 1);
   continue;
  }
  if (n->va < va && end < hi) {
   assert(split != NULL);
   split->va = end; split->size = hi - end; split->backing = n->backing;
   split->backing->refs++; split->next = n->next;
   n->size = va - n->va; n->next = split; split = NULL;
   break;
  }
  if (va <= n->va) { n->va = end; n->size = hi - end; }
  else n->size = va - n->va;
  link = &n->next;
 }
 if (split) IODelete(split, struct panthor_binding, 1);
 return kIOReturnSuccess;
}

static void
flushOneSurfaceBackingLocked(struct panthor_bo *meta)
{
	if (meta == NULL || !meta->imported || meta->surface == NULL || meta->kva == NULL) {
		return;
	}
	if (meta->seed_valid && meta->surface->kbase != NULL &&
	    meta->surface->shared()->seed == meta->last_clean_seed) {
		return;
	}
	hakios_mali610_flush_dcache(meta->kva, (size_t)meta->size);
	__atomic_add_fetch(&gMaliProfPreflushDcHits, 1ull, __ATOMIC_RELAXED);
	if (meta->surface->kbase != NULL) {
		meta->last_clean_seed = meta->surface->shared()->seed;
		meta->seed_valid = true;
	}
}

void
HakiosMali610UserClient::flushImportedSurfacesPreSubmitLocked(struct panthor_client_vm *vm)
{
	MiniIOSurface *seen[64];
	uint32_t seen_count = 0u;

	if (vm != NULL) {
		for (struct panthor_binding *n = vm->bindings; n != NULL; n = n->next) {
			if (n->backing == NULL) {
				continue;
			}
			struct panthor_bo *meta = &n->backing->value;
			if (!meta->imported || meta->surface == NULL) {
				continue;
			}
			bool dup = false;
			for (uint32_t i = 0; i < seen_count; i++) {
				if (seen[i] == meta->surface) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}
			if (seen_count < 64u) {
				seen[seen_count++] = meta->surface;
			}
			flushOneSurfaceBackingLocked(meta);
		}
	}

	uint32_t limit = fSurfaceBoOverflow ? PANTHOR_MAX_BOS : fSurfaceBoCount;
	for (uint32_t i = 0; i < limit; i++) {
		struct panthor_bo *b = fSurfaceBoOverflow
		    ? (fBos != NULL && fBos[i].memory != NULL ? &fBos[i] : NULL)
		    : bo(fSurfaceBoHandles[i]);
		if (b == NULL) {
			continue;
		}
		struct panthor_bo *meta = b->backing != NULL ? &b->backing->value : b;
		if (!meta->imported || meta->surface == NULL) {
			continue;
		}
		bool dup = false;
		for (uint32_t k = 0; k < seen_count; k++) {
			if (seen[k] == meta->surface) {
				dup = true;
				break;
			}
		}
		if (dup) {
			continue;
		}
		if (seen_count < 64u) {
			seen[seen_count++] = meta->surface;
		}
		flushOneSurfaceBackingLocked(meta);
	}

	/*
	 * Non-IOSurface host-imported BOs (e.g. CABackingStore A8 status-bar glyphs,
	 * MTLBuffer bytesNoCopy, client-wrapped IOSurfaces): PanVK advertises
	 * VK_EXT_external_memory_host as HOST_COHERENT, so userland does not emit
	 * boSync() on CPU writes. Clean small active host-import BOs (<= 512 KiB)
	 * to PoC before GPU submit so Mali-G610 never samples stale DRAM lines.
	 */
	uint32_t hlimit = fHostNsBoOverflow ? PANTHOR_MAX_BOS : fHostNsBoCount;
	for (uint32_t i = 0; i < hlimit; i++) {
		struct panthor_bo *b = fHostNsBoOverflow
		    ? (fBos != NULL && fBos[i].memory != NULL ? &fBos[i] : NULL)
		    : bo(fHostNsBoHandles[i]);
		if (b == NULL) {
			continue;
		}
		struct panthor_bo *meta = b->backing != NULL ? &b->backing->value : b;
		if (!meta->host_import || meta->surface != NULL || meta->kva == NULL ||
		    meta->size == 0ull || meta->size > (512ull * 1024ull)) {
			continue;
		}
		hakios_mali610_flush_dcache(meta->kva, (size_t)meta->size);
		__atomic_add_fetch(&gMaliProfHostNsFlushes, 1ull, __ATOMIC_RELAXED);
	}
}

static void
addOneCrossSlotSurfaceLocked(MiniIOSurface *surf, uint32_t my_slot,
    struct mali_xwait_snap *snap, uint32_t *snap_count, uint32_t cap)
{
	if (surf == NULL || snap == NULL || snap_count == NULL) {
		return;
	}
	for (uint32_t s = 0u; s < MINISURF_MALI_SLOTS; s++) {
		/*
		 * Never wait on subqueues (q=0/1/2/3) of our OWN CSG slot: PanVK splits
		 * interdependent vertex/tiler, fragment, and compute streams across queues
		 * within one group using GPU hardware SYNC_WAIT barriers (boot-1158 proved
		 * waiting on s == my_slot && q != my_queue self-deadlocks q=1/q=2 on q=0).
		 */
		if (s == my_slot) {
			continue;
		}
		for (uint32_t q = 0u; q < MINISURF_MALI_QUEUES; q++) {
			struct minisurf_mali_pending *p = &surf->maliPending[s][q];
			if (p->timeline == NULL || p->target_seq == 0ull) {
				continue;
			}
			bool merged = false;
			for (uint32_t j = 0u; j < *snap_count; j++) {
				if (snap[j].tl == p->timeline && snap[j].epoch == p->epoch &&
				    snap[j].queue == q) {
					if (p->target_seq > snap[j].target_seq) {
						snap[j].target_seq = p->target_seq;
					}
					merged = true;
					break;
				}
			}
			if (merged) {
				continue;
			}
			int st = hakios_mali610_timeline_query_terminal_status(
			    p->timeline, p->epoch, q, p->target_seq);
			if (st == kMaliPollPending && *snap_count < cap) {
				hakios_mali610_timeline_retain(p->timeline);
				uint32_t idx = (*snap_count)++;
				snap[idx].tl = p->timeline;
				snap[idx].epoch = p->epoch;
				snap[idx].target_seq = p->target_seq;
				snap[idx].slot = s;
				snap[idx].queue = q;
				snap[idx].done = false;
			}
		}
	}
}

uint32_t
HakiosMali610UserClient::collectCrossSlotSurfaceFencesLocked(struct panthor_client_vm *vm,
    uint32_t my_slot, struct mali_xwait_snap *snap, uint32_t cap)
{
	MiniIOSurface *seen[64];
	uint32_t seen_count = 0u;
	uint32_t snap_count = 0u;

	if (vm != NULL) {
		for (struct panthor_binding *n = vm->bindings; n != NULL; n = n->next) {
			if (n->backing == NULL) {
				continue;
			}
			struct panthor_bo *meta = &n->backing->value;
			if (!meta->imported || meta->surface == NULL) {
				continue;
			}
			bool dup = false;
			for (uint32_t i = 0u; i < seen_count; i++) {
				if (seen[i] == meta->surface) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}
			if (seen_count < 64u) {
				seen[seen_count++] = meta->surface;
			}
			addOneCrossSlotSurfaceLocked(meta->surface, my_slot,
			    snap, &snap_count, cap);
		}
	}

	uint32_t limit = fSurfaceBoOverflow ? PANTHOR_MAX_BOS : fSurfaceBoCount;
	for (uint32_t i = 0u; i < limit; i++) {
		struct panthor_bo *b = fSurfaceBoOverflow
		    ? (fBos != NULL && fBos[i].memory != NULL ? &fBos[i] : NULL)
		    : bo(fSurfaceBoHandles[i]);
		if (b == NULL) {
			continue;
		}
		struct panthor_bo *meta = b->backing != NULL ? &b->backing->value : b;
		if (!meta->imported || meta->surface == NULL) {
			continue;
		}
		bool dup = false;
		for (uint32_t k = 0u; k < seen_count; k++) {
			if (seen[k] == meta->surface) {
				dup = true;
				break;
			}
		}
		if (dup) {
			continue;
		}
		if (seen_count < 64u) {
			seen[seen_count++] = meta->surface;
		}
		addOneCrossSlotSurfaceLocked(meta->surface, my_slot,
		    snap, &snap_count, cap);
	}
	return snap_count;
}

static void
tagOneSurfaceLocked(MiniIOSurface *s, uint32_t slot, uint32_t queue_idx,
    uint64_t gpu_seq, struct mali_fence_timeline *tl, uint64_t epoch,
    struct mali_fence_timeline **deferred_tls, uint32_t *deferred_count,
    uint32_t deferred_cap)
{
	if (s == NULL || tl == NULL || gpu_seq == 0ull ||
	    slot >= MINISURF_MALI_SLOTS || queue_idx >= MINISURF_MALI_QUEUES) {
		return;
	}
	struct minisurf_mali_pending *p = &s->maliPending[slot][queue_idx];
	if (p->timeline == tl && p->epoch == epoch) {
		if (gpu_seq > p->target_seq) {
			p->target_seq = gpu_seq;
		}
		s->maliFenceVersion++;
		return;
	}
	if (p->timeline != NULL) {
		int old_st = hakios_mali610_timeline_query_terminal_status(
		    p->timeline, p->epoch, queue_idx, p->target_seq);
		if (old_st == kMaliPollError || old_st == kMaliPollPending) {
			s->maliContentError = true;
			s->maliFenceVersion++;
			return;
		}
		if (old_st == kMaliPollCancelled) {
			s->maliContentError = true;
		}
		if (*deferred_count < deferred_cap) {
			deferred_tls[(*deferred_count)++] = p->timeline;
		} else {
			hakios_mali610_timeline_release(p->timeline);
		}
		p->timeline = NULL;
		p->epoch = 0ull;
		p->target_seq = 0ull;
	}
	hakios_mali610_timeline_retain(tl);
	p->timeline = tl;
	p->epoch = epoch;
	p->target_seq = gpu_seq;
	s->maliFenceVersion++;
}

void
HakiosMali610UserClient::tagImportedSurfacesPostSubmitLocked(struct panthor_client_vm *vm,
    uint32_t hw_group, uint32_t queue_idx, uint64_t gpu_seq,
    struct mali_fence_timeline *tl,
    struct mali_fence_timeline **deferred_tls, uint32_t *deferred_count,
    uint32_t deferred_cap)
{
	if (hw_group < 1u || hw_group > MINISURF_MALI_SLOTS ||
	    queue_idx >= MINISURF_MALI_QUEUES || gpu_seq == 0ull || tl == NULL) {
		return;
	}
	uint32_t slot = hw_group - 1u;
	uint64_t epoch = hakios_mali610_timeline_epoch(tl);
	MiniIOSurface *seen[64];
	uint32_t seen_count = 0u;

	if (vm != NULL) {
		for (struct panthor_binding *n = vm->bindings; n != NULL; n = n->next) {
			if (n->backing == NULL) {
				continue;
			}
			struct panthor_bo *meta = &n->backing->value;
			if (!meta->imported || meta->surface == NULL) {
				continue;
			}
			bool dup = false;
			for (uint32_t i = 0; i < seen_count; i++) {
				if (seen[i] == meta->surface) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}
			if (seen_count < 64u) {
				seen[seen_count++] = meta->surface;
			}
			if (__atomic_load_n(&meta->surface->fbReading, __ATOMIC_ACQUIRE) != 0u) {
				__atomic_add_fetch(&meta->surface->maliSkippedWhileReading, 1u, __ATOMIC_RELEASE);
				__atomic_add_fetch(&gMaliProfFbReadSkips, 1ull, __ATOMIC_RELAXED);
				continue;
			}
			tagOneSurfaceLocked(meta->surface, slot, queue_idx, gpu_seq, tl, epoch,
			    deferred_tls, deferred_count, deferred_cap);
		}
	}

	uint32_t limit = fSurfaceBoOverflow ? PANTHOR_MAX_BOS : fSurfaceBoCount;
	for (uint32_t i = 0; i < limit; i++) {
		struct panthor_bo *b = fSurfaceBoOverflow
		    ? (fBos != NULL && fBos[i].memory != NULL ? &fBos[i] : NULL)
		    : bo(fSurfaceBoHandles[i]);
		if (b == NULL) {
			continue;
		}
		struct panthor_bo *meta = b->backing != NULL ? &b->backing->value : b;
		if (!meta->imported || meta->surface == NULL) {
			continue;
		}
		bool dup = false;
		for (uint32_t k = 0; k < seen_count; k++) {
			if (seen[k] == meta->surface) {
				dup = true;
				break;
			}
		}
		if (dup) {
			continue;
		}
		if (seen_count < 64u) {
			seen[seen_count++] = meta->surface;
		}
		if (__atomic_load_n(&meta->surface->fbReading, __ATOMIC_ACQUIRE) != 0u) {
			__atomic_add_fetch(&meta->surface->maliSkippedWhileReading, 1u, __ATOMIC_RELEASE);
			__atomic_add_fetch(&gMaliProfFbReadSkips, 1ull, __ATOMIC_RELAXED);
			continue;
		}
		tagOneSurfaceLocked(meta->surface, slot, queue_idx, gpu_seq, tl, epoch,
		    deferred_tls, deferred_count, deferred_cap);
	}
}

struct panthor_client_vm *
HakiosMali610UserClient::findClientVmLocked(uint32_t vm_id)
{
	if (vm_id == 0u) {
		return NULL;
	}
	for (uint32_t i = 0; i < PANTHOR_MAX_CLIENT_VMS; i++) {
		if (fVms[i].active && fVms[i].vm_id == vm_id) {
			return &fVms[i];
		}
	}
	return NULL;
}

struct panthor_syncobj *
HakiosMali610UserClient::syncobjLocked(uint32_t handle)
{
	if (fSyncobjs == NULL || handle == 0u || handle > PANTHOR_MAX_SYNCOBJS ||
	    !fSyncobjs[handle - 1u].in_use) {
		return NULL;
	}
	return &fSyncobjs[handle - 1u];
}

void
HakiosMali610UserClient::recordTimelineFenceLocked(struct panthor_syncobj *so, uint64_t point,
    struct panthor_sync_fence fence)
{
	if (point > so->max_point) {
		so->max_point = point;
	}
	if (fence.hw_group == 0u || fence.target_seq == 0ull) {
		if (point > so->signaled_point) {
			so->signaled_point = point;
		}
		so->binary_signaled = true;
		return;
	}
	unsigned victim = 0u;
	uint64_t lowest_pt = ~0ull;
	for (unsigned i = 0; i < PANTHOR_SYNCOBJ_POINTS; i++) {
		if (so->pending[i].point == 0ull || so->pending[i].point <= so->signaled_point ||
		    so->pending[i].point == point) {
			victim = i;
			lowest_pt = 0ull;
			break;
		}
		if (so->pending[i].point < lowest_pt) {
			lowest_pt = so->pending[i].point;
			victim = i;
		}
	}
	if (lowest_pt != 0ull && lowest_pt < point && lowest_pt > so->signaled_point) {
		/* Wait synchronously only if ring of 8 pending timeline points wraps; rare. */
		bool done = false;
		for (unsigned spin = 0; spin < 1000u && !done; spin++) {
			if (hakios_mali610_queue_poll(so->pending[victim].fence.hw_group,
			    so->pending[victim].fence.queue_idx,
			    so->pending[victim].fence.target_seq, &done) != 0) {
				break;
			}
			if (!done) {
				delay(100);
			}
		}
		if (done && lowest_pt > so->signaled_point) {
			so->signaled_point = lowest_pt;
		}
	}
	so->pending[victim].point = point;
	so->pending[victim].fence = fence;
}

bool
HakiosMali610UserClient::lookupSyncFenceLocked(uint32_t handle, uint64_t point, bool wait_avail,
    bool *out_ready, bool *out_unsubmitted, struct panthor_sync_fence *out_fence)
{
	struct panthor_syncobj *so = syncobjLocked(handle);
	if (so == NULL) {
		return false;
	}
	*out_ready = false;
	*out_unsubmitted = false;
	memset(out_fence, 0, sizeof(*out_fence));

	if (point == 0ull) {
		if (wait_avail) {
			if (so->binary_signaled || so->has_binary_fence || so->max_point > 0ull) {
				*out_ready = true;
			} else {
				*out_unsubmitted = true;
			}
			return true;
		}
		if (so->binary_signaled) {
			*out_ready = true;
			return true;
		}
		if (so->has_binary_fence) {
			*out_fence = so->binary_fence;
			return true;
		}
		*out_unsubmitted = true;
		return true;
	}

	if (point > so->max_point) {
		*out_unsubmitted = true;
		return true;
	}
	if (wait_avail || point <= so->signaled_point) {
		*out_ready = true;
		return true;
	}
	/* Find the earliest pending fence whose point >= requested point, or highest pending. */
	uint64_t best_pt = ~0ull;
	bool found = false;
	for (unsigned i = 0; i < PANTHOR_SYNCOBJ_POINTS; i++) {
		uint64_t pt = so->pending[i].point;
		if (pt >= point && pt < best_pt && so->pending[i].fence.hw_group != 0u) {
			best_pt = pt;
			*out_fence = so->pending[i].fence;
			found = true;
		}
	}
	if (!found) {
		*out_ready = true;
	}
	return true;
}

void
HakiosMali610UserClient::markSyncCompletedLocked(uint32_t handle, uint64_t point,
    struct panthor_sync_fence fence)
{
	struct panthor_syncobj *so = syncobjLocked(handle);
	if (so == NULL) {
		return;
	}
	if (point == 0ull) {
		if (so->has_binary_fence &&
		    so->binary_fence.hw_group == fence.hw_group &&
		    so->binary_fence.queue_idx == fence.queue_idx &&
		    so->binary_fence.target_seq <= fence.target_seq) {
			so->binary_signaled = true;
			so->has_binary_fence = false;
		}
		return;
	}
	for (unsigned i = 0; i < PANTHOR_SYNCOBJ_POINTS; i++) {
		if (so->pending[i].point != 0ull &&
		    so->pending[i].fence.hw_group == fence.hw_group &&
		    so->pending[i].fence.queue_idx == fence.queue_idx &&
		    so->pending[i].fence.target_seq <= fence.target_seq) {
			if (so->pending[i].point > so->signaled_point) {
				so->signaled_point = so->pending[i].point;
			}
			so->pending[i].point = 0ull;
		}
	}
	if (point > so->signaled_point) {
		so->signaled_point = point;
	}
	if (so->signaled_point >= so->max_point && so->max_point > 0ull) {
		so->binary_signaled = true;
	}
}

/* Called WITHOUT gPanthorLock held so sleep polls never block other UAPI requests. */
IOReturn
HakiosMali610UserClient::waitSyncTargetsUnlocked(const uint32_t *handles, const uint64_t *points,
    uint32_t count, uint32_t flags, int64_t timeout_nsec, uint32_t *out_first)
{
	if (count == 0u || count > PANTHOR_MAX_WAIT_HANDLES) {
		return kIOReturnBadArgument;
	}
	bool wait_all = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0u;
	bool wait_for_submit = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT) != 0u;
	bool wait_avail = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) != 0u;

	uint64_t start_ns = panthor_now_ns();
	uint64_t budget_ns = 0ull;
	if (timeout_nsec <= 0) {
		budget_ns = 0ull;
	} else if ((uint64_t)timeout_nsec >= 0x7fffffffffffffffull) {
		budget_ns = PANTHOR_WAIT_CAP_NS;
	} else if ((uint64_t)timeout_nsec > start_ns) {
		budget_ns = (uint64_t)timeout_nsec - start_ns;
		if (budget_ns > PANTHOR_WAIT_CAP_NS) {
			budget_ns = PANTHOR_WAIT_CAP_NS;
		}
	}
	uint64_t deadline_ns = start_ns + budget_ns;
	uint32_t last_hw_group = 0u;

	for (uint32_t spin = 0u; ; spin++) {
		struct panthor_sync_fence fences[PANTHOR_MAX_WAIT_HANDLES];
		bool ready[PANTHOR_MAX_WAIT_HANDLES];
		uint32_t fence_count = 0u;
		bool all_ready = true;
		uint32_t first_ready = 0xffffffffu;

		IOLockLock(gPanthorLock);
		for (uint32_t i = 0; i < count; i++) {
			uint64_t pt = points ? points[i] : 0ull;
			bool is_ready = false, unsubmitted = false;
			struct panthor_sync_fence f;

			if (!lookupSyncFenceLocked(handles[i], pt, wait_avail,
			    &is_ready, &unsubmitted, &f)) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnBadArgument;
			}
			if (unsubmitted && !wait_for_submit) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnNotFound;
			}
			ready[i] = is_ready;
			fences[i] = f;
			if (is_ready) {
				if (first_ready == 0xffffffffu) {
					first_ready = i;
				}
			} else {
				all_ready = false;
				if (f.hw_group != 0u) {
					fence_count++;
					last_hw_group = f.hw_group;
				}
			}
		}
		IOLockUnlock(gPanthorLock);

		if ((wait_all && all_ready) || (!wait_all && first_ready != 0xffffffffu)) {
			if (out_first != NULL && !wait_all) {
				*out_first = first_ready;
			}
			return kIOReturnSuccess;
		}

		/* Poll hardware queues outside gPanthorLock. */
		if (fence_count > 0u) {
			bool progressed = false;
			for (uint32_t i = 0; i < count; i++) {
				if (ready[i] || fences[i].hw_group == 0u) {
					continue;
				}
				bool done = false;
				int perr = hakios_mali610_queue_poll(fences[i].hw_group,
				    fences[i].queue_idx, fences[i].target_seq, &done);
				if (perr != 0) {
					hakios_mali610_report_fault("syncobj wait poll error");
					return panthor_errno_to_ior(perr);
				}
				if (done) {
					IOLockLock(gPanthorLock);
					markSyncCompletedLocked(handles[i],
					    points ? points[i] : 0ull, fences[i]);
					/* Leave surface->maliSeq intact so MiniIOSurfaceDrawn() flushes only the surface actually presented or locked. */
					IOLockUnlock(gPanthorLock);
					progressed = true;
				}
			}
			if (progressed) {
				continue;
			}
		}

		if (!hakios_mali610_ready()) {
			return kIOReturnNotReady;
		}
		if (panthor_now_ns() >= deadline_ns) {
			if (budget_ns >= NSEC_PER_SEC && last_hw_group != 0u) {
				hakios_mali610_group_mark_timedout(last_hw_group);
				hakios_mali610_report_fault("syncobj wait timeout");
			}
			return kIOReturnTimeout;
		}
		if (spin < 8u) {
			delay(25);
		} else if (spin < 24u) {
			delay(50);
		} else if (spin < 48u) {
			IOSleep(1);
		} else {
			IOSleep(2);
		}
	}
}

IOReturn
HakiosMali610UserClient::devQuery(struct drm_panthor_dev_query *q)
{
	union {
		struct mali610_gpu_info gpu;
		struct mali610_csif_info csif;
		struct mali610_timestamp_info ts;
		struct drm_panthor_group_priorities_info prio;
		struct drm_panthor_mmu_info mmu;
	} info;
	size_t kern_size = 0;

	memset(&info, 0, sizeof(info));
	switch (q->type) {
	case DRM_PANTHOR_DEV_QUERY_GPU_INFO:
		kern_size = sizeof(info.gpu);
		if (q->pointer != 0ull && !hakios_mali610_query_gpu_info(&info.gpu)) {
			return kIOReturnNotReady;
		}
		break;
	case DRM_PANTHOR_DEV_QUERY_CSIF_INFO:
		kern_size = sizeof(info.csif);
		if (q->pointer != 0ull && !hakios_mali610_query_csif_info(&info.csif)) {
			return kIOReturnNotReady;
		}
		break;
	case DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO:
		kern_size = sizeof(info.ts);
		if (q->pointer != 0ull) {
			size_t in_sz = q->size < kern_size ? (size_t)q->size : kern_size;
			if (in_sz > 0 && copyin((user_addr_t)q->pointer, &info.ts, in_sz) != 0) {
				return kIOReturnVMError;
			}
			if (!hakios_mali610_query_timestamp_info(&info.ts)) {
				return kIOReturnNotReady;
			}
		}
		break;
	case DRM_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO:
		kern_size = sizeof(info.prio);
		info.prio.allowed_mask = 0x7u;          /* LOW | MEDIUM | HIGH */
		break;
	case DRM_PANTHOR_DEV_QUERY_MMU_INFO:
		kern_size = sizeof(info.mmu);
		info.mmu.page_size_bitmap = 0x1000ull;  /* 4 KiB GPU MMU leaf granule */
		break;
	default:
		return kIOReturnBadArgument;
	}

	if (q->pointer == 0ull) {
		q->size = (uint32_t)kern_size;
		return kIOReturnSuccess;
	}
	if (q->size > 4096u) {
		return kIOReturnBadArgument;
	}
	size_t copy_sz = (size_t)q->size < kern_size ? (size_t)q->size : kern_size;
	if (copy_sz > 0 && copyout(&info, (user_addr_t)q->pointer, copy_sz) != 0) {
		return kIOReturnVMError;
	}
	if ((size_t)q->size > kern_size) {
		uint8_t zeroes[64];
		memset(zeroes, 0, sizeof(zeroes));
		size_t rem = (size_t)q->size - kern_size;
		size_t off = kern_size;
		while (rem > 0) {
			size_t chunk = rem > sizeof(zeroes) ? sizeof(zeroes) : rem;
			if (copyout(zeroes, (user_addr_t)(q->pointer + off), chunk) != 0) {
				return kIOReturnVMError;
			}
			off += chunk;
			rem -= chunk;
		}
	}
	q->size = (uint32_t)copy_sz;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::vmCreate(struct drm_panthor_vm_create *req)
{
	if (req->flags != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_client_vm *slot = NULL;
	for (uint32_t i = 0; i < PANTHOR_MAX_CLIENT_VMS; i++) {
		if (!fVms[i].active) {
			slot = &fVms[i];
			break;
		}
	}
	if (slot == NULL) {
		ledger("vm-create", 0, 0, 0, ENOSPC);
		return kIOReturnNoResources;
	}
	uint64_t uva = req->user_va_range;
	uint32_t vm_id = 0u;
	int err = hakios_mali610_vm_create(&uva, &vm_id);
	ledger("vm-create", vm_id, 0, 0, err);
	if (err != 0 && vm_id == 0) return panthor_errno_to_ior(err);
	slot->closing = err != 0;
	slot->active = true;
	slot->vm_id = vm_id;
	slot->user_va_range = uva;
	req->id = vm_id;
	req->user_va_range = uva;
	return panthor_errno_to_ior(err);
}

bool
HakiosMali610UserClient::freeHeapLocked(struct panthor_tiler_heap *h, bool vm_retired)
{
 if (!h || !h->active) return true;
 while (h->chunk_head) {
  struct panthor_heap_chunk *c = h->chunk_head;
  if (!vm_retired && c->gpu_va) {
   if (hakios_mali610_vm_unmap(h->vm_id, c->gpu_va, h->chunk_size) != 0) return false;
   hakios_mali610_vm_free_kernel_va(h->vm_id, c->gpu_va, h->chunk_size);
  }
  h->chunk_head = c->next;
  OSSafeReleaseNULL(c->mem);
  IODelete(c, struct panthor_heap_chunk, 1);
 }
 h->chunk_tail = NULL;
 if (!vm_retired && h->ctx_gpu_va) {
  if (hakios_mali610_vm_unmap(h->vm_id, h->ctx_gpu_va, 0x1000) != 0) return false;
  hakios_mali610_vm_free_kernel_va(h->vm_id, h->ctx_gpu_va, 0x1000);
 }
 struct panthor_tiler_heap **pp = &gActiveHeapList;
 while (*pp && *pp != h) pp = &(*pp)->global_next;
 if (*pp) *pp = h->global_next;
 OSSafeReleaseNULL(h->ctx_mem);
 memset(h, 0, sizeof(*h));
 return true;
}

IOReturn
HakiosMali610UserClient::vmDestroy(struct drm_panthor_vm_destroy *req)
{
 if (req->pad) return kIOReturnBadArgument;
 struct panthor_client_vm *vm = findClientVmLocked(req->id);
 if (!vm) return kIOReturnBadArgument;
 vm->closing = true;
 /* C owns physical group identities from here; do not keep stale local handles. */
 for (uint32_t g = 0; g < PANTHOR_MAX_CLIENT_GROUPS; ++g) {
  if (fGroupVms[g] == req->id) { fGroups[g] = 0; fGroupVms[g] = 0; }
 }
 int err = hakios_mali610_vm_destroy(req->id);
 ledger("vm-destroy", req->id, 0, 0, err);
 if (err) return panthor_errno_to_ior(err); /* Retain mappings/heaps if AS is not parked. */
 struct panthor_heap_chunk **orphan = &gOrphanChunks;
 while (*orphan) {
  struct panthor_heap_chunk *c = *orphan;
  if (c->vm_id != req->id) { orphan = &c->next; continue; }
  *orphan = c->next;
  c->mem->release();
  IODelete(c, struct panthor_heap_chunk, 1);
 }
 for (uint32_t h = 0; fHeaps && h < PANTHOR_MAX_HEAPS; ++h) {
  if (fHeaps[h].active && fHeaps[h].vm_id == req->id) (void)freeHeapLocked(&fHeaps[h], true);
 }
 while (vm->bindings) {
  struct panthor_binding *n = vm->bindings;
  vm->bindings = n->next;
  putBackingLocked(n->backing);
  IODelete(n, struct panthor_binding, 1);
 }
 memset(vm, 0, sizeof(*vm));
 panthor_publish_flush_id();
 return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::vmGetState(struct drm_panthor_vm_get_state *req)
{
	if (findClientVmLocked(req->vm_id) == NULL) {
		return kIOReturnBadArgument;
	}
	uint32_t st = 0u;
	int err = hakios_mali610_vm_get_state(req->vm_id, &st);
	if (err == 0) {
		req->state = st;
	}
	return panthor_errno_to_ior(err);
}

/* Called WITHOUT gPanthorLock so async wait sync_ops can poll safely. */
IOReturn
HakiosMali610UserClient::vmBind(struct drm_panthor_vm_bind *req)
{
	if ((req->flags & ~DRM_PANTHOR_VM_BIND_ASYNC) != 0u) {
		return kIOReturnBadArgument;
	}
	if (req->ops.count == 0u) {
		return kIOReturnSuccess;
	}
	if (req->ops.array == 0ull || req->ops.stride < 40u ||
	    req->ops.count > PANTHOR_MAX_BIND_OPS) {
		return kIOReturnBadArgument;
	}
	bool is_async = (req->flags & DRM_PANTHOR_VM_BIND_ASYNC) != 0u;

	for (uint32_t idx = 0; idx < req->ops.count; idx++) {
		struct drm_panthor_vm_bind_op op;
		int cerr = panthor_copyin_stride(req->ops.array, req->ops.stride, idx,
		    &op, sizeof(op));
		if (cerr != 0) {
			return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
		}
		if (!is_async && op.syncs.count != 0u) {
			return kIOReturnBadArgument;
		}
		if (op.syncs.count > PANTHOR_MAX_SYNC_OPS ||
		    (op.syncs.count != 0u &&
		    (op.syncs.array == 0ull || op.syncs.stride < sizeof(struct drm_panthor_sync_op)))) {
			return kIOReturnBadArgument;
		}

		/* Process WAIT sync_ops before performing the bind op. */
		for (uint32_t s = 0; s < op.syncs.count; s++) {
			struct drm_panthor_sync_op sop;
			cerr = panthor_copyin_stride(op.syncs.array, op.syncs.stride, s,
			    &sop, sizeof(sop));
			if (cerr != 0) {
				return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
			}
			uint32_t htype = sop.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK;
			if ((sop.flags & ~(DRM_PANTHOR_SYNC_OP_SIGNAL |
			    DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK)) != 0u ||
			    htype > DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ||
			    (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ &&
			    sop.timeline_value != 0ull)) {
				return kIOReturnBadArgument;
			}
			if ((sop.flags & DRM_PANTHOR_SYNC_OP_SIGNAL) == 0u) {
				uint64_t pt = (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ)
				    ? sop.timeline_value : 0ull;
				IOReturn wret = waitSyncTargetsUnlocked(&sop.handle,
				    htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ? &pt : NULL,
				    1u, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, 0x7fffffffffffffffll, NULL);
				if (wret != kIOReturnSuccess) {
					return wret;
				}
			}
		}

		uint32_t op_type = op.flags & DRM_PANTHOR_VM_BIND_OP_TYPE_MASK;
		uint32_t low_flags = op.flags & ~DRM_PANTHOR_VM_BIND_OP_TYPE_MASK;

		IOLockLock(gPanthorLock);
		struct panthor_client_vm *cvm = findClientVmLocked(req->vm_id);
		if (cvm == NULL || cvm->closing || fClosing) {
			IOLockUnlock(gPanthorLock);
			return kIOReturnBadArgument;
		}
		IOReturn op_ret = kIOReturnSuccess;

		if (op_type == DRM_PANTHOR_VM_BIND_OP_TYPE_MAP) {
			if ((low_flags & ~DRM_PANTHOR_VM_BIND_OP_FLAGS_VALID) != 0u ||
			    op.size == 0ull || (op.va & 0xfffull) != 0ull ||
			    (op.size & 0xfffull) != 0ull || (op.bo_offset & 0xfffull) != 0ull ||
			    op.va >= cvm->user_va_range || op.size > cvm->user_va_range - op.va) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnBadArgument;
			}
			struct panthor_bo *b = bo(op.bo_handle);
			if (b == NULL || op.bo_offset >= b->size ||
			    op.size > b->size - op.bo_offset ||
			    (b->exclusive_vm_id != 0u && b->exclusive_vm_id != req->vm_id)) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnBadArgument;
			}
			/*
			 * Match mainline panthor_mmu.c:1092: respect PanVK's own UNCACHED flag
			 * and leave GPU-private, WC, imported, and host BOs Mali L2/LSC cached
			 * (IDX_CACHE = 0x88, PTE_SH_IS). hakios_mali610_queue_submit_tl()
			 * brackets every CALL with FLUSH_CACHE2(L2=CI, LSC=CI, OTHER=INV)
			 * before SYNC_ADD64 so all GPU writes reach DRAM cleanly.
			 * Boot-arg mali_l2=0 restores legacy forced-UNCACHED for A/B debug.
			 */
			if (gMaliL2Cache < 0) {
				int v = 1;
				PE_parse_boot_argn("mali_l2", &v, sizeof(v));
				gMaliL2Cache = (v != 0) ? 1 : 0;
				printf("mali: L2 user-VM caching=%d\n", gMaliL2Cache);
			}
			uint32_t mflags = low_flags;
			if (!gMaliL2Cache && !b->imported && (b->create_flags & DRM_PANTHOR_BO_WB_MMAP) == 0u) {
				mflags |= DRM_PANTHOR_VM_BIND_OP_MAP_UNCACHED;
			}
			if ((mflags & DRM_PANTHOR_VM_BIND_OP_MAP_UNCACHED) != 0u) {
				__atomic_add_fetch(&gMaliProfVmBindUncached, 1ull, __ATOMIC_RELAXED);
			} else {
				__atomic_add_fetch(&gMaliProfVmBindCached, 1ull, __ATOMIC_RELAXED);
			}
			op_ret = mapBindingLocked(cvm, b, op.va, op.size, op.bo_offset, mflags);
			panthor_publish_flush_id();
		} else if (op_type == DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP) {
			if (low_flags != 0u || op.bo_handle != 0u || op.bo_offset != 0ull ||
			    op.size == 0ull || (op.va & 0xfffull) != 0ull ||
			    (op.size & 0xfffull) != 0ull ||
			    op.va >= cvm->user_va_range || op.size > cvm->user_va_range - op.va) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnBadArgument;
			}
			op_ret = unmapBindingsLocked(cvm, op.va, op.size);
			panthor_publish_flush_id();
		} else if (op_type == DRM_PANTHOR_VM_BIND_OP_TYPE_SYNC_ONLY) {
			if (!is_async || op.syncs.count == 0u || low_flags != 0u ||
			    op.bo_handle != 0u || op.bo_offset != 0ull ||
			    op.va != 0ull || op.size != 0ull) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnBadArgument;
			}
		} else {
			IOLockUnlock(gPanthorLock);
			return kIOReturnBadArgument;
		}

		if (op_ret != kIOReturnSuccess) {
			IOLockUnlock(gPanthorLock);
			return op_ret;
		}

		/* Signal out-syncobjs immediately since VM_BIND completed synchronously. */
		for (uint32_t s = 0; s < op.syncs.count; s++) {
			struct drm_panthor_sync_op sop;
			if (panthor_copyin_stride(op.syncs.array, op.syncs.stride, s,
			    &sop, sizeof(sop)) != 0) {
				IOLockUnlock(gPanthorLock);
				return kIOReturnVMError;
			}
			if ((sop.flags & DRM_PANTHOR_SYNC_OP_SIGNAL) != 0u) {
				struct panthor_syncobj *so = syncobjLocked(sop.handle);
				if (so == NULL) {
					IOLockUnlock(gPanthorLock);
					return kIOReturnBadArgument;
				}
				uint32_t htype = sop.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK;
				if (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ) {
					struct panthor_sync_fence imm = { 0u, 0u, 0ull };
					recordTimelineFenceLocked(so, sop.timeline_value, imm);
				} else {
					so->binary_signaled = true;
					so->has_binary_fence = false;
				}
			}
		}
		IOLockUnlock(gPanthorLock);
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::boCreate(struct drm_panthor_bo_create *req)
{
	if (req->pad != 0u ||
	    (req->flags & ~(DRM_PANTHOR_BO_NO_MMAP | DRM_PANTHOR_BO_WB_MMAP)) != 0u ||
	    ((req->flags & DRM_PANTHOR_BO_NO_MMAP) != 0u &&
	    (req->flags & DRM_PANTHOR_BO_WB_MMAP) != 0u)) {
		return kIOReturnBadArgument;
	}
	if (req->exclusive_vm_id != 0u && (findClientVmLocked(req->exclusive_vm_id) == NULL || findClientVmLocked(req->exclusive_vm_id)->closing)) {
		return kIOReturnBadArgument;
	}
	if (req->size == 0ull || req->size > PANTHOR_MAX_BO_SIZE) {
		return kIOReturnBadArgument;
	}
	uint64_t alloc_size = round_page_64(req->size);
	if (alloc_size == 0ull || alloc_size > PANTHOR_MAX_BO_SIZE) {
		return kIOReturnBadArgument;
	}

	struct panthor_bo *slot = NULL;
	uint32_t handle = 0u;
	for (uint32_t n = 0; n < PANTHOR_MAX_BOS; n++) {
		uint32_t i = (fNextBo + n) % PANTHOR_MAX_BOS;
		if (fBos[i].memory == NULL) {
			slot = &fBos[i];
			handle = i + 1u;
			fNextBo = i + 1u;
			break;
		}
	}
	if (slot == NULL) {
		return kIOReturnNoResources;
	}

	IOOptionBits opts = kIODirectionInOut | kIOMemoryKernelUserShared;
	if ((req->flags & DRM_PANTHOR_BO_WB_MMAP) == 0u) {
		opts |= kIOMapWriteCombineCache;
	}
	IOBufferMemoryDescriptor *mem = IOBufferMemoryDescriptor::inTaskWithOptions(
	    kernel_task, opts, (vm_size_t)alloc_size, PAGE_SIZE);
	if (mem == NULL) {
		return kIOReturnNoMemory;
	}
	void *kva = mem->getBytesNoCopy();
	if (kva != NULL) {
		memset(kva, 0, (size_t)alloc_size);
		if ((req->flags & DRM_PANTHOR_BO_WB_MMAP) != 0u) {
			hakios_mali610_flush_dcache(kva, (size_t)alloc_size);
		} else {
			__asm__ volatile ("dsb sy" ::: "memory");
		}
	}

	memset(slot, 0, sizeof(*slot));
	slot->memory = mem;
	slot->kva = kva;
	slot->size = alloc_size;
	slot->create_flags = req->flags;
	slot->exclusive_vm_id = req->exclusive_vm_id;
	slot->imported = false;

	req->size = alloc_size;
	req->handle = handle;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::boCreateHost(struct hakios_bo_create_host *req)
{
	if (req->pad != 0u || req->addr == 0ull || req->size == 0ull ||
	    req->size > PANTHOR_MAX_BO_SIZE ||
	    ((req->addr | req->size) & 0xfffull) != 0ull ||
	    req->addr > UINT64_MAX - req->size) {
		return kIOReturnBadArgument;
	}
	/* Strictly use owning fTask (Sol R17-3 §A2); never fall back to unrelated current_task(). */
	task_t task = fTask;
	if (task == TASK_NULL) {
		return kIOReturnBadArgument;
	}

	/*
	 * Wire caller pages, match unique native MiniIOSurface (if any), and map kernel VA
	 * for ordinary host BOs strictly OUTSIDE gPanthorLock & gSurfaceLock (Sol R17-3 §A2/§A4).
	 */
	IOMemoryDescriptor *mem = IOMemoryDescriptor::withAddressRange(
	    (mach_vm_address_t)req->addr, (mach_vm_size_t)req->size,
	    kIODirectionInOut, task);
	if (mem == NULL) {
		return kIOReturnVMError;
	}
	IOReturn prep = mem->prepare(kIODirectionInOut);
	if (prep != kIOReturnSuccess) {
		mem->release();
		return prep;
	}

	uint64_t surf_off = 0ull;
	int match_reason = kMiniSurfMatchNone;
	MiniIOSurface *surf = MiniIOSurfaceCopyUniqueNativeForPreparedMemory(
	    mem, req->size, &surf_off, &match_reason);

	IOMemoryMap *cpuMap = NULL;
	void *kva = NULL;
	if (surf != NULL) {
		kva = surf->kpixels + surf_off;
	} else {
		/* Ordinary non-IOSurface host BO: persistent kernel map for real boSync() maintenance. */
		cpuMap = mem->createMappingInTask(kernel_task, 0, kIOMapAnywhere, 0, (IOByteCount)req->size);
		if (cpuMap == NULL) {
			(void)mem->complete(kIODirectionInOut);
			mem->release();
			return kIOReturnNoMemory;
		}
		kva = (void *)cpuMap->getVirtualAddress();
		if (kva == NULL) {
			cpuMap->release();
			(void)mem->complete(kIODirectionInOut);
			mem->release();
			return kIOReturnNoMemory;
		}
	}

	struct panthor_bo_ref *backing = IONewZero(struct panthor_bo_ref, 1);
	if (backing == NULL) {
		if (cpuMap != NULL) {
			cpuMap->release();
		}
		(void)mem->complete(kIODirectionInOut);
		mem->release();
		if (surf != NULL) {
			MiniIOSurfaceDrop(surf);
		}
		return kIOReturnNoMemory;
	}
	backing->refs = 1u;
	backing->value.memory = mem;
	backing->value.cpuMap = cpuMap;
	backing->value.kva = kva;
	backing->value.surface = surf;
	backing->value.size = req->size;
	backing->value.create_flags = DRM_PANTHOR_BO_WB_MMAP;
	backing->value.imported = true;
	backing->value.prepared = true;
	backing->value.host_import = true;

	/*
	 * Flush CPU cache and snapshot matched SID while backing is still thread-private
	 * (outside gPanthorLock, before publishing into fBos so concurrent GEM_CLOSE cannot race).
	 */
	uint32_t matched_sid = surf != NULL ? surf->sid : 0u;
	if (kva != NULL) {
		hakios_mali610_flush_dcache(kva, (size_t)req->size);
	}
	if (surf != NULL && surf->kbase != NULL) {
		backing->value.last_clean_seed = surf->shared()->seed;
		backing->value.seed_valid = true;
	}

	IOLockLock(gPanthorLock);
	if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE)) {
		IOLockUnlock(gPanthorLock);
		releaseRetiredBo(&backing->value);
		IODelete(backing, struct panthor_bo_ref, 1);
		return kIOReturnNotOpen;
	}
	struct panthor_bo *slot = NULL;
	uint32_t handle = 0u;
	for (uint32_t n = 0; n < PANTHOR_MAX_BOS; n++) {
		uint32_t i = (fNextBo + n) % PANTHOR_MAX_BOS;
		if (fBos[i].memory == NULL) {
			slot = &fBos[i];
			handle = i + 1u;
			fNextBo = i + 1u;
			break;
		}
	}
	if (slot == NULL) {
		IOLockUnlock(gPanthorLock);
		releaseRetiredBo(&backing->value);
		IODelete(backing, struct panthor_bo_ref, 1);
		return kIOReturnNoResources;
	}

	*slot = backing->value;
	slot->backing = backing;
	if (surf != NULL) {
		if (fSurfaceBoCount < PANTHOR_MAX_SURFACE_TRACK) {
			fSurfaceBoHandles[fSurfaceBoCount++] = handle;
		} else {
			fSurfaceBoOverflow = true;
		}
	} else {
		__atomic_add_fetch(&gMaliProfHostNsCreated, 1ull, __ATOMIC_RELAXED);
		if (fHostNsBoCount < PANTHOR_MAX_SURFACE_TRACK) {
			fHostNsBoHandles[fHostNsBoCount++] = handle;
		} else {
			fHostNsBoOverflow = true;
		}
	}
	IOLockUnlock(gPanthorLock);

	static uint32_t gHostMatchLogged = 0u;
	if (matched_sid != 0u) {
		uint32_t n = __atomic_fetch_add(&gHostMatchLogged, 1u, __ATOMIC_RELAXED);
		if (n < 32u) {
			IOLog("mali: boCreateHost pid=%d handle=%u matched native sid=%u size=%llu\n",
			    fPid, handle, matched_sid, (unsigned long long)req->size);
		}
	} else if (match_reason == kMiniSurfMatchAmbiguous || match_reason == kMiniSurfMatchOverflow) {
		IOLog("mali: boCreateHost pid=%d handle=%u surface match rejected reason=%d size=%llu\n",
		    fPid, handle, match_reason, (unsigned long long)req->size);
	}

	req->handle = handle;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::boMmapOffset(struct drm_panthor_bo_mmap_offset *req)
{
	if (req->pad != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_bo *b = bo(req->handle);
	if (b == NULL) {
		return kIOReturnNotFound;
	}
	if ((b->create_flags & DRM_PANTHOR_BO_NO_MMAP) != 0u) {
		return kIOReturnBadArgument;
	}
	req->offset = kHakiosMmapBaseOffset + ((uint64_t)req->handle << 14);
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::boSync(struct drm_panthor_bo_sync *req)
{
	if (req->ops.count == 0u) {
		return kIOReturnSuccess;
	}
	if (req->ops.array == 0ull || req->ops.stride < sizeof(struct drm_panthor_bo_sync_op) ||
	    req->ops.count > PANTHOR_MAX_BIND_OPS) {
		return kIOReturnBadArgument;
	}

	/* Copy in bounded sync ops unlocked, retain stable backing under gPanthorLock, flush unlocked. */
	struct drm_panthor_bo_sync_op ops[PANTHOR_MAX_BIND_OPS];
	for (uint32_t i = 0; i < req->ops.count; i++) {
		int cerr = panthor_copyin_stride(req->ops.array, req->ops.stride, i,
		    &ops[i], sizeof(ops[i]));
		if (cerr != 0) {
			return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
		}
		if (ops[i].type > 1u) {
			return kIOReturnBadArgument;
		}
	}

	struct panthor_bo_ref *held[PANTHOR_MAX_BIND_OPS];
	uint32_t held_count = 0u;
	IOReturn ret = kIOReturnSuccess;

	IOLockLock(gPanthorLock);
	for (uint32_t i = 0; i < req->ops.count; i++) {
		struct panthor_bo *b = bo(ops[i].handle);
		if (b == NULL || ops[i].offset > b->size || ops[i].size > b->size - ops[i].offset) {
			ret = kIOReturnBadArgument;
			break;
		}
		if (ops[i].size == 0ull) {
			held[held_count++] = NULL;
			continue;
		}
		struct panthor_bo_ref *owner = backingLocked(b);
		if (owner == NULL) {
			ret = kIOReturnNoMemory;
			break;
		}
		if (owner->value.kva == NULL) {
			ret = kIOReturnUnsupported;
			break;
		}
		owner->refs++;
		held[held_count++] = owner;
	}
	if (ret != kIOReturnSuccess) {
		for (uint32_t i = 0; i < held_count; i++) {
			if (held[i] != NULL) {
				putBackingLocked(held[i]);
			}
		}
		IOLockUnlock(gPanthorLock);
		drainRetiredBos();
		return ret;
	}
	IOLockUnlock(gPanthorLock);

	for (uint32_t i = 0; i < held_count; i++) {
		if (held[i] != NULL && ops[i].size != 0ull) {
			hakios_mali610_flush_dcache(
			    (uint8_t *)held[i]->value.kva + ops[i].offset,
			    (size_t)ops[i].size);
		}
	}

	IOLockLock(gPanthorLock);
	for (uint32_t i = 0; i < held_count; i++) {
		if (held[i] != NULL) {
			putBackingLocked(held[i]);
		}
	}
	IOLockUnlock(gPanthorLock);
	drainRetiredBos();
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::boQueryInfo(struct drm_panthor_bo_query_info *req)
{
	struct panthor_bo *b = bo(req->handle);
	if (b == NULL) {
		return kIOReturnNotFound;
	}
	req->extra_flags = b->imported ? DRM_PANTHOR_BO_IS_IMPORTED : 0u;
	req->create_flags = b->imported ? 0u : b->create_flags;
	req->pad = 0u;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::groupCreate(struct drm_panthor_group_create *req)
{
	if (req->pad != 0u || req->queues.count == 0u || req->queues.count > 4u ||
	    req->queues.array == 0ull ||
	    req->queues.stride < sizeof(struct mali610_queue_spec)) {
		return kIOReturnBadArgument;
	}
	if ((findClientVmLocked(req->vm_id) == NULL || findClientVmLocked(req->vm_id)->closing)) {
		return kIOReturnBadArgument;
	}
	uint32_t gslot = 0xffffffffu;
	for (uint32_t i = 0; i < PANTHOR_MAX_CLIENT_GROUPS; i++) {
		if (fGroups[i] == 0u) {
			gslot = i;
			break;
		}
	}
	if (gslot == 0xffffffffu) {
		__atomic_add_fetch(&gMaliGroupEnospc, 1ull, __ATOMIC_RELAXED);
		ledger("group-create", req->vm_id, 0, 0, ENOSPC);
		return kIOReturnNoResources;
	}

	struct mali610_queue_spec qspecs[4];
	for (uint32_t q = 0; q < req->queues.count; q++) {
		int cerr = panthor_copyin_stride(req->queues.array, req->queues.stride, q,
		    &qspecs[q], sizeof(qspecs[q]));
		if (cerr != 0) {
			return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
		}
	}

	struct mali610_group_create_args cargs;
	memset(&cargs, 0, sizeof(cargs));
	cargs.vm_id = req->vm_id;
	cargs.max_compute = req->max_compute_cores;
	cargs.max_fragment = req->max_fragment_cores;
	cargs.max_tiler = req->max_tiler_cores;
	cargs.priority = req->priority;
	cargs.compute_mask = req->compute_core_mask;
	cargs.fragment_mask = req->fragment_core_mask;
	cargs.tiler_mask = req->tiler_core_mask;
	cargs.queue_count = req->queues.count;
	cargs.queues = qspecs;

	uint32_t hw_group = 0u;
	int err = hakios_mali610_group_create(&cargs, &hw_group);
	ledger("group-create", req->vm_id, gslot + 1, hw_group, err);
	if (err != 0) {
		if (err == ENOSPC || err == EBUSY) {
			__atomic_add_fetch(&gMaliGroupEnospc, 1ull, __ATOMIC_RELAXED);
		} else {
			__atomic_add_fetch(&gMaliGroupOtherErr, 1ull, __ATOMIC_RELAXED);
		}
		return panthor_errno_to_ior(err);
	}
	__atomic_add_fetch(&gMaliGroupCreateOk, 1ull, __ATOMIC_RELAXED);
	mali_atomic_max_u64(&gMaliQueueCountMax, (uint64_t)req->queues.count);
	{
		uint64_t hw[26] = {0};
		hakios_mali610_hw_prof_snapshot(hw);
		mali_atomic_max_u64(&gMaliCsgPeak, hw[5]);
	}
	panthor_publish_flush_id();
	fGroups[gslot] = hw_group;
	fGroupVms[gslot] = req->vm_id;
	req->group_handle = gslot + 1u;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::groupDestroy(struct drm_panthor_group_destroy *req)
{
	if (req->pad != 0u || req->group_handle == 0u ||
	    req->group_handle > PANTHOR_MAX_CLIENT_GROUPS) {
		return kIOReturnBadArgument;
	}
	uint32_t hw_group = fGroups[req->group_handle - 1u];
	if (hw_group == 0u) {
		return kIOReturnNotFound;
	}
	uint32_t vm = fGroupVms[req->group_handle - 1u];
	int err = hakios_mali610_group_destroy(hw_group);
	ledger("group-destroy", vm, req->group_handle, hw_group, err);
	if (!err) {
		fGroups[req->group_handle - 1u] = 0;
		fGroupVms[req->group_handle - 1u] = 0;
	}
	panthor_publish_flush_id();
	return panthor_errno_to_ior(err);
}

IOReturn
HakiosMali610UserClient::groupGetState(struct drm_panthor_group_get_state *req)
{
	if (req->pad != 0u || req->group_handle == 0u ||
	    req->group_handle > PANTHOR_MAX_CLIENT_GROUPS) {
		return kIOReturnBadArgument;
	}
	uint32_t hw_group = fGroups[req->group_handle - 1u];
	if (hw_group == 0u) {
		return kIOReturnNotFound;
	}
	uint32_t st = 0u, fq = 0u;
	int err = hakios_mali610_group_get_state(hw_group, &st, &fq);
	if (err == 0) {
		req->state = st;
		req->fatal_queues = fq;
	}
	return panthor_errno_to_ior(err);
}

/* Called WITHOUT gPanthorLock so pre-submit WAIT sync_ops can poll safely. */
IOReturn
HakiosMali610UserClient::groupSubmit(struct drm_panthor_group_submit *req)
{
	if (req->pad != 0u || req->group_handle == 0u ||
	    req->group_handle > PANTHOR_MAX_CLIENT_GROUPS) {
		IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnBadArgument));
		return kIOReturnBadArgument;
	}
	if (req->queue_submits.count == 0u) {
		return kIOReturnSuccess;
	}
	/* PanVK packs multiple subqueues per job. CoreAnimation submits at
	 * least 85 records in a single frame. Each is copied and checked
	 * separately, so the batch bound does not size any stack array. */
	if (req->queue_submits.array == 0ull ||
	    req->queue_submits.stride < sizeof(struct drm_panthor_queue_submit) ||
	    req->queue_submits.count > PANTHOR_MAX_QUEUE_SUBMITS) {
		IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnBadArgument));
		return kIOReturnBadArgument;
	}

	IOLockLock(gPanthorLock);
	uint32_t hw_group = fGroups[req->group_handle - 1u];
	IOLockUnlock(gPanthorLock);
	if (hw_group == 0u) {
		IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnNotFound));
		return kIOReturnNotFound;
	}

	uint64_t sub_start_ns = panthor_now_ns();
	uint32_t ff_mode = __atomic_load_n(&gMaliFastFlush, __ATOMIC_RELAXED);
	uint32_t last_for_q[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
	uint32_t force_sync_bm[32] = { 0 };
	if (ff_mode != 0u && req->queue_submits.count > 1u) {
		for (uint32_t j = 0; j < req->queue_submits.count; j++) {
			struct drm_panthor_queue_submit qscan;
			if (panthor_copyin_stride(req->queue_submits.array,
			    req->queue_submits.stride, j, &qscan, sizeof(qscan)) == 0 &&
			    qscan.queue_index < 4u) {
				if (qscan.stream_size != 0u) {
					last_for_q[qscan.queue_index] = j;
				} else if (qscan.syncs.count != 0u) {
					uint32_t prev_j = last_for_q[qscan.queue_index];
					if (prev_j < 1024u) {
						force_sync_bm[prev_j >> 5] |= (1u << (prev_j & 31u));
					}
				}
			}
		}
	}
	uint32_t pre_inv_q_mask = 0u;
	uint32_t deferred_db_mask = 0u;
	uint64_t pending_tag_seq[4] = { 0ull, 0ull, 0ull, 0ull };
	struct mali_fence_timeline *pending_tag_tl[4] = { NULL, NULL, NULL, NULL };
	auto flushPendingTagsUnlocked = [&]() {
		if (deferred_db_mask != 0u) {
			hakios_mali610_queue_flush_db(hw_group, deferred_db_mask);
			deferred_db_mask = 0u;
		}
		bool any = false;
		for (uint32_t q = 0u; q < 4u; q++) {
			if (pending_tag_seq[q] != 0ull && pending_tag_tl[q] != NULL) {
				any = true;
				break;
			}
		}
		if (!any) {
			return;
		}
		struct mali_fence_timeline *dtls[64];
		uint32_t dcnt = 0u;
		IOLockLock(gPanthorLock);
		struct panthor_client_vm *vm_now = findClientVmLocked(fGroupVms[req->group_handle - 1u]);
		for (uint32_t q = 0u; q < 4u; q++) {
			if (pending_tag_seq[q] != 0ull && pending_tag_tl[q] != NULL) {
				tagImportedSurfacesPostSubmitLocked(vm_now, hw_group, q,
				    pending_tag_seq[q], pending_tag_tl[q], dtls, &dcnt, 64u);
			}
		}
		IOLockUnlock(gPanthorLock);
		for (uint32_t q = 0u; q < 4u; q++) {
			if (pending_tag_tl[q] != NULL) {
				hakios_mali610_timeline_release(pending_tag_tl[q]);
				pending_tag_tl[q] = NULL;
			}
			pending_tag_seq[q] = 0ull;
		}
		for (uint32_t d = 0u; d < dcnt; d++) {
			hakios_mali610_timeline_release(dtls[d]);
		}
	};
	bool batch_xwaited = false;
	bool batch_flushed = false;
	for (uint32_t i = 0; i < req->queue_submits.count; i++) {
		struct drm_panthor_queue_submit qs;
		int cerr = panthor_copyin_stride(req->queue_submits.array,
		    req->queue_submits.stride, i, &qs, sizeof(qs));
		if (cerr != 0) {
			IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument));
			return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
		}
		if (qs.pad != 0u || qs.syncs.count > PANTHOR_MAX_SYNC_OPS ||
		    (qs.syncs.count != 0u &&
		    (qs.syncs.array == 0ull || qs.syncs.stride < sizeof(struct drm_panthor_sync_op)))) {
			IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnBadArgument));
			return kIOReturnBadArgument;
		}

		/* 1. Wait on all input sync_ops. */
		for (uint32_t s = 0; s < qs.syncs.count; s++) {
			struct drm_panthor_sync_op sop;
			cerr = panthor_copyin_stride(qs.syncs.array, qs.syncs.stride, s,
			    &sop, sizeof(sop));
			if (cerr != 0) {
				IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument));
				return cerr == EFAULT ? kIOReturnVMError : kIOReturnBadArgument;
			}
			uint32_t htype = sop.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK;
			if ((sop.flags & ~(DRM_PANTHOR_SYNC_OP_SIGNAL |
			    DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK)) != 0u ||
			    htype > DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ||
			    (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ &&
			    sop.timeline_value != 0ull)) {
				IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnBadArgument));
				return kIOReturnBadArgument;
			}
			if ((sop.flags & DRM_PANTHOR_SYNC_OP_SIGNAL) == 0u) {
				uint64_t pt = (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ)
				    ? sop.timeline_value : 0ull;
				bool skip_wait = false;
				IOLockLock(gPanthorLock);
				bool is_ready = false, unsubmitted = false;
				struct panthor_sync_fence f;
				if (lookupSyncFenceLocked(sop.handle, pt, false, &is_ready,
				    &unsubmitted, &f) &&
				    (is_ready || (!unsubmitted && f.hw_group == hw_group &&
				     f.queue_idx == qs.queue_index))) {
					/* Same CSF FIFO queue: hardware WAIT + L2/LSC flush already serialises jobs. */
					skip_wait = true;
				}
				IOLockUnlock(gPanthorLock);
				if (!skip_wait) {
					if (deferred_db_mask != 0u) {
						hakios_mali610_queue_flush_db(hw_group, deferred_db_mask);
						deferred_db_mask = 0u;
					}
					uint64_t sw0 = panthor_now_ns();
					IOReturn wret = waitSyncTargetsUnlocked(&sop.handle,
					    htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ ? &pt : NULL,
					    1u, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, 0x7fffffffffffffffll, NULL);
					__atomic_add_fetch(&gMaliProfSyncWaits, 1ull, __ATOMIC_RELAXED);
					__atomic_add_fetch(&gMaliProfSyncWaitUs, (panthor_now_ns() - sw0) / 1000ull, __ATOMIC_RELAXED);
					batch_flushed = false;
					pre_inv_q_mask = 0u;
					if (wret != kIOReturnSuccess) {
						flushPendingTagsUnlocked();
						IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(wret));
						return wret;
					}
				}
			}
		}

		/*
		 * 1b. Implicit cross-slot/cross-queue GPU-to-GPU IOSurface fence wait
		 * (dma_resv semantics): CoreAnimation passes IOSurface IDs between apps
		 * (e.g. Metal/PanVK Runner on CSG slot 2) and backboardd (GLES on CSG slot 0)
		 * without DRM syncobjs. Wait on already-submitted hardware fences from other
		 * (slot, queue) pairs sharing any imported surface so compositor never samples
		 * mid-draw and producer never clears mid-composite. Do NOT clear maliPending
		 * here so MiniIOSurfaceDrawn() still invalidates CPU dcache when needed.
		 * Exits with gPanthorLock HELD so the fast path (zero pending cross-slot work)
		 * adds no extra lock round-trip and no TOCTOU window.
		 */
		const uint32_t kMaxXwaitPasses = 2u;
		const uint64_t kXwaitBudgetNs = 500ull * NSEC_PER_MSEC;
		uint64_t xwait_deadline_ns = 0ull;
		struct panthor_client_vm *submit_vm = NULL;
		for (uint32_t xpass = 0u; ; xpass++) {
			IOLockLock(gPanthorLock);
			if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE) ||
			    fGroups[req->group_handle - 1u] != hw_group) {
				IOLockUnlock(gPanthorLock);
				IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnNotFound));
				return kIOReturnNotFound;
			}
			submit_vm = findClientVmLocked(fGroupVms[req->group_handle - 1u]);
			struct mali_xwait_snap xsnap[32];
			uint32_t xcount = 0u;
			if (!batch_xwaited && gMaliSurfXwait != 0u && qs.stream_size != 0u &&
			    hw_group >= 1u && hw_group <= MINISURF_MALI_SLOTS &&
			    xpass < kMaxXwaitPasses) {
				xcount = collectCrossSlotSurfaceFencesLocked(submit_vm,
				    hw_group - 1u, xsnap, 32u);
			}
			if (xcount == 0u) {
				if (qs.stream_size != 0u) {
					batch_xwaited = true;
				}
				break;
			}
			IOLockUnlock(gPanthorLock);
			if (deferred_db_mask != 0u) {
				hakios_mali610_queue_flush_db(hw_group, deferred_db_mask);
				deferred_db_mask = 0u;
			}

			uint64_t t0_ns = panthor_now_ns();
			if (xwait_deadline_ns == 0ull) {
				xwait_deadline_ns = t0_ns + kXwaitBudgetNs;
			}
			bool x_timed_out = false;
			bool x_error = false;
			bool x_cancelled = false;
			uint32_t src_slots = 0u;
			for (uint32_t xi = 0u; xi < xcount; xi++) {
				src_slots |= (1u << xsnap[xi].slot);
			}
			for (uint32_t spin = 0u; ; spin++) {
				bool any_pending = false;
				for (uint32_t xi = 0u; xi < xcount; xi++) {
					if (xsnap[xi].done) {
						continue;
					}
					int st = hakios_mali610_timeline_poll_status(
					    xsnap[xi].tl, xsnap[xi].epoch,
					    xsnap[xi].queue, xsnap[xi].target_seq);
					if (st == kMaliPollComplete) {
						xsnap[xi].done = true;
					} else if (st == kMaliPollPending) {
						any_pending = true;
					} else if (st == kMaliPollCancelled) {
						/* Cleanly exited/quiesced producer: DMA stopped, do not wedge compositor. */
						xsnap[xi].done = true;
						x_cancelled = true;
					} else {
						/* kMaliPollError (quarantined/faulted producer): unsafe surface state. */
						xsnap[xi].done = true;
						x_error = true;
					}
				}
				if (!any_pending || (x_error && gMaliXwaitStrict != 0u)) {
					break;
				}
				if (panthor_now_ns() >= xwait_deadline_ns) {
					x_timed_out = true;
					break;
				}
				if (spin < 16u) {
					delay(25);
				} else if (spin < 64u) {
					delay(50);
				} else {
					IOSleep(1);
				}
			}
			uint64_t waited_us = (panthor_now_ns() - t0_ns) / 1000ull;
			__atomic_add_fetch(&gMaliProfXwaitCnt, 1ull, __ATOMIC_RELAXED);
			__atomic_add_fetch(&gMaliProfXwaitUs, waited_us, __ATOMIC_RELAXED);
			batch_flushed = false;
			pre_inv_q_mask = 0u;
			for (uint32_t xi = 0u; xi < xcount; xi++) {
				hakios_mali610_timeline_release(xsnap[xi].tl);
			}
			uint64_t hits = __atomic_add_fetch(&gMaliXwaitHits, 1ull, __ATOMIC_RELAXED);
			uint64_t tot_us = __atomic_add_fetch(&gMaliXwaitTotalUs, waited_us, __ATOMIC_RELAXED);
			mali_xwait_record_latency(waited_us);
			if (x_cancelled) {
				uint64_t cn = __atomic_add_fetch(&gMaliXwaitCancelled, 1ull, __ATOMIC_RELAXED);
				if (cn <= 8ull) {
					IOLog("mali: xwait cancelled (quiesced) pid=%d grp=%u q=%u src=0x%x waited=%lluus\n",
					    fPid, hw_group, qs.queue_index, src_slots,
					    (unsigned long long)waited_us);
				}
			}
			if (x_error) {
				uint64_t errs = __atomic_add_fetch(&gMaliXwaitErrors, 1ull, __ATOMIC_RELAXED);
				if (errs <= 16ull) {
					IOLog("mali: xwait error pid=%d grp=%u q=%u src=0x%x count=%u waited=%lluus strict=%u\n",
					    fPid, hw_group, qs.queue_index, src_slots, xcount,
					    (unsigned long long)waited_us, gMaliXwaitStrict);
				}
				if (gMaliXwaitStrict != 0u) {
					/* Fail-closed (Sol R17-8 §5.4): abort submit before enqueuing hardware job. */
					IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnAborted));
					return kIOReturnAborted;
				}
			}
			if (x_timed_out) {
				uint64_t to = __atomic_add_fetch(&gMaliXwaitTimeouts, 1ull, __ATOMIC_RELAXED);
				if (to <= 16ull) {
					IOLog("mali: xwait timeout pid=%d grp=%u q=%u src=0x%x count=%u waited=%lluus strict=%u\n",
					    fPid, hw_group, qs.queue_index, src_slots, xcount,
					    (unsigned long long)waited_us, gMaliXwaitStrict);
				}
				if (gMaliXwaitStrict != 0u) {
					/* Fail-closed (Sol R17-8 §5.4): refuse to sample/clear mid-draw surface. */
					IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnTimeout));
					return kIOReturnTimeout;
				}
				batch_xwaited = true;
				IOLockLock(gPanthorLock);
				if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE) ||
				    fGroups[req->group_handle - 1u] != hw_group) {
					IOLockUnlock(gPanthorLock);
					IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnNotFound));
					return kIOReturnNotFound;
				}
				submit_vm = findClientVmLocked(fGroupVms[req->group_handle - 1u]);
				break;
			}
			if (hits == 1ull || (hits % 256ull) == 0ull) {
				IOLog("mali: xwait hits=%llu last=%lluus avg=%lluus max=%lluus "
				    "hist=[%llu,%llu,%llu,%llu,%llu] can=%llu err=%llu to=%llu "
				    "pid=%d grp=%u src=0x%x\n",
				    (unsigned long long)hits,
				    (unsigned long long)waited_us,
				    (unsigned long long)(tot_us / hits),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitMaxUs, __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitHist[0], __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitHist[1], __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitHist[2], __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitHist[3], __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitHist[4], __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitCancelled, __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitErrors, __ATOMIC_RELAXED),
				    (unsigned long long)__atomic_load_n(&gMaliXwaitTimeouts, __ATOMIC_RELAXED),
				    fPid, hw_group, src_slots);
			}
		}

		/* 2. Validate signal sync_ops before enqueuing hardware job (gPanthorLock held). */
		bool has_signal_sync = false;
		for (uint32_t s = 0; s < qs.syncs.count; s++) {
			struct drm_panthor_sync_op sop;
			if (panthor_copyin_stride(qs.syncs.array, qs.syncs.stride, s,
			    &sop, sizeof(sop)) != 0) {
				IOLockUnlock(gPanthorLock);
				IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnVMError));
				return kIOReturnVMError;
			}
			if ((sop.flags & DRM_PANTHOR_SYNC_OP_SIGNAL) != 0u) {
				has_signal_sync = true;
				if (syncobjLocked(sop.handle) == NULL) {
					IOLockUnlock(gPanthorLock);
					IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(kIOReturnBadArgument));
					return kIOReturnBadArgument;
				}
			}
		}

		/* 3. Flush CPU-cached MiniIOSurface pixels once per batch (or after any wait) before enqueuing GPU job. */
		if (!batch_flushed && qs.stream_size != 0u) {
			uint64_t pf0 = panthor_now_ns();
			flushImportedSurfacesPreSubmitLocked(submit_vm);
			__atomic_add_fetch(&gMaliProfPreflushCalls, 1ull, __ATOMIC_RELAXED);
			__atomic_add_fetch(&gMaliProfPreflushUs, (panthor_now_ns() - pf0) / 1000ull, __ATOMIC_RELAXED);
			batch_flushed = true;
		}

		uint32_t submit_flags = MALI_SUBMIT_F_LEGACY;
		bool is_last_q = true;
		bool need_empty_sync = false;
		if (ff_mode != 0u && qs.stream_size != 0u) {
			uint32_t qbit = (qs.queue_index < 4u) ? (1u << qs.queue_index) : 0u;
			bool need_pre = (qbit == 0u) || ((pre_inv_q_mask & qbit) == 0u);
			is_last_q = (req->queue_submits.count <= 1u) || (qs.queue_index >= 4u) ||
			    (i == last_for_q[qs.queue_index]);
			need_empty_sync = (i < 1024u) && ((force_sync_bm[i >> 5] & (1u << (i & 31u))) != 0u);
			submit_flags = 0u;
			if (need_pre) {
				submit_flags |= MALI_SUBMIT_F_PRE_INV;
				pre_inv_q_mask |= qbit;
			}
			if (is_last_q || has_signal_sync || need_empty_sync) {
				submit_flags |= MALI_SUBMIT_F_POST_L2_CLEAN | MALI_SUBMIT_F_EMIT_SYNC | MALI_SUBMIT_F_RING_DB;
				deferred_db_mask &= ~qbit;
				if (is_last_q) {
					__atomic_add_fetch(&gMaliProfFfLast, 1ull, __ATOMIC_RELAXED);
				} else if (has_signal_sync) {
					__atomic_add_fetch(&gMaliProfFfSig, 1ull, __ATOMIC_RELAXED);
				} else {
					__atomic_add_fetch(&gMaliProfFfEmp, 1ull, __ATOMIC_RELAXED);
				}
			} else if (ff_mode >= 3u && qbit != 0u) {
				submit_flags |= MALI_SUBMIT_F_SKIP_POST_BAR;
				deferred_db_mask |= qbit;
				__atomic_add_fetch(&gMaliProfFfCoal, 1ull, __ATOMIC_RELAXED);
			} else if (ff_mode >= 2u && qbit != 0u) {
				submit_flags |= MALI_SUBMIT_F_POST_LSC_CLEAN;
				deferred_db_mask |= qbit;
				__atomic_add_fetch(&gMaliProfFfCoal, 1ull, __ATOMIC_RELAXED);
			} else {
				submit_flags |= MALI_SUBMIT_F_POST_LSC_CLEAN | MALI_SUBMIT_F_EMIT_SYNC | MALI_SUBMIT_F_RING_DB;
			}
			if (i + 1u == req->queue_submits.count) {
				submit_flags |= MALI_SUBMIT_F_BUMP_FLUSH;
			}
		}

		uint64_t gpu_seq = 0ull;
		struct mali_fence_timeline *submit_tl = NULL;
		uint64_t hs0 = panthor_now_ns();
		int serr = hakios_mali610_queue_submit_tl_flags(hw_group, qs.queue_index,
		    qs.stream_addr, qs.stream_size, qs.latest_flush, submit_flags, &gpu_seq, &submit_tl);
		__atomic_add_fetch(&gMaliProfHwSubUs, (panthor_now_ns() - hs0) / 1000ull, __ATOMIC_RELAXED);
		if (serr != 0) {
			IOLockUnlock(gPanthorLock);
			IOLog("mali: submit-hw pid=%d idx=%u q=%u bytes=%u errno=%d\n", fPid, i, qs.queue_index, qs.stream_size, serr);
			if (submit_tl != NULL) {
				hakios_mali610_timeline_release(submit_tl);
			}
			flushPendingTagsUnlocked();
			IOLog("mali: submit-fail pid=%d line=%d grp=%u count=%u stride=%u rc=%#x\n", fPid, __LINE__, req->group_handle, req->queue_submits.count, req->queue_submits.stride, (unsigned)(panthor_errno_to_ior(serr)));
			return panthor_errno_to_ior(serr);
		}
		struct mali_fence_timeline *deferred_tls[64];
		uint32_t deferred_tl_count = 0u;
		if (gpu_seq != 0ull && submit_tl != NULL) {
			if (ff_mode != 0u && qs.queue_index < 4u && !is_last_q && !has_signal_sync && !need_empty_sync) {
				/* Defer VM-wide surface tagging until last record of queue q in this batch */
				hakios_mali610_timeline_retain(submit_tl);
				if (pending_tag_tl[qs.queue_index] != NULL && deferred_tl_count < 64u) {
					deferred_tls[deferred_tl_count++] = pending_tag_tl[qs.queue_index];
				} else if (pending_tag_tl[qs.queue_index] != NULL) {
					hakios_mali610_timeline_release(pending_tag_tl[qs.queue_index]);
				}
				pending_tag_tl[qs.queue_index] = submit_tl;
				pending_tag_seq[qs.queue_index] = gpu_seq;
			} else {
				if (qs.queue_index < 4u && pending_tag_tl[qs.queue_index] != NULL) {
					if (deferred_tl_count < 64u) {
						deferred_tls[deferred_tl_count++] = pending_tag_tl[qs.queue_index];
					} else {
						hakios_mali610_timeline_release(pending_tag_tl[qs.queue_index]);
					}
					pending_tag_tl[qs.queue_index] = NULL;
					pending_tag_seq[qs.queue_index] = 0ull;
				}
				tagImportedSurfacesPostSubmitLocked(submit_vm, hw_group, qs.queue_index,
				    gpu_seq, submit_tl, deferred_tls, &deferred_tl_count, 64u);
			}
		}
		if (gFlushIdPtr != NULL && (ff_mode == 0u || i + 1u == req->queue_submits.count)) {
			uint32_t fid = hakios_mali610_bump_flush_id();
			__atomic_store_n(&gFlushIdPtr[0], fid ? fid : 1u, __ATOMIC_RELEASE);
		}

		/* 4. Attach (hw_group, queue_index, gpu_seq) fence to all output sync_ops. */
		struct panthor_sync_fence fence = {
			.hw_group = gpu_seq == 0ull ? 0u : hw_group,
			.queue_idx = qs.queue_index,
			.target_seq = gpu_seq,
		};
		for (uint32_t s = 0; s < qs.syncs.count; s++) {
			struct drm_panthor_sync_op sop;
			(void)panthor_copyin_stride(qs.syncs.array, qs.syncs.stride, s,
			    &sop, sizeof(sop));
			if ((sop.flags & DRM_PANTHOR_SYNC_OP_SIGNAL) == 0u) {
				continue;
			}
			struct panthor_syncobj *so = syncobjLocked(sop.handle);
			if (so == NULL) {
				continue;
			}
			uint32_t htype = sop.flags & DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_MASK;
			if (htype == DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ) {
				recordTimelineFenceLocked(so, sop.timeline_value, fence);
			} else {
				if (gpu_seq == 0ull) {
					so->binary_signaled = true;
					so->has_binary_fence = false;
				} else {
					so->binary_signaled = false;
					so->has_binary_fence = true;
					so->binary_fence = fence;
				}
			}
		}
		IOLockUnlock(gPanthorLock);
		if (submit_tl != NULL) {
			hakios_mali610_timeline_release(submit_tl);
		}
		for (uint32_t d = 0; d < deferred_tl_count; d++) {
			hakios_mali610_timeline_release(deferred_tls[d]);
		}
	}
	flushPendingTagsUnlocked();
	uint64_t sub_us = (panthor_now_ns() - sub_start_ns) / 1000ull;
	__atomic_add_fetch(&gMaliProfSubBatches, 1ull, __ATOMIC_RELAXED);
	__atomic_add_fetch(&gMaliProfSubRecs, (uint64_t)req->queue_submits.count, __ATOMIC_RELAXED);
	__atomic_store_n(&gMaliProfSubLastCnt, (uint64_t)req->queue_submits.count, __ATOMIC_RELAXED);
	__atomic_add_fetch(&gMaliProfSubTotUs, sub_us, __ATOMIC_RELAXED);
	__atomic_store_n(&gMaliProfSubLastUs, sub_us, __ATOMIC_RELAXED);
	if (req->queue_submits.count > 64u) {
		static uint32_t large_batches;
		uint32_t n = __atomic_add_fetch(&large_batches, 1u, __ATOMIC_RELAXED);
		if (n <= 8u || (n & 255u) == 0u)
			IOLog("mali: large-submit pid=%d grp=%u count=%u total=%u\n",
			    fPid, hw_group, req->queue_submits.count, n);
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::tilerHeapCreate(struct drm_panthor_tiler_heap_create *req)
{
	if (req->initial_chunk_count == 0u || req->initial_chunk_count > req->max_chunks ||
	    (req->chunk_size & 0xfffu) != 0u ||
	    req->chunk_size < (128u << 10) || req->chunk_size > (8u << 20)) {
		return kIOReturnBadArgument;
	}
	if ((findClientVmLocked(req->vm_id) == NULL || findClientVmLocked(req->vm_id)->closing)) {
		return kIOReturnBadArgument;
	}
	struct panthor_tiler_heap *h = NULL;
	uint32_t handle = 0u;
	for (uint32_t i = 0; i < PANTHOR_MAX_HEAPS; i++) {
		if (!fHeaps[i].active) {
			h = &fHeaps[i];
			handle = i + 1u;
			break;
		}
	}
	if (h == NULL) {
		return kIOReturnNoResources;
	}

	uint32_t nchunks = req->initial_chunk_count;
	if (nchunks > PANTHOR_MAX_HEAP_CHUNKS ||
	    (uint64_t)nchunks * req->chunk_size > PANTHOR_MAX_HEAP_BYTES) {
		return kIOReturnNoMemory;
	}

	memset(h, 0, sizeof(*h));
	h->active = true;
	h->vm_id = req->vm_id;
	h->chunk_size = req->chunk_size;
	h->global_next = gActiveHeapList;
	gActiveHeapList = h;

	/* 1. Allocate 64B-aligned zeroed GPU heap context in VM kernel auto-VA. */
	h->ctx_mem = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
	    kIODirectionInOut, PAGE_SIZE, PAGE_SIZE);
	if (h->ctx_mem == NULL) {
		freeHeapLocked(h);
		return kIOReturnNoMemory;
	}
	void *ctx_kva = h->ctx_mem->getBytesNoCopy();
	memset(ctx_kva, 0, PAGE_SIZE);
	hakios_mali610_flush_dcache(ctx_kva, 0x1000u);

	IOByteCount seg_len = 0;
	uint64_t ctx_pa = (uint64_t)h->ctx_mem->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone);
	if (ctx_pa == 0ull ||
	    hakios_mali610_vm_alloc_kernel_va(req->vm_id, 0x1000ull, 0x1000ull, &h->ctx_gpu_va) != 0 ||
	    hakios_mali610_vm_map_pas(req->vm_id, h->ctx_gpu_va, &ctx_pa, 1u,
	    DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC) != 0) {
		freeHeapLocked(h);
		return kIOReturnNoMemory;
	}

	/* 2. Allocate and singly-link initial tiler heap chunks in VM kernel auto-VA. */
	for (uint32_t c = 0; c < nchunks; c++) {
		struct panthor_heap_chunk *chunk = NULL;
		if (!panthor_alloc_heap_chunk_locked(req->vm_id, req->chunk_size, &chunk)) {
			freeHeapLocked(h);
			return kIOReturnNoMemory;
		}
		if (h->chunk_tail != NULL) {
			uint64_t *prev_hdr = (uint64_t *)h->chunk_tail->mem->getBytesNoCopy();
			prev_hdr[0] = (chunk->gpu_va & ~0xfffull) |
			    ((uint64_t)req->chunk_size >> 12);
			hakios_mali610_flush_dcache(prev_hdr, 64u);
			h->chunk_tail->next = chunk;
		} else {
			h->chunk_head = chunk;
		}
		h->chunk_tail = chunk;
		h->chunk_count++;
	}

	panthor_publish_flush_id();
	req->handle = handle;
	req->tiler_heap_ctx_gpu_va = h->ctx_gpu_va;
	req->first_heap_chunk_gpu_va = h->chunk_head->gpu_va;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::tilerHeapDestroy(struct drm_panthor_tiler_heap_destroy *req)
{
	if (req->pad != 0u || req->handle == 0u || req->handle > PANTHOR_MAX_HEAPS ||
	    fHeaps == NULL || !fHeaps[req->handle - 1u].active) {
		return kIOReturnBadArgument;
	}
	if (!freeHeapLocked(&fHeaps[req->handle - 1u])) return kIOReturnIOError;
	panthor_publish_flush_id();
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::surfaceBuffer(struct hakios_surface *req)
{
	/* Prepare IOSurface holder + sub-descriptor + backing OUTSIDE gPanthorLock (Sol R17-3 §A2). */
	MiniIOSurface *s = MiniIOSurfaceCopy(req->surface);
	if (s == NULL) {
		return kIOReturnNotFound;
	}
	if (s->client != NULL) {
		MiniIOSurfaceDrop(s);
		return kIOReturnUnsupported;
	}
	uint64_t size = round_page_64(s->info.allocSize);
	IOMemoryDescriptor *sub = IOSubMemoryDescriptor::withSubRange(
	    s->memory, PAGE_SIZE, (IOByteCount)size, kIODirectionInOut);
	if (sub == NULL || size == 0ull || size > PANTHOR_MAX_BO_SIZE) {
		OSSafeReleaseNULL(sub);
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	req->size = size;
	req->offset = s->info.offset;
	req->rowBytes = s->info.bytesPerRow;
	req->width = s->info.width;
	req->height = s->info.height;
	req->pixelFormat = s->info.pixelFormat;
	req->planes = s->info.planeCount;

	if (req->handle == kHakiosDescribe) {
		req->handle = 0u;
		sub->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnSuccess;
	}

	struct panthor_bo_ref *backing = IONewZero(struct panthor_bo_ref, 1);
	if (backing == NULL) {
		sub->release();
		MiniIOSurfaceDrop(s);
		return kIOReturnNoMemory;
	}
	backing->refs = 1u;
	backing->value.memory = sub;
	backing->value.kva = s->kpixels;
	backing->value.surface = s;
	backing->value.size = size;
	backing->value.create_flags = DRM_PANTHOR_BO_WB_MMAP;
	backing->value.imported = true;
	if (s->kpixels != NULL) {
		hakios_mali610_flush_dcache(s->kpixels, (size_t)size);
	}
	if (s->kbase != NULL) {
		backing->value.last_clean_seed = s->shared()->seed;
		backing->value.seed_valid = true;
	}

	IOLockLock(gPanthorLock);
	if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE)) {
		IOLockUnlock(gPanthorLock);
		releaseRetiredBo(&backing->value);
		IODelete(backing, struct panthor_bo_ref, 1);
		return kIOReturnNotOpen;
	}
	for (uint32_t i = 0; i < PANTHOR_MAX_BOS; i++) {
		if (fBos[i].memory != NULL && fBos[i].surface == s) {
			req->handle = i + 1u;
			IOLockUnlock(gPanthorLock);
			releaseRetiredBo(&backing->value);
			IODelete(backing, struct panthor_bo_ref, 1);
			return kIOReturnSuccess;
		}
	}
	struct panthor_bo *slot = NULL;
	uint32_t handle = 0u;
	for (uint32_t n = 0; n < PANTHOR_MAX_BOS; n++) {
		uint32_t i = (fNextBo + n) % PANTHOR_MAX_BOS;
		if (fBos[i].memory == NULL) {
			slot = &fBos[i];
			handle = i + 1u;
			fNextBo = i + 1u;
			break;
		}
	}
	if (slot == NULL) {
		IOLockUnlock(gPanthorLock);
		releaseRetiredBo(&backing->value);
		IODelete(backing, struct panthor_bo_ref, 1);
		return kIOReturnNoResources;
	}
	*slot = backing->value;
	slot->backing = backing;
	if (fSurfaceBoCount < PANTHOR_MAX_SURFACE_TRACK) {
		fSurfaceBoHandles[fSurfaceBoCount++] = handle;
	} else {
		fSurfaceBoOverflow = true;
	}
	IOLockUnlock(gPanthorLock);
	req->handle = handle;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjCreate(struct drm_syncobj_create *req)
{
	if ((req->flags & ~DRM_SYNCOBJ_CREATE_SIGNALED) != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_syncobj *so = NULL;
	uint32_t handle = 0u;
	for (uint32_t n = 0; n < PANTHOR_MAX_SYNCOBJS; n++) {
		uint32_t i = (fNextSyncobj + n) % PANTHOR_MAX_SYNCOBJS;
		if (!fSyncobjs[i].in_use) {
			so = &fSyncobjs[i];
			handle = i + 1u;
			fNextSyncobj = i + 1u;
			break;
		}
	}
	if (so == NULL) {
		return kIOReturnNoResources;
	}
	memset(so, 0, sizeof(*so));
	so->in_use = true;
	so->binary_signaled = (req->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0u;
	req->handle = handle;
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjDestroy(struct drm_syncobj_destroy *req)
{
	if (req->pad != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_syncobj *so = syncobjLocked(req->handle);
	if (so == NULL) {
		return kIOReturnNotFound;
	}
	memset(so, 0, sizeof(*so));
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjHandleToFd(struct drm_syncobj_handle *req)
{
	if (req->pad != 0u ||
	    (req->flags & ~DRM_SYNCOBJ_HANDLE_TO_FD_EXPORT_SYNC) != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_syncobj *so = syncobjLocked(req->handle);
	if (so == NULL) {
		return kIOReturnNotFound;
	}
	uint32_t slot = 0xffffffffu;
	for (uint32_t i = 0; i < PANTHOR_MAX_SYNC_FILES; i++) {
		if (!fSyncFiles[i].in_use) {
			slot = i;
			break;
		}
	}
	if (slot == 0xffffffffu) {
		return kIOReturnNoResources;
	}
	bool ready = false, unsub = false;
	struct panthor_sync_fence f;
	(void)lookupSyncFenceLocked(req->handle, so->max_point, false, &ready, &unsub, &f);
	fSyncFiles[slot].in_use = true;
	fSyncFiles[slot].signaled = ready || unsub;
	fSyncFiles[slot].has_fence = !ready && !unsub && f.hw_group != 0u;
	fSyncFiles[slot].fence = f;
	req->fd = (int32_t)(0x4000u + slot);
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjFdToHandle(struct drm_syncobj_handle *req)
{
	if (req->pad != 0u ||
	    (req->flags & ~DRM_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNC) != 0u ||
	    req->fd < 0x4000 || (uint32_t)(req->fd - 0x4000) >= PANTHOR_MAX_SYNC_FILES) {
		return kIOReturnBadArgument;
	}
	uint32_t slot = (uint32_t)(req->fd - 0x4000);
	if (!fSyncFiles[slot].in_use) {
		return kIOReturnNotFound;
	}
	struct panthor_syncobj *so = NULL;
	if ((req->flags & DRM_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNC) != 0u) {
		so = syncobjLocked(req->handle);
		if (so == NULL) {
			return kIOReturnNotFound;
		}
	} else {
		struct drm_syncobj_create cr = { 0u, 0u };
		IOReturn cret = syncobjCreate(&cr);
		if (cret != kIOReturnSuccess) {
			return cret;
		}
		req->handle = cr.handle;
		so = syncobjLocked(cr.handle);
	}
	so->binary_signaled = fSyncFiles[slot].signaled;
	so->has_binary_fence = fSyncFiles[slot].has_fence;
	so->binary_fence = fSyncFiles[slot].fence;
	memset(&fSyncFiles[slot], 0, sizeof(fSyncFiles[slot]));
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjResetOrSignal(struct drm_syncobj_array *req, bool signal)
{
	if (req->pad != 0u || req->count_handles > PANTHOR_MAX_SYNCOBJS) {
		return kIOReturnBadArgument;
	}
	if (req->count_handles == 0u) {
		return kIOReturnSuccess;
	}
	if (req->handles == 0ull) {
		return kIOReturnBadArgument;
	}
	for (uint32_t off = 0; off < req->count_handles; off += 64u) {
		uint32_t handles[64];
		uint32_t batch = (req->count_handles - off) > 64u ? 64u : (req->count_handles - off);
		if (copyin((user_addr_t)(req->handles + (uint64_t)off * sizeof(uint32_t)),
		    handles, batch * sizeof(uint32_t)) != 0) {
			return kIOReturnVMError;
		}
		for (uint32_t k = 0; k < batch; k++) {
			struct panthor_syncobj *so = syncobjLocked(handles[k]);
			if (so == NULL) {
				return kIOReturnNotFound;
			}
			if (signal) {
				so->binary_signaled = true;
				so->has_binary_fence = false;
			} else {
				memset(so, 0, sizeof(*so));
				so->in_use = true;
			}
		}
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjQueryOrTimelineSignal(struct drm_syncobj_timeline_array *req,
    bool signal)
{
	if (req->count_handles > PANTHOR_MAX_SYNCOBJS) {
		return kIOReturnBadArgument;
	}
	if (signal && req->flags != 0u) {
		return kIOReturnBadArgument;
	}
	if (!signal && (req->flags & ~DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) != 0u) {
		return kIOReturnBadArgument;
	}
	if (req->count_handles == 0u) {
		return kIOReturnSuccess;
	}
	if (req->handles == 0ull || req->points == 0ull) {
		return kIOReturnBadArgument;
	}
	bool last_sub = (req->flags & DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) != 0u;

	for (uint32_t off = 0; off < req->count_handles; off += 32u) {
		uint32_t handles[32];
		uint64_t points[32];
		uint32_t batch = (req->count_handles - off) > 32u ? 32u : (req->count_handles - off);

		if (copyin((user_addr_t)(req->handles + (uint64_t)off * sizeof(uint32_t)),
		    handles, batch * sizeof(uint32_t)) != 0) {
			return kIOReturnVMError;
		}
		if (signal) {
			if (copyin((user_addr_t)(req->points + (uint64_t)off * sizeof(uint64_t)),
			    points, batch * sizeof(uint64_t)) != 0) {
				return kIOReturnVMError;
			}
			for (uint32_t k = 0; k < batch; k++) {
				struct panthor_syncobj *so = syncobjLocked(handles[k]);
				if (so == NULL) {
					return kIOReturnNotFound;
				}
				struct panthor_sync_fence imm = { 0u, 0u, 0ull };
				recordTimelineFenceLocked(so, points[k], imm);
			}
		} else {
			for (uint32_t k = 0; k < batch; k++) {
				struct panthor_syncobj *so = syncobjLocked(handles[k]);
				if (so == NULL) {
					return kIOReturnNotFound;
				}
				if (!last_sub) {
					for (unsigned p = 0; p < PANTHOR_SYNCOBJ_POINTS; p++) {
						if (so->pending[p].point > so->signaled_point &&
						    so->pending[p].fence.hw_group != 0u) {
							bool done = false;
							if (hakios_mali610_queue_poll(
							    so->pending[p].fence.hw_group,
							    so->pending[p].fence.queue_idx,
							    so->pending[p].fence.target_seq,
							    &done) == 0 && done) {
								/* Leave surface->maliSeq for MiniIOSurfaceDrawn() to flush on demand. */
								so->signaled_point = so->pending[p].point;
								so->pending[p].point = 0ull;
							}
						}
					}
				}
				points[k] = last_sub ? so->max_point : so->signaled_point;
			}
			if (copyout(points,
			    (user_addr_t)(req->points + (uint64_t)off * sizeof(uint64_t)),
			    batch * sizeof(uint64_t)) != 0) {
				return kIOReturnVMError;
			}
		}
	}
	return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::syncobjTransfer(struct drm_syncobj_transfer *req)
{
	if (req->pad != 0u ||
	    (req->flags & ~(DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT |
	    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE)) != 0u) {
		return kIOReturnBadArgument;
	}
	struct panthor_syncobj *src = syncobjLocked(req->src_handle);
	struct panthor_syncobj *dst = syncobjLocked(req->dst_handle);
	if (src == NULL || dst == NULL) {
		return kIOReturnNotFound;
	}

	uint64_t src_pt = req->src_point;
	if (src_pt == 0ull && !src->has_binary_fence && !src->binary_signaled && src->max_point > 0ull) {
		src_pt = src->max_point;
	}
	bool ready = false, unsubmitted = false;
	struct panthor_sync_fence fence;
	(void)lookupSyncFenceLocked(req->src_handle, src_pt, false, &ready, &unsubmitted, &fence);
	if (unsubmitted) {
		return kIOReturnNotFound;
	}

	if (req->dst_point == 0ull) {
		if (ready || fence.hw_group == 0u) {
			dst->binary_signaled = true;
			dst->has_binary_fence = false;
		} else {
			dst->binary_signaled = false;
			dst->has_binary_fence = true;
			dst->binary_fence = fence;
		}
	} else {
		if (ready) {
			struct panthor_sync_fence imm = { 0u, 0u, 0ull };
			recordTimelineFenceLocked(dst, req->dst_point, imm);
		} else {
			recordTimelineFenceLocked(dst, req->dst_point, fence);
		}
	}
	return kIOReturnSuccess;
}

bool
HakiosMali610UserClient::teardownLocked(void)
{
 bool safe = true;
 for (uint32_t v = 0; v < PANTHOR_MAX_CLIENT_VMS; ++v) {
  if (!fVms[v].active) continue;
  struct drm_panthor_vm_destroy req = {};
  req.id = fVms[v].vm_id;
  if (vmDestroy(&req) != kIOReturnSuccess) safe = false;
 }
 return safe; /* Closed handles drain without allocating, after every AS is retired. */
}

void
HakiosMali610UserClient::reapQuarantine(void)
{
 if (!gPanthorLock) return;
 IOLockLock(gPanthorLock);
 HakiosMali610UserClient **link = &quarantinedClients;
 while (*link) {
  HakiosMali610UserClient *c = *link;
  if (!c->teardownLocked()) { link = &c->fQuarantineNext; continue; }
  *link = c->fQuarantineNext;
  c->fOnQuarantine = false;
  /* Retired descriptors can enter VM/IOKit; never release them under the lock. */
  IOLockUnlock(gPanthorLock);
  c->drainClosedHandles();
  c->release();
  IOLockLock(gPanthorLock);
  link = &quarantinedClients; /* Another reaper may have changed the list. */
 }
 IOLockUnlock(gPanthorLock);
}

IOReturn
HakiosMali610UserClient::clientClose(void)
{
 if (gPanthorLock) {
  IOLockLock(gPanthorLock);
  __atomic_store_n(&fClosing, true, __ATOMIC_RELEASE);
  bool safe = teardownLocked();
  if (!safe && !fOnQuarantine) {
   retain(); /* Keep resources reachable until physical ownership is confirmed retired. */
   fOnQuarantine = true;
   fQuarantineNext = quarantinedClients;
   quarantinedClients = this;
  }
  IOLockUnlock(gPanthorLock);
  if (safe) drainClosedHandles(); else drainRetiredBos();
 }
 terminate();
 return kIOReturnSuccess;
}

IOReturn
HakiosMali610UserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
	if (!hakios_mali610_ready()) {
		return kIOReturnNotReady;
	}
	if (type == kHakiosFlushIdMemoryType) {
		if (gFlushIdMem == NULL) {
			return kIOReturnNoMemory;
		}
		gFlushIdMem->retain();
		*memory = gFlushIdMem;
		*options = kIOMapReadOnly;
		return kIOReturnSuccess;
	}

	uint32_t handle = type;
	if (type >= (uint32_t)kHakiosMmapBaseOffset + (1u << 14) &&
	    ((type - (uint32_t)kHakiosMmapBaseOffset) & 0x3fffu) == 0u) {
		handle = (type - (uint32_t)kHakiosMmapBaseOffset) >> 14;
	}

	IOReturn ret = kIOReturnBadArgument;
	IOLockLock(gPanthorLock);
	struct panthor_bo *b = bo(handle);
	if (b != NULL && (b->create_flags & DRM_PANTHOR_BO_NO_MMAP) == 0u) {
		b->memory->retain();
		*memory = b->memory;
		*options = 0;
		ret = kIOReturnSuccess;
	}
	IOLockUnlock(gPanthorLock);
	return ret;
}

IOReturn
HakiosMali610UserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
 struct Drain { HakiosMali610UserClient *client; ~Drain() { if (gPanthorLock) client->drainRetiredBos(); } } drain{this};

	union {
		struct drm_gem_close gem_close;
		struct drm_panthor_dev_query dev_query;
		struct drm_panthor_vm_create vm_create;
		struct drm_panthor_vm_destroy vm_destroy;
		struct drm_panthor_vm_bind vm_bind;
		struct drm_panthor_vm_get_state vm_state;
		struct drm_panthor_bo_create bo_create;
		struct drm_panthor_bo_mmap_offset bo_mmap;
		struct drm_panthor_group_create group_create;
		struct drm_panthor_group_destroy group_destroy;
		struct drm_panthor_group_submit group_submit;
		struct drm_panthor_group_get_state group_state;
		struct drm_panthor_tiler_heap_create heap_create;
		struct drm_panthor_tiler_heap_destroy heap_destroy;
		struct drm_panthor_bo_set_label bo_label;
		struct drm_panthor_set_user_mmio_offset mmio_off;
		struct drm_panthor_bo_sync bo_sync;
		struct drm_panthor_bo_query_info bo_info;
		struct drm_syncobj_create sync_create;
		struct drm_syncobj_destroy sync_destroy;
		struct drm_syncobj_handle sync_fd;
		struct drm_syncobj_transfer sync_xfer;
		struct drm_syncobj_wait sync_wait;
		struct drm_syncobj_timeline_wait sync_twait;
		struct drm_syncobj_array sync_arr;
		struct drm_syncobj_timeline_array sync_tarr;
		struct hakios_surface surface;
		struct hakios_show show;
		struct hakios_mmio mmio;
		struct hakios_bo_create_host bo_host;
		uint8_t raw[256];
	} r;
	size_t size = args->structureInputSize;

	if (args->structureInput == NULL || size == 0u || size > sizeof(r) ||
	    fBos == NULL || fHeaps == NULL || fSyncobjs == NULL || gPanthorLock == NULL) {
		return kIOReturnBadArgument;
	}
	if (!hakios_mali610_ready()) {
		return kIOReturnNotReady;
	}
	memset(&r, 0, sizeof(r));
	memcpy(&r, args->structureInput, size);

	if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE)) return kIOReturnNotOpen;
	IOReturn ret = kIOReturnSuccess;

	/* Dispatch sleeping/copyin operations without holding gPanthorLock across waits. */
	switch (selector) {
	case kDrmGemClose: {
		if (r.gem_close.pad != 0u) {
			ret = kIOReturnBadArgument;
			goto out;
		}
		struct panthor_bo retired = {};
		IOLockLock(gPanthorLock);
		struct panthor_bo *b = bo(r.gem_close.handle);
		if (b == NULL) {
			ret = kIOReturnNotFound;
		} else {
			detachBoLocked(b, &retired);
		}
		IOLockUnlock(gPanthorLock);
		releaseRetiredBo(&retired);
		goto out;
	}
	case kHakiosBoCreateHost:
		if (size < sizeof(struct hakios_bo_create_host)) {
			ret = kIOReturnBadArgument;
		} else {
			ret = boCreateHost(&r.bo_host);
		}
		goto out;
	case kPanthorBoSync:
		ret = boSync(&r.bo_sync);
		goto out;
	case kHakiosSurface:
		ret = surfaceBuffer(&r.surface);
		goto out;
	case kPanthorDevQuery:
		ret = devQuery(&r.dev_query);
		goto out;
	case kPanthorVmBind:
		ret = vmBind(&r.vm_bind);
		goto out;
	case kPanthorGroupSubmit:
		ret = groupSubmit(&r.group_submit);
		goto out;
	case kDrmSyncobjWait: {
		if (r.sync_wait.pad != 0u ||
		    r.sync_wait.count_handles > PANTHOR_MAX_WAIT_HANDLES ||
		    (r.sync_wait.flags & ~(DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_DEADLINE)) != 0u) {
			return kIOReturnBadArgument;
		}
		if (r.sync_wait.count_handles == 0u) {
			goto out;
		}
		uint32_t handles[PANTHOR_MAX_WAIT_HANDLES];
		if (r.sync_wait.handles == 0ull ||
		    copyin((user_addr_t)r.sync_wait.handles, handles,
		    r.sync_wait.count_handles * sizeof(uint32_t)) != 0) {
			return kIOReturnVMError;
		}
		ret = waitSyncTargetsUnlocked(handles, NULL, r.sync_wait.count_handles,
		    r.sync_wait.flags, r.sync_wait.timeout_nsec, &r.sync_wait.first_signaled);
		goto out;
	}
	case kDrmSyncobjTimelineWait: {
		if (r.sync_twait.pad != 0u ||
		    r.sync_twait.count_handles > PANTHOR_MAX_WAIT_HANDLES ||
		    (r.sync_twait.flags & ~(DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE |
		    DRM_SYNCOBJ_WAIT_FLAGS_WAIT_DEADLINE)) != 0u) {
			return kIOReturnBadArgument;
		}
		if (r.sync_twait.count_handles == 0u) {
			goto out;
		}
		uint32_t handles[PANTHOR_MAX_WAIT_HANDLES];
		uint64_t points[PANTHOR_MAX_WAIT_HANDLES];
		if (r.sync_twait.handles == 0ull || r.sync_twait.points == 0ull ||
		    copyin((user_addr_t)r.sync_twait.handles, handles,
		    r.sync_twait.count_handles * sizeof(uint32_t)) != 0 ||
		    copyin((user_addr_t)r.sync_twait.points, points,
		    r.sync_twait.count_handles * sizeof(uint64_t)) != 0) {
			return kIOReturnVMError;
		}
		ret = waitSyncTargetsUnlocked(handles, points, r.sync_twait.count_handles,
		    r.sync_twait.flags, r.sync_twait.timeout_nsec, &r.sync_twait.first_signaled);
		goto out;
	}
	case kHakiosMmio: {
		/*
		 * One 32-bit access to an absolute physical address, for reading the
		 * display engine's own registers while working out where it scans from.
		 *
		 * Only blocks this driver can prove are powered are reachable. Reading a
		 * register in a block whose clock is off does not return an error on this
		 * SoC: the bus never answers, the read never retires, and the calling
		 * thread waits there for good. LARB (0x14020000) did exactly that on the
		 * first attempt -- 0x140213a4, the port 9 NONSEC_CON that would have said
		 * whether the display path goes through an IOMMU. Until something can
		 * show that block is up, it is not on this list.
		 *
		 * MMSYS, OVL4/6 and DSI0 are: the panel is scanning out of them right
		 * now, and dispDump() reads OVL4/6 on every fb_disp line.
		 */
		static const struct {
			uint64_t lo, hi;
			const char *name;
			bool ro;
		} kPowered[] = {
			{ 0x10000000ull, 0x10001000ull, "topckgen", true  },
			{ 0x14000000ull, 0x14001000ull, "mmsys",    false },
			{ 0x14001000ull, 0x14002000ull, "mutex0",   true  },
			{ 0x14002000ull, 0x14003000ull, "ovl0",     true  },
			{ 0x14004000ull, 0x14005000ull, "ovl4",     false },
			{ 0x14006000ull, 0x14007000ull, "rdma0",    true  },
			{ 0x14016000ull, 0x14017000ull, "merge0",   true  },
			{ 0x14017000ull, 0x14018000ull, "dsi0",     false },
			{ 0x14402000ull, 0x14403000ull, "ovl1",     true  },
			{ 0x14404000ull, 0x14405000ull, "ovl6",     false },
			/* Graded read-only SMI / SPM / MMINFRA whitelist per Sol R16-2/R16-3 audits (NO 0x380+ NON_SEC_CON, NO 0x14400f08). */
			{ 0x144000f0ull, 0x14400104ull, "mmsys1_sodi", true },
			{ 0x14400110ull, 0x14400114ull, "mmsys1_cg1", true },
			{ 0x14400400ull, 0x14400404ull, "mmsys1_s400", true },
			{ 0x14401000ull, 0x14402000ull, "mutex1", true },
			{ 0x14406000ull, 0x14407000ull, "rdma2", true },
			{ 0x14015000ull, 0x14015004ull, "dsc0_con", true },
			{ 0x14015018ull, 0x14015024ull, "dsc0_pic", true },
			{ 0x14415000ull, 0x14415004ull, "dsc1_con", true },
			{ 0x14415018ull, 0x14415024ull, "dsc1_pic", true },
			{ 0x14416000ull, 0x14416018ull, "merge1", true },
			{ 0x1c001e34ull, 0x1c001e3cull, "spm_vde_pwr", true },
			{ 0x1c001e64ull, 0x1c001e74ull, "spm_mm_pwr", true },
			{ 0x1c001f08ull, 0x1c001f0cull, "spm_f08", true },
			{ 0x1c001f34ull, 0x1c001f3cull, "spm_pwr_sta", true },
			{ 0x10000030ull, 0x10000034ull, "topckgen_cfg2", true },
			{ 0x1e800100ull, 0x1e800104ull, "mminfra_cg0", true },
			/* Sol R17-4 guarded RO normal bank0 MDP IOMMU (0x1e810000) single-reg candidates only (NO bank1..4, NO DISP 0x1e802000). */
			{ 0x1e810000ull, 0x1e810004ull, "mdp_mmu_pt", true },
			{ 0x1e810048ull, 0x1e81004cull, "mdp_mmu_misc", true },
			{ 0x1e810050ull, 0x1e810058ull, "mdp_mmu_dcm", true },
			{ 0x1e810110ull, 0x1e810118ull, "mdp_mmu_ctrl", true },
			{ 0x1e810120ull, 0x1e810128ull, "mdp_mmu_int", true },
			{ 0x1e81012cull, 0x1e810130ull, "mdp_mmu_cpe", true },
			/* SMI_DISP_COMM (0x1e801000) & SMI_MDP_COMM (0x1e80f000) */
			{ 0x1e801100ull, 0x1e801124ull, "smi_disp_l1", true },
			{ 0x1e801220ull, 0x1e801224ull, "smi_disp_bus", true },
			{ 0x1e801234ull, 0x1e801240ull, "smi_disp_th", true },
			{ 0x1e801300ull, 0x1e801304ull, "smi_disp_dcm", true },
			{ 0x1e801400ull, 0x1e801448ull, "smi_disp_dbg", true },
			{ 0x1e80f100ull, 0x1e80f124ull, "smi_mdp_l1", true },
			{ 0x1e80f220ull, 0x1e80f224ull, "smi_mdp_bus", true },
			{ 0x1e80f234ull, 0x1e80f240ull, "smi_mdp_th", true },
			{ 0x1e80f300ull, 0x1e80f304ull, "smi_mdp_dcm", true },
			{ 0x1e80f400ull, 0x1e80f448ull, "smi_mdp_dbg", true },
			/* SMI_SUB_COMM0 (0x14023000) & SMI_SUB_COMM1 (0x14423000) */
			{ 0x14023100ull, 0x14023124ull, "smi_sub0_l1", true },
			{ 0x14023220ull, 0x14023224ull, "smi_sub0_bus", true },
			{ 0x14023244ull, 0x14023248ull, "smi_sub0_pu", true },
			{ 0x14023300ull, 0x14023304ull, "smi_sub0_dcm", true },
			{ 0x14023444ull, 0x14023448ull, "smi_sub0_dum", true },
			{ 0x14423100ull, 0x14423124ull, "smi_sub1_l1", true },
			{ 0x14423220ull, 0x14423224ull, "smi_sub1_bus", true },
			{ 0x14423244ull, 0x14423248ull, "smi_sub1_pu", true },
			{ 0x14423300ull, 0x14423304ull, "smi_sub1_dcm", true },
			{ 0x14423444ull, 0x14423448ull, "smi_sub1_dum", true },
			/* SMI_LARB0 (0x14021000) & SMI_LARB20 (0x14421000) non-NON_SEC_CON QoS + Sol R16-6 RO debug regs only */
			{ 0x14021000ull, 0x14021004ull, "larb0_stat", true },
			{ 0x14021024ull, 0x14021028ull, "larb0_thrt", true },
			{ 0x14021040ull, 0x14021044ull, "larb0_flag", true },
			{ 0x14021060ull, 0x14021064ull, "larb0_ostd", true },
			{ 0x14021070ull, 0x14021078ull, "larb0_ultra", true },
			{ 0x140210b0ull, 0x140210b8ull, "larb0_dbg", true },
			{ 0x140210c8ull, 0x140210d0ull, "larb0_ong", true },
			{ 0x1402121cull, 0x14021228ull, "larb0_p79", true },
			{ 0x1402129cull, 0x140212a8ull, "larb0_omon", true },
			{ 0x14021524ull, 0x14021528ull, "larb0_thrt2", true },
			{ 0x14421000ull, 0x14421004ull, "larb20_stat", true },
			{ 0x14421024ull, 0x14421028ull, "larb20_thrt", true },
			{ 0x14421040ull, 0x14421044ull, "larb20_flag", true },
			{ 0x14421060ull, 0x14421064ull, "larb20_ostd", true },
			{ 0x14421070ull, 0x14421078ull, "larb20_ultra", true },
			{ 0x144210b0ull, 0x144210b8ull, "larb20_dbg", true },
			{ 0x144210c8ull, 0x144210d0ull, "larb20_ong", true },
			{ 0x1442121cull, 0x14421228ull, "larb20_p79", true },
			{ 0x1442129cull, 0x144212a8ull, "larb20_omon", true },
			{ 0x14421524ull, 0x14421528ull, "larb20_thrt2", true },
			/* Exact single-word read-only DVFSRC whitelist per Sol R16 audit (no 4 KiB sweep). */
			{ 0x1c00f000ull, 0x1c00f004ull, "dvfsrc_basic", true },
			{ 0x1c00f018ull, 0x1c00f01cull, "dvfsrc_sw_req", true },
			{ 0x1c00f080ull, 0x1c00f084ull, "dvfsrc_vcore_req", true },
			{ 0x1c00f1e8ull, 0x1c00f1ecull, "dvfsrc_sw_bw", true },
			{ 0x1c00f1f4ull, 0x1c00f1f8ull, "dvfsrc_sw_peak", true },
			{ 0x1c00f20cull, 0x1c00f210ull, "dvfsrc_sw_hrt", true },
			{ 0x1c00f5dcull, 0x1c00f5e4ull, "dvfsrc_force", true },
			{ 0x1c00f5ecull, 0x1c00f5f4ull, "dvfsrc_lvl", true },
		};
		bool powered = false;
		bool read_only = false;

		if (r.mmio.addr == 0ull || (r.mmio.addr & 3ull) != 0ull ||
		    r.mmio.addr > 0xffffffffull || r.mmio.write > 1u) {
			return kIOReturnBadArgument;
		}
		for (size_t i = 0; i < sizeof(kPowered) / sizeof(kPowered[0]); i++) {
			if (r.mmio.addr >= kPowered[i].lo && r.mmio.addr < kPowered[i].hi) {
				powered = true;
				read_only = kPowered[i].ro;
				break;
			}
		}
		if (!powered) {
			return kIOReturnUnsupported;
		}
		if (r.mmio.write != 0u && read_only) {
			return kIOReturnNotWritable;
		}
		/*
		 * ml_io_map takes a page-aligned physical address and maps one page, and
		 * the caller reaches into it with the offset inside that page. Passing a
		 * register address straight in -- 0x14004f40 for OVL4's layer zero --
		 * maps from 0x14004000 but then adds 0xf40 to a window that already
		 * starts there, so the read lands at 0x14005e80, past the mapping. That
		 * faulted, which is why the first attempt read nothing and stopped.
		 */
		const uint64_t page = r.mmio.addr & ~(uint64_t)(PAGE_SIZE - 1);
		const uint64_t within = r.mmio.addr - page;
		/*
		 * ml_io_map() allocates from io_submap with KMA_PERMANENT, so pairing it with
		 * ml_io_unmap() -> kmem_free(kernel_map, ...) panics immediately. Use
		 * ml_io_map_unmappable(..., VM_WIMG_IO) so the temporary mapping lives in kernel_map.
		 */
		vm_offset_t window = ml_io_map_unmappable((vm_offset_t)page, PAGE_SIZE, VM_WIMG_IO);

		if (window == 0) {
			return kIOReturnNoMemory;
		}
		volatile uint32_t *reg = (volatile uint32_t *)(window + within);

		if (r.mmio.write != 0u) {
			*reg = r.mmio.value;
			__builtin_arm_dsb(0xf);
		}
		r.mmio.value = *reg;
		ml_io_unmap(window, PAGE_SIZE);
		goto out;
	}
	case kHakiosShow: {
		uint64_t bytes = (uint64_t)r.show.rowBytes * r.show.height;
		uint8_t *pixels = NULL;
		if (r.show.width == 0u || r.show.width > 4096u ||
		    r.show.height == 0u || r.show.height > 4096u ||
		    r.show.rowBytes < 4u * r.show.width ||
		    bytes > (64ull << 20) ||
		    (pixels = (uint8_t *)IOMallocData(bytes)) == NULL) {
			return kIOReturnBadArgument;
		}
		if (copyin((user_addr_t)r.show.pixels, pixels, bytes) != 0) {
			ret = kIOReturnVMError;
		} else {
			MiniIOMobileFramebufferShow(pixels, r.show.width, r.show.height,
			    r.show.rowBytes);
		}
		IOFreeData(pixels, bytes);
		goto out;
	}
	default:
		break;
	}

	IOLockLock(gPanthorLock);
	if (__atomic_load_n(&fClosing, __ATOMIC_ACQUIRE)) { IOLockUnlock(gPanthorLock); ret = kIOReturnNotOpen; goto out; }
	switch (selector) {
	case kPanthorVmCreate:
		ret = vmCreate(&r.vm_create);
		break;
	case kPanthorVmDestroy:
		ret = vmDestroy(&r.vm_destroy);
		break;
	case kPanthorVmGetState:
		ret = vmGetState(&r.vm_state);
		break;
	case kPanthorBoCreate:
		ret = boCreate(&r.bo_create);
		break;
	case kPanthorBoMmapOffset:
		ret = boMmapOffset(&r.bo_mmap);
		break;
	case kPanthorGroupCreate:
		ret = groupCreate(&r.group_create);
		break;
	case kPanthorGroupDestroy:
		ret = groupDestroy(&r.group_destroy);
		break;
	case kPanthorGroupGetState:
		ret = groupGetState(&r.group_state);
		break;
	case kPanthorTilerHeapCreate:
		ret = tilerHeapCreate(&r.heap_create);
		break;
	case kPanthorTilerHeapDestroy:
		ret = tilerHeapDestroy(&r.heap_destroy);
		break;
	case kPanthorBoSetLabel:
		if (r.bo_label.pad != 0u) {
			ret = kIOReturnBadArgument;
		} else if (bo(r.bo_label.handle) == NULL) {
			ret = kIOReturnNotFound;
		}
		break;
	case kPanthorSetUserMmioOffset:
		if (r.mmio_off.offset != DRM_PANTHOR_USER_MMIO_OFFSET_32BIT &&
		    r.mmio_off.offset != DRM_PANTHOR_USER_MMIO_OFFSET_64BIT) {
			ret = kIOReturnBadArgument;
		} else {
			fUserMmioOffset = r.mmio_off.offset;
		}
		break;
	case kPanthorBoQueryInfo:
		ret = boQueryInfo(&r.bo_info);
		break;
	case kDrmSyncobjCreate:
		ret = syncobjCreate(&r.sync_create);
		break;
	case kDrmSyncobjDestroy:
		ret = syncobjDestroy(&r.sync_destroy);
		break;
	case kDrmSyncobjHandleToFd:
		ret = syncobjHandleToFd(&r.sync_fd);
		break;
	case kDrmSyncobjFdToHandle:
		ret = syncobjFdToHandle(&r.sync_fd);
		break;
	case kDrmSyncobjReset:
		ret = syncobjResetOrSignal(&r.sync_arr, false);
		break;
	case kDrmSyncobjSignal:
		ret = syncobjResetOrSignal(&r.sync_arr, true);
		break;
	case kDrmSyncobjQuery:
		ret = syncobjQueryOrTimelineSignal(&r.sync_tarr, false);
		break;
	case kDrmSyncobjTimelineSignal:
		ret = syncobjQueryOrTimelineSignal(&r.sync_tarr, true);
		break;
	case kDrmSyncobjTransfer:
		ret = syncobjTransfer(&r.sync_xfer);
		break;
	default:
		IOLog("HakiosGPU: unsupported selector %#x (%zu bytes)\n", selector, size);
		ret = kIOReturnUnsupported;
		break;
	}
	IOLockUnlock(gPanthorLock);

out:
	if (args->structureOutput != NULL && args->structureOutputSize >= size) {
		memcpy(args->structureOutput, &r, size);
		args->structureOutputSize = (uint32_t)size;
	}
	return ret;
}
