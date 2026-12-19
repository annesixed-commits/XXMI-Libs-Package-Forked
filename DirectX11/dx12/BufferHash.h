#pragma once

#include <map>
#include <memory_resource>
#include <unordered_map>
#include <vector>

#include "RecordedRangeTypes.h"	// v15.0: the types alone, see there
#include "ResourceTracker.h"

// Under D3D11 a vertex or index buffer is one resource, hashed from the data
// and the D3D11_BUFFER_DESC passed to CreateBuffer. A D3D12 renderer carves
// its buffers out of large pooled resources and fills each with a copy from
// an upload buffer, so here a "buffer" is the range written by one such copy,
// hashed when the copy is recorded and looked up by resource and offset.
//
// This only identifies buffers whose upload is a single copy of the same
// bytes D3D11 would have been given. Where a game uploads differently, the
// range has to be hashed from the GPU copy instead, which needs command lists
// of our own and comes with the engine shim.

struct Dx12BufferHash {
	UINT64 bytes;
	uint32_t data_hash;
	// dx12_frame when the copy was recorded
	UINT frame;
};

// What a copy into a buffer of the GPU's memory writes, kept by the list it is
// recorded to. Its range gets that as soon as the copy is recorded, for the
// draws recorded after it, and again each time the list is executed if
// anything else was put there since: lists are executed in an order of their
// own, and may be executed more than once.
//
// An upload writes what the copy was recorded with, hashed or not, the first
// time the list is executed. The GPU copies what the upload buffer holds when
// the list is executed, which the game may have changed by the time it is
// executed again, so then the upload buffer is hashed again. A copy from
// another buffer of the GPU's memory, as a renderer compacting its pools
// makes, moves what was uploaded before, where D3D11 buffers never move. What
// it writes is only known once it is executed: it has no hash until then, and
// then the hashes of the source's ranges it copies whole if the source still
// has those ranges as recorded and the lists that wrote them were executed
// before it on the GPU (see Dx12QueueAfter), otherwise none.
//
// With dx12_defer_upload_hash, hashing an upload stops once the frame has spent
// its budget for hashing uploads, see Dx12HashBudgetLeft, at recording and at
// each execution alike. The rest is then hashed from a GPU copy made when the
// list is executed, see Dx12BufferUpload, and the range is pending until then.
// A range that already had a hash from an earlier execution of the same write
// keeps it meanwhile. A copy from the GPU's memory that takes a pending range
// gets its hash when the range does.
struct Dx12BufferWrite {
	struct Range {
		UINT64 offset, bytes;
		uint32_t data_hash;
		UINT64 version;
		// As the source range has them, see BufferRange
		bool valid;
		bool pending;
		UINT64 check;
	};
	ID3D12Resource *dst;
	UINT64 dst_offset, bytes;
	// The buffer of the GPU's memory copied from, NULL for an upload
	ID3D12Resource *src;
	UINT64 src_offset;
	// dx12_frame at recording
	UINT frame;
	// Of an upload. The upload buffer is alive whenever the list is
	// executed.
	ID3D12Resource *upload;
	uint32_t data_hash;
	bool hashed;
	// Of an upload whose hash is left to a GPU copy: the bytes hashed so
	// far and what they came to
	bool deferred;
	UINT64 partial;
	uint32_t partial_crc;
	// The hash last written to the hash dump for it
	bool dumped;
	uint32_t dumped_hash;
	// Whether the list has been executed with it before
	bool executed;
	// Of a copy from the GPU's memory: the source's hashed ranges it takes
	// whole, as recorded
	std::vector<Range> ranges;
	// Of the ranges the write last put in place, and whether with hashes
	UINT64 version;
	bool placed_hashed;
};

// The writes of a list. What the ranges of all resources have is as of the
// copies recorded and executed so far by every list, which is not what the
// list's own draws read where the list copied to before them: those read what
// its copies put there whatever was executed or recorded elsewhere since.
struct Dx12ListBufferWrites {
	// v23.3 T5: never copied or moved (one per Dx12GraphicsCommandList, by
	// value): last_destination and destination_cache point into this
	// object's own map, which a copy would carry over to another's. The
	// build proves no copy is made.
	Dx12ListBufferWrites() = default;
	Dx12ListBufferWrites(const Dx12ListBufferWrites&) = delete;
	Dx12ListBufferWrites& operator=(const Dx12ListBufferWrites&) = delete;

	std::vector<Dx12BufferWrite> writes;
	// By destination and offset, not overlapping: the write that put
	// there last of those recorded so far, and whether all of it is still
	// there from this offset on
	typedef Dx12RecordedRange Recorded;

	// Local change 2026-11-20 (v11.2, not upstream): the ranges of a
	// destination in a sorted vector (RecordedRanges.h) instead of a
	// std::map, and the destinations kept, with that memory, from one
	// recording to the next: one counts only while its epoch is
	// recorded_epoch, which clear() moves on instead of freeing every node
	// as the lists' Reset did, 0.22% of ZZZ's render thread (CPU sample 4).
	// Emptied for real once more than RECORDED_KEPT destinations are kept.
	// Use recorded_of, record_to and any_recorded, not the map itself.
	struct Destination {
		UINT epoch = 0;
		Dx12RecordedRanges ranges;
	};
	std::unordered_map<ID3D12Resource*, Destination> recorded;
	UINT recorded_epoch = 1;
	// The destinations of this epoch
	size_t recorded_live = 0;
	static const size_t RECORDED_KEPT = 1024;

	// Local change 2026-11-20 (v11.1, not upstream): a bit per slot of the
	// resources recorded to, set by record_to and cleared with the epoch,
	// so that the per-draw questions about a resource the list never wrote
	// (Dx12ListWroteBuffer, Dx12FindListBufferHash) skip the map's find,
	// which was 0.28% of ZZZ's render thread (CPU sample 4). A bit set by
	// another resource of the same slot only costs that find again. v11.2:
	// 1024 bits instead of 256, as some of the finds left were for those.
	UINT64 recorded_slots[16] = {};
	static unsigned recorded_slot(const ID3D12Resource *resource)
	{
		return (unsigned)(((UINT64)(uintptr_t)resource * 0x9e3779b97f4a7c15ull) >> 54);
	}
	void note_recorded(const ID3D12Resource *resource)
	{
		note_recorded_slot(recorded_slot(resource));
	}
	// v23.3 T5: the same for a slot record_to has already worked out
	void note_recorded_slot(unsigned slot)
	{
		recorded_slots[slot >> 6] |= 1ull << (slot & 63);
	}
	bool may_have_recorded(const ID3D12Resource *resource) const
	{
		unsigned slot = recorded_slot(resource);

		return (recorded_slots[slot >> 6] >> (slot & 63)) & 1;
	}
	// local change 2026-11-23 (v13.2): the same for a slot number kept from
	// recorded_slot(), for whoever remembers resources by it (the draw memo
	// in DrawPath.cpp). Any number is safe to ask with.
	bool slot_recorded(unsigned slot) const
	{
		return (recorded_slots[(slot >> 6) & (ARRAYSIZE(recorded_slots) - 1)] >> (slot & 63)) & 1;
	}

	// Whether any copy was recorded since the last clear
	bool any_recorded() const { return recorded_live != 0; }
	// The ranges recorded to resource since then, NULL for none
	const Dx12RecordedRanges* recorded_of(ID3D12Resource *resource) const
	{
		if (!recorded_live || !may_have_recorded(resource))
			return NULL;
		auto i = recorded.find(resource);
		return i != recorded.end() && i->second.epoch == recorded_epoch ? &i->second.ranges : NULL;
	}
	// Local change 2026-11-21 (v11.5, not upstream): the destination of the
	// last record_to, as copies come in runs to one buffer: the map's
	// try_emplace was 0.22% of ZZZ's render thread (CPU sample 7). An
	// element of an unordered_map stays where it is until it is erased,
	// which only clear() does, and clear() forgets this too.
	ID3D12Resource *last_dst = NULL;
	Destination *last_destination = NULL;
	// v23.3 T5: behind last_dst, the destinations of the last resources
	// recorded to, by the low bits of their recorded_slot(), for copies that
	// alternate between buffers (A, B, A, B) and for the same buffers in the
	// next recording: the map's try_emplace was 1.3% of the loader (v23.1
	// fight profile). The whole key is compared, so a slot shared by two
	// resources only costs the map's lookup. Kept across epochs like the
	// destinations themselves; emptied where clear() frees them, the one
	// place the map erases anything.
	struct DestinationCacheEntry {
		ID3D12Resource *key;
		Destination *destination;
	};
	static const unsigned DESTINATION_CACHE_SIZE = 16;
	DestinationCacheEntry destination_cache[DESTINATION_CACHE_SIZE] = {};

	// For add_write: the ranges of dst, emptied first if they are of an
	// earlier recording
	Dx12RecordedRanges& record_to(ID3D12Resource *dst)
	{
		// Noted and of this epoch already, see below
		if (dst == last_dst && last_destination)
			return last_destination->ranges;

		// v23.3 T5: one recorded_slot() for the cache and note_recorded
		unsigned slot = recorded_slot(dst);
		DestinationCacheEntry &cached = destination_cache[slot & (DESTINATION_CACHE_SIZE - 1)];
		Destination *found;

		if (cached.key == dst && cached.destination) {
			found = cached.destination;
		} else {
			found = &recorded[dst];
			cached.key = dst;
			cached.destination = found;
		}
		Destination &destination = *found;

		note_recorded_slot(slot);	// v23.3 T5: was note_recorded(dst)
		if (destination.epoch != recorded_epoch) {
			destination.epoch = recorded_epoch;
			destination.ranges.clear();
			recorded_live++;
		}
		last_dst = dst;
		last_destination = &destination;
		return destination.ranges;
	}

	bool empty() const { return writes.empty(); }
	void clear()
	{
		writes.clear();
		last_dst = NULL;	// v11.5, see record_to
		last_destination = NULL;
		recorded_live = 0;
		for (UINT64 &word : recorded_slots)
			word = 0;
		if (recorded.size() > RECORDED_KEPT || !++recorded_epoch) {
			recorded.clear();
			recorded_epoch = 1;
			// v23.3 T5: the cached destinations were freed with the map
			for (DestinationCacheEntry &entry : destination_cache)
				entry = {};
		}
	}
};

// What is left to hash of an upload when its list is executed, see
// Dx12BufferWrite. The hash is for the range of that version, if this is still
// the check it waits for.
struct Dx12BufferUpload {
	ID3D12Resource *dst;
	UINT64 dst_offset, bytes, version, check;
	ID3D12Resource *upload;
	UINT64 src_offset;
	UINT64 hashed;
	uint32_t crc;
};

// For the command list proxy, before it forwards the call. Adds what it
// records to the list's writes.
void Dx12CopyBufferRegion(Dx12ListBufferWrites *writes, ID3D12Resource *dst, UINT64 dst_offset, ID3D12Resource *src,
		UINT64 src_offset, UINT64 bytes);
// Likewise for CopyResource, which does nothing unless both are buffers
void Dx12CopyBuffer(Dx12ListBufferWrites *writes, ID3D12Resource *dst, ID3D12Resource *src);
// For the queue proxy, for each list it executes, in order, every time, with
// the order Dx12QueueExecutes gave the execution. Adds the uploads whose hash
// is left to a GPU copy to deferred, and the QueryPerformanceCounter ticks
// spent hashing uploads to *hash_ticks while the spike log is on.
void Dx12BufferWritesExecuted(Dx12ListBufferWrites *writes, ID3D12CommandQueue *queue, UINT64 order, std::vector<Dx12BufferUpload> *deferred,
		INT64 *hash_ticks);
// Hashes the rest of the upload from the upload buffer, which has to be alive
// and hold what the copy reads: when the list is executed and no GPU copy can
// be made
void Dx12HashBufferUploadNow(const Dx12BufferUpload *upload);
// Sets the hash a deferred upload came to, data_hash NULL for none, and the
// same for what copies from the GPU's memory took of it meanwhile
void Dx12BufferHashDone(const Dx12BufferUpload *upload, const uint32_t *data_hash);
// For a list reset or released without having been executed
void Dx12AbandonBufferWrites(Dx12ListBufferWrites *writes);

bool Dx12FindBufferHash(ID3D12Resource *resource, UINT64 offset, Dx12BufferHash *hash);
// The same for a draw recorded to a list with these writes, or NULL. *own is
// set if the list's copies decided it, which then holds for the list alone.
bool Dx12FindListBufferHash(const Dx12ListBufferWrites *writes, ID3D12Resource *resource, UINT64 offset, Dx12BufferHash *hash, bool *own);
// Whether a copy recorded to the list wrote to any of these bytes
bool Dx12ListWroteBuffer(const Dx12ListBufferWrites *writes, ID3D12Resource *resource, UINT64 offset, UINT64 bytes);
// For the report: what is known of the copies into the resource at the offset,
// which says why Dx12FindBufferHash has or has no hash for it
void Dx12DescribeBufferRange(ID3D12Resource *resource, UINT64 offset, char *text, size_t size);
// For remembering what Dx12FindBufferHash said about a range: a number that
// has changed if anything was written to these bytes of the resource, or
// forgotten about them, since. It may change without that as well. Taken
// before asking, or what was written in between goes unnoticed. False if the
// range is too large to be told apart from the rest of its resource.
bool Dx12BufferHashStamp(ID3D12Resource *resource, UINT64 offset, UINT64 bytes, UINT64 *stamp);
// The counters that stamp is the sum of, like Dx12FindBufferStampCounters:
// how many of them, 0 where there is no stamp or they are more than max
UINT Dx12BufferHashStampCounters(ID3D12Resource *resource, UINT64 offset, UINT64 bytes, const volatile LONG64 **counters, UINT max);
void Dx12ForgetBufferHashes(ID3D12Resource *resource);

// The hash HackerDevice::CreateBuffer would have calculated for a default
// usage buffer of this size with these D3D11_BIND_FLAGs
uint32_t Dx12BufferDescHash(const Dx12BufferHash *hash, UINT bind_flags);

struct Dx12BufferStats {
	volatile LONG64 hashed;
	volatile LONG64 hashed_bytes;
	// Ranges rewritten every few frames are not buffers a mod would match
	volatile LONG64 dynamic;
	volatile LONG64 not_mappable;
	volatile LONG64 untracked;
	volatile LONG64 out_of_bounds;
	// Hashed ranges moved by those not mappable, see Dx12BufferWrite
	volatile LONG64 copy_propagated;
	// dx12_defer_upload_hash: hashes left to a GPU copy at execution,
	// ranges moved while pending, uploads hashed in full at recording
	// although the option is on, those hashed from the upload heap at
	// execution after all, results for ranges written over before they
	// came, and uploads of lists never executed
	volatile LONG64 deferred;
	volatile LONG64 copy_deferred;
	volatile LONG64 hashed_at_once;
	volatile LONG64 deferred_on_cpu;
	volatile LONG64 deferred_superseded;
	volatile LONG64 deferred_abandoned;
};
extern Dx12BufferStats dx12_buffer_stats;
