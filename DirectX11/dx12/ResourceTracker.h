#pragma once

#include <stdint.h>

#include <vector>

#include "Dx12Common.h"

// Resources are not wrapped: the game holds the original ID3D12Resource. What
// we know about each one lives in a table keyed by its address, filled when
// the resource is created through the device proxy and emptied when D3D12
// destroys it. Resources that reach the game another way (swap chain buffers,
// shared handles, another layer's device) are simply not in the table.
//
// Nothing here keeps a resource alive, short of the Evict calls held back
// below, so a resource pointer taken from a descriptor or a view is only ever
// used as a key, never dereferenced.

const LONG DX12_STATE_UNKNOWN = -1;
const LONG DX12_STATE_COPY_ACCESS = -2;

struct Dx12ResourceInfo {
	D3D12_RESOURCE_DESC desc;
	D3D12_HEAP_TYPE heap_type;
	bool placed;
	bool dhash_output;
	// Whether Map can be expected to work
	bool cpu_accessible;
	// Buffers only
	UINT64 va;

	// The state the executed command lists left the whole resource in, or
	// DX12_STATE_UNKNOWN: subresources in different states, enhanced
	// barriers, or a resource created with a layout. COMMON for one D3D12
	// takes back to it after each execution, see decays in ResourceTracker.cpp.
	LONG state;
	// The same for subresource 0 alone, which is known more often: a
	// texture whose mips were transitioned one by one has no state above
	LONG top_state;

	// Textures: crc32c of the top mip as 3DMigoto calculates it for
	// D3D11, see TextureHash.h
	bool has_data_hash;
	uint32_t data_hash;
	// local change 2026-11-21 (v11.14): the top mip levels the data hash
	// leaves out, 1 while it is that of the second mip, which stands in
	// until the top mip's comes: the hash then goes by the texture of half
	// the size whose top mip that is (Dx12TextureDesc), see TextureHash.cpp
	// second_mip_uploaded
	UINT8 data_hash_levels;
	// Textures: a hash of an upload or copy is being worked out elsewhere,
	// see Dx12BeginTextureHash. Changes with every write to the top mip
	// that sets or clears the hash, and only the result of the latest one
	// is taken.
	bool hash_pending;
	UINT hash_generation;
	// v11.14: the data_hash_levels of the hash pending, 1 for one of the
	// second mip, which a write to the top mip supersedes
	UINT8 pending_levels;
	// D3D12 does not tell a cube map from a 2D array until a view is made
	bool cube;
	// Textures: see Dx12NoteTopMipUpload
	bool top_uploaded;
	UINT top_upload_frame;
	UINT top_upload_hot;

	// See Dx12GameEvict: whether the game's own Evict and MakeResident
	// calls left the resource evicted, how many of its Evict calls were
	// held back since, and when a list of ours last read it
	// (GetTickCount64, 0 for never) in a submission of which fence
	bool game_evicted;
	UINT evictions_held;
	ULONGLONG read_time;
	UINT64 read_fence;

	// Tells the resource from one created at its address after it was
	// destroyed. Never 0.
	UINT64 serial;

	// local change 2026-11-23 (v13.4, diagnostic, see Dx12NoteCreation):
	// GetTickCount64 when it was made
	ULONGLONG born;
	// local change 2026-11-23 (v13.5): the kept heap this placed resource
	// was created in, which is told of its end, see Dx12PoolPlaced. NULL for
	// every other resource.
	ID3D12Heap *pooled_heap;
};

// Calls back once when D3D12 destroys the object. One callback per object.
void Dx12NotifyDestruction(ID3D12Object *object, void (*callback)(void *object));
// The same for callbacks of another kind, which need a GUID of their own to
// not take the place of the above. False if it could not be arranged.
bool Dx12NotifyDestruction(ID3D12Object *object, REFGUID guid, void (*callback)(void *context), void *context);

// For the operator delete of device and queue proxies: their storage is kept,
// never freed, so that no other object can be made at the address. Overlays
// keep such pointers after the game made its swap chain again (RTSS hands them
// to D3D11On12CreateDevice), and calling into one crashes.
void Dx12KeepGone(void *storage);
// Whether the object is a deleted proxy, which with the storage kept cannot be
// anything alive
bool Dx12IsGone(const void *object);

// For the device's Create*Resource methods, on success. ppvResource is what
// the game asked for, which may be nothing at all.
enum class Dx12DHashTracking { none, committed, placed };
void Dx12TrackResource(REFIID riid, void **ppvResource, LONG initial_state, Dx12DHashTracking tracking);

// local change 2026-11-23 (v13.4): DIAGNOSTIC, to come out when its question
// is answered (own-builds README, v13.4). What the game creates and destroys.
// In two fight samples of about ten (SAMPLE 11 on v11.6, SAMPLE 19 on v13.1)
// the game's main thread made a heap and mapped it about 6 times a second, up
// to 24, and waited about 7 ms in the video memory manager each time, with as
// many destroys on the render thread: 11-13% of the frames late where 2% is
// usual. The same fight on v12.3 and v13.3 minutes apart had 9 and 17 of them
// in 90 s (SAMPLES 20 and 21), so it is not a matter of the loader's version;
// nothing recorded how often it happens, or what leads up to it. These counts
// go to dx12_report.txt (Dx12ReportAllocations), so that every session says.
// What tells such a stretch: heaps made (and destroyed young). Committed and
// placed resources are made all the time, as many in a good fight as in a bad
// one (about 1% of the render thread in SAMPLES 19, 20 and 21 alike).
enum Dx12AllocKind {
	DX12_ALLOC_HEAP,
	DX12_ALLOC_COMMITTED,
	DX12_ALLOC_PLACED,
	DX12_ALLOC_RESERVED,
	DX12_ALLOC_KINDS
};
// QueryPerformanceCounter, for the "began" of the two below: taken before
// the call into D3D12
LONG64 Dx12AllocClock();
// For the device's Create*Resource methods, on success. desc is the game's (a
// D3D12_RESOURCE_DESC1 begins with the same members), heap_type that of the
// heap the resource goes to (0 where the call does not say).
void Dx12NoteCreation(Dx12AllocKind kind, D3D12_HEAP_TYPE heap_type, const D3D12_RESOURCE_DESC *desc, LONG64 began);
// For the device's CreateHeap methods, on success. ppvHeap is what the game
// asked for, which may be nothing at all (a test of the arguments).
void Dx12NoteHeap(const D3D12_HEAP_DESC *desc, void **ppvHeap, LONG64 began);
// local change 2026-12-05 (v16.3, diagnostic): for the device's three
// Create*PipelineState methods, after the call into D3D12 (made or not: the
// time was spent), with the Dx12AllocClock from before it. For the report's
// "Frame times (v16.3)" line, see FRAME_LIMITS_MS in ResourceTracker.cpp.
// Pipelines loaded from a pipeline library are not timed.
void Dx12NotePipeline(LONG64 began);
// v16.3 (diagnostic): for the swap chain's Present and Present1, after the
// call into DXGI, with the Dx12AllocClock from before it (the same line)
void Dx12NotePresentCall(LONG64 began);
// Once a frame end, on its thread: the lines in dx12_report.txt, at most every
// 5 seconds, and only when something was made or destroyed since the last
// (v13.6: and a line on the heaps that are followed, see below; v15.1: and one
// on the game's upload heaps the pool did not keep, and why; v16.1: and one on
// the pool's zeroing of the heaps made without CREATE_NOT_ZEROED; v16.2: and
// one on the heaps the pool made ahead; v16.3: and, every 5 seconds whatever
// was made, one on frame times: how many frames ran over 20 / 25 / 33.4 / 50 /
// 100 ms from one frame end to the next, and what the game spent in creation
// calls and in Present in the ones over 25 ms). v15.0: called
// from Dx12DrawPathFrameEnded (upstream 0bd6ceaf), the present without frame
// generation, so "the present's thread" of its lines is that frame end's thread.
void Dx12ReportAllocations();

// local change 2026-11-23 (v13.5), reworked 2026-11-24 after an independent
// review of it (v13.6): THE GAME'S UPLOAD HEAPS ARE KEPT AND HANDED BACK.
// What v13.4's counts showed in their first session: in the stretches with
// late frames the game's main thread makes an upload heap of 64 MB (flags
// CREATE_NOT_ZEROED) 5-7 times a second, puts next to nothing into it (2-10
// MB of uploads in 5 seconds) and lets it go within 2 seconds: its allocator
// drops a block with the last buffer in it and makes a new one for the next.
// Each costs the main thread 2.3-2.6 ms in CreateHeap and about 5 ms more in
// the first Map (SAMPLE 19: waiting for the video memory manager), and the
// render thread a destroy. So such a heap is followed (a reference of ours)
// from its creation, and when the game asks for one of the same description
// it gets one it has let go of: nothing is made, mapped for the first time or
// destroyed.
// A heap is handed back only when all of this holds:
//  1. the only reference left is ours: the game let go of the heap;
//  2. no placed resource the game created in it THROUGH THIS PROXY is alive.
//     They are counted here, because D3D12 does not say whether a placed
//     resource counts as a reference to its heap. A resource placed through a
//     device pointer the proxy did not hand out would not be counted: for
//     that one rule 1 stands alone;
//  3. it has rested: the upkeep of a present found it unused (rules 1 and 2),
//     POOL_REST_FRAMES presents have passed since, and the fence of the shim's
//     next submission after that present has been reached (or a second has
//     passed, for a shim that submits nothing). Why: an application is to let
//     go of a resource only when the GPU is done with it, but Windows keeps a
//     destroyed heap's memory until the work queued before the destroy has
//     run, so a game that lets go early gets away with it. Handing the same
//     memory on at once would take that grace away: the GPU would copy the
//     next holder's bytes. Whether ZZZ lets go early is not known; the report
//     says how old the youngest buffer was when it was destroyed.
// Followed are upload heaps of 4 MB or more, made resident, not shared, for
// display or protected, not denying buffers (v16.1: the zeroing below places
// one), with or without CREATE_NOT_ZEROED (v16.1; up to v16.0 only with it),
// and only while presents come (the upkeep runs at each present, with or
// without the shim). A heap goes only to a request of the same description,
// flags and all, so one made with CREATE_NOT_ZEROED never answers one made
// without it, nor the other way round. One is never handed back once the
// game evicted it, or once a resource in it could not be followed. An unused
// one is let go after 10 minutes (v16.2: only while more than 1 GB of them
// is unused, see below), or sooner while more than 2 GB of them are
// unused (v16.1; up to v16.0: 20 seconds and 1 GB. The game's bursts come
// minutes apart, and a pool that emptied in between starts each one cold):
// one a second at most, on a thread of the system's pool (the destroy
// of a 64 MB heap cost SAMPLE 19's render thread 1.4 ms).
// Known and accepted: the game's last Release of a followed heap returns 1,
// not 0; a heap that is handed back has the name, the private data and the
// residency count of its life before.
// [Rendering] dx12_pool_upload_heaps = 0 turns it off.
// local change 2026-12-02 (v15.1, diagnostic): ZZZ 3.4 still makes 64 MB
// upload heaps (in two fights of a 6-hour session about two a second), but
// the pool took up none of them, on v14.0 and v15.0 alike. Each upload heap
// it does not follow is counted by shape and by the test that turned it down,
// for the report's line "Upload heaps the pool did not keep" (see
// pool_note_turned_down). Nothing else changed.
// local change 2026-12-04 (v16.1): THE HEAPS MADE WITHOUT CREATE_NOT_ZEROED
// ARE FOLLOWED TOO, AND HANDED BACK ZEROED. The 15.1 line showed why 3.4's
// heaps were turned down: the game no longer sets CREATE_NOT_ZEROED, and each
// such heap it makes costs about one present. Such a heap ("of the zeroed
// kind") carries one more rule:
//  4. it is clean: a job of ours wrote zeros over THE WHOLE heap after the
//     game last had it. It is not clean from the moment the game has it
//     (taken up, handed back, or found in use by the upkeep); no record is
//     kept of which bytes the game wrote.
// The job (pool_zero_work): the upkeep starts one for the first heap of the
// zeroed kind that is unused, rested (rule 3, the same test as the hand-back:
// pool_rested), not clean and not retired, with the pool on; one per present
// at most and one at a time. On a thread of the system's pool (only its
// memset at below-normal priority: the D3D12 calls around it take locks the
// game's threads take too), holding a reference of its own on the heap: the
// real device
// (heap->GetDevice: the heap is the device's own, not a proxy), no job on a
// removed device; one placed buffer over the whole heap (GENERIC_READ, as
// D3D12 asks of an upload heap), Map with nothing to read, memset of the
// whole heap, an sfence, Unmap, Release. No lock of ours is held in any D3D12
// call. While it runs the heap is "zeroing": never handed back, never let go,
// and its references are not looked at (the job's own would show it in use).
// A job that fails retires the heap (never handed back, let go first). No
// hand-back can meet a job: both run under pool_lock held exclusive, a job
// starts only on a heap the game holds no reference to and found unused, and
// the heap is clean only once the job has let go of it.
// Limits: about 3-6 ms of one core for each 64 MB recycled; a request that
// finds no clean heap (resting, waiting for or in its zeroing) gets a new one
// from Windows, as without the pool, and that new one is followed only while
// no more than 2 GB is unused (such requests could else pile heaps up to the
// 256 the pool follows: the report's "did not keep" line names them "too
// much unused"); tile mappings onto a followed heap and
// placements that do not pass this proxy are not seen (as for rule 2).
// The report's line "Game heap pool zeroing (v16.1)" counts it.
// local change 2026-12-04 (v16.2): THE FIRST GB OF UNUSED HEAPS IS KEPT, AND
// HEAPS OF THE ZEROED KIND ARE MADE AHEAD. Two sessions of v16.1: 98% of the
// game's requests got a clean heap; the rest (22 and 8) it made itself, at
// about a present each. When (misses.py on the first session's report): 7 at
// the start, while the pool grew a heap a miss to the 6 the first fight
// needed; 15 later, because the 10 minutes had taken the heaps a calmer
// stretch did not use (17 let go) and the next big fight needed them again
// (up to 8 followed at once). So:
//  - an unused heap is let go for its 10 minutes only while more than 1 GB is
//    unused (POOL_KEEP_UNUSED_BYTES): what the game's fights needed once
//    stays for the next one, as long as the game runs;
//  5. when the game has made a heap of the zeroed kind itself (it found no
//     clean one) and the pool takes it up, a job of ours (pool_ahead_work, a
//     thread of the system's pool, one job at a time) makes more of that
//     description: up to 8 followed in all for the game's 64 MB (half the
//     "room": 16 heaps, or 1 GB of a shape of up to 128 MB; none is made
//     ahead of a bigger one), and 2 more per such heap once the pool follows
//     that many, never past the room. Each by the real device's CreateHeap
//     with the game's description, ordered AFTER the game's own CreateHeap
//     returned (the description is one the device takes, and the job does
//     not start beside that call; a later CreateHeap of the game can still
//     meet the job's), and put among the followed ones as unused, rested and
//     NOT clean. The upkeep's zeroing job then makes it clean as any other
//     (rule 4 is untouched: only a heap pool_zero_work wrote whole is handed
//     back), and its memset is the first touch of the new memory, off the
//     game's threads. No order while a heap of that description waits for
//     its zeroing (the zeroing is what is short then), nor where a heap of
//     the game's would not be taken up (the upkeep does not run, more than
//     2 GB is unused, 256 followed); the job asks that and the room again
//     before each heap and when it puts it in, with the heap's own size
//     counted as unused.
// Cost: memory. Up to 1 GB of unused heaps stays for the whole run of the
// game (the two v16.1 sessions would have kept 512 MB), and 7 heaps of 64 MB
// are made in the first seconds, when the game makes its first. A heap made
// ahead is not among the "Game allocations" (the game did not ask for it);
// the report's line "Game heap pool made ahead (v16.2)" counts them. Not
// known: whether the job's CreateHeap or the first zeroing of a new heap
// slows a call the game makes at the same moment (they share the video
// memory manager's locks); the heaps of a later order (2 more) are made in a
// fight.
// Known and accepted (v16.2): unused heaps of a device the game no longer
// uses (it made another) are never asked for again, and under the first-GB
// rule they stay, with their device, until the process ends; up to v16.1
// they went after 10 minutes. ZZZ is not known to make a second device.
//
// For Dx12Device::CreateHeap and CreateHeap1, before the call into D3D12: a
// followed heap of this device that fits (v16.1: of the zeroed kind, only a
// clean one), as riid in *ppvHeap. False: there is none, and the device is to
// make one (which Dx12PoolHeap then takes up).
bool Dx12PooledHeap(ID3D12Device *device, const D3D12_HEAP_DESC *desc, REFIID riid, void **ppvHeap);
// After the device made a heap for the game (v16.2: and it orders the heaps
// made ahead, rule 5)
void Dx12PoolHeap(ID3D12Device *device, const D3D12_HEAP_DESC *desc, void **ppvHeap);
// For the device's CreatePlacedResource methods, on success and after
// Dx12TrackResource: counts the resource if its heap is a followed one
void Dx12PoolPlaced(ID3D12Heap *heap, void **ppvResource);
// For Dx12Device::Evict: a followed heap the game evicts is its own business
// from then on and is never handed back
void Dx12PoolEvicted(ID3D12Pageable *object);
// Once a present (Dx12FramePresented), after dx12_frame was counted up: finds
// the heaps that are unused and lets go of those whose time is up (v16.1:
// and starts the zeroing of one, see above)
void Dx12HeapPoolUpkeep();
void Dx12SetHeapPool(bool on);

bool Dx12GetResourceInfo(ID3D12Resource *resource, Dx12ResourceInfo *info);

// local change 2026-11-20 (v10.7): what the per-call paths read of a resource
// (Dx12CopyBufferRegion, the views of skinning dispatches), without copying
// all of Dx12ResourceInfo (about 150 bytes, several cache lines) out of the
// map for each call (CPU sample of the game: 1.2% of the render thread in
// Dx12GetResourceInfo, much of it that copy). v10.8: answered from a cache of
// each thread's last lookups where it can be, see ResourceTracker.cpp.
struct Dx12ResourceBasics {
	D3D12_RESOURCE_DIMENSION dimension;
	D3D12_HEAP_TYPE heap_type;
	bool cpu_accessible;
	UINT64 width;
	// Buffers only
	UINT64 va;
};
bool Dx12GetResourceBasics(ID3D12Resource *resource, Dx12ResourceBasics *basics);

// Lists of ours read resources of the game (copies from its buffers) that the
// game's own lists may not use until later, and an engine that manages
// residency itself evicts whatever its lists have not used lately once it is
// over budget: a read of an evicted resource is a page fault that removes the
// device. MakeResident and Evict are counted, so the device proxy holds back
// the game's Evict of a resource read since read_since or in a submission the
// GPU has not finished (true: not to be passed on), which keeps it resident.
// What was held back is passed on by Dx12TakeExpiredEvictions alone, and the
// game's MakeResident calls are always passed on, as a call that was not would
// come back or signal before the resource is resident. The object need not be
// a tracked resource.
// Long enough for what a list of ours read to have been executed, and for a
// read that comes every frame not to have the resource evicted and made
// resident again in between
const ULONGLONG DX12_GAME_READ_HOLD_MS = 10000;
bool Dx12GameEvict(ID3D12Pageable *object, ULONGLONG read_since, bool (*reached)(UINT64 fence));
// After the game's MakeResident or EnqueueMakeResident was passed on
void Dx12GameMadeResident(ID3D12Pageable *object, bool succeeded);
// For a list of ours about to read a resource of the game, in a submission of
// that fence, which the caller sees is made. If the game has it evicted,
// make_resident is called for it, and if that works it counts as an Evict held
// back. The read has to be left out on DX12_GAME_READ_FAILED, which keeps the
// time and fence of the read before.
enum Dx12GameReadResult {
	DX12_GAME_READ_RESIDENT,
	DX12_GAME_READ_RESTORED,
	DX12_GAME_READ_FAILED,
};
Dx12GameReadResult Dx12GameRead(ID3D12Resource *resource, ULONGLONG now, UINT64 fence, HRESULT (*make_resident)(ID3D12Pageable *object));
// The Evict calls held back for resources last read before read_before in a
// submission the GPU has finished, which the caller passes on, then releases
// each resource once
struct Dx12HeldEviction {
	ID3D12Resource *resource;
	UINT count;
};
void Dx12TakeExpiredEvictions(ULONGLONG read_before, bool (*reached)(UINT64 fence), std::vector<Dx12HeldEviction> *expired);

// For a transition barrier of a command list that is being executed.
// subresource is as in D3D12_RESOURCE_TRANSITION_BARRIER.
void Dx12ApplyTransition(ID3D12Resource *resource, UINT subresource, LONG state, bool copy_queue);

// Local change 2026-11-20 (v11.2, not upstream): a transition as a list
// proxy records it (Dx12Transition is this), and Dx12ApplyTransition for all
// of a list's at once, in their order: each shard's lock is taken once for
// all of its own, and a resource the calling thread has seen since it was
// created is found from a cache of the thread's. One by one that was a lock
// and a find each, 0.76% of ZZZ's render thread (CPU sample 5). v11.3: the
// cache also keeps resources that are not tracked, and the entries a few
// changes ahead are prefetched.
// v16 (upstream 2b2ad534): copy_queue, DX12_STATE_COPY_ACCESS and the per-mip
// states as in Dx12ApplyTransition. Called from the queue proxy's loop after
// the waits, under its locks, where he calls Dx12ApplyTransition.
struct Dx12StateChange {
	ID3D12Resource *resource;
	UINT subresource;
	LONG state;
};
void Dx12ApplyTransitions(const Dx12StateChange *changes, size_t count, bool copy_queue);

// Supersedes a hash that is still pending. levels (v11.14): see
// data_hash_levels, that of the hash given (a copy carries its source's).
void Dx12SetTextureDataHash(ID3D12Resource *resource, bool has_data_hash, uint32_t data_hash, UINT levels = 0);
// For a write to the top mip whose hash comes later: marks it pending until
// Dx12FinishTextureHash with what this returns, 0 for an untracked texture.
// The hash the texture had stays until then.
UINT Dx12BeginTextureHash(ID3D12Resource *resource, UINT64 *serial);
// False if the texture is gone or was written again since that Begin.
// known false keeps the hash the texture had. levels (v11.14): those of the
// hash that came.
bool Dx12FinishTextureHash(ID3D12Resource *resource, UINT64 serial, UINT generation, bool known, bool has_data_hash, uint32_t data_hash,
		UINT levels = 0);
// local change 2026-11-21 (v11.14): for a write to the second mip whose hash
// is to stand in for the top mip's (data_hash_levels 1), at once or pending
// like the two above, but only while the texture has no hash and none is
// pending, else false / 0: what a write to the top mip set or is working out
// always goes before it, also when another thread recorded that meanwhile.
bool Dx12SetSecondMipHash(ID3D12Resource *resource, uint32_t data_hash);
UINT Dx12BeginSecondMipHash(ID3D12Resource *resource, UINT64 *serial);
void Dx12MarkCubeTexture(ID3D12Resource *resource);
// For a copy that writes a texture's whole top mip: false while the game keeps
// writing it, by the DX12_HOT_FRAMES and DX12_HOT_TEXTURE_LIMIT rule
bool Dx12NoteTopMipUpload(ID3D12Resource *resource);
// For remembering what Dx12GetResourceInfo said of a texture without asking
// again: a number that has changed if the resource at the address, the hash of
// its data or whether it is a cube map has since, and may have changed without
// that. Taken before asking.
UINT64 Dx12TextureStamp(ID3D12Resource *resource);

bool Dx12FindBuffer(UINT64 va, ID3D12Resource **resource, UINT64 *offset);
// DRED fallback for buffers excluded from the binding VA index. Prefers the
// highest matching start VA, then the highest serial at that address.
bool Dx12FindReadbackBuffer(UINT64 va, ID3D12Resource **resource, Dx12ResourceInfo *info);
// For remembering what Dx12FindBuffer said about an address: a number that
// has changed if a buffer was created or destroyed there since, and may have
// changed without that. Taken before asking.
UINT64 Dx12FindBufferStamp(UINT64 va);
// The counters that stamp is the sum of, for keeping the stamps of several
// addresses as one: they only go up
const UINT DX12_VA_STAMP_COUNTERS = 3;
void Dx12FindBufferStampCounters(UINT64 va, const volatile LONG64 *counters[DX12_VA_STAMP_COUNTERS]);

struct DHashRect;
void Dx12DHashWritten(ID3D12Resource *resource, UINT mip, DHashRect dst, ID3D12Resource *src, UINT src_mip, DHashRect src_area);
void Dx12DHashCopied(ID3D12Resource *dst, ID3D12Resource *src);
void Dx12DHashOutput(ID3D12Resource *resource, UINT mip, bool cleared);
bool Dx12DHashMip(ID3D12Resource *resource, UINT64 serial, UINT preferred, UINT64 after, UINT first, UINT count,
	UINT *level, UINT64 *generation, LONG *state, UINT64 *invalidated = nullptr, UINT64 *upload_version = nullptr);
