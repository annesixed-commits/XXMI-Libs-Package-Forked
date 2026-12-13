#pragma once

// Local change 2026-12-01 (v15.0, not upstream): the types of RecordedRanges.h
// alone, for BufferHash.h. The functions that work on them stay in
// RecordedRanges.h, which only BufferHash.cpp includes: they need <algorithm>,
// which under C++17 and later declares std::sample, and with log.h's using
// namespace std every file that got it through BufferHash.h saw that next to
// its own names (HashDump.cpp's static DrawSample sample was then ambiguous,
// error C2872, the first time the patch was built as C++23).

#include <stdint.h>

#include <utility>
#include <vector>

struct Dx12RecordedRange {
	uint64_t bytes;
	size_t write;
	bool whole;
};
typedef std::pair<uint64_t, Dx12RecordedRange> Dx12RecordedEntry;
typedef std::vector<Dx12RecordedEntry> Dx12RecordedRanges;
