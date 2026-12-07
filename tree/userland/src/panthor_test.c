/*
 * panthor_test: standalone M3 hardware acceptance test for HakiosGPU (Mali-G610 MC6 Panthor UAPI).
 *
 * Exercises the full Mesa 25.0.7 panthor_kmod UAPI surface end-to-end without Mesa or backboardd:
 *   - IOServiceNameMatching("HakiosGPU") + IOServiceOpen
 *   - DEV_QUERY (GPU_INFO, CSIF_INFO, TIMESTAMP_INFO, GROUP_PRIORITIES_INFO, MMU_INFO)
 *   - LATEST_FLUSH_ID read-only page mapping (type 0x7fff0000, initial value >= 1)
 *   - 10 full create/destroy rounds of:
 *       VM_CREATE -> BO_CREATE -> BO_MMAP_OFFSET + IOConnectMapMemory64 ->
 *       VM_BIND (sync + ASYNC with timeline syncobj + WAIT_AVAILABLE) ->
 *       TILER_HEAP_CREATE -> GROUP_CREATE -> SYNCOBJ_CREATE ->
 *       GROUP_SUBMIT (indirect CALL executing both CEU STORE_STATE/SYNC_ADD64 0xdeadbeef
 *       and 16-thread Valhall v10 RUN_COMPUTE shader on 6 cores) ->
 *       SYNCOBJ_TRANSFER + ExportSyncFile/ImportSyncFile + SYNCOBJ_TIMELINE_WAIT ->
 *       CPU readback verification + GROUP_GET_STATE + VM_GET_STATE ->
 *       TILER_HEAP_DESTROY + GROUP_DESTROY + VM_BIND(UNMAP) + GEM_CLOSE + VM_DESTROY.
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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
	kPanthorBoQueryInfo             = 0x50,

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

#define DRM_PANTHOR_DEV_QUERY_GPU_INFO          0u
#define DRM_PANTHOR_DEV_QUERY_CSIF_INFO         1u
#define DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO    2u
#define DRM_PANTHOR_DEV_QUERY_PRIORITIES_INFO   3u
#define DRM_PANTHOR_DEV_QUERY_MMU_INFO          4u

#define DRM_PANTHOR_VM_BIND_ASYNC               (1u << 0)
#define DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC       (1u << 1)
#define DRM_PANTHOR_VM_BIND_OP_TYPE_MAP         (0u << 28)
#define DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP       (1u << 28)

#define DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ          0u
#define DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ 1u
#define DRM_PANTHOR_SYNC_OP_SIGNAL                       (1u << 31)

#define DRM_SYNCOBJ_HANDLE_TO_FD_EXPORT_SYNC    (1u << 0)
#define DRM_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNC    (1u << 0)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL         (1u << 0)
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE   (1u << 2)

struct drm_gem_close {
	uint32_t handle;
	uint32_t pad;
};

struct drm_panthor_obj_array {
	uint32_t stride;
	uint32_t count;
	uint64_t array;
};

#define PANTHOR_OBJ_ARRAY(cnt, ptr) \
	{ .stride = (uint32_t)sizeof((ptr)[0]), .count = (cnt), .array = (uint64_t)(uintptr_t)(ptr) }

struct drm_panthor_sync_op {
	uint32_t flags;
	uint32_t handle;
	uint64_t timeline_value;
};

struct drm_panthor_gpu_info {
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

struct drm_panthor_csif_info {
	uint32_t csg_slot_count;
	uint32_t cs_slot_count;
	uint32_t cs_reg_count;
	uint32_t scoreboard_slot_count;
	uint32_t unpreserved_cs_reg_count;
	uint32_t pad;
};

struct drm_panthor_timestamp_info {
	uint64_t timestamp_frequency;
	uint64_t current_timestamp;
	uint64_t timestamp_offset;
	uint32_t flags;
	uint32_t duration_nsec;
	uint64_t cycle_count;
	uint64_t cpu_timestamp_sec;
	uint64_t cpu_timestamp_nsec;
};

struct drm_panthor_group_priorities_info {
	uint8_t allowed_mask;
	uint8_t pad[3];
};

struct drm_panthor_mmu_info {
	uint64_t page_size_bitmap;
};

struct drm_panthor_dev_query {
	uint32_t type;
	uint32_t size;
	uint64_t pointer;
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

struct drm_panthor_bo_query_info {
	uint32_t handle;
	uint32_t extra_flags;
	uint32_t create_flags;
	uint32_t pad;
};

struct drm_panthor_queue_create {
	uint8_t priority;
	uint8_t pad[3];
	uint32_t ringbuf_size;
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

static kern_return_t
uapi_call(io_connect_t conn, uint32_t selector, void *arg, size_t size)
{
	size_t out_size = size;
	return IOConnectCallStructMethod(conn, selector, arg, size, arg, &out_size);
}

static int64_t
abs_timeout_ns(uint64_t rel_ns)
{
	mach_timebase_info_data_t tb = { 0, 0 };
	mach_timebase_info(&tb);
	uint64_t now_ns = (mach_absolute_time() * tb.numer) / (tb.denom ? tb.denom : 1u);
	return (int64_t)(now_ns + rel_ns);
}

static uint32_t
popcount64(uint64_t v)
{
	return (uint32_t)__builtin_popcountll(v);
}

#define CHECK_KR(expr, what) do { \
	kern_return_t _kr = (expr); \
	if (_kr != KERN_SUCCESS) { \
		printf("panthor_test: FAIL: %s returned %#x\n", (what), _kr); \
		return 1; \
	} \
} while (0)

int
main(int argc, char **argv)
{
	int rounds = 10;
	if (argc > 1) {
		int parsed = atoi(argv[1]);
		if (parsed > 0 && parsed <= 100) {
			rounds = parsed;
		}
	}

	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("panthor_test: waiting for HakiosGPU service (rounds=%d)...\n", rounds);

	io_service_t service = IO_OBJECT_NULL;
	for (int attempt = 0; attempt < 80; attempt++) {
		service = IOServiceGetMatchingService(0, IOServiceNameMatching("HakiosGPU"));
		if (service != IO_OBJECT_NULL) {
			break;
		}
		usleep(100 * 1000);
	}
	if (service == IO_OBJECT_NULL) {
		printf("panthor_test: FAIL: HakiosGPU service not found (is mali_gpu=1 set?)\n");
		return 1;
	}

	io_connect_t conn = IO_OBJECT_NULL;
	kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &conn);
	IOObjectRelease(service);
	CHECK_KR(kr, "IOServiceOpen(HakiosGPU)");

	/* 1. Device queries */
	struct drm_panthor_gpu_info gpu_info;
	struct drm_panthor_csif_info csif_info;
	struct drm_panthor_timestamp_info ts_info;
	struct drm_panthor_group_priorities_info prio_info;
	struct drm_panthor_mmu_info mmu_info;

	memset(&gpu_info, 0, sizeof(gpu_info));
	struct drm_panthor_dev_query dq = {
		.type = DRM_PANTHOR_DEV_QUERY_GPU_INFO,
		.size = 0,
		.pointer = 0,
	};
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(GPU_INFO size)");
	if (dq.size != sizeof(gpu_info)) {
		printf("panthor_test: FAIL: GPU_INFO size %u != %zu\n", dq.size, sizeof(gpu_info));
		return 1;
	}
	dq.pointer = (uint64_t)(uintptr_t)&gpu_info;
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(GPU_INFO)");

	memset(&csif_info, 0, sizeof(csif_info));
	dq.type = DRM_PANTHOR_DEV_QUERY_CSIF_INFO;
	dq.size = sizeof(csif_info);
	dq.pointer = (uint64_t)(uintptr_t)&csif_info;
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(CSIF_INFO)");

	memset(&ts_info, 0, sizeof(ts_info));
	ts_info.flags = (1u << 0) | (1u << 1) | (1u << 5) | (1u << 6);
	dq.type = DRM_PANTHOR_DEV_QUERY_TIMESTAMP_INFO;
	dq.size = sizeof(ts_info);
	dq.pointer = (uint64_t)(uintptr_t)&ts_info;
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(TIMESTAMP_INFO)");

	memset(&prio_info, 0, sizeof(prio_info));
	dq.type = DRM_PANTHOR_DEV_QUERY_PRIORITIES_INFO;
	dq.size = sizeof(prio_info);
	dq.pointer = (uint64_t)(uintptr_t)&prio_info;
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(PRIORITIES_INFO)");

	memset(&mmu_info, 0, sizeof(mmu_info));
	dq.type = DRM_PANTHOR_DEV_QUERY_MMU_INFO;
	dq.size = sizeof(mmu_info);
	dq.pointer = (uint64_t)(uintptr_t)&mmu_info;
	CHECK_KR(uapi_call(conn, kPanthorDevQuery, &dq, sizeof(dq)), "DEV_QUERY(MMU_INFO)");

	printf("panthor_test: gpu_id=%#x csf_id=%#x shader_present=%#" PRIx64
	    " tiler_present=%#" PRIx64 " as_present=%#x mmu=%#x\n",
	    gpu_info.gpu_id, gpu_info.csf_id, gpu_info.shader_present,
	    gpu_info.tiler_present, gpu_info.as_present, gpu_info.mmu_features);
	printf("panthor_test: csif csg=%u cs=%u regs=%u sb=%u unpreserved=%u | ts_freq=%" PRIu64 "\n",
	    csif_info.csg_slot_count, csif_info.cs_slot_count, csif_info.cs_reg_count,
	    csif_info.scoreboard_slot_count, csif_info.unpreserved_cs_reg_count,
	    ts_info.timestamp_frequency);

	if (gpu_info.gpu_id != 0xa8670004u || gpu_info.shader_present == 0ull ||
	    csif_info.cs_reg_count < 8u || mmu_info.page_size_bitmap != 0x1000ull) {
		printf("panthor_test: FAIL: unexpected device query values\n");
		return 1;
	}

	/* 2. Map LATEST_FLUSH_ID read-only page */
	mach_vm_address_t flush_addr = 0;
	mach_vm_size_t flush_size = 0;
	CHECK_KR(IOConnectMapMemory64(conn, kHakiosFlushIdMemoryType, mach_task_self(),
	    &flush_addr, &flush_size, kIOMapAnywhere), "MapMemory(LATEST_FLUSH_ID)");
	volatile const uint32_t *flush_ptr = (volatile const uint32_t *)(uintptr_t)flush_addr;
	uint32_t flush0 = *flush_ptr;
	printf("panthor_test: LATEST_FLUSH_ID mapped at %#llx (%llu B), initial=%u\n",
	    (unsigned long long)flush_addr, (unsigned long long)flush_size, flush0);
	if (flush0 == 0u) {
		printf("panthor_test: FAIL: LATEST_FLUSH_ID must never be 0\n");
		return 1;
	}

	uint64_t final_seq = 0;
	uint32_t final_wrote = 0;

	/* 3. Multi-round lifecycle + GPU CS + Valhall v10 compute shader execution */
	for (int r = 0; r < rounds; r++) {
		struct drm_panthor_vm_create vmc = { .flags = 0, .id = 0, .user_va_range = 0 };
		CHECK_KR(uapi_call(conn, kPanthorVmCreate, &vmc, sizeof(vmc)), "VM_CREATE");
		if (vmc.id == 0u || vmc.user_va_range < (1ull << 36)) {
			printf("panthor_test: FAIL: invalid VM id=%u range=%#" PRIx64 "\n",
			    vmc.id, vmc.user_va_range);
			return 1;
		}

		struct drm_panthor_bo_create cs_bo = {
			.size = 16384,
			.flags = 0,
			.exclusive_vm_id = vmc.id,
		};
		struct drm_panthor_bo_create out_bo = {
			.size = 16384,
			.flags = 0,
			.exclusive_vm_id = 0,
		};
		CHECK_KR(uapi_call(conn, kPanthorBoCreate, &cs_bo, sizeof(cs_bo)), "BO_CREATE(cs)");
		CHECK_KR(uapi_call(conn, kPanthorBoCreate, &out_bo, sizeof(out_bo)), "BO_CREATE(out)");

		struct drm_panthor_bo_query_info qinfo = { .handle = cs_bo.handle };
		CHECK_KR(uapi_call(conn, kPanthorBoQueryInfo, &qinfo, sizeof(qinfo)), "BO_QUERY_INFO");

		struct drm_panthor_bo_mmap_offset cs_off = { .handle = cs_bo.handle };
		struct drm_panthor_bo_mmap_offset out_off = { .handle = out_bo.handle };
		CHECK_KR(uapi_call(conn, kPanthorBoMmapOffset, &cs_off, sizeof(cs_off)),
		    "BO_MMAP_OFFSET(cs)");
		CHECK_KR(uapi_call(conn, kPanthorBoMmapOffset, &out_off, sizeof(out_off)),
		    "BO_MMAP_OFFSET(out)");
		if (cs_off.offset < 0x100000ull || out_off.offset < 0x100000ull ||
		    cs_off.offset == out_off.offset) {
			printf("panthor_test: FAIL: bad mmap offsets %#" PRIx64 " / %#" PRIx64 "\n",
			    cs_off.offset, out_off.offset);
			return 1;
		}

		mach_vm_address_t cs_map = 0, out_map = 0;
		mach_vm_size_t cs_msz = 0, out_msz = 0;
		uint32_t cs_mtype = (r & 1) ? (uint32_t)cs_off.offset : cs_bo.handle;
		uint32_t out_mtype = (r & 1) ? (uint32_t)out_off.offset : out_bo.handle;
		CHECK_KR(IOConnectMapMemory64(conn, cs_mtype, mach_task_self(),
		    &cs_map, &cs_msz, kIOMapAnywhere), "MapMemory(cs_bo)");
		CHECK_KR(IOConnectMapMemory64(conn, out_mtype, mach_task_self(),
		    &out_map, &out_msz, kIOMapAnywhere), "MapMemory(out_bo)");

		/* Create syncobjs for VM_BIND(ASYNC), GROUP_SUBMIT, and TRANSFER/SyncFile */
		struct drm_syncobj_create vm_so = { 0, 0 }, job_so = { 0, 0 }, xfer_so = { 0, 0 };
		CHECK_KR(uapi_call(conn, kDrmSyncobjCreate, &vm_so, sizeof(vm_so)), "SYNCOBJ_CREATE(vm)");
		CHECK_KR(uapi_call(conn, kDrmSyncobjCreate, &job_so, sizeof(job_so)), "SYNCOBJ_CREATE(job)");
		CHECK_KR(uapi_call(conn, kDrmSyncobjCreate, &xfer_so, sizeof(xfer_so)), "SYNCOBJ_CREATE(xfer)");

		uint64_t cs_va = 0x100000000ull + (uint64_t)r * 0x100000ull;
		uint64_t out_va = cs_va + 0x20000ull;

		/* Synchronous VM_BIND for cs_bo (executable for embedded Valhall shader) */
		struct drm_panthor_vm_bind_op bind_cs = {
			.flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP,
			.bo_handle = cs_bo.handle,
			.bo_offset = 0,
			.va = cs_va,
			.size = cs_bo.size,
		};
		struct drm_panthor_vm_bind vmb_sync = {
			.vm_id = vmc.id,
			.flags = 0,
			.ops = PANTHOR_OBJ_ARRAY(1, &bind_cs),
		};
		CHECK_KR(uapi_call(conn, kPanthorVmBind, &vmb_sync, sizeof(vmb_sync)), "VM_BIND(sync)");

		/* Asynchronous VM_BIND for out_bo + WAIT_AVAILABLE check (Mesa panthor_kmod pattern) */
		struct drm_panthor_sync_op vm_sig = {
			.flags = DRM_PANTHOR_SYNC_OP_SIGNAL | DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ,
			.handle = vm_so.handle,
			.timeline_value = 1ull,
		};
		struct drm_panthor_vm_bind_op bind_out = {
			.flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP | DRM_PANTHOR_VM_BIND_OP_MAP_NOEXEC,
			.bo_handle = out_bo.handle,
			.bo_offset = 0,
			.va = out_va,
			.size = out_bo.size,
			.syncs = PANTHOR_OBJ_ARRAY(1, &vm_sig),
		};
		struct drm_panthor_vm_bind vmb_async = {
			.vm_id = vmc.id,
			.flags = DRM_PANTHOR_VM_BIND_ASYNC,
			.ops = PANTHOR_OBJ_ARRAY(1, &bind_out),
		};
		CHECK_KR(uapi_call(conn, kPanthorVmBind, &vmb_async, sizeof(vmb_async)), "VM_BIND(async)");

		uint64_t vm_pt = 1ull;
		struct drm_syncobj_timeline_wait vm_tw = {
			.handles = (uint64_t)(uintptr_t)&vm_so.handle,
			.points = (uint64_t)(uintptr_t)&vm_pt,
			.timeout_nsec = 0,
			.count_handles = 1,
			.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjTimelineWait, &vm_tw, sizeof(vm_tw)),
		    "SYNCOBJ_TIMELINE_WAIT(vm WAIT_AVAILABLE)");

		/* TILER_HEAP_CREATE */
		struct drm_panthor_tiler_heap_create heapc = {
			.vm_id = vmc.id,
			.initial_chunk_count = 2,
			.chunk_size = 131072,
			.max_chunks = 8,
			.target_in_flight = 4,
		};
		CHECK_KR(uapi_call(conn, kPanthorTilerHeapCreate, &heapc, sizeof(heapc)),
		    "TILER_HEAP_CREATE");
		if (heapc.tiler_heap_ctx_gpu_va < vmc.user_va_range ||
		    heapc.first_heap_chunk_gpu_va < vmc.user_va_range) {
			printf("panthor_test: FAIL: heap VAs not in kernel auto-VA range\n");
			return 1;
		}

		/* GROUP_CREATE */
		struct drm_panthor_queue_create qspec = {
			.priority = 1,
			.ringbuf_size = 4096,
		};
		struct drm_panthor_group_create grpc = {
			.queues = PANTHOR_OBJ_ARRAY(1, &qspec),
			.max_compute_cores = (uint8_t)popcount64(gpu_info.shader_present),
			.max_fragment_cores = (uint8_t)popcount64(gpu_info.shader_present),
			.max_tiler_cores = (uint8_t)popcount64(gpu_info.tiler_present),
			.priority = 1,
			.compute_core_mask = gpu_info.shader_present,
			.fragment_core_mask = gpu_info.shader_present,
			.tiler_core_mask = gpu_info.tiler_present,
			.vm_id = vmc.id,
		};
		CHECK_KR(uapi_call(conn, kPanthorGroupCreate, &grpc, sizeof(grpc)), "GROUP_CREATE");

		/* Build user command stream + Valhall v10 compute shader in cs_bo / out_bo */
		uint8_t *cs_cpu = (uint8_t *)(uintptr_t)cs_map;
		uint8_t *out_cpu = (uint8_t *)(uintptr_t)out_map;
		memset(cs_cpu, 0, 4096);
		memset(out_cpu, 0, 4096);

		volatile uint64_t *ceu_magic = (volatile uint64_t *)(out_cpu + 0x00);
		volatile uint64_t *ceu_cycles = (volatile uint64_t *)(out_cpu + 0x40);
		volatile uint32_t *comp_out = (volatile uint32_t *)(out_cpu + 0x200);
		for (unsigned t = 0; t < 16u; t++) {
			comp_out[t] = 0x55555555u;
		}

		/* 3-instruction Valhall v10 compute shader at cs_bo + 0x400 */
		uint64_t shader_va = cs_va + 0x400ull;
		uint64_t spd_va = cs_va + 0x500ull;
		uint64_t tsd_va = cs_va + 0x540ull;
		uint64_t fau_va = cs_va + 0x580ull;
		uint64_t comp_out_va = out_va + 0x200ull;
		uint32_t round_base = 0xdead0000u + ((uint32_t)r << 8);

		uint64_t *shader_code = (uint64_t *)(cs_cpu + 0x400);
		shader_code[0] = 0x01a3c00020273c80ull; /* SHADDX.u64 r0, u0, r60.w0, shift:0x2 */
		shader_code[1] = 0x00a0c20000007c82ull; /* IADD.u32   r2, u2, ^r60              */
		shader_code[2] = 0x7861420218000040ull; /* STORE.i32.slot0.end @r2, ^r0, off:0  */

		uint32_t *spd = (uint32_t *)(cs_cpu + 0x500);
		spd[0] = 8u | (1u << 4);
		spd[1] = 1u << 12;
		spd[2] = (uint32_t)shader_va;
		spd[3] = (uint32_t)(shader_va >> 32);

		uint32_t *tsd = (uint32_t *)(cs_cpu + 0x540);
		tsd[1] = 31u;

		uint64_t *fau = (uint64_t *)(cs_cpu + 0x580);
		fau[0] = comp_out_va;
		fau[1] = (uint64_t)round_base;
		uint64_t fau_reg = (fau_va & 0xffffffffffffull) | (2ull << 56);

		uint64_t *cmds = (uint64_t *)cs_cpu;
		unsigned n = 0;
		uint64_t magic64 = (((uint64_t)(r + 1)) << 32) | 0xdeadbeefull;

		/* CEU writes GPU cycle counter + 64-bit magic (low word 0xdeadbeef) */
		cmds[n++] = (1ull << 56) | (0ull << 48) | ((out_va + 0x40ull) & 0xffffffffffffull);
		cmds[n++] = (40ull << 56) | (0ull << 40) | (1ull << 32);
		cmds[n++] = (1ull << 56) | (0ull << 48) | (out_va & 0xffffffffffffull);
		cmds[n++] = (1ull << 56) | (2ull << 48) | (magic64 & 0xffffffffffffull);
		cmds[n++] = (51ull << 56) | (0ull << 48) | (0ull << 40) | (2ull << 32) | 1ull;

		/* Dispatch 16-thread Valhall v10 compute shader across shader cores */
		cmds[n++] = (34ull << 56) | 1ull;                                       /* REQ_RESOURCE compute */
		cmds[n++] = (23ull << 56) | (2ull << 0) | (0ull << 4);                  /* SET_SB_ENTRY 2, 0    */
		cmds[n++] = (1ull << 56) | (0ull << 48) | 0ull;                         /* SRT = 0              */
		cmds[n++] = (2ull << 56) | (8ull << 48) | (fau_reg & 0xffffffffull);
		cmds[n++] = (2ull << 56) | (9ull << 48) | (fau_reg >> 32);
		cmds[n++] = (1ull << 56) | (16ull << 48) | (spd_va & 0xffffffffffffull);
		cmds[n++] = (1ull << 56) | (24ull << 48) | (tsd_va & 0xffffffffffffull);
		cmds[n++] = (2ull << 56) | (32ull << 48) | 0ull;
		cmds[n++] = (2ull << 56) | (33ull << 48) | (3ull | (1ull << 31));       /* wg (4,1,1) */
		cmds[n++] = (2ull << 56) | (34ull << 48) | 0ull;
		cmds[n++] = (2ull << 56) | (35ull << 48) | 0ull;
		cmds[n++] = (2ull << 56) | (36ull << 48) | 0ull;
		cmds[n++] = (2ull << 56) | (37ull << 48) | 4ull;                        /* 4 workgroups */
		cmds[n++] = (2ull << 56) | (38ull << 48) | 1ull;
		cmds[n++] = (2ull << 56) | (39ull << 48) | 1ull;
		cmds[n++] = (4ull << 56) | 4ull;                                        /* RUN_COMPUTE */
		cmds[n++] = (3ull << 56) | (0xffull << 16);                             /* WAIT all sb */
		__asm__ volatile ("dsb sy" ::: "memory");

		uint32_t flush_before_submit = *flush_ptr;
		uint64_t job_pt = (uint64_t)(r + 1);
		struct drm_panthor_sync_op submit_syncs[2] = {
			{
				.flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ,
				.handle = vm_so.handle,
				.timeline_value = 1ull,
			},
			{
				.flags = DRM_PANTHOR_SYNC_OP_SIGNAL |
				    DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ,
				.handle = job_so.handle,
				.timeline_value = job_pt,
			},
		};
		struct drm_panthor_queue_submit qsub = {
			.queue_index = 0,
			.stream_size = n * (uint32_t)sizeof(uint64_t),
			.stream_addr = cs_va,
			.latest_flush = flush_before_submit,
			.syncs = PANTHOR_OBJ_ARRAY(2, submit_syncs),
		};
		struct drm_panthor_group_submit gsub = {
			.group_handle = grpc.group_handle,
			.queue_submits = PANTHOR_OBJ_ARRAY(1, &qsub),
		};
		CHECK_KR(uapi_call(conn, kPanthorGroupSubmit, &gsub, sizeof(gsub)), "GROUP_SUBMIT");

		/* Transfer timeline point to xfer_so (Mesa panthor_kmod.c:609 pattern) and wait */
		uint64_t xfer_pt = 100ull + (uint64_t)r;
		struct drm_syncobj_transfer xfer = {
			.src_handle = job_so.handle,
			.dst_handle = xfer_so.handle,
			.src_point = job_pt,
			.dst_point = xfer_pt,
			.flags = 0,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjTransfer, &xfer, sizeof(xfer)), "SYNCOBJ_TRANSFER");

		struct drm_syncobj_timeline_wait twait = {
			.handles = (uint64_t)(uintptr_t)&xfer_so.handle,
			.points = (uint64_t)(uintptr_t)&xfer_pt,
			.timeout_nsec = abs_timeout_ns(3000000000ull),
			.count_handles = 1,
			.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjTimelineWait, &twait, sizeof(twait)),
		    "SYNCOBJ_TIMELINE_WAIT(job)");

		/* Also verify ExportSyncFile + ImportSyncFile + SYNCOBJ_QUERY */
		uint64_t queried_pt = 0;
		struct drm_syncobj_timeline_array qarr = {
			.handles = (uint64_t)(uintptr_t)&xfer_so.handle,
			.points = (uint64_t)(uintptr_t)&queried_pt,
			.count_handles = 1,
			.flags = 0,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjQuery, &qarr, sizeof(qarr)), "SYNCOBJ_QUERY");
		if (queried_pt < xfer_pt) {
			printf("panthor_test: FAIL: queried_pt=%" PRIu64 " < %" PRIu64 "\n",
			    queried_pt, xfer_pt);
			return 1;
		}

		struct drm_syncobj_handle exp_sf = {
			.handle = xfer_so.handle,
			.flags = DRM_SYNCOBJ_HANDLE_TO_FD_EXPORT_SYNC,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjHandleToFd, &exp_sf, sizeof(exp_sf)),
		    "ExportSyncFile");
		struct drm_syncobj_handle imp_sf = {
			.handle = vm_so.handle,
			.flags = DRM_SYNCOBJ_FD_TO_HANDLE_IMPORT_SYNC,
			.fd = exp_sf.fd,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjFdToHandle, &imp_sf, sizeof(imp_sf)),
		    "ImportSyncFile");

		__asm__ volatile ("dsb sy" ::: "memory");
		uint64_t got_magic = *ceu_magic;
		uint64_t got_cycles = *ceu_cycles;
		unsigned matched = 0;
		for (unsigned t = 0; t < 16u; t++) {
			if (comp_out[t] == round_base + t) {
				matched++;
			}
		}
		uint32_t flush_after = *flush_ptr;

		struct drm_panthor_group_get_state gstate = { .group_handle = grpc.group_handle };
		CHECK_KR(uapi_call(conn, kPanthorGroupGetState, &gstate, sizeof(gstate)),
		    "GROUP_GET_STATE");
		struct drm_panthor_vm_get_state vstate = { .vm_id = vmc.id };
		CHECK_KR(uapi_call(conn, kPanthorVmGetState, &vstate, sizeof(vstate)),
		    "VM_GET_STATE");

		printf("panthor_test: round %d/%d: vm=%u magic=%#" PRIx64 " cycles=%#" PRIx64
		    " compute=%u/16 flush=%u->%u gstate=%#x vstate=%#x\n",
		    r + 1, rounds, vmc.id, got_magic, got_cycles, matched,
		    flush_before_submit, flush_after, gstate.state, vstate.state);

		if ((uint32_t)got_magic != 0xdeadbeefu ||
		    (uint32_t)(got_magic >> 32) != (uint32_t)(r + 1) ||
		    matched != 16u || gstate.state != 0u || vstate.state != 0u ||
		    flush_after <= flush_before_submit) {
			printf("panthor_test: FAIL at round %d (comp[0]=%#x comp[15]=%#x)\n",
			    r + 1, comp_out[0], comp_out[15]);
			return 1;
		}
		final_seq = job_pt;
		final_wrote = (uint32_t)got_magic;

		/* Clean teardown in reverse order */
		struct drm_panthor_tiler_heap_destroy heapd = { .handle = heapc.handle };
		CHECK_KR(uapi_call(conn, kPanthorTilerHeapDestroy, &heapd, sizeof(heapd)),
		    "TILER_HEAP_DESTROY");

		struct drm_panthor_group_destroy grpd = { .group_handle = grpc.group_handle };
		CHECK_KR(uapi_call(conn, kPanthorGroupDestroy, &grpd, sizeof(grpd)),
		    "GROUP_DESTROY");

		struct drm_panthor_vm_bind_op unmap_ops[2] = {
			{ .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP, .va = cs_va, .size = cs_bo.size },
			{ .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_UNMAP, .va = out_va, .size = out_bo.size },
		};
		struct drm_panthor_vm_bind vmb_unmap = {
			.vm_id = vmc.id,
			.flags = 0,
			.ops = PANTHOR_OBJ_ARRAY(2, unmap_ops),
		};
		CHECK_KR(uapi_call(conn, kPanthorVmBind, &vmb_unmap, sizeof(vmb_unmap)),
		    "VM_BIND(unmap)");

		CHECK_KR(IOConnectUnmapMemory64(conn, cs_mtype, mach_task_self(), cs_map),
		    "UnmapMemory(cs_bo)");
		CHECK_KR(IOConnectUnmapMemory64(conn, out_mtype, mach_task_self(), out_map),
		    "UnmapMemory(out_bo)");

		uint32_t rst_handles[3] = { vm_so.handle, job_so.handle, xfer_so.handle };
		struct drm_syncobj_array sreset = {
			.handles = (uint64_t)(uintptr_t)rst_handles,
			.count_handles = 3,
		};
		CHECK_KR(uapi_call(conn, kDrmSyncobjReset, &sreset, sizeof(sreset)), "SYNCOBJ_RESET");
		for (int s = 0; s < 3; s++) {
			struct drm_syncobj_destroy sd = { .handle = rst_handles[s] };
			CHECK_KR(uapi_call(conn, kDrmSyncobjDestroy, &sd, sizeof(sd)),
			    "SYNCOBJ_DESTROY");
		}

		struct drm_gem_close gc1 = { .handle = cs_bo.handle };
		struct drm_gem_close gc2 = { .handle = out_bo.handle };
		CHECK_KR(uapi_call(conn, kDrmGemClose, &gc1, sizeof(gc1)), "GEM_CLOSE(cs)");
		CHECK_KR(uapi_call(conn, kDrmGemClose, &gc2, sizeof(gc2)), "GEM_CLOSE(out)");

		struct drm_panthor_vm_destroy vmd = { .id = vmc.id };
		CHECK_KR(uapi_call(conn, kPanthorVmDestroy, &vmd, sizeof(vmd)), "VM_DESTROY");
	}

	CHECK_KR(IOConnectUnmapMemory64(conn, kHakiosFlushIdMemoryType, mach_task_self(), flush_addr),
	    "UnmapMemory(LATEST_FLUSH_ID)");
	IOServiceClose(conn);

	printf("panthor_test: PASS (gpu_id=%#x, seq=%" PRIu64 ", wrote=%#x)\n",
	    gpu_info.gpu_id, final_seq, final_wrote);
	return 0;
}
