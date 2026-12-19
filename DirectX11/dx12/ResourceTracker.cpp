#include "ResourceTracker.h"
#include "../TextureDHash.h"

#include <stdarg.h>
#include <stdio.h>
#include <xmmintrin.h>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "Bridge.h"
#include "BufferHash.h"
#include "HashDump.h"
#include "ResourcesAhead.h"	// local change 2026-12-14 (v23.1)

// {5D0C2A8E-93B4-4F0E-9C57-3E1B7A64D2F1}
static const GUID DestructionNotifierGuid = { 0x5d0c2a8e, 0x93b4, 0x4f0e, { 0x9c, 0x57, 0x3e, 0x1b, 0x7a, 0x64, 0xd2, 0xf1 } };
// v13.4: of the notifier that tells a game heap's age at its destruction, see
// Dx12NoteHeap. {7B1E64C2-0D5A-4E83-A1F9-52C7D03B986E}
static const GUID HeapLifeGuid = { 0x7b1e64c2, 0x0d5a, 0x4e83, { 0xa1, 0xf9, 0x52, 0xc7, 0xd0, 0x3b, 0x98, 0x6e } };

// v13.4 (diagnostic, see ResourceTracker.h): destroyed younger than this, a
// heap or resource was made for the moment (frames of work), not as content
// that stays. Counted by resource_destroyed and heap_destroyed, which D3D12
// calls on whichever thread lets go of the object last: no lock there.
const ULONGLONG ALLOC_YOUNG_MS = 2000;
static volatile LONG64 alloc_heaps_destroyed, alloc_heaps_young;
static volatile LONG64 alloc_resources_destroyed, alloc_resources_young;

// v13.5: see the followed heaps below
static void pool_resource_gone(ID3D12Heap *heap, ULONGLONG born);

// D3D12 objects release the interfaces stored as their private data when they
// are destroyed, which is the only notification of that there is (this is how
// ReShade tracks resource lifetime as well).
class DestructionNotifier final : public IUnknown
{
	volatile LONG mRef;
	void *mObject;
	void (*mCallback)(void *object);

public:
	DestructionNotifier(void *object, void (*callback)(void *object)) :
		mRef(1), mObject(object), mCallback(callback)
	{}

	void Disarm()
	{
		mCallback = NULL;
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
	{
		if (!ppvObject)
			return E_POINTER;
		if (!IsEqualIID(riid, __uuidof(IUnknown))) {
			*ppvObject = NULL;
			return E_NOINTERFACE;
		}
		AddRef();
		*ppvObject = this;
		return S_OK;
	}

	ULONG STDMETHODCALLTYPE AddRef() override
	{
		return InterlockedIncrement(&mRef);
	}

	ULONG STDMETHODCALLTYPE Release() override
	{
		ULONG ref = InterlockedDecrement(&mRef);

		if (!ref) {
			if (mCallback)
				mCallback(mObject);
			delete this;
		}
		return ref;
	}
};

bool Dx12NotifyDestruction(ID3D12Object *object, REFGUID guid, void (*callback)(void *context), void *context)
{
	DestructionNotifier *notifier = new DestructionNotifier(context, callback);
	bool armed = SUCCEEDED(object->SetPrivateDataInterface(guid, notifier));

	if (!armed)
		notifier->Disarm();
	notifier->Release();
	return armed;
}

void Dx12NotifyDestruction(ID3D12Object *object, void (*callback)(void *object))
{
	Dx12NotifyDestruction(object, DestructionNotifierGuid, callback, object);
}

static SRWLOCK gone_lock = SRWLOCK_INIT;
static std::unordered_set<const void*> gone;

void Dx12KeepGone(void *storage)
{
	AcquireSRWLockExclusive(&gone_lock);
	gone.insert(storage);
	ReleaseSRWLockExclusive(&gone_lock);
}

bool Dx12IsGone(const void *object)
{
	bool result;

	AcquireSRWLockShared(&gone_lock);
	result = gone.count(object) != 0;
	ReleaseSRWLockShared(&gone_lock);
	return result;
}

struct ResourceShard {
	struct DHashMipStates {
		DHashMipHistory history;
		std::array<LONG, 16> states;
		std::optional<UINT> last_gpu_write;
	};
	std::unordered_map<ID3D12Resource*, DHashMipStates> mips;
	SRWLOCK lock;
	std::unordered_map<ID3D12Resource*, Dx12ResourceInfo> resources;
};

// Resources are created and destroyed from several threads at once while
// textures stream in, hence more than one lock.
static ResourceShard shards[64];

struct BufferRange {
	UINT64 end;
	ID3D12Resource *resource;
};

static SRWLOCK buffer_lock = SRWLOCK_INIT;
static std::map<UINT64, BufferRange> buffers;

// Each address depends on a hashed 64 KiB counter, a hashed 16 MiB counter,
// and the global counter. Updating only one tier bounds the work of stamping
// large buffers without invalidating unrelated addresses for every allocation.
const UINT VA_STAMP_SHIFT = 16;
const UINT64 VA_STAMP_MAX_SPAN = 256;
const UINT VA_COARSE_STAMP_SHIFT = 24;
const UINT64 VA_COARSE_STAMP_MAX_SPAN = 17;
static volatile LONG64 va_stamps[16384];
static volatile LONG64 va_coarse_stamps[4096];
static volatile LONG64 va_stamp_all;

static volatile LONG64* va_stamp(UINT64 granule)
{
	return &va_stamps[(granule * 0x9e3779b97f4a7c15ull) >> 50];
}

static volatile LONG64* va_coarse_stamp(UINT64 granule)
{
	return &va_coarse_stamps[(granule * 0x9e3779b97f4a7c15ull) >> 52];
}

// With buffer_lock held
static void stamp_buffer(UINT64 va, UINT64 end)
{
	UINT64 last_byte = end > va ? end - 1 : va;
	UINT64 first = va >> VA_STAMP_SHIFT, last = last_byte >> VA_STAMP_SHIFT;

	if (last - first < VA_STAMP_MAX_SPAN) {
		for (; first <= last; first++)
			InterlockedIncrement64(va_stamp(first));
		return;
	}
	first = va >> VA_COARSE_STAMP_SHIFT;
	last = last_byte >> VA_COARSE_STAMP_SHIFT;
	if (last - first < VA_COARSE_STAMP_MAX_SPAN) {
		for (; first <= last; first++)
			InterlockedIncrement64(va_coarse_stamp(first));
		return;
	}
	InterlockedIncrement64(&va_stamp_all);
}

UINT64 Dx12FindBufferStamp(UINT64 va)
{
	// local change 2026-11-23 (v13.2): the three counters of
	// Dx12FindBufferStampCounters read here, not through an array of
	// pointers and a loop as upstream has it since the third counter came
	// (bddd180f): every Dx12FindBuffer and every buffer cache entry asks
	// this, and as a call with that loop it was 0.15% of ZZZ's render
	// thread (SAMPLE 19, 20 us a frame; inlined and unseen up to v12.3).
	// The sum is the same: keep the two functions in step.
	return (UINT64)va_stamp_all + (UINT64)*va_stamp(va >> VA_STAMP_SHIFT)
		+ (UINT64)*va_coarse_stamp(va >> VA_COARSE_STAMP_SHIFT);
}

void Dx12FindBufferStampCounters(UINT64 va, const volatile LONG64 *counters[DX12_VA_STAMP_COUNTERS])
{
	counters[0] = &va_stamp_all;
	counters[1] = va_stamp(va >> VA_STAMP_SHIFT);
	counters[2] = va_coarse_stamp(va >> VA_COARSE_STAMP_SHIFT);
}

static volatile LONG64 resource_serial;

// See Dx12TextureStamp. Counted up with the lock of the resource's shard held.
static volatile LONG64 texture_stamps[4096];

static volatile LONG64* texture_stamp(ID3D12Resource *resource)
{
	return &texture_stamps[((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 52];
}

UINT64 Dx12TextureStamp(ID3D12Resource *resource)
{
	return (UINT64)*texture_stamp(resource);
}

// Local change 2026-11-20 (v11.1, not upstream): counted up, with the shard's
// lock held, only where a resource is tracked or destroyed at an address, for
// the cache of Dx12GetResourceBasics: what that keeps never changes in between,
// while texture_stamp also moves with each hash of a texture of the same slot,
// which kept emptying the cache (CPU sample 4: its misses, the map's find,
// were 0.41% of ZZZ's render thread).
static volatile LONG64 life_stamps[4096];

static volatile LONG64* life_stamp(ID3D12Resource *resource)
{
	return &life_stamps[((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 52];
}

static ResourceShard* shard_of(ID3D12Resource *resource)
{
	return &shards[((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 58];
}

static void resource_destroyed(void *object)
{
	ID3D12Resource *resource = (ID3D12Resource*)object;
	ResourceShard *shard = shard_of(resource);
	UINT64 va = 0;
	bool readback = false;
	ULONGLONG born = 0;	// v13.4
	ID3D12Heap *pooled_heap = NULL;	// v13.5

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		va = i->second.va;
		readback = i->second.heap_type == D3D12_HEAP_TYPE_READBACK;
		shard->mips.erase(resource);
		born = i->second.born;
		pooled_heap = i->second.pooled_heap;
		shard->resources.erase(i);
	}
	InterlockedIncrement64(texture_stamp(resource));
	InterlockedIncrement64(life_stamp(resource));	// v11.1
	ReleaseSRWLockExclusive(&shard->lock);

	if (va && !readback) {
		AcquireSRWLockExclusive(&buffer_lock);
		auto range = buffers.find(va);
		if (range != buffers.end() && range->second.resource == resource) {
			stamp_buffer(va, range->second.end);
			buffers.erase(range);
		}
		ReleaseSRWLockExclusive(&buffer_lock);
	}
	if (va)
		Dx12ForgetBufferHashes(resource);
	// v13.4 (diagnostic): see ALLOC_YOUNG_MS
	if (born) {
		InterlockedIncrement64(&alloc_resources_destroyed);
		if (GetTickCount64() - born < ALLOC_YOUNG_MS)
			InterlockedIncrement64(&alloc_resources_young);
	}
	// v13.5: one resource fewer in its followed heap
	if (pooled_heap)
		pool_resource_gone(pooled_heap, born);
}

// ---- v13.4 (diagnostic, see ResourceTracker.h): what the game creates ----

struct AllocCounts {
	LONG64 made;
	LONG64 on_present_thread;
	// By the kind of heap: [0] the CPU writes it (upload, GPU upload), [1]
	// default, [2] the others (readback, custom, not known)
	LONG64 by_heap[3];
	// Heaps and buffers
	LONG64 bytes;
	// In the calls into D3D12, as QueryPerformanceCounter counts
	LONG64 ticks, worst;
};

// What was made, to tell a pool of the game's by. a: the Dx12AllocKind (4
// bits), the heap type (4), the dimension (4), then the format, or for a heap
// its flags (16). b: the bytes of a heap or buffer, or a texture's width (32
// bits), height (16) and depth or array size (16).
struct AllocShape {
	UINT64 a, b;
	LONG64 made;
};

static SRWLOCK alloc_lock = SRWLOCK_INIT;
// Since the last line of the report
static AllocCounts alloc_line[DX12_ALLOC_KINDS];
static AllocShape alloc_shapes[24];
// Since the start
static LONG64 alloc_total[DX12_ALLOC_KINDS];
// The thread of the last present, see Dx12ReportAllocations
static volatile LONG alloc_present_thread;

// local change 2026-12-05 (v16.3, diagnostic): FRAME TIMES. The report's
// lines count presents over 5 seconds, which hides a single long frame, and
// since v16.1 that average is 59.9 of 60 in play: what is left to see is
// long frames. So the time from one frame end to the next
// (Dx12ReportAllocations: once a frame of the game, on the present's thread)
// is counted against FRAME_LIMITS_MS, and for the frames over
// FRAME_LIMITS_MS[FRAME_SLOW] ("slow": at 60 a second such a frame missed
// its slot) their time in all and what the game spent, between those two
// frame ends and on any thread, in the calls note_alloc times (heaps,
// committed, placed and reserved resources) and in making pipelines
// (Dx12NotePipeline). That is an upper bound of what those calls cost the
// frame: a call on another thread counts whole, and one that spans a frame
// end counts for the frame it ends in. And the time in the swap chain's own
// Present (Dx12NotePresentCall): a frame end comes before the Present of its
// frame, so a frame here is that Present, then the game's work up to the
// next frame end, and the loader's own work at both frame ends (its time at
// present is in the report's "upload hash finish" line). A frame limiter
// that hooks Present waits inside it: a slow frame with little of its time
// in Present was held up by the game's, the driver's or the loader's work,
// one with most of it there by the display side. Where the game sends
// Reflex latency markers (ZZZ does) the frame end is the marker that ends
// its frame and not the present (PresentPass.cpp); the reading is the same,
// one Present still falls into each frame. One line
// every 5 seconds ("Frame times (v16.3)"), with or without allocations;
// session_report.py sums them. Cost: three clock reads and a few compares a
// frame.
// (The dev's spike log, [Logging] spike_log_threshold, says far more about a
// slow frame, but with it on a harness frame costs 1.10-1.23 times as much:
// D:\DX12 WIP\TRICKS-PLAN.md.)
const double FRAME_LIMITS_MS[] = { 20, 25, 33.4, 50, 100 };	// ascending
const size_t FRAME_SLOW = 1;
// Since the last frame end: any thread adds, the frame end takes
static volatile LONG64 frame_create_ticks, frame_pipeline_ticks, frame_present_ticks;
// The pipelines the game made since the last line: how many, the ticks in
// the calls, the longest (any thread adds, the line takes)
static volatile LONG64 pipeline_made, pipeline_ticks, pipeline_worst;
// The rest on the present's thread only. Since the last line: frames, those
// over each limit, the longest, and of the slow ones the ticks in all, in
// the creation calls, in the making of pipelines and in Present.
static LONG64 frame_last, frame_line_began, frame_frequency;
static LONG64 frame_limits[ARRAYSIZE(FRAME_LIMITS_MS)];
static LONG64 frame_count, frame_over[ARRAYSIZE(FRAME_LIMITS_MS)], frame_worst;
static LONG64 frame_slow_ticks, frame_slow_create, frame_slow_pipeline, frame_slow_present;

LONG64 Dx12AllocClock()
{
	LARGE_INTEGER now;

	QueryPerformanceCounter(&now);
	return now.QuadPart;
}

// v16.3: see FRAME_LIMITS_MS
void Dx12NotePipeline(LONG64 began)
{
	LONG64 ticks = Dx12AllocClock() - began, worst = pipeline_worst;

	InterlockedExchangeAdd64(&frame_pipeline_ticks, ticks);
	InterlockedExchangeAdd64(&pipeline_ticks, ticks);
	while (ticks > worst) {
		LONG64 was = InterlockedCompareExchange64(&pipeline_worst, ticks, worst);

		if (was == worst)
			break;
		worst = was;
	}
	InterlockedIncrement64(&pipeline_made);
}

// v16.3: see FRAME_LIMITS_MS. For the swap chain's Present methods, after the
// call, with the Dx12AllocClock from before it.
void Dx12NotePresentCall(LONG64 began)
{
	const LONG64 ticks = Dx12AllocClock() - began;

	InterlockedExchangeAdd64(&frame_present_ticks, ticks);
	// local change 2026-12-14 (v23.1): the spare-time rule of ResourcesAhead.h
	ResourcesAheadNotePresent(ticks);
}

// v16.3: at each frame end, on the present's thread
static void frame_times_note()
{
	LONG64 tick = Dx12AllocClock();
	LONG64 create = InterlockedExchange64(&frame_create_ticks, 0);
	LONG64 pipeline = InterlockedExchange64(&frame_pipeline_ticks, 0);
	LONG64 present = InterlockedExchange64(&frame_present_ticks, 0);
	size_t i;

	if (!frame_frequency) {
		LARGE_INTEGER f;

		QueryPerformanceFrequency(&f);
		frame_frequency = f.QuadPart;
		for (i = 0; i < ARRAYSIZE(frame_limits); i++)
			frame_limits[i] = (LONG64)(FRAME_LIMITS_MS[i] * frame_frequency / 1000.0);
		frame_line_began = tick;
	}
	// The first frame end has none before it to measure from
	if (frame_last) {
		LONG64 took = tick - frame_last;

		frame_count++;
		if (took > frame_worst)
			frame_worst = took;
		for (i = 0; i < ARRAYSIZE(frame_limits) && took > frame_limits[i]; i++)
			frame_over[i]++;
		if (took > frame_limits[FRAME_SLOW]) {
			frame_slow_ticks += took;
			frame_slow_create += create;
			frame_slow_pipeline += pipeline;
			frame_slow_present += present;
		}
	}
	frame_last = tick;
}

// v16.3: the line, every 5 seconds (Dx12ReportAllocations, before the gate
// of its own lines), on the present's thread. Nothing before the first
// measured frame. A pipeline that is counted between the reads below has its
// time in this line and its count in the next, and "the longest" of a line
// can for the same reason be one pipeline off (above the line's time, or 0
// for the one pipeline of the next line).
static void frame_times_report(LONG64 presents)
{
	LONG64 tick = frame_last;
	double ms = frame_frequency ? 1000.0 / frame_frequency : 0;

	if (!frame_count)
		return;
	{
		LONG64 made = InterlockedExchange64(&pipeline_made, 0);
		LONG64 ticks = InterlockedExchange64(&pipeline_ticks, 0);
		LONG64 worst = InterlockedExchange64(&pipeline_worst, 0);

		// session_report.py and check.sh (frames) read this line
		Dx12ReportNote("Frame times (v16.3): at present %lld, in %.1f s: %lld frames, over 20 ms %lld, over 25 ms %lld,"
			" over 33.4 ms %lld, over 50 ms %lld, over 100 ms %lld, the longest %.1f ms; the frames over 25 ms took %.1f ms"
			" in all, and in them the game spent %.1f ms making heaps and resources and %.1f ms making pipelines (any"
			" thread) and %.1f ms in Present; pipelines made %lld (%.1f ms, the longest %.1f ms)\n",
			presents, (tick - frame_line_began) * ms / 1000.0, frame_count, frame_over[0], frame_over[1], frame_over[2],
			frame_over[3], frame_over[4], frame_worst * ms, frame_slow_ticks * ms, frame_slow_create * ms,
			frame_slow_pipeline * ms, frame_slow_present * ms, made, ticks * ms, worst * ms);
	}
	frame_line_began = tick;
	frame_count = 0;
	memset(frame_over, 0, sizeof(frame_over));
	frame_worst = 0;
	frame_slow_ticks = 0;
	frame_slow_create = 0;
	frame_slow_pipeline = 0;
	frame_slow_present = 0;
}

static void note_alloc(Dx12AllocKind kind, D3D12_HEAP_TYPE heap_type, UINT64 a, UINT64 b, LONG64 bytes, LONG64 began)
{
	LONG64 ticks = Dx12AllocClock() - began;
	bool present_thread = (LONG)GetCurrentThreadId() == alloc_present_thread;
	int heap = heap_type == D3D12_HEAP_TYPE_UPLOAD || heap_type == D3D12_HEAP_TYPE_GPU_UPLOAD ? 0
		: heap_type == D3D12_HEAP_TYPE_DEFAULT ? 1 : 2;
	AllocCounts *counts = &alloc_line[kind];
	AllocShape *shape = NULL;
	size_t i;

	// v16.3: for the frame this call ends in, see FRAME_LIMITS_MS
	InterlockedExchangeAdd64(&frame_create_ticks, ticks);
	// The game makes these a few hundred times a second at most (loads):
	// one lock for all of it is not felt
	AcquireSRWLockExclusive(&alloc_lock);
	counts->made++;
	counts->on_present_thread += present_thread;
	counts->by_heap[heap]++;
	counts->bytes += bytes;
	counts->ticks += ticks;
	if (ticks > counts->worst)
		counts->worst = ticks;
	alloc_total[kind]++;
	for (i = 0; i < ARRAYSIZE(alloc_shapes); i++) {
		if (!alloc_shapes[i].made || (alloc_shapes[i].a == a && alloc_shapes[i].b == b)) {
			shape = &alloc_shapes[i];
			break;
		}
	}
	// One that finds the table full is among the "other shapes" of the line
	if (shape) {
		shape->a = a;
		shape->b = b;
		shape->made++;
	}
	ReleaseSRWLockExclusive(&alloc_lock);
}

void Dx12NoteCreation(Dx12AllocKind kind, D3D12_HEAP_TYPE heap_type, const D3D12_RESOURCE_DESC *desc, LONG64 began)
{
	UINT64 a = (UINT64)kind | (UINT64)(heap_type & 15) << 4, b = 0;
	LONG64 bytes = 0;

	if (desc) {
		a |= (UINT64)(desc->Dimension & 15) << 8 | (UINT64)(desc->Format & 0xffff) << 12;
		if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
			b = desc->Width;
			bytes = (LONG64)desc->Width;
		} else {
			b = (desc->Width & 0xffffffff) << 32 | (UINT64)(desc->Height & 0xffff) << 16 | desc->DepthOrArraySize;
		}
	}
	note_alloc(kind, heap_type, a, b, bytes, began);
}

static void heap_destroyed(void *context)
{
	// The low bits of GetTickCount64 at its making, see Dx12NoteHeap: the
	// difference is right across a wrap of them (32-bit builds)
	uintptr_t age = (uintptr_t)GetTickCount64() - (uintptr_t)context;

	InterlockedIncrement64(&alloc_heaps_destroyed);
	if (age < ALLOC_YOUNG_MS)
		InterlockedIncrement64(&alloc_heaps_young);
}

void Dx12NoteHeap(const D3D12_HEAP_DESC *desc, void **ppvHeap, LONG64 began)
{
	D3D12_HEAP_TYPE type = desc ? desc->Properties.Type : (D3D12_HEAP_TYPE)0;
	UINT64 bytes = desc ? desc->SizeInBytes : 0;
	ID3D12Object *heap = NULL;

	// With ppvHeap NULL the game only asked whether such a heap could be
	// made: nothing was
	if (!ppvHeap || !*ppvHeap)
		return;
	note_alloc(DX12_ALLOC_HEAP, type, (UINT64)DX12_ALLOC_HEAP | (UINT64)(type & 15) << 4
		| (UINT64)((desc ? desc->Flags : 0) & 0xffff) << 12, bytes, (LONG64)bytes, began);
	if (FAILED(((IUnknown*)*ppvHeap)->QueryInterface(IID_PPV_ARGS(&heap))))
		return;
	// When it was made rides along as the callback's context: nothing is
	// kept for a heap
	Dx12NotifyDestruction(heap, HeapLifeGuid, heap_destroyed, (void*)(uintptr_t)GetTickCount64());
	heap->Release();
}

// ---- v13.5 / v13.6: the game's upload heaps, followed and handed back (ResourceTracker.h) ----

struct PooledHeap {
	// Our reference
	ID3D12Heap *heap;
	// The device that made it: a heap goes back to that device's calls only
	ID3D12Device *device;
	D3D12_HEAP_DESC desc;
	// The placed resources the game created in it that are alive (the
	// Interlocked functions, with pool_lock held shared)
	LONG live;
	// Never handed back again: the game evicted it, or a resource in it
	// could not be followed to its end
	bool retired;
	// v13.6, rule 3: set by the upkeep of a present that finds the heap
	// unused, with that present (dx12_frame), the shim's pending fence and
	// the time; cleared when the heap is handed back or seen in use
	bool unused;
	UINT unused_frame;
	UINT64 unused_fence;
	ULONGLONG unused_since;
	// v16.1, rule 4: made without CREATE_NOT_ZEROED, so handed back only
	// clean: zeroed whole by pool_zero_work since the game last had it.
	// clean is false from the moment the game has the heap. zeroing: a job
	// of ours zeroes it now and holds a reference of its own on it; the
	// upkeep neither looks at its references nor lets it go.
	bool zeroed_kind;
	bool clean;
	bool zeroing;
};

const UINT64 POOL_MIN_HEAP_BYTES = 4ull << 20;
// While more than this is unused, the one unused longest is let go
// (v16.1: 2 GB; 1 GB up to v16.0. Memory may be spent on this PC for fewer
// stalls, the user's word 2026-12-04; a burst needs about 15 heaps of 64 MB)
const UINT64 POOL_MAX_UNUSED_BYTES = 2048ull << 20;
// Heaps followed at one time, in use or not (every look walks them all)
const size_t POOL_MAX_HEAPS = 256;
// An unused heap is let go after this long (v16.1: 10 minutes; 20 s up to
// v16.0. The game's bursts of heaps come minutes apart: a pool that let its
// heaps go in between starts each burst cold, the first heaps made anew by
// the game at a present each. Heaps of the zeroed kind wait here clean.)
const ULONGLONG POOL_IDLE_MS = 600000;
// v16.2: but only while more than this is unused: the first GB of unused
// heaps is kept as long as the game runs. The first v16.1 session (2.8 hours)
// showed why: the pool grew to what a fight needed (5 to 8 heaps of 64 MB),
// lost the ones a calmer stretch did not use to the 10 minutes (17 let go),
// and the next big fight made them anew, at a present each: 15 of that
// session's 22 requests that found no clean heap. Memory may be spent on
// this (the user's word, see POOL_MAX_UNUSED_BYTES).
const UINT64 POOL_KEEP_UNUSED_BYTES = 1024ull << 20;
// Rule 3: the presents a heap rests after it was found unused. A swap chain
// lets the game run 3 frames ahead of the GPU at most (the default latency),
// so the work queued when the heap was let go is done by then; the fence
// says the same for the presenting queue, exactly.
const UINT POOL_REST_FRAMES = 6;
// After this long unused the fence is not asked: a shim with nothing to
// submit never signals it
const ULONGLONG POOL_REST_MAX_MS = 1000;
// A heap is taken up only if the upkeep ran this recently: it runs at
// presents, and without it nothing would ever be let go
const ULONGLONG POOL_UPKEEP_STALE_MS = 5000;

static SRWLOCK pool_lock = SRWLOCK_INIT;
static std::unordered_map<ID3D12Heap*, PooledHeap> pool;
static bool pool_on = true;
static ULONGLONG pool_upkeep_time;
// As the last upkeep found them (with pool_lock held), for the report and for
// pool_takes_more (v16.2: plus the heaps made ahead since that upkeep, see
// pool_ahead_work)
static UINT64 pool_followed, pool_followed_bytes, pool_unused, pool_unused_bytes;
// Since the start, for the report
static volatile LONG64 pool_taken_up, pool_handed_back, pool_let_go;
// How old, in ms, the youngest placed resource was that was destroyed in a
// followed heap: since the last line of the report (which sets it back) and
// since the start. A game that lets go of its upload buffers within a frame
// or two of making them is one that rule 3 is there for.
const LONG64 POOL_NO_AGE = 0x7fffffffffffffffll;
static volatile LONG64 pool_youngest_line = POOL_NO_AGE, pool_youngest_ever = POOL_NO_AGE;
// v16.1: a zeroing job is in flight (pool_zero_work; with pool_lock held)
static bool pool_zero_busy;
// v16.1, since the start, for the report's zeroing line: jobs done, their
// bytes, their setup (GetDevice to Map returned) and memset in
// Dx12AllocClock ticks, the failed ones; heaps of the zeroed kind handed
// back; requests of the zeroed kind the pool could not serve, by why: a
// matching unused heap has not rested, a matching rested one is not clean
// yet (waiting for its job or in it), no matching unused heap is kept. The
// longest job in ticks since the last line (the report sets it back).
static volatile LONG64 pool_zeroed, pool_zero_bytes, pool_zero_setup_ticks, pool_zero_memset_ticks, pool_zero_failed;
static volatile LONG64 pool_handed_zeroed, pool_asked_resting, pool_asked_zeroing, pool_asked_none;
static volatile LONG64 pool_zero_longest_line;

// v16.2, rule 5 (ResourceTracker.h): heaps of the zeroed kind MADE AHEAD by a
// job of ours (pool_ahead_work), ordered when the game had to make one itself
// (Dx12PoolHeap). The "room" of a description (pool_ahead_room) is the number
// of its heaps the pool may follow before none is made ahead any more:
// POOL_AHEAD_MAX_HEAPS, or fewer for a big heap (POOL_AHEAD_MAX_BYTES in
// all): 16 heaps for the game's 64 MB = 1 GB. A description with room for
// fewer than POOL_AHEAD_MIN_ROOM (a heap above 128 MB) has none made ahead: a
// single request of such a shape would leave hundreds of MB behind that the
// first-GB rule (POOL_KEEP_UNUSED_BYTES) then keeps. An order fills the pool
// to half the room (8 heaps of 64 MB: the busiest of the two v16.1 sessions
// followed 8 at once), and once it has that, makes POOL_AHEAD_MORE more.
const size_t POOL_AHEAD_MAX_HEAPS = 16;
const UINT64 POOL_AHEAD_MAX_BYTES = 1024ull << 20;
const size_t POOL_AHEAD_MIN_ROOM = 8;
const size_t POOL_AHEAD_MORE = 2;
// A job is ordered or runs (with pool_lock held): one at a time
static bool pool_ahead_busy;
// Its order: written under pool_lock by the call that sets pool_ahead_busy
// (Dx12PoolHeap), before the job is submitted; read by the job only. device
// carries a reference for the job, taken by that call.
static struct {
	ID3D12Device *device;
	D3D12_HEAP_DESC desc;
	size_t count;
} pool_ahead;
// Since the start, for the report's "made ahead" line: heaps made, their
// bytes, the time in CreateHeap in Dx12AllocClock ticks, the CreateHeap calls
// that failed; the longest CreateHeap since the last line (the report sets it
// back)
static volatile LONG64 pool_ahead_made, pool_ahead_bytes, pool_ahead_ticks, pool_ahead_failed;
static volatile LONG64 pool_ahead_longest_line;
static VOID CALLBACK pool_ahead_work(PTP_CALLBACK_INSTANCE instance, PVOID context);
static void pool_ahead_end();

void Dx12SetHeapPool(bool on)
{
	AcquireSRWLockExclusive(&pool_lock);
	pool_on = on;
	ReleaseSRWLockExclusive(&pool_lock);
}

// local change 2026-12-02 (v15.1, diagnostic): why a heap of the game's was
// not kept, as bits; the report's line "Upload heaps the pool did not keep"
// names them (see pool_note_turned_down). The first four are pool_wants'
// tests, the others Dx12PoolHeap's.
enum {
	POOL_WHY_TYPE = 1,		// not D3D12_HEAP_TYPE_UPLOAD
	// v16.1: not set any more (such heaps are followed and handed back
	// zeroed); kept, with its name in append_turned_down, for old lines
	POOL_WHY_ZEROED = 2,		// without CREATE_NOT_ZEROED: the game expects zeros
	POOL_WHY_FLAGS = 4,		// a flag of pool_why_not's "never"
	POOL_WHY_SMALL = 8,		// under POOL_MIN_HEAP_BYTES
	POOL_WHY_OFF = 16,		// dx12_pool_upload_heaps = 0
	POOL_WHY_FULL = 32,		// POOL_MAX_HEAPS followed already
	POOL_WHY_NO_UPKEEP = 64,	// no present's upkeep for POOL_UPKEEP_STALE_MS
	POOL_WHY_UNUSED = 128,		// v16.1: more than POOL_MAX_UNUSED_BYTES unused already
};

// pool_wants' tests, each that fails as its bit (v15.1); 0 = a heap to follow.
// v16.1: a heap without CREATE_NOT_ZEROED is followed too (rule 4,
// ResourceTracker.h), so POOL_WHY_ZEROED is never set.
static UINT pool_why_not(const D3D12_HEAP_DESC *desc)
{
	// CREATE_NOT_RESIDENT: a heap that is handed back is resident, a new
	// one of that kind is not. DENY_BUFFERS (v16.1): pool_zero_work places
	// a buffer over the heap.
	const UINT never = D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER | D3D12_HEAP_FLAG_ALLOW_DISPLAY
		| D3D12_HEAP_FLAG_HARDWARE_PROTECTED | D3D12_HEAP_FLAG_ALLOW_WRITE_WATCH | D3D12_HEAP_FLAG_CREATE_NOT_RESIDENT
		| D3D12_HEAP_FLAG_DENY_BUFFERS;	// v16.1
	UINT why = 0;

	if (desc->Properties.Type != D3D12_HEAP_TYPE_UPLOAD)
		why |= POOL_WHY_TYPE;
	if ((UINT)desc->Flags & never)
		why |= POOL_WHY_FLAGS;
	if (desc->SizeInBytes < POOL_MIN_HEAP_BYTES)
		why |= POOL_WHY_SMALL;
	return why;
}

static bool pool_wants(const D3D12_HEAP_DESC *desc)
{
	return desc && !pool_why_not(desc);
}

// Member by member: the padding between them is whatever was on the game's
// stack
static bool same_heap_desc(const D3D12_HEAP_DESC *a, const D3D12_HEAP_DESC *b)
{
	return a->SizeInBytes == b->SizeInBytes && a->Alignment == b->Alignment && a->Flags == b->Flags
		&& a->Properties.Type == b->Properties.Type && a->Properties.CPUPageProperty == b->Properties.CPUPageProperty
		&& a->Properties.MemoryPoolPreference == b->Properties.MemoryPoolPreference
		&& a->Properties.CreationNodeMask == b->Properties.CreationNodeMask
		&& a->Properties.VisibleNodeMask == b->Properties.VisibleNodeMask;
}

// local change 2026-12-02 (v15.1, diagnostic): THE GAME'S UPLOAD HEAPS THE
// POOL DID NOT KEEP, AND WHY. ZZZ 3.4 (12-01) still asks for 64 MB upload
// heaps (the report's lines that made only upload heaps: 64.0 MB each, about
// 2 ms in CreateHeap, as in 3.3), in two fights of the 12-02 session about
// two a second (88 in 10 lines of 5 s, 58.6 presents a second against 60),
// but the pool took up none in any 3.4 session, on v14.0 and v15.0 alike,
// while a 3.3 session (v14.0, 11-27) had 4735 handed back. No line of the
// report said which test turned them down: this one does. Upload kinds only
// (UPLOAD and GPU_UPLOAD, the report's "upload" heaps), by shape and why,
// since the start; the shapes past the table's end are counted only.
struct TurnedDown {
	D3D12_HEAP_DESC desc;
	UINT why;
	LONG64 count;
};
const size_t POOL_TURNED_DOWN_SHAPES = 6;
// With pool_lock held
static TurnedDown pool_turned_down[POOL_TURNED_DOWN_SHAPES];
static LONG64 pool_turned_down_total, pool_turned_down_other;

static void pool_note_turned_down(const D3D12_HEAP_DESC *desc, UINT why)
{
	size_t i;

	if (desc->Properties.Type != D3D12_HEAP_TYPE_UPLOAD && desc->Properties.Type != D3D12_HEAP_TYPE_GPU_UPLOAD)
		return;
	AcquireSRWLockExclusive(&pool_lock);
	pool_turned_down_total++;
	for (i = 0; i < POOL_TURNED_DOWN_SHAPES; i++) {
		TurnedDown *shape = &pool_turned_down[i];

		if (!shape->count || (shape->why == why && same_heap_desc(&shape->desc, desc))) {
			shape->desc = *desc;
			shape->why = why;
			shape->count++;
			break;
		}
	}
	if (i == POOL_TURNED_DOWN_SHAPES)
		pool_turned_down_other++;
	ReleaseSRWLockExclusive(&pool_lock);
}

// The references to the heap, ours among them
static ULONG heap_references(ID3D12Heap *heap)
{
	heap->AddRef();
	return heap->Release();
}

// Rule 3 (v16.1: one test for the hand-back and the start of a zeroing job,
// so that a heap is never zeroed before it may be handed back), with
// pool_lock held: the heap was found unused POOL_REST_FRAMES presents ago or
// more, and the fence of the shim's next submission after that present has
// been reached, or a second has passed, or there is no shim
static bool pool_rested(const PooledHeap &kept, UINT frame, ULONGLONG now)
{
	if (frame - kept.unused_frame < POOL_REST_FRAMES)
		return false;
	return now - kept.unused_since >= POOL_REST_MAX_MS || !dx12_shim || Dx12ShimFenceReached(kept.unused_fence);
}

bool Dx12PooledHeap(ID3D12Device *device, const D3D12_HEAP_DESC *desc, REFIID riid, void **ppvHeap)
{
	ID3D12Heap *found = NULL;
	ULONGLONG now;
	UINT frame;
	HRESULT hr;
	// v16.1: a request of the zeroed kind (rule 4), and for one the pool
	// cannot serve, the nearest a matching heap came: 0 none unused, 1
	// unused but not rested, 2 rested but not clean (waiting for or in its
	// zeroing)
	bool zeroed_kind, found_zeroed = false;
	int nearest = 0;

	if (!ppvHeap || !pool_wants(desc))
		return false;
	// A removed device makes nothing: the game is to hear that from the
	// device's own CreateHeap
	if (device->GetDeviceRemovedReason() != S_OK)
		return false;
	zeroed_kind = !((UINT)desc->Flags & D3D12_HEAP_FLAG_CREATE_NOT_ZEROED);	// v16.1
	now = GetTickCount64();
	frame = dx12_frame;
	AcquireSRWLockExclusive(&pool_lock);
	if (pool_on) {
		for (auto &i : pool) {
			PooledHeap &kept = i.second;

			if (kept.device != device || kept.retired || !kept.unused || kept.live || !same_heap_desc(&kept.desc, desc))
				continue;
			// Rule 3: rested
			if (!pool_rested(kept, frame, now)) {
				if (nearest < 1)
					nearest = 1;	// v16.1
				continue;
			}
			// v16.1, rule 4: of the zeroed kind (the same as the
			// request's: the flags are compared), only clean and not in
			// a job; a heap in a job is not clean either
			if (kept.zeroed_kind && (!kept.clean || kept.zeroing)) {
				nearest = 2;
				continue;
			}
			// Rule 1 once more, at the moment of the hand-over (v16.1: a
			// reference that is not ours may be the game's: not clean)
			if (heap_references(kept.heap) != 1) {
				kept.clean = false;	// v16.1
				continue;
			}
			// A reference for the hand-over, taken with the lock held:
			// a thread that asks now finds this heap in use
			kept.heap->AddRef();
			kept.unused = false;
			// v16.1: the game has it from here on
			kept.clean = false;
			found_zeroed = kept.zeroed_kind;
			found = kept.heap;
			break;
		}
		// v16.1: a request of the zeroed kind that is not served, by why
		// (only while the pool is on: off, it serves none)
		if (!found && zeroed_kind)
			InterlockedIncrement64(nearest == 2 ? &pool_asked_zeroing : nearest == 1 ? &pool_asked_resting : &pool_asked_none);
	}
	ReleaseSRWLockExclusive(&pool_lock);
	if (!found)
		return false;
	// The game's reference is the one QueryInterface counts
	hr = found->QueryInterface(riid, ppvHeap);
	found->Release();
	if (FAILED(hr))
		return false;
	InterlockedIncrement64(&pool_handed_back);
	if (found_zeroed)
		InterlockedIncrement64(&pool_handed_zeroed);	// v16.1
	return true;
}

// With pool_lock held: a heap more may be followed now (the tests of
// Dx12PoolHeap, v16.2 also those of a heap made ahead): the pool is on, has
// not POOL_MAX_HEAPS, no more than POOL_MAX_UNUSED_BYTES is unused, and the
// upkeep ran within POOL_UPKEEP_STALE_MS. more_unused: the bytes the heap
// adds to the unused ones at once: 0 for a heap of the game's (it holds it),
// its size for one made ahead, which must fit under the cap whole (else the
// upkeep would let go of an older, clean heap for it).
static bool pool_takes_more(UINT64 more_unused)
{
	return pool_on && pool.size() < POOL_MAX_HEAPS && pool_unused_bytes + more_unused <= POOL_MAX_UNUSED_BYTES
		&& pool_upkeep_time && GetTickCount64() - pool_upkeep_time < POOL_UPKEEP_STALE_MS;
}

// v16.2, see POOL_AHEAD_MAX_HEAPS (a followed heap has POOL_MIN_HEAP_BYTES or
// more, so nothing is divided by 0). 0: none of this description is made
// ahead (a heap above 128 MB).
static size_t pool_ahead_room(const D3D12_HEAP_DESC *desc)
{
	UINT64 room = POOL_AHEAD_MAX_BYTES / desc->SizeInBytes;

	if (room < POOL_AHEAD_MIN_ROOM)
		return 0;
	return room < POOL_AHEAD_MAX_HEAPS ? (size_t)room : POOL_AHEAD_MAX_HEAPS;
}

// v16.2, with pool_lock held: the heaps of this description that the pool
// follows for this device (not the retired ones); *queued = those of them of
// the zeroed kind that wait for their zeroing or are in it (unused, rested,
// not clean: what Dx12PooledHeap counts as "waiting for or in a zeroing";
// one that still rests is not among them)
static size_t pool_like(ID3D12Device *device, const D3D12_HEAP_DESC *desc, size_t *queued)
{
	ULONGLONG now = GetTickCount64();
	UINT frame = dx12_frame;
	size_t have = 0;

	*queued = 0;
	for (auto &i : pool) {
		const PooledHeap &kept = i.second;

		if (kept.device != device || kept.retired || !same_heap_desc(&kept.desc, desc))
			continue;
		have++;
		if (kept.zeroed_kind && kept.unused && !kept.clean && (kept.zeroing || pool_rested(kept, frame, now)))
			(*queued)++;
	}
	return have;
}

void Dx12PoolHeap(ID3D12Device *device, const D3D12_HEAP_DESC *desc, void **ppvHeap)
{
	ID3D12Heap *heap = NULL;
	bool keep = false;
	// v16.2: this call orders heaps made ahead (rule 5)
	bool ahead = false;
	UINT why;

	if (!ppvHeap || !*ppvHeap || !desc)
		return;
	// v15.1: a heap not followed is noted with why, see pool_note_turned_down
	why = pool_why_not(desc);
	if (why) {
		pool_note_turned_down(desc, why);
		return;
	}
	if (FAILED(((IUnknown*)*ppvHeap)->QueryInterface(IID_PPV_ARGS(&heap))))
		return;
	AcquireSRWLockExclusive(&pool_lock);
	// v16.1: nor while more than POOL_MAX_UNUSED_BYTES is unused, as the last
	// upkeep found it. A heap of the zeroed kind is not handed back at once
	// (rest, then its job, one at a time), so requests that come faster than
	// that would each make a heap to follow, up to POOL_MAX_HEAPS of them
	// (16 GB at 64 MB each), and the upkeep lets go of one a second only.
	// The report's "did not keep" line names such a heap "too much unused".
	if (pool_takes_more(0)) {
		PooledHeap kept = {};

		kept.heap = heap;
		kept.device = device;
		kept.desc = *desc;
		// v16.1, rule 4: the game holds it, so it is not clean, though
		// Windows zeroed it
		kept.zeroed_kind = !((UINT)desc->Flags & D3D12_HEAP_FLAG_CREATE_NOT_ZEROED);
		kept.clean = false;
		kept.zeroing = false;
		pool[heap] = kept;
		keep = true;
		// v16.2, rule 5: the game made this heap of the zeroed kind itself
		// (it asked Dx12PooledHeap first: none was clean), which cost it
		// about a present. So that its next requests find a clean one, a
		// job makes more of this description: up to half the room if the
		// pool follows fewer (this one counted), else POOL_AHEAD_MORE,
		// never past the room (none at all for a heap above 128 MB, see
		// pool_ahead_room). Not while a heap of this description waits
		// for its zeroing or is in it: the zeroing is what is short then,
		// and more heaps would only wait behind those. Ordered here, after
		// the game's own CreateHeap returned: its description is one the
		// device takes, and the job does not start beside that call (a
		// later CreateHeap of the game can still meet the job's).
		if (kept.zeroed_kind && !pool_ahead_busy) {
			size_t queued, have = pool_like(device, desc, &queued), room = pool_ahead_room(desc);

			if (!queued && have < room) {
				pool_ahead.device = device;
				pool_ahead.desc = *desc;
				pool_ahead.count = have < room / 2 ? room / 2 - have : POOL_AHEAD_MORE;
				if (pool_ahead.count > room - have)
					pool_ahead.count = room - have;
				pool_ahead_busy = true;
				ahead = true;
			}
		}
	} else {
		why = !pool_on ? POOL_WHY_OFF : pool.size() >= POOL_MAX_HEAPS ? POOL_WHY_FULL
			: pool_unused_bytes > POOL_MAX_UNUSED_BYTES ? POOL_WHY_UNUSED : POOL_WHY_NO_UPKEEP;
	}
	ReleaseSRWLockExclusive(&pool_lock);
	// v16.2: the job, after the lock, with a reference to the device for it
	// (the caller's device is alive in this call). A submit that fails only
	// takes the order back.
	if (ahead) {
		device->AddRef();
		if (!TrySubmitThreadpoolCallback(pool_ahead_work, NULL, NULL)) {
			device->Release();
			pool_ahead_end();
		}
	}
	if (keep) {
		InterlockedIncrement64(&pool_taken_up);
	} else {
		heap->Release();
		pool_note_turned_down(desc, why);
	}
}

static void pool_uncount(ID3D12Heap *heap)
{
	AcquireSRWLockShared(&pool_lock);
	auto i = pool.find(heap);
	if (i != pool.end())
		InterlockedDecrement(&i->second.live);
	ReleaseSRWLockShared(&pool_lock);
}

static void pool_note_age(volatile LONG64 *slot, LONG64 age)
{
	LONG64 seen = *slot;

	while (age < seen) {
		LONG64 was = InterlockedCompareExchange64(slot, age, seen);

		if (was == seen)
			break;
		seen = was;
	}
}

// From resource_destroyed, with no lock of the tracker's held: a placed
// resource of a followed heap is gone
static void pool_resource_gone(ID3D12Heap *heap, ULONGLONG born)
{
	LONG64 age = (LONG64)(GetTickCount64() - born);

	pool_note_age(&pool_youngest_line, age);
	pool_note_age(&pool_youngest_ever, age);
	pool_uncount(heap);
}

static void pool_retire(ID3D12Heap *heap)
{
	AcquireSRWLockExclusive(&pool_lock);
	auto i = pool.find(heap);
	if (i != pool.end())
		i->second.retired = true;
	ReleaseSRWLockExclusive(&pool_lock);
}

void Dx12PoolPlaced(ID3D12Heap *heap, void **ppvResource)
{
	ID3D12Resource *resource = NULL;
	bool kept = false, noted = false;

	if (!heap || !ppvResource || !*ppvResource)
		return;
	AcquireSRWLockShared(&pool_lock);
	auto i = pool.find(heap);
	if (i != pool.end()) {
		InterlockedIncrement(&i->second.live);
		kept = true;
	}
	ReleaseSRWLockShared(&pool_lock);
	if (!kept)
		return;

	// The resource's record says which heap to tell of its end, see
	// resource_destroyed. Dx12TrackResource made the record just now.
	if (SUCCEEDED(((IUnknown*)*ppvResource)->QueryInterface(IID_PPV_ARGS(&resource)))) {
		ResourceShard *shard = shard_of(resource);

		AcquireSRWLockExclusive(&shard->lock);
		auto record = shard->resources.find(resource);
		if (record != shard->resources.end()) {
			record->second.pooled_heap = heap;
			noted = true;
		}
		ReleaseSRWLockExclusive(&shard->lock);
		resource->Release();
	}
	// Without a record nothing will tell of its end. The heap is never
	// handed back then, and its count is taken back, so that the heap is
	// let go once the game has let go of it: as without the pool.
	if (!noted) {
		pool_uncount(heap);
		pool_retire(heap);
	}
}

void Dx12PoolEvicted(ID3D12Pageable *object)
{
	// Only compared with the followed heaps: an object of another kind is
	// not among them
	pool_retire(static_cast<ID3D12Heap*>(object));
}

static VOID CALLBACK pool_release_work(PTP_CALLBACK_INSTANCE instance, PVOID context)
{
	((ID3D12Heap*)context)->Release();
}

// v16.1: the end of a zeroing job (rule 4, ResourceTracker.h), called after the job let go of its reference to
// the heap, so that the upkeep, which looks at the references of every heap
// not marked zeroing, never sees the job's. The heap is still followed: one
// marked zeroing is never let go, and the pool's own reference keeps it.
// ok: zeroed whole, so clean. Else retired (never handed back, let go first
// by the upkeep), or with retire false (the job never ran) only no longer
// zeroing.
static void pool_zero_done(ID3D12Heap *heap, bool ok, bool retire)
{
	AcquireSRWLockExclusive(&pool_lock);
	auto i = pool.find(heap);
	if (i != pool.end()) {
		i->second.zeroing = false;
		if (ok)
			i->second.clean = true;
		else if (retire)
			i->second.retired = true;
	}
	pool_zero_busy = false;
	ReleaseSRWLockExclusive(&pool_lock);
}

// v16.1: a zeroing job, started by the upkeep on a thread of the system's
// pool; context = the heap, with the reference the upkeep took for the job
// under pool_lock. No lock of ours is held in any D3D12 call. Only the memset
// runs at below-normal priority: the calls around it enter the D3D12 runtime,
// the driver and VidMm, whose locks the game's threads take as well, and a low
// thread pushed off the CPU while it holds one would stall them (the stall
// this pool is there to take away). heap->GetDevice gives the real
// device (the proxy hands the game the device's own heaps), so the buffer
// below is none of the game's: not tracked, not counted as live. An upload
// heap holds only buffers in GENERIC_READ, which the GPU never writes, and
// the CPU writes them only through Map: after the memset the heap reads
// zero. The memset writes only (write-combined memory is not to be read).
static VOID CALLBACK pool_zero_work(PTP_CALLBACK_INSTANCE instance, PVOID context)
{
	ID3D12Heap *heap = (ID3D12Heap*)context;
	UINT64 bytes = heap->GetDesc().SizeInBytes;
	HANDLE thread = GetCurrentThread();
	int priority;
	ID3D12Device *device = NULL;
	ID3D12Resource *buffer = NULL;
	D3D12_RESOURCE_DESC buffer_desc = {};
	D3D12_RANGE none = { 0, 0 };
	void *cpu = NULL;
	LONG64 began, mapped = 0, set = 0, ended;
	bool ok = false;

	buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer_desc.Alignment = 0;
	buffer_desc.Width = bytes;
	buffer_desc.Height = 1;
	buffer_desc.DepthOrArraySize = 1;
	buffer_desc.MipLevels = 1;
	buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
	buffer_desc.SampleDesc.Count = 1;
	buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	buffer_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
	began = Dx12AllocClock();
	// (A heap too big for this build's address space fails, as Map would)
	if ((UINT64)(size_t)bytes == bytes && SUCCEEDED(heap->GetDevice(IID_PPV_ARGS(&device)))) {
		// A removed device: no job, the heap is retired
		if (device->GetDeviceRemovedReason() == S_OK
		    && SUCCEEDED(device->CreatePlacedResource(heap, 0, &buffer_desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
				IID_PPV_ARGS(&buffer)))) {
			// Nothing is read
			if (SUCCEEDED(buffer->Map(0, &none, &cpu))) {
				if (cpu) {
					mapped = Dx12AllocClock();
					priority = GetThreadPriority(thread);
					if (priority != THREAD_PRIORITY_ERROR_RETURN)
						SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
					memset(cpu, 0, (size_t)bytes);
					// The write-combined stores reach memory before
					// the heap can be clean
					_mm_sfence();
					// The old priority back before any call that may
					// take a lock (Unmap and the Releases below, then
					// pool_lock)
					if (priority != THREAD_PRIORITY_ERROR_RETURN)
						SetThreadPriority(thread, priority);
					set = Dx12AllocClock();
					ok = true;
				}
				// NULL: all of it was written
				buffer->Unmap(0, NULL);
			}
			buffer->Release();
		}
		device->Release();
	}
	ended = Dx12AllocClock();
	if (ok) {
		LONG64 longest = pool_zero_longest_line, took = ended - began;

		InterlockedExchangeAdd64(&pool_zero_bytes, (LONG64)bytes);
		InterlockedExchangeAdd64(&pool_zero_setup_ticks, mapped - began);
		InterlockedExchangeAdd64(&pool_zero_memset_ticks, set - mapped);
		while (took > longest) {
			LONG64 was = InterlockedCompareExchange64(&pool_zero_longest_line, took, longest);

			if (was == longest)
				break;
			longest = was;
		}
		// The count last: the report reads it first (Dx12ReportAllocations)
		InterlockedIncrement64(&pool_zeroed);
	} else {
		InterlockedIncrement64(&pool_zero_failed);
	}
	// Our reference first, then the mark: see pool_zero_done
	heap->Release();
	pool_zero_done(heap, ok, true);
}

// v16.2: the order is done or was taken back
static void pool_ahead_end()
{
	AcquireSRWLockExclusive(&pool_lock);
	pool_ahead_busy = false;
	ReleaseSRWLockExclusive(&pool_lock);
}

// v16.2, rule 5 (ResourceTracker.h): the job that makes heaps ahead, on a
// thread of the system's pool, ordered by Dx12PoolHeap (pool_ahead; the
// device there is the real one, with a reference for this job). Each heap is
// made as the game made its own (the same description on the same device)
// and put among the followed ones as unused, rested (it was never in use: no
// work of the GPU can touch it) and NOT clean: the upkeep's zeroing job
// (pool_zero_work) is what makes it clean, and with its memset pays for the
// first touch of the new memory, which is the cost a new heap has for the
// game. So rule 4 holds for it as for any other, and no heap is ever handed
// back that pool_zero_work did not write whole. Not at a lower priority:
// CreateHeap takes locks the game's threads take too. No lock of ours is held
// in any D3D12 call. Before each heap, and again when it is put in, the tests
// of a heap that is taken up (pool_takes_more, with the heap's size: it comes
// in unused) and the room of the description are asked: the pool may have
// been turned off or filled since the order, and the game may have made heaps
// of its own meanwhile. It stops at the first heap that is not to be made,
// cannot be made or cannot be kept.
static VOID CALLBACK pool_ahead_work(PTP_CALLBACK_INSTANCE instance, PVOID context)
{
	ID3D12Device *device = pool_ahead.device;
	D3D12_HEAP_DESC desc = pool_ahead.desc;
	size_t count = pool_ahead.count, room = pool_ahead_room(&desc), queued, n;

	for (n = 0; n < count; n++) {
		ID3D12Heap *heap = NULL;
		LONG64 began, took, longest;
		bool go, keep = false;

		// Only read: shared
		AcquireSRWLockShared(&pool_lock);
		go = pool_takes_more(desc.SizeInBytes) && pool_like(device, &desc, &queued) < room;
		ReleaseSRWLockShared(&pool_lock);
		// A removed device makes nothing
		if (!go || device->GetDeviceRemovedReason() != S_OK)
			break;
		began = Dx12AllocClock();
		if (FAILED(device->CreateHeap(&desc, IID_PPV_ARGS(&heap))) || !heap) {
			// Counted unless the device was removed under the call
			if (device->GetDeviceRemovedReason() == S_OK)
				InterlockedIncrement64(&pool_ahead_failed);
			break;
		}
		took = Dx12AllocClock() - began;
		AcquireSRWLockExclusive(&pool_lock);
		if (pool_takes_more(desc.SizeInBytes) && pool_like(device, &desc, &queued) < room) {
			PooledHeap kept = {};

			kept.heap = heap;
			kept.device = device;
			kept.desc = desc;
			// Unused and rested from the start (pool_rested: the presents
			// and the time have passed; the fence is not asked then)
			kept.unused = true;
			kept.unused_frame = dx12_frame - POOL_REST_FRAMES;
			kept.unused_fence = 0;
			kept.unused_since = GetTickCount64() - POOL_REST_MAX_MS;
			kept.zeroed_kind = true;
			kept.clean = false;
			kept.zeroing = false;
			pool[heap] = kept;
			// The upkeep's counts, which pool_takes_more asks, with
			// this heap in them until the next upkeep counts anew:
			// the job's heaps stop at the unused cap as the game's do
			pool_followed++;
			pool_followed_bytes += desc.SizeInBytes;
			pool_unused++;
			pool_unused_bytes += desc.SizeInBytes;
			keep = true;
		}
		ReleaseSRWLockExclusive(&pool_lock);
		if (!keep) {
			heap->Release();
			break;
		}
		InterlockedExchangeAdd64(&pool_ahead_bytes, (LONG64)desc.SizeInBytes);
		InterlockedExchangeAdd64(&pool_ahead_ticks, took);
		longest = pool_ahead_longest_line;
		while (took > longest) {
			LONG64 was = InterlockedCompareExchange64(&pool_ahead_longest_line, took, longest);

			if (was == longest)
				break;
			longest = was;
		}
		// The count last: the report reads it first (Dx12ReportAllocations)
		InterlockedIncrement64(&pool_ahead_made);
	}
	device->Release();
	pool_ahead_end();
}

void Dx12HeapPoolUpkeep()
{
	static ULONGLONG last_let_go;
	ULONGLONG now = GetTickCount64();
	UINT frame = dx12_frame;
	UINT64 fence = dx12_shim ? Dx12ShimPendingFence() : 0;
	UINT64 bytes = 0, unused = 0, unused_bytes = 0;
	PooledHeap *oldest = NULL, *retired = NULL, *leave = NULL;
	ID3D12Heap *gone = NULL;
	// v16.1: the heap a zeroing job starts on, with its reference for the job
	ID3D12Heap *zero = NULL;

	AcquireSRWLockExclusive(&pool_lock);
	pool_upkeep_time = now;
	for (auto &i : pool) {
		PooledHeap &kept = i.second;

		bytes += kept.desc.SizeInBytes;
		// v16.1: a heap in a zeroing job is unused (the job started only on
		// an unused one, and nothing hands it back meanwhile). Its
		// references are not looked at (the job's own is among them) and
		// it is never let go.
		if (kept.zeroing) {
			unused++;
			unused_bytes += kept.desc.SizeInBytes;
			continue;
		}
		// Rules 1 and 2
		if (kept.live || heap_references(kept.heap) != 1) {
			kept.unused = false;
			// v16.1, rule 4: the game has it
			kept.clean = false;
			continue;
		}
		if (!kept.unused) {
			kept.unused = true;
			kept.unused_frame = frame;
			kept.unused_fence = fence;
			kept.unused_since = now;
		}
		unused++;
		unused_bytes += kept.desc.SizeInBytes;
		// v16.1: one zeroing job at a time, started on the first heap of
		// the zeroed kind that is unused (just now: rules 1 and 2), rested
		// as a hand-back needs it (rule 3), not clean and not retired, with
		// the pool on. Marked zeroing here, under the lock: from now on no
		// hand-back takes it (Dx12PooledHeap runs under it as well) and
		// it is not chosen below to be let go.
		if (!zero && !pool_zero_busy && pool_on && kept.zeroed_kind && !kept.clean && !kept.retired
		    && pool_rested(kept, frame, now)) {
			kept.zeroing = true;
			kept.heap->AddRef();
			pool_zero_busy = true;
			zero = kept.heap;
			continue;
		}
		if (kept.retired)
			retired = &kept;
		if (!oldest || kept.unused_since < oldest->unused_since)
			oldest = &kept;
	}
	// One heap a second at most is let go: a retired one first, else the
	// one unused longest if its time is up, the pool is off, or too much
	// is unused (v16.1: never one in a zeroing job, nor the one whose job
	// starts now: the loop above leaves them out of both)
	if (now - last_let_go >= 1000) {
		if (retired)
			leave = retired;
		// (v16.2: its time is up only while more than
		// POOL_KEEP_UNUSED_BYTES is unused)
		else if (oldest && (!pool_on || unused_bytes > POOL_MAX_UNUSED_BYTES
				|| (unused_bytes > POOL_KEEP_UNUSED_BYTES && now - oldest->unused_since >= POOL_IDLE_MS)))
			leave = oldest;
		if (leave) {
			gone = leave->heap;
			bytes -= leave->desc.SizeInBytes;
			unused--;
			unused_bytes -= leave->desc.SizeInBytes;
			pool.erase(gone);
			last_let_go = now;
		}
	}
	pool_followed = pool.size();
	pool_followed_bytes = bytes;
	pool_unused = unused;
	pool_unused_bytes = unused_bytes;
	ReleaseSRWLockExclusive(&pool_lock);

	// The destroy of a 64 MB heap cost SAMPLE 19's render thread 1.4 ms:
	// on a thread of the system's pool, not at this present. No lock of
	// ours is held, and the end of a heap only reaches heap_destroyed,
	// which takes none.
	if (gone) {
		InterlockedIncrement64(&pool_let_go);
		if (!TrySubmitThreadpoolCallback(pool_release_work, gone, NULL))
			gone->Release();
	}
	// v16.1: the zeroing job, after the lock. A submit that fails only
	// takes the mark back (the heap is not retired): a later upkeep tries
	// again.
	if (zero && !TrySubmitThreadpoolCallback(pool_zero_work, zero, NULL)) {
		zero->Release();
		pool_zero_done(zero, false, false);
	}
}

// Appends to out, which holds size chars and has *used of them. What does not
// fit is left out: the report's lines are cut at 1024 chars (note() in
// HashDump.cpp), newline and all.
static void alloc_append(char *out, size_t size, size_t *used, const char *format, ...)
{
	va_list args;
	int n;

	if (*used + 1 >= size)
		return;
	va_start(args, format);
	n = _vsnprintf_s(out + *used, size - *used, _TRUNCATE, format, args);
	va_end(args);
	*used = n < 0 ? size - 1 : *used + n;
}

static void append_shape(char *out, size_t size, size_t *used, const AllocShape *shape)
{
	static const char *const kinds[] = { "heap", "committed", "placed", "reserved" };
	static const char *const heaps[] = { "", " default", " upload", " readback", " custom", " gpu-upload" };
	UINT kind = shape->a & 15, heap = shape->a >> 4 & 15, dimension = shape->a >> 8 & 15, format = shape->a >> 12 & 0xffff;
	const char *heap_name = heap < ARRAYSIZE(heaps) ? heaps[heap] : " ?";

	if (kind == DX12_ALLOC_HEAP)
		alloc_append(out, size, used, "%lld x heap%s %llu B flags 0x%x", shape->made, heap_name, shape->b, format);
	else if (dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
		alloc_append(out, size, used, "%lld x %s%s buffer %llu B", shape->made, kinds[kind & 3], heap_name, shape->b);
	else
		alloc_append(out, size, used, "%lld x %s%s texture %ux%ux%u format %u", shape->made, kinds[kind & 3], heap_name,
			(UINT)(shape->b >> 32), (UINT)(shape->b >> 16 & 0xffff), (UINT)(shape->b & 0xffff), format);
}

// v15.1: a shape the pool did not keep, see pool_note_turned_down. The numbers
// are D3D12's: type 2 = UPLOAD, 5 = GPU_UPLOAD; flags 0x1000 = CREATE_NOT_ZEROED.
static void append_turned_down(char *out, size_t size, size_t *used, const TurnedDown *shape)
{
	// v16.1: "no CREATE_NOT_ZEROED" is never named any more (POOL_WHY_ZEROED
	// is not set), and stays so that the bits keep their names
	static const char *const whys[] = { "not UPLOAD", "no CREATE_NOT_ZEROED", "a flag never kept", "under 4 MB",
		"pool off", "pool full", "no upkeep", "too much unused" };
	const D3D12_HEAP_DESC *d = &shape->desc;
	const char *comma = " ";
	UINT bit;

	alloc_append(out, size, used, "%lld x type %u flags 0x%x %llu B (alignment %llu, CPU page %u, memory pool %u, nodes %u/%u),"
		" why:", shape->count, (UINT)d->Properties.Type, (UINT)d->Flags, d->SizeInBytes, d->Alignment,
		(UINT)d->Properties.CPUPageProperty, (UINT)d->Properties.MemoryPoolPreference, d->Properties.CreationNodeMask,
		d->Properties.VisibleNodeMask);
	for (bit = 0; bit < ARRAYSIZE(whys); bit++) {
		if (shape->why & 1u << bit) {
			alloc_append(out, size, used, "%s%s", comma, whys[bit]);
			comma = " + ";
		}
	}
}

void Dx12ReportAllocations()
{
	static ULONGLONG last, last_line;
	static LONG64 presents, frequency;
	static LONG64 seen_heaps_destroyed, seen_heaps_young, seen_resources_destroyed, seen_resources_young;
	static LONG64 seen_handed_back, seen_taken_up;	// v13.5
	LONG64 handed_back, taken_up, let_go, youngest_line, youngest_ever;
	LONG64 handed_zeroed;	// v16.1
	UINT64 followed, followed_bytes, unused, unused_bytes;
	AllocCounts line[DX12_ALLOC_KINDS];
	AllocShape shapes[ARRAYSIZE(alloc_shapes)];
	LONG64 total[DX12_ALLOC_KINDS], made = 0, other_shapes;
	LONG64 heaps_destroyed, heaps_young, resources_destroyed, resources_young;
	char text[1000];
	ULONGLONG now;
	size_t i, k, used = 0;

	presents++;
	alloc_present_thread = (LONG)GetCurrentThreadId();
	frame_times_note();	// v16.3
	now = GetTickCount64();
	if (!last_line)
		last_line = now;
	if (now - last < 5000)
		return;
	last = now;
	// v16.3: every 5 seconds, whatever was made or not
	frame_times_report(presents);
	Dx12TricksReport(presents);	// v16.5: and the state of the tricks, if any is in play

	// Young before destroyed: a destroy between the two reads then makes
	// "destroyed" one too high for this line, never "young" higher than it
	heaps_young = alloc_heaps_young;
	heaps_destroyed = alloc_heaps_destroyed;
	resources_young = alloc_resources_young;
	resources_destroyed = alloc_resources_destroyed;
	// v16.1: the zeroed ones before all of them (a hand-back counts all
	// first), so that one report never shows more handed back zeroed than
	// handed back
	handed_zeroed = pool_handed_zeroed;
	handed_back = pool_handed_back;
	taken_up = pool_taken_up;
	let_go = pool_let_go;

	AcquireSRWLockExclusive(&alloc_lock);
	for (k = 0; k < DX12_ALLOC_KINDS; k++)
		made += alloc_line[k].made;
	if (!made && heaps_destroyed == seen_heaps_destroyed && resources_destroyed == seen_resources_destroyed
	    && handed_back == seen_handed_back) {
		ReleaseSRWLockExclusive(&alloc_lock);
		return;
	}
	memcpy(line, alloc_line, sizeof(line));
	memcpy(shapes, alloc_shapes, sizeof(shapes));
	memcpy(total, alloc_total, sizeof(total));
	memset(alloc_line, 0, sizeof(alloc_line));
	memset(alloc_shapes, 0, sizeof(alloc_shapes));
	ReleaseSRWLockExclusive(&alloc_lock);

	if (!frequency) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		frequency = f.QuadPart;
	}

	// session_report.py and check.sh (allocs) read both lines
	const AllocCounts *h = &line[DX12_ALLOC_HEAP];
	alloc_append(text, sizeof(text), &used, "Game allocations (v13.4): at present %lld, in %.1f s: heaps %lld made (upload %lld,"
		" default %lld, other %lld; %.1f MB; %.2f ms in the calls, the longest %.2f ms; %lld on the present's thread) and"
		" %lld destroyed (%lld under 2 s old)", presents, (now - last_line) / 1000.0, h->made, h->by_heap[0], h->by_heap[1],
		h->by_heap[2], h->bytes / 1048576.0, h->ticks * 1000.0 / frequency, h->worst * 1000.0 / frequency,
		h->on_present_thread, heaps_destroyed - seen_heaps_destroyed, heaps_young - seen_heaps_young);
	for (k = DX12_ALLOC_COMMITTED; k <= DX12_ALLOC_PLACED; k++) {
		const AllocCounts *c = &line[k];
		alloc_append(text, sizeof(text), &used, "; %s %lld (upload %lld, default %lld, other %lld; buffers %.1f MB; %.2f ms,"
			" the longest %.2f ms; %lld on the present's thread)", k == DX12_ALLOC_COMMITTED ? "committed" : "placed", c->made,
			c->by_heap[0], c->by_heap[1], c->by_heap[2], c->bytes / 1048576.0, c->ticks * 1000.0 / frequency,
			c->worst * 1000.0 / frequency, c->on_present_thread);
	}
	alloc_append(text, sizeof(text), &used, "; reserved %lld; resources destroyed %lld (%lld under 2 s old); made most: ",
		line[DX12_ALLOC_RESERVED].made, resources_destroyed - seen_resources_destroyed,
		resources_young - seen_resources_young);
	// The three shapes made most often, and how many were of other shapes
	other_shapes = made;
	for (k = 0; k < 3; k++) {
		AllocShape *best = NULL;
		for (i = 0; i < ARRAYSIZE(shapes); i++) {
			if (shapes[i].made && (!best || shapes[i].made > best->made))
				best = &shapes[i];
		}
		if (!best)
			break;
		if (k)
			alloc_append(text, sizeof(text), &used, ", ");
		append_shape(text, sizeof(text), &used, best);
		other_shapes -= best->made;
		best->made = 0;
	}
	if (!k)
		alloc_append(text, sizeof(text), &used, "nothing");
	alloc_append(text, sizeof(text), &used, " (%lld of other shapes)", other_shapes);
	// The line ends in a newline whatever was cut of it
	if (used > sizeof(text) - 2)
		used = sizeof(text) - 2;
	text[used] = 10;
	text[used + 1] = 0;
	Dx12ReportNote("%s", text);
	Dx12ReportNote("Game allocations since the start (v13.4): at present %lld: heaps %lld made and %lld destroyed (%lld under"
		" 2 s old), committed %lld, placed %lld, reserved %lld, resources destroyed %lld (%lld under 2 s old)\n",
		presents, total[DX12_ALLOC_HEAP], heaps_destroyed, heaps_young, total[DX12_ALLOC_COMMITTED],
		total[DX12_ALLOC_PLACED], total[DX12_ALLOC_RESERVED], resources_destroyed, resources_young);
	// v13.5 / v13.6: the followed heaps, when there are or were any
	// (session_report.py and check.sh pool read the line). "Handed back" is
	// the times the game asked for a heap and got one it had let go of:
	// creations that did not happen. The youngest buffer: see
	// pool_youngest_line; -1 = none was destroyed.
	AcquireSRWLockShared(&pool_lock);
	followed = pool_followed;
	followed_bytes = pool_followed_bytes;
	unused = pool_unused;
	unused_bytes = pool_unused_bytes;
	ReleaseSRWLockShared(&pool_lock);
	if (followed || taken_up || handed_back) {
		youngest_line = InterlockedExchange64(&pool_youngest_line, POOL_NO_AGE);
		youngest_ever = pool_youngest_ever;
		Dx12ReportNote("Game heap pool (v13.6): at present %lld: %llu upload heaps followed (%.0f MB), %llu of them unused"
			" (%.0f MB); since the last line handed back %lld times and %lld taken up, the youngest buffer destroyed in"
			" one was %lld ms old; since the start handed back %lld times, %lld taken up, %lld let go, the youngest buffer"
			" %lld ms old\n",
			presents, followed, followed_bytes / 1048576.0, unused, unused_bytes / 1048576.0,
			handed_back - seen_handed_back, taken_up - seen_taken_up, youngest_line == POOL_NO_AGE ? -1 : youngest_line,
			handed_back, taken_up, let_go, youngest_ever == POOL_NO_AGE ? -1 : youngest_ever);
	}
	// v16.1: the zeroing of the heaps made without CREATE_NOT_ZEROED (rule 4,
	// ResourceTracker.h), when a count since the last line is not zero
	// (session_report.py and check.sh pool-zero read the line). "Asked" =
	// requests of that kind the pool could not serve, by why: resting =
	// a matching unused heap has not rested; waiting for or in a zeroing = a
	// matching rested one is not clean yet; none kept = no matching unused
	// heap. Times: setup = GetDevice to Map returned, memset = the memset and
	// its sfence, the longest job = GetDevice to the buffer's and device's
	// Release. Counts that move while no line is written (the gate above)
	// go into the next one.
	{
		static LONG64 seen_zeroed, seen_zero_bytes, seen_zero_setup, seen_zero_memset, seen_handed_zeroed;
		static LONG64 seen_asked_resting, seen_asked_zeroing, seen_asked_none;
		// The count before the bytes and times: a job adds those first and
		// counts itself last, so a line never has a job without its bytes
		LONG64 zeroed = pool_zeroed;
		LONG64 asked_resting = pool_asked_resting, asked_zeroing = pool_asked_zeroing, asked_none = pool_asked_none;
		LONG64 zero_failed = pool_zero_failed;
		LONG64 zero_setup = pool_zero_setup_ticks, zero_memset = pool_zero_memset_ticks, zero_bytes = pool_zero_bytes;
		LONG64 asked_line = asked_resting - seen_asked_resting + asked_zeroing - seen_asked_zeroing + asked_none - seen_asked_none;

		if (zeroed != seen_zeroed || handed_zeroed != seen_handed_zeroed || asked_line) {
			LONG64 longest = InterlockedExchange64(&pool_zero_longest_line, 0);

			Dx12ReportNote("Game heap pool zeroing (v16.1): at present %u: since the last line %lld heaps zeroed (%.1f MB;"
				" setup %.2f ms, memset %.2f ms, the longest job %.2f ms), %lld handed back zeroed, %lld asked while none"
				" was clean (%lld resting, %lld waiting for or in a zeroing, %lld none kept); since the start %lld zeroed"
				" (%.1f MB), %lld handed back zeroed, %lld asked while none was clean, %lld zeroings failed\n",
				(UINT)presents, zeroed - seen_zeroed, (zero_bytes - seen_zero_bytes) / 1048576.0,
				(zero_setup - seen_zero_setup) * 1000.0 / frequency, (zero_memset - seen_zero_memset) * 1000.0 / frequency,
				longest * 1000.0 / frequency, handed_zeroed - seen_handed_zeroed, asked_line,
				asked_resting - seen_asked_resting, asked_zeroing - seen_asked_zeroing, asked_none - seen_asked_none,
				zeroed, zero_bytes / 1048576.0, handed_zeroed, asked_resting + asked_zeroing + asked_none, zero_failed);
			seen_zeroed = zeroed;
			seen_zero_bytes = zero_bytes;
			seen_zero_setup = zero_setup;
			seen_zero_memset = zero_memset;
			seen_handed_zeroed = handed_zeroed;
			seen_asked_resting = asked_resting;
			seen_asked_zeroing = asked_zeroing;
			seen_asked_none = asked_none;
		}
	}
	// v16.2: the heaps made ahead (rule 5, pool_ahead_work), when one was
	// made or could not be made since the last line. Their zeroing is in the
	// line above, as any heap's. Counts that move while no line is written
	// (the gate above) go into the next one, and a line written while the
	// job is between a heap's bytes and its count has that heap's MB one
	// line early (the totals since the start are right).
	{
		static LONG64 seen_ahead, seen_ahead_bytes, seen_ahead_ticks, seen_ahead_failed;
		// The count before the bytes and the time, as above
		LONG64 ahead = pool_ahead_made;
		LONG64 ahead_failed = pool_ahead_failed;
		LONG64 ahead_bytes = pool_ahead_bytes, ahead_ticks = pool_ahead_ticks;

		if (ahead != seen_ahead || ahead_failed != seen_ahead_failed) {
			LONG64 longest = InterlockedExchange64(&pool_ahead_longest_line, 0);

			Dx12ReportNote("Game heap pool made ahead (v16.2): at present %u: since the last line %lld heaps made ahead (%.1f MB;"
				" CreateHeap %.2f ms, the longest %.2f ms); since the start %lld made ahead (%.1f MB), %lld could not be made\n",
				(UINT)presents, ahead - seen_ahead, (ahead_bytes - seen_ahead_bytes) / 1048576.0,
				(ahead_ticks - seen_ahead_ticks) * 1000.0 / frequency, longest * 1000.0 / frequency,
				ahead, ahead_bytes / 1048576.0, ahead_failed);
			seen_ahead = ahead;
			seen_ahead_bytes = ahead_bytes;
			seen_ahead_ticks = ahead_ticks;
			seen_ahead_failed = ahead_failed;
		}
	}
	// v15.1 (diagnostic): the game's upload heaps the pool did not keep, when
	// one was since the last line: by shape and why, since the start
	// (session_report.py prints the last such line)
	{
		static LONG64 seen_turned_down;
		TurnedDown downs[POOL_TURNED_DOWN_SHAPES];
		LONG64 down_total, down_other;

		AcquireSRWLockShared(&pool_lock);
		memcpy(downs, pool_turned_down, sizeof(downs));
		down_total = pool_turned_down_total;
		down_other = pool_turned_down_other;
		ReleaseSRWLockShared(&pool_lock);
		if (down_total != seen_turned_down) {
			used = 0;
			alloc_append(text, sizeof(text), &used, "Upload heaps the pool did not keep (v15.1 diagnostic): at present %lld:"
				" %lld since the last line, %lld since the start, by shape: ", presents, down_total - seen_turned_down,
				down_total);
			for (i = 0; i < POOL_TURNED_DOWN_SHAPES && downs[i].count; i++) {
				if (i)
					alloc_append(text, sizeof(text), &used, "; ");
				append_turned_down(text, sizeof(text), &used, &downs[i]);
			}
			alloc_append(text, sizeof(text), &used, " (%lld of other shapes)", down_other);
			if (used > sizeof(text) - 2)
				used = sizeof(text) - 2;
			text[used] = 10;
			text[used + 1] = 0;
			Dx12ReportNote("%s", text);
			seen_turned_down = down_total;
		}
	}
	seen_handed_back = handed_back;
	seen_taken_up = taken_up;
	seen_heaps_destroyed = heaps_destroyed;
	seen_heaps_young = heaps_young;
	seen_resources_destroyed = resources_destroyed;
	seen_resources_young = resources_young;
	last_line = now;
}

// D3D12 takes a buffer, and a texture made for simultaneous access, back to
// COMMON once the ExecuteCommandLists it was used in is done on the GPU, and
// a buffer is made in COMMON whatever the state asked for. Our lists are
// executed by calls of their own, so for them that is the state it is in.
// Upload and readback memory keep the one state they are made with.
static bool decays(const Dx12ResourceInfo &info)
{
	return info.heap_type != D3D12_HEAP_TYPE_UPLOAD && info.heap_type != D3D12_HEAP_TYPE_READBACK
		&& (info.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER
		 || (info.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS));
}

void Dx12TrackResource(REFIID riid, void **ppvResource, LONG initial_state, Dx12DHashTracking tracking = Dx12DHashTracking::none)
{
	ID3D12Resource *resource = NULL;
	D3D12_HEAP_PROPERTIES heap = {};
	Dx12ResourceInfo info = {};
	ResourceShard *shard;

	if (!ppvResource || !*ppvResource)
		return;
	if (FAILED(((IUnknown*)*ppvResource)->QueryInterface(IID_PPV_ARGS(&resource))))
		return;

	info.desc = resource->GetDesc();
	info.placed = tracking == Dx12DHashTracking::placed;
	info.serial = InterlockedIncrement64(&resource_serial);
	info.born = GetTickCount64();	// v13.4, see ALLOC_YOUNG_MS
	// Fails for reserved resources, which have no heap of their own
	if (SUCCEEDED(resource->GetHeapProperties(&heap, NULL))) {
		info.heap_type = heap.Type;
		info.cpu_accessible = heap.Type == D3D12_HEAP_TYPE_UPLOAD
			|| heap.Type == D3D12_HEAP_TYPE_READBACK
			|| heap.Type == D3D12_HEAP_TYPE_GPU_UPLOAD
			|| (heap.Type == D3D12_HEAP_TYPE_CUSTOM && heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
	}
	if (info.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
		info.va = resource->GetGPUVirtualAddress();
	if (initial_state != DX12_STATE_UNKNOWN && decays(info) && info.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
		initial_state = D3D12_RESOURCE_STATE_COMMON;
	info.state = info.top_state = initial_state;

	const bool writable = info.desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	const bool track_mips = tracking != Dx12DHashTracking::none && info.desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D
	    && info.desc.DepthOrArraySize == 1 && info.desc.SampleDesc.Count == 1
	    && !(info.desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE));
	info.dhash_output = track_mips && writable && !(info.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);

	shard = shard_of(resource);
	AcquireSRWLockExclusive(&shard->lock);
	shard->resources[resource] = info;
	shard->mips.erase(resource);
	// Subresource transitions are applied before the first upload or clear.
	// Only a single-mip output can recover its state from the resource alone.
	if (track_mips && (!writable || (info.dhash_output && info.desc.MipLevels > 1)))
		shard->mips[resource].states.fill(info.state);
	InterlockedIncrement64(texture_stamp(resource));
	InterlockedIncrement64(life_stamp(resource));	// v11.1
	ReleaseSRWLockExclusive(&shard->lock);

	if (info.va && info.heap_type != D3D12_HEAP_TYPE_READBACK) {
		AcquireSRWLockExclusive(&buffer_lock);
		// One that was at the address before and is still in the map
		// may have reached further
		auto previous = buffers.find(info.va);
		if (previous != buffers.end())
			stamp_buffer(info.va, previous->second.end);
		buffers[info.va] = { info.va + info.desc.Width, resource };
		stamp_buffer(info.va, info.va + info.desc.Width);
		ReleaseSRWLockExclusive(&buffer_lock);
	}

	Dx12NotifyDestruction(resource, resource_destroyed);

	resource->Release();
}

bool Dx12GetResourceInfo(ID3D12Resource *resource, Dx12ResourceInfo *info)
{
	ResourceShard *shard = shard_of(resource);
	bool found = false;

	if (!resource)
		return false;

	AcquireSRWLockShared(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		*info = i->second;
		found = true;
	}
	ReleaseSRWLockShared(&shard->lock);

	return found;
}

bool Dx12FindReadbackBuffer(UINT64 va, ID3D12Resource **resource, Dx12ResourceInfo *info)
{
	bool found = false;

	for (ResourceShard &shard : shards) {
		AcquireSRWLockShared(&shard.lock);
		for (const auto &entry : shard.resources) {
			const Dx12ResourceInfo &candidate = entry.second;

			if (candidate.heap_type != D3D12_HEAP_TYPE_READBACK || !candidate.va
			    || va < candidate.va || va - candidate.va >= candidate.desc.Width)
				continue;
			if (found && (candidate.va < info->va || (candidate.va == info->va && candidate.serial <= info->serial)))
				continue;
			*resource = entry.first;
			*info = candidate;
			found = true;
		}
		ReleaseSRWLockShared(&shard.lock);
	}
	return found;
}

// local change 2026-11-20 (v10.7), see ResourceTracker.h. v10.8: each thread
// keeps the answers of its last lookups, good while the stamp of the
// resource's address is what it was before the lookup (Dx12TrackResource and
// resource_destroyed both count it up, so an entry never outlives its
// resource, and none of these fields change in between): the same buffers are
// asked about every frame, and the map's find was most of the cost left (CPU
// sample 3: 0.60% of the game's render thread). v11.1: by life_stamp instead of
// texture_stamp, and 4096 entries instead of 256 (192 KB per thread, the RAM is
// there): in a fight more buffers than 256 went through here each frame and
// the misses were still 0.41% of the render thread (CPU sample 4).
struct BasicsCacheEntry {
	ID3D12Resource *resource;
	LONG64 stamp;
	Dx12ResourceBasics basics;
};
static const UINT BASICS_CACHE_BITS = 12;
static thread_local BasicsCacheEntry basics_cache[1 << BASICS_CACHE_BITS];

bool Dx12GetResourceBasics(ID3D12Resource *resource, Dx12ResourceBasics *basics)
{
	BasicsCacheEntry *cached;
	ResourceShard *shard;
	LONG64 stamp;
	bool found = false;

	if (!resource)
		return false;

	cached = &basics_cache[(((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 40) & ((1 << BASICS_CACHE_BITS) - 1)];
	stamp = *life_stamp(resource);
	if (cached->resource == resource && cached->stamp == stamp) {
		*basics = cached->basics;
		return true;
	}

	shard = shard_of(resource);
	AcquireSRWLockShared(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		basics->dimension = i->second.desc.Dimension;
		basics->heap_type = i->second.heap_type;
		basics->cpu_accessible = i->second.cpu_accessible;
		basics->width = i->second.desc.Width;
		basics->va = i->second.va;
		found = true;
	}
	ReleaseSRWLockShared(&shard->lock);

	if (found) {
		cached->resource = resource;
		cached->stamp = stamp;
		cached->basics = *basics;
	}
	return found;
}

// The resources with Evict calls held back, each with a reference of ours so
// that Dx12TakeExpiredEvictions can pass those on whatever the game does with
// it. Taken after the lock of the resource's shard.
static SRWLOCK held_lock = SRWLOCK_INIT;
static std::unordered_set<ID3D12Resource*> held_resources;

// With the shard lock held, for the first Evict held back
static void hold(ID3D12Resource *resource)
{
	resource->AddRef();
	AcquireSRWLockExclusive(&held_lock);
	held_resources.insert(resource);
	ReleaseSRWLockExclusive(&held_lock);
}

// With the shard lock held, once none is held back any longer. The caller
// releases the reference after the shard lock.
static void unhold(ID3D12Resource *resource)
{
	AcquireSRWLockExclusive(&held_lock);
	held_resources.erase(resource);
	ReleaseSRWLockExclusive(&held_lock);
}

bool Dx12GameEvict(ID3D12Pageable *object, ULONGLONG read_since, bool (*reached)(UINT64 fence))
{
	// Only a key: a heap or another pageable is simply not found
	ID3D12Resource *resource = static_cast<ID3D12Resource*>(object);
	ResourceShard *shard = shard_of(resource);
	bool held = false;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		Dx12ResourceInfo &info = i->second;

		info.game_evicted = true;
		// Once one is held back, the rest wait for
		// Dx12TakeExpiredEvictions as well
		if (info.evictions_held || (info.read_time && (info.read_time >= read_since || !reached(info.read_fence)))) {
			if (!info.evictions_held++)
				hold(resource);
			held = true;
		}
	}
	ReleaseSRWLockExclusive(&shard->lock);
	return held;
}

void Dx12GameMadeResident(ID3D12Pageable *object, bool succeeded)
{
	ID3D12Resource *resource = static_cast<ID3D12Resource*>(object);
	ResourceShard *shard = shard_of(resource);

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end())
		i->second.game_evicted = !succeeded;
	ReleaseSRWLockExclusive(&shard->lock);
}

Dx12GameReadResult Dx12GameRead(ID3D12Resource *resource, ULONGLONG now, UINT64 fence, HRESULT (*make_resident)(ID3D12Pageable *object))
{
	ResourceShard *shard = shard_of(resource);
	Dx12GameReadResult result = DX12_GAME_READ_RESIDENT;

	// Held while making it resident, so that the game's own calls for it
	// come after and see whether that worked
	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		if (i->second.game_evicted && !i->second.evictions_held) {
			result = DX12_GAME_READ_FAILED;
			if (SUCCEEDED(make_resident(resource))) {
				i->second.evictions_held = 1;
				hold(resource);
				result = DX12_GAME_READ_RESTORED;
			}
		}
		// A read left out leaves what an earlier one did
		if (result != DX12_GAME_READ_FAILED) {
			i->second.read_time = now;
			i->second.read_fence = fence;
		}
	}
	ReleaseSRWLockExclusive(&shard->lock);
	return result;
}

void Dx12TakeExpiredEvictions(ULONGLONG read_before, bool (*reached)(UINT64 fence), std::vector<Dx12HeldEviction> *expired)
{
	std::vector<ID3D12Resource*> candidates;

	AcquireSRWLockShared(&held_lock);
	candidates.assign(held_resources.begin(), held_resources.end());
	ReleaseSRWLockShared(&held_lock);

	// Alive for the reference that is held with them
	for (ID3D12Resource *resource : candidates) {
		ResourceShard *shard = shard_of(resource);

		AcquireSRWLockExclusive(&shard->lock);
		auto i = shard->resources.find(resource);
		if (i != shard->resources.end() && i->second.evictions_held
		    && i->second.read_time < read_before && reached(i->second.read_fence)) {
			expired->push_back({ resource, i->second.evictions_held });
			i->second.evictions_held = 0;
			unhold(resource);
		}
		ReleaseSRWLockExclusive(&shard->lock);
	}
}

void Dx12ApplyTransition(ID3D12Resource *resource, UINT subresource, LONG state, bool copy_queue)
{
	ResourceShard *shard = shard_of(resource);

	AcquireSRWLockShared(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		const D3D12_RESOURCE_DESC *desc = &i->second.desc;

		if (state == DX12_STATE_COPY_ACCESS) {
			auto mips = shard->mips.find(resource);
			if (mips != shard->mips.end()) {
				for (unsigned mip = 0; mip < mips->second.states.size(); ++mip) {
					auto &current = mips->second.states[mip];
					if ((subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || mip == subresource)
					    && current != DX12_STATE_UNKNOWN)
						InterlockedExchange(&current, D3D12_RESOURCE_STATE_COMMON);
				}
			}
			ReleaseSRWLockShared(&shard->lock);
			return;
		}
		if (copy_queue && state != DX12_STATE_UNKNOWN && i->second.heap_type != D3D12_HEAP_TYPE_UPLOAD
		    && i->second.heap_type != D3D12_HEAP_TYPE_READBACK)
			state = D3D12_RESOURCE_STATE_COMMON;
		const bool decay = state != DX12_STATE_UNKNOWN && decays(i->second);
		auto mips = shard->mips.find(resource);
		if (mips != shard->mips.end()) {
			LONG after = decay ? D3D12_RESOURCE_STATE_COMMON : state;
			if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
				for (auto &current : mips->second.states)
					InterlockedExchange(&current, after);
			else if (subresource < mips->second.states.size())
				InterlockedExchange(&mips->second.states[subresource], after);
		}

		if (decay) {
			state = D3D12_RESOURCE_STATE_COMMON;
			subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		}

		if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || !subresource)
			InterlockedExchange(&i->second.top_state, state);

		// A single state is all that is kept per resource, so a
		// transition of one subresource out of several leaves it
		// unknown. Depth stencil formats have a subresource per plane.
		if (subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
		    && desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER
		    && (desc->MipLevels != 1
		     || (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D && desc->DepthOrArraySize != 1)
		     || (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))
			state = DX12_STATE_UNKNOWN;

		InterlockedExchange(&i->second.state, state);
	}
	ReleaseSRWLockShared(&shard->lock);
}

// Local change 2026-11-20 (v11.2): see Dx12ApplyTransitions. What a thread
// found for a resource, good while the life_stamp of its address is what it
// was then: an entry stays where it is until its resource is destroyed (an
// unordered_map does not move its elements), and resource_destroyed counts
// the stamp up with the shard's lock held exclusively, so read under the
// shared lock an unchanged stamp means the entry is still there. 128 KB per
// thread (96 KB before v16's mips).
// v11.3: a resource that is not tracked is kept too, with info NULL - a
// resource tracked at its address later counts the stamp up - as those were
// found again for each of their transitions (CPU sample 6: the finds on misses
// were 0.21% of ZZZ's render thread).
// v16: and its entry of upstream 2b2ad534's per-mip states (shard->mips), NULL
// for none: those are only added or erased in Dx12TrackResource and
// resource_destroyed, which count the stamp up the same way.
struct TransitionCacheEntry {
	ID3D12Resource *resource;
	LONG64 stamp;
	Dx12ResourceInfo *info;
	ResourceShard::DHashMipStates *mips;	// v16
};
static const UINT TRANSITION_CACHE_BITS = 12;
static thread_local TransitionCacheEntry transition_cache[1 << TRANSITION_CACHE_BITS];

static inline TransitionCacheEntry* transition_cache_entry(ID3D12Resource *resource)
{
	return &transition_cache[(((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 40) & ((1 << TRANSITION_CACHE_BITS) - 1)];
}

// Dx12ApplyTransition's writes, without the full fence of InterlockedExchange
// and none where the state is the same: the fields are only ever replaced
// whole, and read by copying the entry (Dx12GetResourceInfo)
static inline void store_state(LONG *field, LONG state)
{
	volatile LONG *v = field;

	if (*v != state)
		*v = state;
}

// What Dx12ApplyTransition does, with the lock of the resource's shard held
// shared. v16: with upstream 2b2ad534's rules, in his order: copy_queue, the
// DX12_STATE_COPY_ACCESS marker and the per-mip states (shard->mips).
static void apply_change_locked(ResourceShard *shard, const Dx12StateChange *change, bool copy_queue)
{
	ID3D12Resource *resource = change->resource;
	TransitionCacheEntry *cached = transition_cache_entry(resource);
	LONG64 stamp = *life_stamp(resource);
	UINT subresource = change->subresource;
	LONG state = change->state;
	Dx12ResourceInfo *info;
	ResourceShard::DHashMipStates *mips;	// v16

	if (cached->resource == resource && cached->stamp == stamp) {
		info = cached->info;
		mips = cached->mips;	// v16
	} else {
		auto i = shard->resources.find(resource);
		info = i != shard->resources.end() ? &i->second : NULL;
		mips = NULL;	// v16
		if (info) {	// v16
			auto m = shard->mips.find(resource);
			if (m != shard->mips.end())
				mips = &m->second;
		}
		cached->resource = resource;
		cached->stamp = stamp;
		cached->info = info;
		cached->mips = mips;	// v16
	}
	if (!info)
		return;

	// v16: upstream 2b2ad534, as in Dx12ApplyTransition: a copy on a copy list
	// only puts the mips it touches (that are known) in COMMON
	if (state == DX12_STATE_COPY_ACCESS) {
		if (mips) {
			for (UINT mip = 0; mip < (UINT)mips->states.size(); mip++) {
				if ((subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || mip == subresource)
				    && mips->states[mip] != DX12_STATE_UNKNOWN)
					store_state(&mips->states[mip], D3D12_RESOURCE_STATE_COMMON);
			}
		}
		return;
	}
	// v16: upstream 2b2ad534: on a copy queue all but upload and readback
	// resources end up COMMON
	if (copy_queue && state != DX12_STATE_UNKNOWN && info->heap_type != D3D12_HEAP_TYPE_UPLOAD
	    && info->heap_type != D3D12_HEAP_TYPE_READBACK)
		state = D3D12_RESOURCE_STATE_COMMON;
	const bool decay = state != DX12_STATE_UNKNOWN && decays(*info);	// v16
	// v16: upstream 2b2ad534's per-mip states, before the decay below widens
	// the subresource
	if (mips) {
		LONG after = decay ? D3D12_RESOURCE_STATE_COMMON : state;
		if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
			for (LONG &current : mips->states)
				store_state(&current, after);
		} else if (subresource < mips->states.size()) {
			store_state(&mips->states[subresource], after);
		}
	}

	// local change 2026-12-01 (v15.0): upstream 380ecb61 records a decaying
	// resource (decays) as COMMON in Dx12ApplyTransition; the game's lists all
	// come through here since v11.2, so the same rule has to be here, or his
	// reach_readable / game_source refuse those buffers without a word.
	// All of it, whichever subresource the transition was for
	if (decay) {	// v16: decay worked out above, after the copy queue rule
		state = D3D12_RESOURCE_STATE_COMMON;
		subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	}

	if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || !subresource)
		store_state(&info->top_state, state);

	// As in Dx12ApplyTransition
	const D3D12_RESOURCE_DESC *desc = &info->desc;
	if (subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
	    && desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER
	    && (desc->MipLevels != 1
	     || (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D && desc->DepthOrArraySize != 1)
	     || (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))
		state = DX12_STATE_UNKNOWN;

	store_state(&info->state, state);
}

void Dx12ApplyTransitions(const Dx12StateChange *changes, size_t count, bool copy_queue)
{
	static const size_t CHUNK = 1024;
	UINT16 order[CHUNK];
	UINT8 shard_index[CHUNK];
	UINT ends[ARRAYSIZE(shards) + 1];
	size_t base, n, k, end;
	UINT s;

	for (base = 0; base < count; base += n) {
		n = count - base < CHUNK ? count - base : CHUNK;

		// Too few to be worth sorting
		if (n < 8) {
			for (k = 0; k < n; k++) {
				const Dx12StateChange *change = &changes[base + k];
				ResourceShard *shard;

				if (!change->resource)
					continue;
				shard = shard_of(change->resource);
				AcquireSRWLockShared(&shard->lock);
				apply_change_locked(shard, change, copy_queue);	// v16: copy_queue
				ReleaseSRWLockShared(&shard->lock);
			}
			continue;
		}

		// By shard, stable, so that the changes of each resource stay in
		// their order: a resource is in one shard
		for (s = 0; s <= ARRAYSIZE(shards); s++)
			ends[s] = 0;
		for (k = 0; k < n; k++) {
			shard_index[k] = (UINT8)(shard_of(changes[base + k].resource) - shards);
			ends[shard_index[k] + 1]++;
		}
		for (s = 1; s <= ARRAYSIZE(shards); s++)
			ends[s] += ends[s - 1];
		for (k = 0; k < n; k++)
			order[ends[shard_index[k]]++] = (UINT16)k;

		// ends[s] is now where the changes of shard s end, and they begin
		// where those of shard s - 1 end
		for (s = 0, k = 0; s < ARRAYSIZE(shards); s++) {
			ResourceShard *shard = &shards[s];

			end = ends[s];
			if (k == end)
				continue;
			AcquireSRWLockShared(&shard->lock);
			for (; k < end; k++) {
				const Dx12StateChange *change = &changes[base + order[k]];

				// v11.3: the cache entries of the changes 8 on, and
				// the resource entries of those 4 on, are on their
				// way while this one is applied (CPU sample 6: the
				// first touch of an entry was 0.21% of the render
				// thread). Only hints: nothing is read through them.
				if (k + 8 < n)
					_mm_prefetch((const char*)transition_cache_entry(changes[base + order[k + 8]].resource), _MM_HINT_T0);
				if (k + 4 < n) {
					ID3D12Resource *later = changes[base + order[k + 4]].resource;
					const TransitionCacheEntry *ahead = transition_cache_entry(later);

					if (ahead->resource == later && ahead->info) {
						_mm_prefetch((const char*)ahead->info, _MM_HINT_T0);
						_mm_prefetch((const char*)&ahead->info->state, _MM_HINT_T0);
					}
				}

				if (change->resource)
					apply_change_locked(shard, change, copy_queue);	// v16: copy_queue
			}
			ReleaseSRWLockShared(&shard->lock);
		}
	}
}

void Dx12SetTextureDataHash(ID3D12Resource *resource, bool has_data_hash, uint32_t data_hash, UINT levels)
{
	ResourceShard *shard = shard_of(resource);
	UINT8 data_levels = has_data_hash ? (UINT8)levels : 0;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		i->second.hash_generation++;
		if (i->second.hash_pending || i->second.has_data_hash != has_data_hash || i->second.data_hash != data_hash
		    || i->second.data_hash_levels != data_levels) {
			i->second.hash_pending = false;
			i->second.pending_levels = 0;
			i->second.has_data_hash = has_data_hash;
			i->second.data_hash = data_hash;
			i->second.data_hash_levels = data_levels;
			InterlockedIncrement64(texture_stamp(resource));
		}
	}
	ReleaseSRWLockExclusive(&shard->lock);
}

UINT Dx12BeginTextureHash(ID3D12Resource *resource, UINT64 *serial)
{
	ResourceShard *shard = shard_of(resource);
	UINT generation = 0;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		if (!++i->second.hash_generation)
			i->second.hash_generation = 1;
		if (!i->second.hash_pending) {
			i->second.hash_pending = true;
			InterlockedIncrement64(texture_stamp(resource));
		}
		i->second.pending_levels = 0;	// v11.14
		generation = i->second.hash_generation;
		*serial = i->second.serial;
	}
	ReleaseSRWLockExclusive(&shard->lock);

	return generation;
}

// local change 2026-11-21 (v11.14): see the header
bool Dx12SetSecondMipHash(ID3D12Resource *resource, uint32_t data_hash)
{
	ResourceShard *shard = shard_of(resource);
	bool taken = false;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end() && !i->second.has_data_hash && !i->second.hash_pending) {
		i->second.hash_generation++;
		i->second.has_data_hash = true;
		i->second.data_hash = data_hash;
		i->second.data_hash_levels = 1;
		InterlockedIncrement64(texture_stamp(resource));
		taken = true;
	}
	ReleaseSRWLockExclusive(&shard->lock);

	return taken;
}

UINT Dx12BeginSecondMipHash(ID3D12Resource *resource, UINT64 *serial)
{
	ResourceShard *shard = shard_of(resource);
	UINT generation = 0;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end() && !i->second.has_data_hash && !i->second.hash_pending) {
		if (!++i->second.hash_generation)
			i->second.hash_generation = 1;
		i->second.hash_pending = true;
		i->second.pending_levels = 1;
		InterlockedIncrement64(texture_stamp(resource));
		generation = i->second.hash_generation;
		*serial = i->second.serial;
	}
	ReleaseSRWLockExclusive(&shard->lock);

	return generation;
}

bool Dx12FinishTextureHash(ID3D12Resource *resource, UINT64 serial, UINT generation, bool known, bool has_data_hash, uint32_t data_hash,
		UINT levels)
{
	ResourceShard *shard = shard_of(resource);
	bool taken = false;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end() && i->second.serial == serial
	    && i->second.hash_pending && i->second.hash_generation == generation) {
		i->second.hash_pending = false;
		i->second.pending_levels = 0;
		if (known) {
			i->second.has_data_hash = has_data_hash;
			i->second.data_hash = has_data_hash ? data_hash : 0;
			i->second.data_hash_levels = has_data_hash ? (UINT8)levels : 0;
		}
		InterlockedIncrement64(texture_stamp(resource));
		taken = true;
	}
	ReleaseSRWLockExclusive(&shard->lock);

	return taken;
}

bool Dx12NoteTopMipUpload(ID3D12Resource *resource)
{
	ResourceShard *shard = shard_of(resource);
	UINT frame = dx12_frame;
	bool hash_it = true;

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end()) {
		Dx12ResourceInfo &info = i->second;

		if (info.top_uploaded && frame == info.top_upload_frame) {
			// Counted already
		} else if (info.top_uploaded && frame - info.top_upload_frame < DX12_HOT_FRAMES) {
			if (info.top_upload_hot < DX12_HOT_TEXTURE_LIMIT)
				info.top_upload_hot++;
		} else {
			info.top_upload_hot = 0;
		}
		info.top_uploaded = true;
		info.top_upload_frame = frame;
		hash_it = info.top_upload_hot < DX12_HOT_TEXTURE_LIMIT;
	}
	ReleaseSRWLockExclusive(&shard->lock);

	return hash_it;
}

void Dx12MarkCubeTexture(ID3D12Resource *resource)
{
	ResourceShard *shard = shard_of(resource);

	AcquireSRWLockExclusive(&shard->lock);
	auto i = shard->resources.find(resource);
	if (i != shard->resources.end() && !i->second.cube) {
		i->second.cube = true;
		InterlockedIncrement64(texture_stamp(resource));
	}
	ReleaseSRWLockExclusive(&shard->lock);
}

// The buffers found before, by the 64 KiB of address space asked about, for
// the threads recording: they ask for the buffers of every draw that are not
// the same from frame to frame, with the map behind a lock they all share.
// What a slot has goes while the stamp of where it was asked is the one taken
// before asking. seq is odd while a slot is being written.
struct alignas(64) FoundBuffer {
	volatile LONG seq;
	UINT64 granule, start, end, stamp;
	ID3D12Resource *resource;
};
static FoundBuffer found_buffers[4096];

bool Dx12FindBuffer(UINT64 va, ID3D12Resource **resource, UINT64 *offset)
{
	FoundBuffer *slot, remembered;
	UINT64 stamp;
	bool found = false;
	LONG seq;

	if (!va)
		return false;

	stamp = Dx12FindBufferStamp(va);
	slot = &found_buffers[((va >> VA_STAMP_SHIFT) * 0x9e3779b97f4a7c15ull) >> 52];
	seq = slot->seq;
	if (!(seq & 1)) {
		remembered.granule = slot->granule;
		remembered.start = slot->start;
		remembered.end = slot->end;
		remembered.stamp = slot->stamp;
		remembered.resource = slot->resource;
		if (slot->seq == seq && remembered.granule == va >> VA_STAMP_SHIFT && remembered.stamp == stamp
		    && va >= remembered.start && va < remembered.end) {
			*resource = remembered.resource;
			*offset = va - remembered.start;
			return true;
		}
	}

	AcquireSRWLockShared(&buffer_lock);
	auto i = buffers.upper_bound(va);
	if (i != buffers.begin()) {
		--i;
		if (va < i->second.end) {
			*resource = i->second.resource;
			*offset = va - i->first;
			remembered.start = i->first;
			remembered.end = i->second.end;
			found = true;
		}
	}
	ReleaseSRWLockShared(&buffer_lock);

	if (found && !(seq & 1) && InterlockedCompareExchange(&slot->seq, seq + 1, seq) == seq) {
		slot->granule = va >> VA_STAMP_SHIFT;
		slot->start = remembered.start;
		slot->end = remembered.end;
		slot->stamp = stamp;
		slot->resource = *resource;
		InterlockedExchange(&slot->seq, seq + 2);
	}

	return found;
}

static DHashMipHistory copy_mip_history(ID3D12Resource *src)
{
	auto *shard = shard_of(src);
	AcquireSRWLockShared(&shard->lock);
	auto it = shard->mips.find(src);
	DHashMipHistory history;
	if (it != shard->mips.end())
		history = it->second.history;
	ReleaseSRWLockShared(&shard->lock);
	return history;
}

static auto writable_mips(ResourceShard *shard, ID3D12Resource *resource)
{
	auto found = shard->mips.find(resource);
	if (found != shard->mips.end())
		return found;
	auto info = shard->resources.find(resource);
	if (info == shard->resources.end() || !info->second.dhash_output)
		return found;
	auto entry = shard->mips.try_emplace(resource).first;
	entry->second.states.fill(info->second.state);
	return entry;
}

void Dx12DHashWritten(ID3D12Resource *resource, UINT mip, DHashRect dst, ID3D12Resource *src, UINT src_mip, DHashRect src_area)
{
	auto source = src ? copy_mip_history(src) : DHashMipHistory{};
	auto *shard = shard_of(resource);
	AcquireSRWLockExclusive(&shard->lock);
	auto found = writable_mips(shard, resource);
	if (found != shard->mips.end()) {
		auto &history = found->second.history;
		const auto &desc = shard->resources.at(resource).desc;
		history.update(mip, DHashMipHistory::bounds(UINT(desc.Width), desc.Height, mip), dst,
			history.generation + 1, &source, src_mip, src ? &src_area : nullptr);
	}
	ReleaseSRWLockExclusive(&shard->lock);
}

void Dx12DHashOutput(ID3D12Resource *resource, UINT mip, bool cleared)
{
	auto *shard = shard_of(resource);
	AcquireSRWLockExclusive(&shard->lock);
	auto found = cleared ? writable_mips(shard, resource) : shard->mips.find(resource);
	if (found != shard->mips.end()) {
		auto &history = found->second.history;
		const UINT levels = shard->resources.at(resource).desc.MipLevels;
		++history.generation;
		found->second.last_gpu_write = UINT(dx12_frame);
		for (UINT i = 0; i < levels; ++i) {
			if (mip != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && mip != i)
				continue;
			history.partial.erase(i);
			history.invalidated[i] = history.generation;
			history.written[i] = cleared ? history.generation : 0;
		}
	}
	ReleaseSRWLockExclusive(&shard->lock);
}

void Dx12DHashCopied(ID3D12Resource *dst, ID3D12Resource *src)
{
	auto copied = copy_mip_history(src);
	auto *dest = shard_of(dst);
	AcquireSRWLockExclusive(&dest->lock);
	auto found = writable_mips(dest, dst);
	if (found != dest->mips.end()) {
		auto &history = found->second.history;
		++history.generation;
		history.partial = std::move(copied.partial);
		for (size_t mip = 0; mip < history.written.size(); ++mip) {
			if (history.written[mip] && !copied.written[mip])
				history.invalidated[mip] = history.generation;
			history.written[mip] = copied.written[mip] ? history.generation : 0;
		}
	}
	ReleaseSRWLockExclusive(&dest->lock);
}

bool Dx12DHashMip(ID3D12Resource *resource, UINT64 serial, UINT preferred, UINT64 after, UINT first, UINT count,
	UINT *level, UINT64 *generation, LONG *state, UINT64 *invalidated, UINT64 *upload_version)
{
	auto *shard = shard_of(resource);
	AcquireSRWLockShared(&shard->lock);
	auto found = shard->mips.find(resource);
	int mip = -1;
	if (found != shard->mips.end()) {
		const auto &info = shard->resources.at(resource);
		const auto &history = found->second.history;
		// Leave one full frame for recurring render and compute writes before scheduling a read.
		if (info.serial == serial && history.generation > after &&
		    (!found->second.last_gpu_write || dx12_frame - *found->second.last_gpu_write > 1)) {
			mip = history.select((UINT)info.desc.Width, info.desc.Height, info.desc.MipLevels, preferred, after, first, count);
			// Only fall back to a smaller mip if it is the finest one available.
			if (mip < 0 && preferred && count > 1) {
				mip = history.select((UINT)info.desc.Width, info.desc.Height, info.desc.MipLevels, 0, 0, first, count);
				if (mip >= 0 && history.written[mip] <= after)
					mip = -1;
			}
			if (mip >= 0 && info.dhash_output &&
			    (found->second.states[mip] & (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
				D3D12_RESOURCE_STATE_RESOLVE_DEST)))
				mip = -1;
			if (mip >= 0) {
				*level = mip;
				*state = found->second.states[mip];
				*generation = history.written[mip];
				if (invalidated) *invalidated = history.invalidated[mip];
				if (upload_version) *upload_version = history.generation;
			}
		}
	}
	ReleaseSRWLockShared(&shard->lock);
	return mip >= 0;
}
