#include "Dx12Common.h"

#include <immintrin.h>
#include <intrin.h>

#include "util.h"

#include "../globals.h"
#include "../IniHandler.h"

#include "Bridge.h"
#include "HashDump.h"
#include "ResourceTracker.h"
#include "UploadHashReadback.h"

Dx12Stats dx12_stats;
Dx12Memory dx12_memory;
volatile UINT dx12_frame;
volatile UINT dx12_raytracing_frame;

static bool has_avx2()
{
	int regs[4];

	__cpuid(regs, 0);
	if (regs[0] < 7)
		return false;
	// AVX and OSXSAVE, then the OS saving the XMM and YMM state
	__cpuid(regs, 1);
	if ((regs[2] & 0x18000000) != 0x18000000 || (_xgetbv(0) & 6) != 6)
		return false;
	__cpuidex(regs, 7, 0);
	return (regs[1] & 0x20) != 0;
}

static const bool avx2_available = has_avx2();

bool Dx12HasAvx2()
{
	return avx2_available;
}

static void copy_write_combined_sse41(BYTE *dst, const BYTE *src, size_t count)
{
	size_t head, i;

	head = (16 - ((uintptr_t)src & 15)) & 15;
	if (head > count)
		head = count;

	memcpy(dst, src, head);
	for (i = head; i + 16 <= count; i += 16)
		_mm_storeu_si128((__m128i*)(dst + i), _mm_stream_load_si128((__m128i*)(src + i)));
	memcpy(dst + i, src + i, count - i);
}

// Local change 2026-11-19 (not upstream; v11 2026-11-20: moved into the dev's
// helper): eight 256-bit streaming loads before storing, instead of one at a
// time. On a Ryzen 7 5800X3D that read write-combined memory at 13.6 GB/s
// instead of 5.8 GB/s with 16-byte loads (C:\Tools\wcbench). The bytes that end
// up in dst, and so the hash, are the same on every path.
static void copy_write_combined_avx2(BYTE *dst, const BYTE *src, size_t count)
{
	size_t head, i;

	head = (32 - ((uintptr_t)src & 31)) & 31;
	if (head > count)
		head = count;

	memcpy(dst, src, head);
	// src + i is 32-byte aligned from here on, dst + i may not be
	for (i = head; i + 256 <= count; i += 256) {
		const __m256i *s = (const __m256i*)(src + i);
		__m256i r0 = _mm256_stream_load_si256(s);
		__m256i r1 = _mm256_stream_load_si256(s + 1);
		__m256i r2 = _mm256_stream_load_si256(s + 2);
		__m256i r3 = _mm256_stream_load_si256(s + 3);
		__m256i r4 = _mm256_stream_load_si256(s + 4);
		__m256i r5 = _mm256_stream_load_si256(s + 5);
		__m256i r6 = _mm256_stream_load_si256(s + 6);
		__m256i r7 = _mm256_stream_load_si256(s + 7);
		__m256i *t = (__m256i*)(dst + i);
		_mm256_storeu_si256(t, r0);
		_mm256_storeu_si256(t + 1, r1);
		_mm256_storeu_si256(t + 2, r2);
		_mm256_storeu_si256(t + 3, r3);
		_mm256_storeu_si256(t + 4, r4);
		_mm256_storeu_si256(t + 5, r5);
		_mm256_storeu_si256(t + 6, r6);
		_mm256_storeu_si256(t + 7, r7);
	}
	for (; i + 32 <= count; i += 32)
		_mm256_storeu_si256((__m256i*)(dst + i), _mm256_stream_load_si256((const __m256i*)(src + i)));
	_mm256_zeroupper();
	memcpy(dst + i, src + i, count - i);
}

uint32_t Dx12Crc32cWriteCombined(uint32_t hash, const BYTE *src, size_t length)
{
	__declspec(align(32)) BYTE chunk[16 * 1024];
	size_t count;

	// Local change 2026-11-19 (not upstream): drain this thread's
	// write-combining buffers first. Reading back an upload the same thread
	// has just written was up to 2.8x slower without it
	// (C:\Tools\wcbench\rawbench.cpp).
	_mm_sfence();

	while (length) {
		count = length < sizeof(chunk) ? length : sizeof(chunk);
		if (avx2_available)
			copy_write_combined_avx2(chunk, src, count);
		else
			copy_write_combined_sse41(chunk, src, count);

		hash = crc32c_hw(hash, chunk, count);
		src += count;
		length -= count;
	}

	return hash;
}

void Dx12LogForwardedQuery(const char *proxy, REFIID riid, HRESULT hr)
{
	static SRWLOCK lock = SRWLOCK_INIT;
	static GUID seen[64];
	static unsigned count;
	bool is_new = true;
	unsigned i;

	AcquireSRWLockExclusive(&lock);
	for (i = 0; i < count && is_new; i++)
		is_new = !IsEqualGUID(seen[i], riid);
	if (is_new && count < ARRAYSIZE(seen))
		seen[count++] = riid;
	else
		is_new = false;
	ReleaseSRWLockExclusive(&lock);

	if (is_new)
		Dx12LogInfo("%s forwarded QueryInterface(%s) to the original = 0x%x\n", proxy, NameFromIID(riid).c_str(), hr);
}

// ---- v16.5: tricks, and one of them on trial (Dx12Common.h) ----

enum { TRICK_MMCSS, TRICK_BOOST, TRICK_COUNT };
static const wchar_t *const trick_names[TRICK_COUNT] = { L"mmcss", L"boost" };
static const char *const trick_names_narrow[TRICK_COUNT] = { "mmcss", "boost" };
// After this many presents in a row from a thread that is not the one a trick
// is on for, the trick is given up
const UINT TRICK_OTHER_THREAD_PRESENTS = 600;
// What the ini wants: written at a config load on its thread, read at presents
static volatile LONG trick_wanted[TRICK_COUNT];
static volatile LONG trial_trick = -1, trial_ms = 300000, tricks_generation;
// The state: changed at presents (tricks_upkeep), read by the report's line,
// which may come on another thread (the frame end of a game that sends
// Reflex markers): under tricks_lock.
// trick_on: in effect for trick_thread (mmcss: that thread is in its task;
// boost: its priority is raised and boost_handle is held). trick_failed: it
// could not be switched on, or was given up; not wanted until the config is
// read again.
static SRWLOCK tricks_lock = SRWLOCK_INIT;
static bool trick_on[TRICK_COUNT], trick_failed[TRICK_COUNT];
static DWORD trick_thread[TRICK_COUNT];
// The presents in a row that came from another thread than trick_thread
static UINT trick_other_thread[TRICK_COUNT];
static char trick_note[TRICK_COUNT][112];
static LONG tricks_seen_generation;
// A trick that was on when the config was read again and could not be
// switched off then (mmcss, asked by another thread than its own): it is not
// wanted until it has gone off, whatever the config says now
static bool trick_stale[TRICK_COUNT];
// The trick on trial as the last upkeep took it (-1: none, or one that can
// have no turns: trial_void_good / trial_void_boost say why), the turn its
// timer wants, whether its trick was switched since the report's last line,
// how often since the start
static LONG trial_seen = -1;
// Why a named trial has no turns: its trick (this index) is on for good as
// well; it is boost while mmcss is named. And: boost is wanted but held off
// by mmcss. Flags for the report's line, which makes the text.
static int trial_void_good = -1;
static bool trial_void_boost, boost_held;
static bool trial_on, trial_switched;
static ULONGLONG trial_since;
static LONG64 trial_switches;
static HANDLE mmcss_handle;
// Another thread asked the one in the task to leave, and the note says so
// (written once, not at each present that asks)
static bool mmcss_leave_asked;
// The Multimedia Class Scheduler's task the thread joins ([Rendering]
// dx12_mmcss_task)
static wchar_t mmcss_task[64] = L"Games";
// A handle of the boosted thread (to put its priority back from any thread)
// and the priority it had
static HANDLE boost_handle;
static int boost_before;

// Whether name is one of the names of list (separated by commas, semicolons
// or blanks; case does not matter)
static bool trick_named(const wchar_t *list, const wchar_t *name)
{
	size_t length = wcslen(name);

	while (list && *list) {
		size_t token = wcscspn(list, L",; \t");

		if (token == length && !_wcsnicmp(list, name, length))
			return true;
		list += token;
		list += wcsspn(list, L",; \t");
	}
	return false;
}

void Dx12SetTricks(const wchar_t *on, const wchar_t *trial, int trial_seconds, const wchar_t *task)
{
	LONG on_trial = -1;
	int t;

	AcquireSRWLockExclusive(&tricks_lock);
	wcsncpy_s(mmcss_task, task && *task ? task : L"Games", _TRUNCATE);
	ReleaseSRWLockExclusive(&tricks_lock);
	for (t = 0; t < TRICK_COUNT; t++) {
		InterlockedExchange(&trick_wanted[t], trick_named(on, trick_names[t]));
		if (trick_named(trial, trick_names[t]) && on_trial < 0)
			on_trial = t;
	}
	if (trial_seconds < 1)
		trial_seconds = 1;
	if (trial_seconds > 86400)
		trial_seconds = 86400;
	InterlockedExchange(&trial_ms, trial_seconds * 1000);
	InterlockedExchange(&trial_trick, on_trial);
	// The next present switches off whatever is on and starts anew: what
	// failed may be tried again, a trial begins with an "off" turn
	InterlockedIncrement(&tricks_generation);
}

// With tricks_lock held, at a present.
// on: for the calling thread. False: it could not be switched on (the note
// says why); the caller then has nothing to undo.
// off: for trick_thread[trick]. False: it is still on, because only that
// thread can do it and another one asked (mmcss); the caller keeps the trick
// as on and asks again at later presents.
static bool trick_switch(int trick, bool on)
{
	char *note = trick_note[trick];
	const size_t size = sizeof(trick_note[trick]);
	DWORD me = GetCurrentThreadId();
	HANDLE thread = GetCurrentThread();

	if (trick == TRICK_MMCSS) {
		static HMODULE avrt;
		static HANDLE (WINAPI *join)(LPCWSTR, LPDWORD);
		static BOOL (WINAPI *leave)(HANDLE);

		if (on) {
			DWORD index = 0;
			int before = GetThreadPriority(thread);

			if (!avrt && (avrt = LoadLibraryW(L"avrt.dll")) != NULL) {
				join = (HANDLE (WINAPI *)(LPCWSTR, LPDWORD))GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW");
				leave = (BOOL (WINAPI *)(HANDLE))GetProcAddress(avrt, "AvRevertMmThreadCharacteristics");
			}
			if (!join || !leave) {
				_snprintf_s(note, size, _TRUNCATE, "avrt.dll cannot be used");
				return false;
			}
			// One that is at HIGHEST or above already may be in a task
			// of the game's own choosing: not touched
			if (before == THREAD_PRIORITY_ERROR_RETURN || before >= THREAD_PRIORITY_HIGHEST) {
				_snprintf_s(note, size, _TRUNCATE, "thread %lu is at priority %d already: not joined", me, before);
				return false;
			}
			mmcss_handle = join(mmcss_task, &index);
			if (!mmcss_handle) {
				// 1550 (ERROR_INVALID_TASK_NAME): no such task, or one
				// whose registry values the scheduler does not take
				_snprintf_s(note, size, _TRUNCATE, "joining the task \"%ls\" failed, error %lu", mmcss_task, GetLastError());
				return false;
			}
			_snprintf_s(note, size, _TRUNCATE, "thread %lu joined the task \"%ls\", priority %d -> %d", me, mmcss_task, before,
				GetThreadPriority(thread));
			mmcss_leave_asked = false;
			return true;
		}
		// Only the thread that joined can leave
		if (me != trick_thread[trick]) {
			if (!mmcss_leave_asked)
				_snprintf_s(note, size, _TRUNCATE, "thread %lu is to leave its task when it presents again (thread %lu asked)",
					trick_thread[trick], me);
			mmcss_leave_asked = true;
			return false;
		}
		mmcss_leave_asked = false;
		if (leave(mmcss_handle))
			_snprintf_s(note, size, _TRUNCATE, "thread %lu left its task", me);
		else
			_snprintf_s(note, size, _TRUNCATE, "thread %lu could not leave its task, error %lu", me, GetLastError());
		mmcss_handle = NULL;
		return true;
	}
	if (trick == TRICK_BOOST) {
		if (on) {
			int before = GetThreadPriority(thread);

			// Raised, never lowered: nothing to do for a thread that is
			// there or above already (which then counts as not switched)
			if (before == THREAD_PRIORITY_ERROR_RETURN || before >= THREAD_PRIORITY_ABOVE_NORMAL) {
				_snprintf_s(note, size, _TRUNCATE, "thread %lu is at priority %d already: nothing to raise", me, before);
				return false;
			}
			if (!DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &boost_handle, THREAD_SET_INFORMATION,
					FALSE, 0)) {
				_snprintf_s(note, size, _TRUNCATE, "no handle of thread %lu, error %lu", me, GetLastError());
				boost_handle = NULL;
				return false;
			}
			if (!SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL)) {
				_snprintf_s(note, size, _TRUNCATE, "the priority could not be raised, error %lu", GetLastError());
				CloseHandle(boost_handle);
				boost_handle = NULL;
				return false;
			}
			boost_before = before;
			_snprintf_s(note, size, _TRUNCATE, "thread %lu: priority %d -> %d", me, before, GetThreadPriority(thread));
			return true;
		}
		// Through the handle: the thread may not be the caller
		if (SetThreadPriority(boost_handle, boost_before))
			_snprintf_s(note, size, _TRUNCATE, "thread %lu: priority back to %d", trick_thread[trick], boost_before);
		else
			_snprintf_s(note, size, _TRUNCATE, "thread %lu: priority %d could not be put back, error %lu", trick_thread[trick],
				boost_before, GetLastError());
		CloseHandle(boost_handle);
		boost_handle = NULL;
		return true;
	}
	return on ? false : true;
}

// With tricks_lock held: trick t, which is on, is switched off if that can be
// done from this thread, and a switch of the trial's trick is counted
static void trick_off(int t, LONG trial)
{
	if (!trick_switch(t, false))
		return;
	trick_on[t] = false;
	if (t == trial) {
		trial_switches++;
		trial_switched = true;
	}
}

// At each present, on its thread. With nothing wanted, on or on trial this
// is a few loads and compares, and no lock.
static void tricks_upkeep()
{
	LONG generation = tricks_generation, trial = trial_trick;
	bool anything = trial >= 0 || generation != tricks_seen_generation, want[TRICK_COUNT];
	DWORD me;
	int t;

	for (t = 0; t < TRICK_COUNT && !anything; t++)
		anything = trick_wanted[t] || trick_on[t];
	if (!anything)
		return;

	me = GetCurrentThreadId();
	AcquireSRWLockExclusive(&tricks_lock);
	if (trial < 0 || trial >= TRICK_COUNT)
		trial = -1;
	if (generation != tricks_seen_generation) {
		// The config was read: everything goes off (as far as this thread
		// can do it), then on again as it is wanted now, with the task
		// named now; what failed may be tried again; a trial starts anew
		tricks_seen_generation = generation;
		for (t = 0; t < TRICK_COUNT; t++) {
			if (trick_on[t])
				trick_off(t, trial_seen);
			// One that only its own thread can switch off is still
			// on: stale, see trick_stale
			trick_stale[t] = trick_on[t];
			trick_failed[t] = false;
			trick_other_thread[t] = 0;
		}
		trial_on = false;
		trial_since = 0;
	}
	// A trial that can have no turns is none: its trick is on for good as
	// well, or it is boost while mmcss is named (boost then stays off)
	trial_void_good = -1;
	trial_void_boost = false;
	if (trial >= 0 && trick_wanted[trial]) {
		trial_void_good = trial;
		trial = -1;
	} else if (trial == TRICK_BOOST && trick_wanted[TRICK_MMCSS]) {
		trial_void_boost = true;
		trial = -1;
	}
	trial_seen = trial;
	if (trial < 0 || trick_failed[trial]) {
		// (A trick that cannot be switched has no turns either)
		trial_on = false;
	} else {
		ULONGLONG now = GetTickCount64();

		if (!trial_since) {
			trial_since = now;
		} else if (now - trial_since >= (ULONGLONG)trial_ms) {
			trial_on = !trial_on;
			trial_since = now;
		}
	}
	for (t = 0; t < TRICK_COUNT; t++)
		want[t] = !trick_failed[t] && !trick_stale[t] && (trick_wanted[t] || (t == trial && trial_on));
	// The two are about the same thing, one thread's priority, and one would
	// read what the other did: never both at once. mmcss goes first: boost is
	// held off while mmcss is wanted (named for good, or its trial's turn is
	// ON) or is still on (an "off" that waits for its own thread). local change
	// 2026-12-06 (v18.1): boost was held off for a WHOLE trial of mmcss, so with
	// boost named for good (kept after trial 1) the off turns had neither trick
	// and the trial set mmcss against nothing; now an off turn has boost from
	// its second present (the hold is decided before mmcss leaves, so boost
	// comes back one present later), and a trial of mmcss sets it against
	// boost (trial 2). Also new: an mmcss that failed or was given up is not
	// wanted, so once its thread has left the task it no longer keeps boost
	// off (named for good with it, or in a trial of mmcss that failed). Not
	// changed: a trial of BOOST has no turns while mmcss is named in
	// dx12_trick, failed or not (trial_void_boost above).
	boost_held = want[TRICK_BOOST] && (want[TRICK_MMCSS] || trick_on[TRICK_MMCSS]);
	if (boost_held)
		want[TRICK_BOOST] = false;
	// A trick stays with the thread it was switched on for. If another one
	// presents for long, the trick is given up (failed until the config is
	// read again): its effect is on a thread that no longer presents.
	for (t = 0; t < TRICK_COUNT; t++) {
		if (!trick_on[t])
			continue;
		if (me == trick_thread[t]) {
			trick_other_thread[t] = 0;
		} else if (++trick_other_thread[t] >= TRICK_OTHER_THREAD_PRESENTS) {
			trick_other_thread[t] = 0;
			trick_failed[t] = true;
			want[t] = false;
		}
	}
	// Off first, then on. An "off" that only the trick's own thread can do
	// (mmcss) is asked again at each present until that thread presents. A
	// stale trick that has gone off is wanted again from the next present.
	for (t = 0; t < TRICK_COUNT; t++) {
		if (trick_on[t] && !want[t])
			trick_off(t, trial);
		if (!trick_on[t])
			trick_stale[t] = false;
	}
	for (t = 0; t < TRICK_COUNT; t++) {
		if (trick_on[t] || !want[t])
			continue;
		if (trick_switch(t, true)) {
			trick_on[t] = true;
			trick_thread[t] = me;
			trick_other_thread[t] = 0;
			if (t == trial) {
				trial_switches++;
				trial_switched = true;
			}
		} else {
			trick_failed[t] = true;
		}
	}
	ReleaseSRWLockExclusive(&tricks_lock);
}

void Dx12TricksReport(LONG64 presents)
{
	char on[64] = "", notes[TRICK_COUNT * 128 + 192] = "";
	const char *state;
	bool anything, switched;
	LONG64 switches;
	LONG trial;
	int t;

	AcquireSRWLockExclusive(&tricks_lock);
	trial = trial_seen;
	anything = trial >= 0 || trial_void_good >= 0 || trial_void_boost || boost_held;
	for (t = 0; t < TRICK_COUNT; t++) {
		anything |= trick_wanted[t] || trick_on[t] || trick_note[t][0];
		if (trick_on[t]) {
			strcat_s(on, on[0] ? ", " : "");
			strcat_s(on, trick_names_narrow[t]);
		}
		if (trick_note[t][0]) {
			strcat_s(notes, notes[0] ? "; " : "");
			strcat_s(notes, trick_names_narrow[t]);
			strcat_s(notes, ": ");
			strcat_s(notes, trick_note[t]);
		}
	}
	if (boost_held) {
		strcat_s(notes, notes[0] ? "; " : "");
		strcat_s(notes, "boost: not with mmcss in play");
	}
	if (trial_void_good >= 0) {
		strcat_s(notes, notes[0] ? "; " : "");
		strcat_s(notes, "no trial of ");
		strcat_s(notes, trick_names_narrow[trial_void_good]);
		strcat_s(notes, ": it is named in dx12_trick as well");
	}
	if (trial_void_boost) {
		strcat_s(notes, notes[0] ? "; " : "");
		strcat_s(notes, "no trial of boost: it stays off while mmcss is named");
	}
	// The turn that is in effect: ON while the trial's trick is on (also one
	// that was given up and whose thread has yet to leave its task), else
	// "failed" for one that could not be switched (it has no turns), or off
	state = trial < 0 ? "-" : trick_on[trial] ? "ON" : trick_failed[trial] ? "failed" : "off";
	switched = trial_switched;
	trial_switched = false;
	switches = trial_switches;
	ReleaseSRWLockExclusive(&tricks_lock);
	if (!anything)
		return;
	// session_report.py, trial.py and check.sh (tricks) read this line
	Dx12ReportNote("Tricks (v16.5): at present %lld: on: %s; trial: %s %s%s, %lld switches since the start; %s\n", presents,
		on[0] ? on : "none", trial >= 0 ? trick_names_narrow[trial] : "none", state, switched ? " (switched in this line)" : "",
		switches, notes[0] ? notes : "nothing switched yet");
}

void Dx12FramePresented()
{
	static ULONGLONG last_report;
	static unsigned frames, reports;
	ULONGLONG now = GetTickCount64();
	double seconds, per_frame;
	LONG64 draws, dispatches, closed, executed, calls, blas, rays, skips, reruns;

	dx12_frame++;
	tricks_upkeep();	// v16.5
	// local change 2026-11-24 (v13.6): the followed upload heaps, see
	// Dx12PooledHeap in ResourceTracker.h. Here, at every present and not
	// under the shim's lock.
	Dx12HeapPoolUpkeep();
	Dx12FinishUploadHashes();
	Dx12DumpFramePresented();

	// Without the shim there is no engine to load the mods, but what the
	// game uses can still be compared with them
	if (!dx12_shim && !G->gConfigInitialized
	    && (GetSystemTicks() - G->ticks_at_launch) / 1'000'000.0f > G->gConfigInitializationDelay)
		LoadSkippedIncludes();

	if (!last_report)
		last_report = now;
	frames++;
	if (now - last_report < 5000)
		return;

	draws = InterlockedExchange64(&dx12_stats.draws, 0);
	dispatches = InterlockedExchange64(&dx12_stats.dispatches, 0);
	closed = InterlockedExchange64(&dx12_stats.lists_closed, 0);
	executed = InterlockedExchange64(&dx12_stats.lists_executed, 0);
	calls = InterlockedExchange64(&dx12_stats.execute_calls, 0);
	blas = InterlockedExchange64(&dx12_stats.blas_builds, 0);
	rays = InterlockedExchange64(&dx12_stats.dispatch_rays, 0);
	seconds = (now - last_report) / 1000.0;
	per_frame = 1.0 / frames;

	// Keeps a long session from filling the log at the default log level
	const unsigned startup_reports = 12;
	const bool info = ++reports <= startup_reports;
	if (info) {
		Dx12LogInfo("%u frames in %.1fs (%.1f fps), per frame: %.0f draws, %.0f dispatches, %.1f command lists closed, %.1f executed in %.1f calls\n",
			frames, seconds, frames / seconds, draws * per_frame, dispatches * per_frame,
			closed * per_frame, executed * per_frame, calls * per_frame);
	} else {
		Dx12LogDebug("%u frames in %.1fs (%.1f fps), per frame: %.0f draws, %.0f dispatches, %.1f command lists closed, %.1f executed in %.1f calls\n",
			frames, seconds, frames / seconds, draws * per_frame, dispatches * per_frame,
			closed * per_frame, executed * per_frame, calls * per_frame);
	}
	skips = InterlockedExchange64(&dx12_stats.present_skips, 0);
	reruns = InterlockedExchange64(&dx12_stats.present_reruns, 0);
	if (skips || reruns) {
		if (info)
			Dx12LogInfo("Frame generation presents: %lld left [Present] out, %lld ran it again\n", skips, reruns);
		else
			Dx12LogDebug("Frame generation presents: %lld left [Present] out, %lld ran it again\n", skips, reruns);
	}
	if (blas || rays) {
		Dx12LogInfo("Ray tracing: %.1f acceleration structure builds and %.1f DispatchRays per frame\n",
			blas * per_frame, rays * per_frame);
	}
	Dx12HashReport(info, reports == startup_reports);
	if (LogFile)
		fflush(LogFile);

	frames = 0;
	last_report = now;
}
