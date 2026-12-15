// v23.1 (ours, not upstream): see ResourcesAhead.h. v23.2: the video-memory limit.

#include "ResourcesAhead.h"

#include <dxgi1_4.h>

#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../ResourceLoading.h"
#include "Bridge.h"
#include "HashDump.h"
#include "ShimDevice.h"

#include "../CommandList.h"
#include "../globals.h"
#include "../HackerDevice.h"

thread_local bool ResourcesAheadSpeculative = false;

namespace {

// How far the queue is looked into for an entry that fits the spare time
const size_t LOOK_AHEAD = 8;
// Spare time (the shortest of the last RING_SIZE original Present calls) a
// pump needs with dx12_resources_ahead = 1, and the part of it left over
const double SPARE_MS = 6.0, SPARE_KEPT_MS = 2.0;
// A file larger than this is left to its first use (12 ms at the starting
// estimate). By SIZE, not by the estimate that follows the measurements: one
// slow creation would otherwise drop the whole queue for the session.
const double TOO_LARGE_MB = 20.0;
// The estimate of a creation starts here (ms a MB) and follows the measured
// ones within these limits (a wait on the disk or a share of a texture that
// is there already says nothing about the next creation)
const double START_MS_PER_MB = 0.6, LEAST_MS_PER_MB = 0.2, MOST_MS_PER_MB = 1.0;
// Local video memory use above this part of the budget stops the pump
const double MEMORY_LIMIT = 0.8;
// v23.2: what is made ahead since the last config load may take at most this
// part of the local video memory budget (dx12_resources_ahead_mb overrides it
// in MB). 16 GB card ~1.2 GB, 8 GB ~0.6 GB, 4 GB ~0.3 GB. A file that would
// pass it is left to its first use, as before v23.1. A file counts once when
// its sections share one texture (share_duplicate_resources on, no pool
// index: the parts of ShareableFromFile that qualifies() does not cover),
// otherwise once per section; at least 64 KB (the smallest allocation a
// texture takes).
const double CARD_PART = 0.08, LEAST_CHARGE_MB = 0.0625;
const size_t RING_SIZE = 4;

std::mutex ahead_lock;
// The history's paths, as RecordResourceFileUse writes them, in its order
std::vector<std::wstring> history_paths;
std::unordered_set<std::wstring> history_set;
// Section NAMES of customResources, in the history's order, each with its
// file's size once it was looked at (-1 = not yet)
struct Entry {
	std::wstring name;
	double mb = -1;
};
std::deque<Entry> wanted;
bool queue_dirty = true;

// Counts. The first block is only touched under ahead_lock (the pump's
// thread); the second by Substantiate, on any thread
unsigned made, made_mb_x1000, failed, dropped, over_20;
// v23.2: MB made ahead since the last config load (a reload lets every texture
// go) and its shared files, the SECTIONS the limit left to their first use,
// and the limit (0 in the report = not known yet: no pump got as far as the
// query)
unsigned load_mb_x1000, capped;
std::unordered_set<std::wstring> charged;
double cap_mb;
INT64 made_ticks, made_longest;
volatile LONG64 used_since, made_again, on_use_count, on_use_ticks;

double ms_per_mb = START_MS_PER_MB;
INT64 frequency;
// Written after every original Present, outside the shim lock (a second swap
// chain may present on another thread: whole values only, a mixed ring is
// just a poorer estimate), read by the pump
volatile LONG64 present_ticks[RING_SIZE];
volatile LONG present_count;

INT64 previous_pump, last_report;
bool previous_made;
unsigned quiet_frames;
LONG64 seen_signature, reported_signature;

std::wstring plain_path(const std::wstring &path)
{
	if (path.starts_with(L"\\\\?\\UNC\\"))
		return L"\\\\" + path.substr(8);
	if (path.starts_with(L"\\\\?\\"))
		return path.substr(4);
	return path;
}

bool is_dds(const std::wstring &path)
{
	return path.size() > 4 && !_wcsicmp(path.c_str() + path.size() - 4, L".dds");
}

// The rules of design item 2, for the queue's build and for each take
bool qualifies(const CustomResource &r)
{
	if (r.filename.empty() || !is_dds(r.filename))
		return false;
	switch (r.override_type) {
	case CustomResourceType::BUFFER:
	case CustomResourceType::STRUCTURED_BUFFER:
	case CustomResourceType::RAW_BUFFER:
	case CustomResourceType::SAMPLER_STATE:
	case CustomResourceType::VIDEO:
		return false;
	default:
		break;
	}
	if (r.written_by_command_list || r.pool)
		return false;
	if ((r.bind_flags & ~D3D11_BIND_SHADER_RESOURCE) || r.misc_flags)
		return false;
	if (r.override_bind_flags != CustomResourceBindFlags::INVALID || r.override_misc_flags != ResourceMiscFlags::INVALID)
		return false;
	if (r.substantiated || r.resource || r.view)
		return false;
	return history_set.count(plain_path(r.filename)) != 0;
}

void build_queue()
{
	std::unordered_map<std::wstring, std::vector<std::wstring>> by_file;

	wanted.clear();
	for (const auto &entry : customResources) {
		if (qualifies(entry.second))
			by_file[plain_path(entry.second.filename)].push_back(entry.first);
	}
	for (const auto &path : history_paths) {
		auto found = by_file.find(path);
		if (found != by_file.end()) {
			for (const auto &name : found->second)
				wanted.push_back({name});
		}
	}
}

// MB, 0 when the file cannot be looked at (the pump then leaves it to its first use)
double file_mb(const std::wstring &path)
{
	WIN32_FILE_ATTRIBUTE_DATA data;

	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data))
		return 0;
	return ((double)data.nFileSizeHigh * 4294967296.0 + data.nFileSizeLow) / 1048576.0;
}

LONG64 signature()
{
	return (LONG64)made + failed + dropped + capped + (LONG64)cap_mb + over_20 + used_since + made_again + on_use_count + ((LONG64)wanted.size() << 32);
}

// Every 5 s while it changes, at once after the first change, and in between
// when 30 frames passed with no change (the last numbers of a burst); never
// twice in a quarter of a second
void report(INT64 now)
{
	const LONG64 sig = signature();

	if (sig != seen_signature) {
		seen_signature = sig;
		quiet_frames = 0;
	} else {
		quiet_frames++;
	}
	if (sig == reported_signature || !frequency)
		return;
	const double since = last_report ? (double)(now - last_report) / frequency : 1e9;
	if (since < 0.25 || (since < 5.0 && quiet_frames < 30))
		return;
	last_report = now;
	reported_signature = sig;
	const double ms = 1000.0 / frequency;
	// session_report.py and the harness's ahead_check.py read this line (v23.2 added its last clause)
	Dx12ReportNote("Mod resources made ahead (v23.1): %u made (%.0f MB, %.1f ms in all, the longest %.1f ms), %zu waiting,"
		" %u dropped as too large, %lld used since, %lld made again for other flags, %u failed; of the frames that made one"
		" %u ended over 20 ms; first uses that still made a texture from a file: %lld (%.1f ms);"
		" left to their first use by the video-memory limit of %.0f MB (v23.2): %u\n",
		made, made_mb_x1000 / 1000.0, made_ticks * ms, made_longest * ms, wanted.size(), dropped,
		(LONG64)used_since, (LONG64)made_again, failed, over_20, (LONG64)on_use_count, (LONG64)on_use_ticks * ms,
		cap_mb, capped);
}

}	// namespace

INT64 ResourcesAheadClock()
{
	LARGE_INTEGER now;

	QueryPerformanceCounter(&now);
	return now.QuadPart;
}

void ResourcesAheadHistoryAdd(const wchar_t *path)
{
	std::lock_guard<std::mutex> lock(ahead_lock);
	std::wstring plain = plain_path(path);

	if (history_set.insert(plain).second)
		history_paths.push_back(std::move(plain));
}

void ResourcesAheadConfigReloading()
{
	std::lock_guard<std::mutex> lock(ahead_lock);

	wanted.clear();
	queue_dirty = false;
	load_mb_x1000 = 0;
	charged.clear();
	cap_mb = 0;
}

void ResourcesAheadConfigReloaded(bool succeeded)
{
	std::lock_guard<std::mutex> lock(ahead_lock);

	queue_dirty = succeeded;
}

void ResourcesAheadNotePresent(LONG64 ticks)
{
	const LONG n = InterlockedIncrement(&present_count);

	InterlockedExchange64(&present_ticks[(ULONG)(n - 1) % RING_SIZE], ticks);
}

void ResourcesAheadNoteOnUse(INT64 ticks)
{
	InterlockedExchangeAdd64(&on_use_ticks, ticks);
	InterlockedIncrement64(&on_use_count);
}

void ResourcesAheadNoteUsed()
{
	InterlockedIncrement64(&used_since);
}

void ResourcesAheadNoteRemade()
{
	InterlockedIncrement64(&made_again);
}

void ResourcesAheadPump()
{
	const UINT mode = G->dx12_resources_ahead;

	if (!mode || !dx12_shim || !dx12_shim->hacker_device || ShimNative())
		return;
	std::lock_guard<std::mutex> lock(ahead_lock);
	const INT64 now = ResourcesAheadClock();

	if (!frequency) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		frequency = f.QuadPart;
	}
	// The frame that made a texture ended when this one began
	if (previous_made && previous_pump && (now - previous_pump) * 1000 > 20 * frequency)
		over_20++;
	previous_made = false;
	previous_pump = now;
	if (G->dx12_resources_ahead_mb)
		cap_mb = (double)G->dx12_resources_ahead_mb;
	report(now);

	// Without prefetch_resource_files nothing is made ahead (d3dx.ini says so),
	// also when it was switched off by a reload after the history was read
	if (!G->gConfigInitialized || G->gReloadConfigPending || !G->prefetch_resource_files || history_paths.empty())
		return;
	if (queue_dirty) {
		build_queue();
		queue_dirty = false;
	}
	if (wanted.empty())
		return;

	double spare = 0;
	if (mode == 1) {
		if ((ULONG)present_count < RING_SIZE)
			return;
		LONG64 shortest = present_ticks[0];
		for (size_t i = 1; i < RING_SIZE; i++) {
			const LONG64 ticks = present_ticks[i];
			if (ticks < shortest)
				shortest = ticks;
		}
		spare = shortest * 1000.0 / frequency;
		if (spare < SPARE_MS)
			return;
	}
	// Before the allocation, not after: a failed query or no budget = no pump
	DXGI_QUERY_VIDEO_MEMORY_INFO memory = {};
	if (!QueryLocalMemory(static_cast<ID3D11Device*>(dx12_shim->shim_device), &memory) || !memory.Budget
			|| memory.CurrentUsage > memory.Budget * MEMORY_LIMIT)
		return;
	cap_mb = G->dx12_resources_ahead_mb ? (double)G->dx12_resources_ahead_mb : memory.Budget * CARD_PART / 1048576.0;

	// The first of the next LOOK_AHEAD entries that fits. One that does not
	// fit goes to the BACK of the queue: left at the front, eight large files
	// would hold up every smaller one behind them for the whole session.
	const size_t look = wanted.size() < LOOK_AHEAD ? wanted.size() : LOOK_AHEAD;
	for (size_t seen = 0; seen < look; seen++) {
		Entry entry = std::move(wanted.front());
		wanted.pop_front();
		auto found = customResources.find(entry.name);
		if (found == customResources.end() || !qualifies(found->second))
			continue;
		CustomResource &resource = found->second;
		const bool waited = entry.mb >= 0;
		if (!waited)
			entry.mb = file_mb(resource.filename);
		const double mb = entry.mb;
		if (mb <= 0) {
			// No file there: not tried, so that no warning comes up for a
			// section nothing may ever draw. First use tries, and says so.
			failed++;
			continue;
		}
		if (mb > TOO_LARGE_MB) {
			dropped++;
			continue;
		}
		if (mode == 1 && mb * ms_per_mb > spare - SPARE_KEPT_MS) {
			wanted.push_back(std::move(entry));
			continue;
		}
		// An entry that waited was measured frames ago: if the file is gone or
		// another by now, it is looked at afresh at its next turn
		if (waited && file_mb(resource.filename) != mb) {
			entry.mb = -1;
			wanted.push_back(std::move(entry));
			continue;
		}
		// v23.2: over the video-memory limit = out of the queue until the next
		// load, so that it does not come round again
		std::wstring path = plain_path(resource.filename);
		const bool shared = G->share_duplicate_resources && resource.pool_index == -2;
		const bool charge_it = !shared || !charged.count(path);
		const unsigned charge_x1000 = (unsigned)((mb < LEAST_CHARGE_MB ? LEAST_CHARGE_MB : mb) * 1000 + 0.5);
		if (charge_it && (load_mb_x1000 + charge_x1000) / 1000.0 > cap_mb) {
			capped++;
			continue;
		}

		const INT64 began = ResourcesAheadClock();
		const bool made_it = resource.SubstantiateAhead(dx12_shim->hacker_device->GetPassThroughOrigDevice1());
		const INT64 took = ResourcesAheadClock() - began;
		if (!made_it) {
			failed++;
			break;
		}
		made++;
		made_mb_x1000 += (unsigned)(mb * 1000);
		if (charge_it) {
			load_mb_x1000 += charge_x1000;
			if (shared)
				charged.insert(std::move(path));
		}
		made_ticks += took;
		if (took > made_longest)
			made_longest = took;
		previous_made = true;
		// The estimate follows what a creation measured, from files that are worth
		// it and creations that copied something (under 1 ms = a texture another
		// section had made already, handed over)
		const double took_ms = took * 1000.0 / frequency;
		if (mb >= 1.0 && took_ms >= 1.0) {
			ms_per_mb = 0.5 * ms_per_mb + 0.5 * took_ms / mb;
			ms_per_mb = ms_per_mb < LEAST_MS_PER_MB ? LEAST_MS_PER_MB : ms_per_mb > MOST_MS_PER_MB ? MOST_MS_PER_MB : ms_per_mb;
		}
		break;
	}
}
