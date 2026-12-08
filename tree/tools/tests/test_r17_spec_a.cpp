#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

/*
 * Host ASan + UBSan + TSan regression harness for Track 1 Spec A (Sol R17-3 §5).
 * Mirrors the exact data model, lock discipline, epoch/timeline transitions,
 * 4 KiB physical-page matching, GEM_CLOSE-while-VM-bound lifetime, and
 * 4x4 surface fence wait/retry/cancel/quarantine semantics implemented in:
 *   - xnu/files/iokit/Kernel/MiniIOSurface.{h,cpp}
 *   - mtk/mt6895/drivers/gpu/hakios.mali610.{c,cpp}
 */

static constexpr uint32_t kSlots = 4u;
static constexpr uint32_t kQueues = 4u;
static constexpr uint32_t kTimelinePoolSize = 64u;
static constexpr uint64_t kPageSize = 16384ull;

enum MaliTimelineState : uint32_t {
	MALI_TL_LIVE               = 0u,
	MALI_TL_STOPPED_OK         = 1u,
	MALI_TL_CANCELLED_QUIESCED = 2u,
	MALI_TL_QUARANTINED        = 3u,
};

enum MaliPollStatus : int {
	MALI_POLL_PENDING   = 0,
	MALI_POLL_COMPLETE  = 1,
	MALI_POLL_CANCELLED = 2,
	MALI_POLL_ERROR     = 3,
};

struct MaliFenceTimeline {
	std::atomic<uint32_t> refs{0};
	uint32_t hw_group{0};
	uint32_t state{MALI_TL_LIVE};
	uint64_t epoch{0};
	uint64_t submitted[kQueues]{};
	uint64_t completed[kQueues]{};
};

struct FakeGroup {
	bool active{false};
	bool quarantined{false};
	bool timedout{false};
	uint32_t fatal_queues{0};
	uint32_t queue_count{kQueues};
	MaliFenceTimeline *timeline{nullptr};
	uint64_t hw_completed[kQueues]{};
};

struct MiniSurfPending {
	MaliFenceTimeline *timeline{nullptr};
	uint64_t epoch{0};
	uint64_t target_seq{0};
};

struct FakeSurface {
	uint32_t sid{0};
	uint64_t allocSize{0};
	uint32_t offset{0};
	bool wrapped{false};
	std::vector<uint64_t> pagePAs; /* 4 KiB PAs starting at pixel offset 0 */
	std::atomic<uint32_t> holders{1};
	std::atomic<uint32_t> flushCount{0};
	uint32_t seed{1};
	MiniSurfPending pending[kSlots][kQueues]{};
	uint64_t fenceVersion{0};
	bool contentError{false};
	bool freed{false};
};

static std::mutex gMaliApiLock;
static std::mutex gPanthorLock;
static MaliFenceTimeline gTimelinePool[kTimelinePoolSize];
static uint64_t gMaliTimelineEpoch = 1ull;
static FakeGroup gGroups[kSlots];
static bool gHwLive = true;

static void tlRetain(MaliFenceTimeline *tl) {
	if (tl) tl->refs.fetch_add(1u, std::memory_order_relaxed);
}
static void tlRelease(MaliFenceTimeline *tl) {
	if (tl) {
		uint32_t prev = tl->refs.fetch_sub(1u, std::memory_order_acq_rel);
		assert(prev > 0u);
	}
}

static MaliFenceTimeline *tlAllocLocked(uint32_t hw_group) {
	if (gMaliTimelineEpoch == UINT64_MAX) return nullptr;
	for (uint32_t i = 0; i < kTimelinePoolSize; i++) {
		if (gTimelinePool[i].refs.load(std::memory_order_acquire) == 0u) {
			MaliFenceTimeline *tl = &gTimelinePool[i];
			tl->hw_group = hw_group;
			tl->state = MALI_TL_LIVE;
			tl->epoch = gMaliTimelineEpoch++;
			for (uint32_t q = 0; q < kQueues; q++) {
				tl->submitted[q] = 0;
				tl->completed[q] = 0;
			}
			tl->refs.store(1u, std::memory_order_release);
			return tl;
		}
	}
	return nullptr;
}

static void resetDriverState() {
	std::lock_guard<std::mutex> g1(gPanthorLock);
	std::lock_guard<std::mutex> g2(gMaliApiLock);
	gHwLive = true;
	gMaliTimelineEpoch = 1ull;
	for (uint32_t s = 0; s < kSlots; s++) {
		gGroups[s] = FakeGroup{};
	}
	for (uint32_t i = 0; i < kTimelinePoolSize; i++) {
		assert(gTimelinePool[i].refs.load() == 0u);
		gTimelinePool[i].hw_group = 0;
		gTimelinePool[i].state = MALI_TL_LIVE;
		gTimelinePool[i].epoch = 0;
		for (uint32_t q = 0; q < kQueues; q++) {
			gTimelinePool[i].submitted[q] = 0;
			gTimelinePool[i].completed[q] = 0;
		}
	}
}

static uint32_t groupCreate(uint32_t slot) {
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	assert(slot < kSlots && !gGroups[slot].active && !gGroups[slot].quarantined);
	FakeGroup &g = gGroups[slot];
	g = FakeGroup{};
	g.active = true;
	g.queue_count = kQueues;
	g.timeline = tlAllocLocked(slot + 1u);
	assert(g.timeline != nullptr);
	return slot + 1u;
}

static void groupAdvanceHw(uint32_t hw_group, uint32_t q, uint64_t seq) {
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	FakeGroup &g = gGroups[hw_group - 1u];
	if (seq > g.hw_completed[q]) g.hw_completed[q] = seq;
}

static int groupRelease(uint32_t hw_group, bool safe) {
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	FakeGroup &g = gGroups[hw_group - 1u];
	assert(g.active);
	MaliFenceTimeline *tl = g.timeline;
	if (tl) {
		for (uint32_t q = 0; q < kQueues; q++) {
			if (g.hw_completed[q] > tl->completed[q]) tl->completed[q] = g.hw_completed[q];
		}
	}
	if (!safe) {
		g.quarantined = true;
		if (tl) tl->state = MALI_TL_QUARANTINED;
		return -1;
	}
	if (tl) {
		bool all_done = true;
		for (uint32_t q = 0; q < kQueues; q++) {
			if (tl->completed[q] < tl->submitted[q]) { all_done = false; break; }
		}
		tl->state = (all_done && !g.timedout && g.fatal_queues == 0u)
		    ? MALI_TL_STOPPED_OK : MALI_TL_CANCELLED_QUIESCED;
		g.timeline = nullptr;
		tlRelease(tl);
	}
	g = FakeGroup{};
	return 0;
}

static int queueSubmitTl(uint32_t hw_group, uint32_t q, uint64_t *out_seq, MaliFenceTimeline **out_tl) {
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	FakeGroup &g = gGroups[hw_group - 1u];
	if (!g.active || g.quarantined || !gHwLive || q >= g.queue_count || !g.timeline) return -1;
	g.timeline->submitted[q]++;
	*out_seq = g.timeline->submitted[q];
	if (out_tl) {
		tlRetain(g.timeline);
		*out_tl = g.timeline;
	}
	return 0;
}

static int timelinePollStatus(MaliFenceTimeline *tl, uint64_t expected_epoch,
    uint32_t q, uint64_t target_seq) {
	if (!tl || expected_epoch == 0 || q >= kQueues || target_seq == 0) return MALI_POLL_ERROR;
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	if (tl->epoch != expected_epoch || tl->state == MALI_TL_QUARANTINED) return MALI_POLL_ERROR;
	if (tl->completed[q] >= target_seq) return MALI_POLL_COMPLETE;
	if (tl->state == MALI_TL_STOPPED_OK || tl->state == MALI_TL_CANCELLED_QUIESCED) {
		return MALI_POLL_CANCELLED;
	}
	FakeGroup &g = gGroups[tl->hw_group - 1u];
	if (!g.active || g.timeline != tl || g.quarantined || g.timedout || g.fatal_queues != 0u || !gHwLive) {
		return MALI_POLL_ERROR;
	}
	if (g.hw_completed[q] > tl->completed[q]) tl->completed[q] = g.hw_completed[q];
	if (tl->completed[q] >= target_seq) return MALI_POLL_COMPLETE;
	return MALI_POLL_PENDING;
}

static int timelineQueryTerminal(MaliFenceTimeline *tl, uint64_t expected_epoch,
    uint32_t q, uint64_t target_seq) {
	if (!tl || expected_epoch == 0 || q >= kQueues || target_seq == 0) return MALI_POLL_ERROR;
	std::lock_guard<std::mutex> lk(gMaliApiLock);
	if (tl->epoch != expected_epoch || tl->state == MALI_TL_QUARANTINED) return MALI_POLL_ERROR;
	if (tl->completed[q] >= target_seq) return MALI_POLL_COMPLETE;
	if (tl->state == MALI_TL_STOPPED_OK || tl->state == MALI_TL_CANCELLED_QUIESCED) {
		return MALI_POLL_CANCELLED;
	}
	return MALI_POLL_PENDING;
}

static void tagOneSurfaceLocked(FakeSurface *s, uint32_t slot, uint32_t q,
    uint64_t seq, MaliFenceTimeline *tl, std::vector<MaliFenceTimeline *> &deferred) {
	MiniSurfPending &p = s->pending[slot][q];
	if (p.timeline == tl && p.epoch == tl->epoch) {
		if (seq > p.target_seq) p.target_seq = seq;
		s->fenceVersion++;
		return;
	}
	if (p.timeline != nullptr) {
		int old_st = timelineQueryTerminal(p.timeline, p.epoch, q, p.target_seq);
		if (old_st == MALI_POLL_ERROR || old_st == MALI_POLL_PENDING) {
			s->contentError = true;
			s->fenceVersion++;
			return;
		}
		if (old_st == MALI_POLL_CANCELLED) {
			s->contentError = true;
		}
		deferred.push_back(p.timeline);
		p.timeline = nullptr;
		p.epoch = 0;
		p.target_seq = 0;
	}
	tlRetain(tl);
	p.timeline = tl;
	p.epoch = tl->epoch;
	p.target_seq = seq;
	s->fenceVersion++;
}

static void submitAndTagSurface(uint32_t hw_group, uint32_t q, FakeSurface *s,
    int injectDelayMsBeforeTag = 0) {
	MaliFenceTimeline *tl = nullptr;
	std::vector<MaliFenceTimeline *> deferred;
	{
		std::lock_guard<std::mutex> lk(gPanthorLock);
		uint64_t seq = 0;
		int err = queueSubmitTl(hw_group, q, &seq, &tl);
		assert(err == 0 && seq > 0 && tl != nullptr);
		if (injectDelayMsBeforeTag > 0) {
			std::this_thread::sleep_for(std::chrono::milliseconds(injectDelayMsBeforeTag));
		}
		tagOneSurfaceLocked(s, hw_group - 1u, q, seq, tl, deferred);
	}
	tlRelease(tl);
	for (auto *d : deferred) tlRelease(d);
}

static bool surfaceDrawn(FakeSurface *s, uint64_t timeoutMs) {
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	for (;;) {
		struct Snap {
			MaliFenceTimeline *tl;
			uint64_t epoch;
			uint64_t target_seq;
			uint32_t slot;
			uint32_t q;
			bool done;
		} snap[kSlots * kQueues];
		uint32_t snap_count = 0;
		uint64_t snap_ver = 0;
		bool content_err = false;
		{
			std::lock_guard<std::mutex> lk(gPanthorLock);
			content_err = s->contentError;
			snap_ver = s->fenceVersion;
			if (!content_err) {
				for (uint32_t sl = 0; sl < kSlots; sl++) {
					for (uint32_t q = 0; q < kQueues; q++) {
						auto &p = s->pending[sl][q];
						if (p.timeline && p.target_seq) {
							tlRetain(p.timeline);
							snap[snap_count++] = {p.timeline, p.epoch, p.target_seq, sl, q, false};
						}
					}
				}
			}
		}
		if (content_err) return false;
		if (snap_count == 0) return true;

		bool failed = false, timed_out = false;
		for (;;) {
			bool any_pending = false;
			for (uint32_t i = 0; i < snap_count; i++) {
				if (snap[i].done) continue;
				int st = timelinePollStatus(snap[i].tl, snap[i].epoch, snap[i].q, snap[i].target_seq);
				if (st == MALI_POLL_COMPLETE) snap[i].done = true;
				else if (st == MALI_POLL_PENDING) any_pending = true;
				else { failed = true; break; }
			}
			if (failed || !any_pending) break;
			if (std::chrono::steady_clock::now() >= deadline) { timed_out = true; break; }
			std::this_thread::sleep_for(std::chrono::microseconds(100));
		}

		if (failed || timed_out) {
			std::vector<MaliFenceTimeline *> drop;
			if (failed) {
				std::lock_guard<std::mutex> lk(gPanthorLock);
				s->contentError = true;
				for (uint32_t i = 0; i < snap_count; i++) {
					if (snap[i].done) {
						auto &p = s->pending[snap[i].slot][snap[i].q];
						if (p.timeline == snap[i].tl && p.epoch == snap[i].epoch &&
						    p.target_seq == snap[i].target_seq) {
							drop.push_back(p.timeline);
							p = MiniSurfPending{};
						}
					}
				}
			}
			for (auto *d : drop) tlRelease(d);
			for (uint32_t i = 0; i < snap_count; i++) tlRelease(snap[i].tl);
			return false;
		}

		std::vector<MaliFenceTimeline *> retired;
		bool stable_ok = false, retry_err = false;
		{
			std::lock_guard<std::mutex> lk(gPanthorLock);
			for (uint32_t i = 0; i < snap_count; i++) {
				auto &p = s->pending[snap[i].slot][snap[i].q];
				if (p.timeline == snap[i].tl && p.epoch == snap[i].epoch &&
				    p.target_seq == snap[i].target_seq) {
					retired.push_back(p.timeline);
					p = MiniSurfPending{};
				}
			}
			if (!s->contentError && s->fenceVersion == snap_ver) {
				s->flushCount.fetch_add(1u, std::memory_order_relaxed);
				stable_ok = true;
			}
			retry_err = s->contentError;
		}
		for (auto *r : retired) tlRelease(r);
		for (uint32_t i = 0; i < snap_count; i++) tlRelease(snap[i].tl);
		if (stable_ok) return true;
		if (retry_err || std::chrono::steady_clock::now() >= deadline) return false;
	}
}

static void surfaceFreeFences(FakeSurface *s) {
	for (uint32_t sl = 0; sl < kSlots; sl++) {
		for (uint32_t q = 0; q < kQueues; q++) {
			if (s->pending[sl][q].timeline) {
				tlRelease(s->pending[sl][q].timeline);
				s->pending[sl][q] = MiniSurfPending{};
			}
		}
	}
	s->freed = true;
}

/* ---- 4 KiB full-page unique native matcher (mirrors MiniIOSurface.cpp) ---- */
static FakeSurface *matchUniqueNative(const std::vector<FakeSurface *> &table,
    const std::vector<uint64_t> &host4kPAs, uint64_t len, int *outReason) {
	if (len == 0 || (len & 0xfffu) != 0 || host4kPAs.size() != len / 4096u) {
		*outReason = 1; /* BadArg */
		return nullptr;
	}
	FakeSurface *winner = nullptr;
	uint32_t matches = 0;
	for (FakeSurface *s : table) {
		if (!s || s->wrapped || s->offset != 0 || s->allocSize == 0) continue;
		uint64_t surfLen = (s->allocSize + kPageSize - 1) & ~(kPageSize - 1);
		if (surfLen != len || s->pagePAs.size() != host4kPAs.size()) continue;
		bool all_match = true;
		for (size_t p = 0; p < host4kPAs.size(); p++) {
			uint64_t hPa = host4kPAs[p], sPa = s->pagePAs[p];
			if (hPa == 0 || sPa == 0 || (hPa & 0xfffu) || (sPa & 0xfffu) || hPa != sPa) {
				all_match = false;
				break;
			}
		}
		if (all_match) {
			matches++;
			if (matches == 1) winner = s;
		}
	}
	if (matches == 1) { *outReason = 0; return winner; }
	*outReason = matches > 1 ? 3 : 2; /* Ambiguous vs None */
	return nullptr;
}

/* ---- Backing refcount + GEM_CLOSE while VM-bound test ---- */
struct FakeBacking {
	uint32_t refs{1};
	FakeSurface *surf{nullptr};
	bool hasCpuMap{false};
	bool released{false};
};

struct FakeVmBinding {
	FakeBacking *backing{nullptr};
};

static void testMultiGroupMultiQueueOutOfOrder() {
	resetDriverState();
	uint32_t gA = groupCreate(0);
	uint32_t gB = groupCreate(1);
	FakeSurface s{};
	s.sid = 10;

	/* Submit groupA.Q0 (slow), groupA.Q3 (slow), groupB.Q0 (fast). */
	submitAndTagSurface(gA, 0, &s);
	submitAndTagSurface(gA, 3, &s);
	submitAndTagSurface(gB, 0, &s);

	/* groupB finishes immediately -> surfaceDrawn MUST still wait for groupA.Q0 and Q3. */
	groupAdvanceHw(gB, 0, 1);
	assert(!surfaceDrawn(&s, 5));

	/* groupA.Q0 finishes -> still waiting on Q3! */
	groupAdvanceHw(gA, 0, 1);
	assert(!surfaceDrawn(&s, 5));

	/* groupA.Q3 finishes -> now completes and flushes exactly once. */
	groupAdvanceHw(gA, 3, 1);
	assert(surfaceDrawn(&s, 50));
	assert(s.flushCount.load() == 1u);

	assert(groupRelease(gA, true) == 0);
	assert(groupRelease(gB, true) == 0);
	surfaceFreeFences(&s);
	printf("[PASS] testMultiGroupMultiQueueOutOfOrder\n");
}

static void testMonotonicSeqAndLateCompletionPreservesNewerSeq() {
	resetDriverState();
	uint32_t gA = groupCreate(0);
	FakeSurface s{};
	s.sid = 11;

	/* Submit seq 1..10, then start waiter while seq 10 completes and seq 11 is submitted. */
	for (int i = 0; i < 10; i++) submitAndTagSurface(gA, 1, &s);
	assert(s.pending[0][1].target_seq == 10u);

	std::thread completer([&]() {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		/* Submit seq 11 BEFORE completing seq 10 -> version changes! */
		submitAndTagSurface(gA, 1, &s);
		groupAdvanceHw(gA, 1, 10);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		/* At this point seq 10 is done but seq 11 is NOT; waiter must retry and wait for 11! */
		groupAdvanceHw(gA, 1, 11);
	});

	assert(surfaceDrawn(&s, 500));
	completer.join();
	assert(s.pending[0][1].timeline == nullptr);
	assert(groupRelease(gA, true) == 0);
	surfaceFreeFences(&s);
	printf("[PASS] testMonotonicSeqAndLateCompletionPreservesNewerSeq\n");
}

static void testDoorbellToTagWindowSerialized() {
	resetDriverState();
	uint32_t gA = groupCreate(0);
	FakeSurface s{};
	s.sid = 12;

	std::atomic<bool> submitStarted{false};
	std::thread submitter([&]() {
		submitStarted.store(true, std::memory_order_release);
		/* Holds gPanthorLock for 25ms between doorbell and tag. */
		submitAndTagSurface(gA, 0, &s, 25);
	});

	while (!submitStarted.load(std::memory_order_acquire)) {}
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	/* Consumer snapshot MUST block behind gPanthorLock, see pending seq 1, and NOT return early true! */
	bool drawnBeforeComplete = surfaceDrawn(&s, 10);
	assert(!drawnBeforeComplete);

	submitter.join();
	groupAdvanceHw(gA, 0, 1);
	assert(surfaceDrawn(&s, 50));
	assert(groupRelease(gA, true) == 0);
	surfaceFreeFences(&s);
	printf("[PASS] testDoorbellToTagWindowSerialized\n");
}

static void testCancelledGroupAndSlotEpochReuseNeverFakesDone() {
	resetDriverState();
	uint32_t gOld = groupCreate(0);
	FakeSurface s{};
	s.sid = 13;

	/* Submit 100 jobs on old epoch, complete only 50, then terminate group cleanly -> CANCELLED_QUIESCED. */
	for (int i = 0; i < 100; i++) submitAndTagSurface(gOld, 0, &s);
	groupAdvanceHw(gOld, 0, 50);
	assert(groupRelease(gOld, true) == 0);

	/* Reuse SAME physical slot 0 with a NEW group and complete seq 200 on the new epoch! */
	uint32_t gNew = groupCreate(0);
	uint64_t newSeq = 0;
	MaliFenceTimeline *newTl = nullptr;
	for (int i = 0; i < 200; i++) {
		assert(queueSubmitTl(gNew, 0, &newSeq, &newTl) == 0);
		tlRelease(newTl);
	}
	groupAdvanceHw(gNew, 0, 200);

	/* Old surface fence (old epoch seq 100) MUST NOT be satisfied by new epoch seq 200! */
	assert(!surfaceDrawn(&s, 20));
	assert(s.contentError);
	assert(s.flushCount.load() == 0u);

	assert(groupRelease(gNew, true) == 0);
	surfaceFreeFences(&s);
	printf("[PASS] testCancelledGroupAndSlotEpochReuseNeverFakesDone\n");
}

static void testCleanExitCompletedThenSlotReuseSucceeds() {
	resetDriverState();
	uint32_t gOld = groupCreate(0);
	FakeSurface s{};
	s.sid = 14;

	submitAndTagSurface(gOld, 0, &s);
	groupAdvanceHw(gOld, 0, 1);
	/* Old group exits cleanly AFTER completing seq 1 -> STOPPED_OK with completed[0]==1. */
	assert(groupRelease(gOld, true) == 0);

	/* Reuse slot 0 with new group and tag same surface -> old_st==COMPLETE, cleanly replaced! */
	uint32_t gNew = groupCreate(0);
	submitAndTagSurface(gNew, 0, &s);
	assert(!s.contentError);
	groupAdvanceHw(gNew, 0, 1);
	assert(surfaceDrawn(&s, 50));
	assert(s.flushCount.load() == 1u);

	assert(groupRelease(gNew, true) == 0);
	surfaceFreeFences(&s);
	printf("[PASS] testCleanExitCompletedThenSlotReuseSucceeds\n");
}

static void testQuarantineAndHwNotReadyNeverFakeDone() {
	resetDriverState();
	uint32_t gQ = groupCreate(2);
	FakeSurface s{};
	s.sid = 15;

	submitAndTagSurface(gQ, 0, &s);
	/* Hardware goes not-ready -> MUST return false! */
	{
		std::lock_guard<std::mutex> lk(gMaliApiLock);
		gHwLive = false;
	}
	assert(!surfaceDrawn(&s, 20));
	assert(s.contentError);

	/* Quarantined group (unsafe release) -> MUST also fail even on a fresh surface! */
	FakeSurface s2{};
	s2.sid = 16;
	{
		std::lock_guard<std::mutex> lk(gMaliApiLock);
		gHwLive = true;
	}
	submitAndTagSurface(gQ, 0, &s2);
	assert(groupRelease(gQ, false) == -1);
	assert(!surfaceDrawn(&s2, 20));
	assert(s2.contentError);

	/* Release quarantined timeline manually for pool cleanup check */
	surfaceFreeFences(&s);
	surfaceFreeFences(&s2);
	{
		std::lock_guard<std::mutex> lk(gMaliApiLock);
		tlRelease(gGroups[2].timeline);
		gGroups[2] = FakeGroup{};
	}
	printf("[PASS] testQuarantineAndHwNotReadyNeverFakeDone\n");
}

static void testFull4kPhysicalPageMatcher() {
	FakeSurface nativeA{}, nativeB{}, wrappedC{}, offsetD{}, aliasA{};
	nativeA.sid = 1; nativeA.allocSize = 32768; /* 8 x 4KiB pages */
	nativeA.pagePAs = {0x100000, 0x101000, 0x102000, 0x103000, 0x104000, 0x105000, 0x106000, 0x107000};

	nativeB.sid = 2; nativeB.allocSize = 32768; /* differs ONLY in middle page #4 */
	nativeB.pagePAs = {0x100000, 0x101000, 0x102000, 0x103000, 0x999000, 0x105000, 0x106000, 0x107000};

	wrappedC.sid = 3; wrappedC.allocSize = 32768; wrappedC.wrapped = true;
	wrappedC.pagePAs = nativeA.pagePAs;

	offsetD.sid = 4; offsetD.allocSize = 32768; offsetD.offset = 4096;
	offsetD.pagePAs = nativeA.pagePAs;

	std::vector<FakeSurface *> tbl = {&nativeA, &nativeB, &wrappedC, &offsetD};
	int reason = -1;

	/* Exact native match (ignores wrappedC and offsetD) */
	assert(matchUniqueNative(tbl, nativeA.pagePAs, 32768, &reason) == &nativeA && reason == 0);

	/* Mid-page mismatch -> None */
	auto badMid = nativeA.pagePAs;
	badMid[5] = 0xdead000;
	assert(matchUniqueNative(tbl, badMid, 32768, &reason) == nullptr && reason == 2);

	/* Subrange length mismatch -> None */
	std::vector<uint64_t> sub(nativeA.pagePAs.begin(), nativeA.pagePAs.begin() + 4);
	assert(matchUniqueNative(tbl, sub, 16384, &reason) == nullptr && reason == 2);

	/* PA == 0 -> None */
	auto zeroPa = nativeA.pagePAs;
	zeroPa[0] = 0;
	assert(matchUniqueNative(tbl, zeroPa, 32768, &reason) == nullptr && reason == 2);

	/* Ambiguous (two native surfaces share same physical pages) -> Ambiguous (3) */
	aliasA.sid = 5;
	aliasA.allocSize = nativeA.allocSize;
	aliasA.pagePAs = nativeA.pagePAs;
	tbl.push_back(&aliasA);
	assert(matchUniqueNative(tbl, nativeA.pagePAs, 32768, &reason) == nullptr && reason == 3);
	printf("[PASS] testFull4kPhysicalPageMatcher\n");
}

static void testGemCloseWhileVmBoundLifetime() {
	resetDriverState();
	uint32_t g0 = groupCreate(0);
	FakeSurface surf{};
	surf.sid = 42;
	surf.holders.store(2); /* table + backing */

	FakeBacking *backing = new FakeBacking();
	backing->refs = 1; /* handle ref */
	backing->surf = &surf;

	/* VM_BIND adds second ref */
	FakeVmBinding binding{backing};
	backing->refs++;

	/* GEM_CLOSE drops handle ref -> backing stays alive because VM still bound! */
	assert(--backing->refs == 1);
	assert(!backing->released);

	/* Submit scans VM bindings -> STILL tags surf even though handle is closed! */
	submitAndTagSurface(g0, 0, binding.backing->surf);
	assert(surf.pending[0][0].target_seq == 1u);

	/* Wait after hardware completes */
	groupAdvanceHw(g0, 0, 1);
	assert(surfaceDrawn(&surf, 50));

	/* VM_UNMAP drops final backing ref -> backing released cleanly once */
	assert(--backing->refs == 0);
	backing->released = true;
	assert(surf.holders.fetch_sub(1) == 2);
	delete backing;

	assert(groupRelease(g0, true) == 0);
	surfaceFreeFences(&surf);
	printf("[PASS] testGemCloseWhileVmBoundLifetime\n");
}

static void testCrossSlotImplicitSurfaceFenceWait() {
	resetDriverState();
	uint32_t g0 = groupCreate(0); /* backboardd compositor */
	uint32_t g2 = groupCreate(2); /* Runner Metal app */
	FakeSurface surf{};
	surf.allocSize = 4096u;

	struct XwaitSnap {
		MaliFenceTimeline *tl;
		uint64_t epoch;
		uint64_t target_seq;
		uint32_t queue;
		bool done;
	};
	auto submitWithXwait = [&](uint32_t hw_group, uint32_t my_q, FakeSurface *s,
	                           uint64_t budgetMs, uint32_t *out_waits, bool *out_timeout) {
		uint32_t my_slot = hw_group - 1u;
		uint32_t waits = 0u;
		bool timed_out = false;
		auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budgetMs);
		for (uint32_t pass = 0u; ; pass++) {
			std::vector<XwaitSnap> snap;
			std::vector<MaliFenceTimeline *> deferred;
			MaliFenceTimeline *submit_tl = nullptr;
			bool submitted = false;
			{
				std::lock_guard<std::mutex> lk(gPanthorLock);
				if (pass < 2u) {
					for (uint32_t sl = 0u; sl < kSlots; sl++) {
						if (sl == my_slot) continue; /* never wait on own CSG subqueues (PanVK q=0/1/2) */
						for (uint32_t q = 0u; q < kQueues; q++) {
							auto &p = s->pending[sl][q];
							if (!p.timeline || p.target_seq == 0ull) continue;
							if (timelineQueryTerminal(p.timeline, p.epoch, q, p.target_seq) == 0) {
								tlRetain(p.timeline);
								snap.push_back({p.timeline, p.epoch, p.target_seq, q, false});
							}
						}
					}
				}
				if (snap.empty()) {
					uint64_t seq = 0;
					assert(queueSubmitTl(hw_group, my_q, &seq, &submit_tl) == 0);
					tagOneSurfaceLocked(s, my_slot, my_q, seq, submit_tl, deferred);
					submitted = true;
				}
			}
			for (auto *dt : deferred) tlRelease(dt);
			if (submit_tl) tlRelease(submit_tl);
			if (submitted) break;

			waits++;
			for (;;) {
				bool any = false;
				for (auto &x : snap) {
					if (x.done) continue;
					int st = timelinePollStatus(x.tl, x.epoch, x.queue, x.target_seq);
					if (st == 0) any = true;
					else x.done = true; /* complete, cancelled, or error */
				}
				if (!any) break;
				if (std::chrono::steady_clock::now() >= deadline) {
					timed_out = true;
					break;
				}
				std::this_thread::sleep_for(std::chrono::microseconds(50));
			}
			for (auto &x : snap) tlRelease(x.tl);
			if (timed_out) {
				std::vector<MaliFenceTimeline *> tdef;
				MaliFenceTimeline *ttl = nullptr;
				{
					std::lock_guard<std::mutex> lk(gPanthorLock);
					uint64_t seq = 0;
					assert(queueSubmitTl(hw_group, my_q, &seq, &ttl) == 0);
					tagOneSurfaceLocked(s, my_slot, my_q, seq, ttl, tdef);
				}
				for (auto *dt : tdef) tlRelease(dt);
				if (ttl) tlRelease(ttl);
				break;
			}
		}
		if (out_waits) *out_waits = waits;
		if (out_timeout) *out_timeout = timed_out;
	};

	/* 1) Same-slot submits across q=0, q=1, q=2 must NEVER self-wait (boot-1158 regression). */
	uint32_t w = 99u;
	bool to = true;
	submitWithXwait(g2, 0, &surf, 100, &w, &to);
	assert(w == 0u && !to);
	submitWithXwait(g2, 0, &surf, 100, &w, &to);
	assert(w == 0u && !to);
	submitWithXwait(g2, 1, &surf, 100, &w, &to);
	assert(w == 0u && !to);
	submitWithXwait(g2, 2, &surf, 100, &w, &to);
	assert(w == 0u && !to);
	assert(surf.pending[2][0].target_seq == 2u);
	assert(surf.pending[2][1].target_seq == 1u);
	assert(surf.pending[2][2].target_seq == 1u);

	/* 2) Cross-slot submit from g0 MUST block until ALL g2 subqueues (q=0,1,2) complete. */
	std::atomic<bool> g2Done{false};
	std::atomic<bool> g0Submitted{false};
	std::thread tComp([&]() {
		uint32_t cw = 0;
		bool cto = false;
		submitWithXwait(g0, 0, &surf, 500, &cw, &cto);
		assert(g2Done.load(std::memory_order_acquire));
		assert(cw >= 1u && !cto);
		g0Submitted.store(true, std::memory_order_release);
	});
	groupAdvanceHw(g2, 0, 2);
	groupAdvanceHw(g2, 1, 1);
	std::this_thread::sleep_for(std::chrono::milliseconds(8));
	assert(!g0Submitted.load(std::memory_order_acquire)); /* q=2 still pending! */
	g2Done.store(true, std::memory_order_release);
	groupAdvanceHw(g2, 2, 1);
	tComp.join();
	assert(g0Submitted.load());

	/* 3) maliPending[2][0] was NOT cleared by xwait, so surfaceDrawn still flushes CPU cache! */
	assert(surf.pending[2][0].timeline != nullptr);
	groupAdvanceHw(g0, 0, 1);
	uint32_t beforeFlushes = surf.flushCount.load();
	assert(surfaceDrawn(&surf, 100));
	assert(surf.flushCount.load() == beforeFlushes + 1u);

	/* 4) Bidirectional concurrent ping-pong under TSan: strictly deadlock-free. */
	std::atomic<bool> stopHw{false};
	std::thread tHw([&]() {
		uint64_t s0 = 1, s2 = 2;
		while (!stopHw.load(std::memory_order_relaxed)) {
			{
				std::lock_guard<std::mutex> lk(gMaliApiLock);
				if (gGroups[0].timeline && gGroups[0].timeline->submitted[0] > s0) {
					s0 = gGroups[0].timeline->submitted[0];
					gGroups[0].hw_completed[0] = s0;
				}
				if (gGroups[2].timeline && gGroups[2].timeline->submitted[0] > s2) {
					s2 = gGroups[2].timeline->submitted[0];
					gGroups[2].hw_completed[0] = s2;
				}
			}
			std::this_thread::sleep_for(std::chrono::microseconds(100));
		}
	});
	std::thread tProd([&]() {
		for (int i = 0; i < 40; i++) {
			bool pt = false;
			submitWithXwait(g2, 0, &surf, 500, nullptr, &pt);
			assert(!pt);
		}
	});
	std::thread tCons([&]() {
		for (int i = 0; i < 40; i++) {
			bool ct = false;
			submitWithXwait(g0, 0, &surf, 500, nullptr, &ct);
			assert(!ct);
		}
	});
	tProd.join();
	tCons.join();
	stopHw.store(true);
	tHw.join();

	/* 5) Cancelled (quiesced) producer timeline must NOT wedge compositor xwait. */
	submitAndTagSurface(g2, 0, &surf);
	assert(groupRelease(g2, true) == 0); /* pending submit -> MALI_TL_CANCELLED_QUIESCED */
	bool cto = true;
	submitWithXwait(g0, 0, &surf, 200, nullptr, &cto);
	assert(!cto);

	/* 6) Quarantined producer timeline must also NOT wedge compositor xwait. */
	uint32_t g3 = groupCreate(3);
	submitAndTagSurface(g3, 0, &surf);
	assert(groupRelease(g3, false) == -1); /* MALI_TL_QUARANTINED */
	bool qto = true;
	submitWithXwait(g0, 0, &surf, 200, nullptr, &qto);
	assert(!qto);

	/* 7) Wait returns fail-closed on timeout & mid-wait QUARANTINED error, proceeds on CANCELLED_QUIESCED. */
	auto submitWithXwaitStrict = [&](uint32_t hw_group, uint32_t my_q, FakeSurface *s,
	    uint32_t budget_ms, bool strict, bool *out_enqueued) -> int {
		uint32_t my_slot = hw_group - 1u;
		auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
		if (out_enqueued) *out_enqueued = false;
		for (uint32_t pass = 0u; ; pass++) {
			struct Snap { MaliFenceTimeline *tl; uint64_t epoch; uint32_t queue; uint64_t target_seq; bool done; };
			std::vector<Snap> snap;
			std::vector<MaliFenceTimeline *> deferred;
			MaliFenceTimeline *submit_tl = nullptr;
			{
				std::lock_guard<std::mutex> lk(gPanthorLock);
				if (pass < 2u) {
					for (uint32_t sl = 0u; sl < 4u; sl++) {
						if (sl == my_slot) continue;
						for (uint32_t q = 0u; q < 4u; q++) {
							auto &p = s->pending[sl][q];
							if (!p.timeline || p.target_seq == 0u) continue;
							if (timelineQueryTerminal(p.timeline, p.epoch, q, p.target_seq) == 0) {
								tlRetain(p.timeline);
								snap.push_back({p.timeline, p.epoch, q, p.target_seq, false});
							}
						}
					}
				}
				if (snap.empty()) {
					uint64_t seq = 0;
					assert(queueSubmitTl(hw_group, my_q, &seq, &submit_tl) == 0);
					tagOneSurfaceLocked(s, my_slot, my_q, seq, submit_tl, deferred);
					if (out_enqueued) *out_enqueued = true;
				}
			}
			for (auto *dt : deferred) tlRelease(dt);
			if (submit_tl) tlRelease(submit_tl);
			if (snap.empty()) return 0;

			bool timed_out = false, x_err = false;
			for (;;) {
				bool any = false;
				for (auto &x : snap) {
					if (x.done) continue;
					int st = timelinePollStatus(x.tl, x.epoch, x.queue, x.target_seq);
					if (st == 0) any = true;
					else if (st == 1 || st == 2) x.done = true; /* complete or cancelled(quiesced) */
					else { x.done = true; x_err = true; }        /* error(quarantined) */
				}
				if (!any || (x_err && strict)) break;
				if (std::chrono::steady_clock::now() >= deadline) { timed_out = true; break; }
				std::this_thread::sleep_for(std::chrono::microseconds(50));
			}
			for (auto &x : snap) tlRelease(x.tl);
			if (x_err && strict) return -5;    /* -EIO / kIOReturnAborted */
			if (timed_out) {
				if (strict) return -110;       /* -ETIMEDOUT / kIOReturnTimeout */
				std::vector<MaliFenceTimeline *> tdef;
				MaliFenceTimeline *ttl = nullptr;
				{
					std::lock_guard<std::mutex> lk(gPanthorLock);
					uint64_t seq = 0;
					assert(queueSubmitTl(hw_group, my_q, &seq, &ttl) == 0);
					tagOneSurfaceLocked(s, my_slot, my_q, seq, ttl, tdef);
					if (out_enqueued) *out_enqueued = true;
				}
				for (auto *dt : tdef) tlRelease(dt);
				if (ttl) tlRelease(ttl);
				return 0;
			}
		}
	};

	FakeSurface surf2;
	uint32_t g1 = groupCreate(1);
	submitAndTagSurface(g1, 0, &surf2);
	uint64_t g0_before = gGroups[0].timeline->submitted[0];
	bool enq = true;
	assert(submitWithXwaitStrict(g0, 0, &surf2, 10, true, &enq) == -110);
	assert(!enq && gGroups[0].timeline->submitted[0] == g0_before); /* fail-closed: NOT enqueued! */
	assert(submitWithXwaitStrict(g0, 0, &surf2, 5, false, &enq) == 0);
	assert(enq && gGroups[0].timeline->submitted[0] == g0_before + 1u); /* strict=0 escape hatch */

	/* Mid-wait clean exit (CANCELLED_QUIESCED) proceeds without wedging */
	std::atomic<int> cancel_rc{-999};
	std::atomic<bool> cancel_enq{false};
	std::thread tCan([&]() {
		bool e = false;
		cancel_rc.store(submitWithXwaitStrict(g0, 0, &surf2, 500, true, &e));
		cancel_enq.store(e);
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	assert(groupRelease(g1, true) == 0);
	tCan.join();
	assert(cancel_rc.load() == 0 && cancel_enq.load());

	/* Mid-wait fault (QUARANTINED -> kMaliPollError) fails closed with -EIO and does NOT enqueue */
	FakeSurface surf3;
	uint32_t g2b = groupCreate(2);
	submitAndTagSurface(g2b, 0, &surf3);
	uint64_t g0_before_err = gGroups[0].timeline->submitted[0];
	std::atomic<int> err_rc{-999};
	std::atomic<bool> err_enq{true};
	std::thread tErr([&]() {
		bool e = true;
		err_rc.store(submitWithXwaitStrict(g0, 0, &surf3, 500, true, &e));
		err_enq.store(e);
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	assert(groupRelease(g2b, false) == -1);
	tErr.join();
	assert(err_rc.load() == -5 && !err_enq.load());
	assert(gGroups[0].timeline->submitted[0] == g0_before_err);
	surfaceFreeFences(&surf2);
	surfaceFreeFences(&surf3);

	assert(groupRelease(g0, true) == 0);
	surfaceFreeFences(&surf);
	for (uint32_t i = 0; i < kTimelinePoolSize; i++) {
		if (gGroups[3].timeline == &gTimelinePool[i] ||
		    gGroups[2].timeline == &gTimelinePool[i]) {
			assert(gTimelinePool[i].refs.load() == 1); /* held by quarantined g3 / g2b */
		} else {
			assert(gTimelinePool[i].refs.load() == 0);
		}
	}
	if (gGroups[2].timeline) {
		tlRelease(gGroups[2].timeline);
		gGroups[2].timeline = nullptr;
	}
	if (gGroups[3].timeline) {
		tlRelease(gGroups[3].timeline);
		gGroups[3].timeline = nullptr;
	}
	printf("[PASS] testCrossSlotImplicitSurfaceFenceWait\n");
}

int main() {
	testMultiGroupMultiQueueOutOfOrder();
	testMonotonicSeqAndLateCompletionPreservesNewerSeq();
	testDoorbellToTagWindowSerialized();
	testCancelledGroupAndSlotEpochReuseNeverFakesDone();
	testCleanExitCompletedThenSlotReuseSucceeds();
	testQuarantineAndHwNotReadyNeverFakeDone();
	testFull4kPhysicalPageMatcher();
	testGemCloseWhileVmBoundLifetime();
	testCrossSlotImplicitSurfaceFenceWait();
	resetDriverState();
	printf("ALL 9 R17 SPEC-A HOST TESTS PASSED!\n");
	return 0;
}
