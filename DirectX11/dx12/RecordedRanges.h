#pragma once

// Local change 2026-11-20 (v11.2, not upstream): the ranges a command list has
// recorded copies to, for one destination, sorted by offset and not
// overlapping, in a vector instead of the std::map<offset, Recorded> they
// were in, so that the list's Reset can keep their memory instead of freeing
// every node (see Dx12ListBufferWrites::recorded). The functions answer as the
// std::map code did; C:\Tools\wcbench\rangecheck.cpp compares them with it on
// random copies and questions.
// v15.0 (2026-12-01): the types are in RecordedRangeTypes.h, which BufferHash.h
// includes; this file (with <algorithm>) only BufferHash.cpp includes, see there.

#include <algorithm>
#include <iterator>

#include "RecordedRangeTypes.h"

// The first range at or after offset
static inline Dx12RecordedRanges::iterator dx12_ranges_from(Dx12RecordedRanges &v, uint64_t offset)
{
	return std::lower_bound(v.begin(), v.end(), offset,
		[](const Dx12RecordedEntry &e, uint64_t at) { return e.first < at; });
}

static inline Dx12RecordedRanges::const_iterator dx12_ranges_from(const Dx12RecordedRanges &v, uint64_t offset)
{
	return std::lower_bound(v.begin(), v.end(), offset,
		[](const Dx12RecordedEntry &e, uint64_t at) { return e.first < at; });
}

// A copy of bytes to start, the write-th of the list: what it overlaps gives
// way, and what is left of a range on either side of it stays, with whole
// false and the write it had
static inline void dx12_record_range(Dx12RecordedRanges &v, uint64_t start, uint64_t bytes, size_t write)
{
	uint64_t end = start + bytes;
	Dx12RecordedEntry pieces[3];
	size_t n = 0;
	auto first = dx12_ranges_from(v, start);

	if (first != v.begin() && std::prev(first)->first + std::prev(first)->second.bytes > start)
		--first;
	auto last = first;
	while (last != v.end() && last->first < end)
		++last;

	// Without bytes a range starting at start is not overlapped, and the
	// map had it replaced by the copy's, which went to the same key
	if (first == last && first != v.end() && first->first == start) {
		*first = { start, { bytes, write, true } };
		return;
	}

	if (first != last && first->first < start)
		pieces[n++] = { first->first, { start - first->first, first->second.write, false } };
	pieces[n++] = { start, { bytes, write, true } };
	if (first != last) {
		const Dx12RecordedEntry &tail = *std::prev(last);
		uint64_t after = tail.first + tail.second.bytes;

		// Without bytes that rest would have the key of the copy, which
		// replaced it in the map
		if (after > end && end > start)
			pieces[n++] = { end, { after - end, tail.second.write, false } };
	}

	first = v.erase(first, last);
	v.insert(first, pieces, pieces + n);
}

// Whether a range overlaps bytes at offset
static inline bool dx12_ranges_overlap(const Dx12RecordedRanges &v, uint64_t offset, uint64_t bytes)
{
	auto i = dx12_ranges_from(v, offset);

	if (i != v.end() && i->first < offset + bytes)
		return true;
	return i != v.begin() && std::prev(i)->first + std::prev(i)->second.bytes > offset;
}

// The range that offset is in, NULL for none
static inline const Dx12RecordedEntry* dx12_range_at(const Dx12RecordedRanges &v, uint64_t offset)
{
	auto i = std::upper_bound(v.begin(), v.end(), offset,
		[](uint64_t at, const Dx12RecordedEntry &e) { return at < e.first; });

	if (i != v.begin() && std::prev(i)->first + std::prev(i)->second.bytes > offset)
		return &*std::prev(i);
	return NULL;
}
