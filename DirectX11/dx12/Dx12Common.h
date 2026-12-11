#pragma once

#include <stdint.h>

#include <d3d12.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include "log.h"

#define Dx12LogInfo(fmt, ...) LogInfo("[DX12] " fmt, __VA_ARGS__)
#define Dx12LogDebug(fmt, ...) LogDebug("[DX12] " fmt, __VA_ARGS__)

inline bool Dx12IsHardwareAdapter(IDXGIFactory4 *factory, LUID luid)
{
	Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
	DXGI_ADAPTER_DESC1 desc;
	return SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))
		&& SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
}

// The D3D12 objects the game sees are proxies: COM objects of our own that
// derive from the newest version of the interface in the SDK and forward to
// the original. generated/*.inl holds the forwarding half of each class, see
// tools/gen_dx12_proxies.py.
//
// Reference counting follows the original object: every reference on a proxy
// is also a reference on its original, so the counts the game reads back stay
// what it expects, and the proxy goes away with its last reference.
//
// A proxy asks the original for the newest interface it implements once, when
// it is created, and from then on answers QueryInterface for that version and
// everything below it with itself. Anything else is forwarded, which hands out
// an unwrapped interface: fine for the side interfaces that exist today, but a
// newer ID3D12Device or ID3D12GraphicsCommandList than this SDK knows would
// bypass us, hence the log line.
void Dx12LogForwardedQuery(const char *proxy, REFIID riid, HRESULT hr);

// Returns the original of an object that may be one of our proxies. Proxy
// classes are final, so comparing the vtable pointer identifies them without
// a QueryInterface round trip, which matters for ExecuteCommandLists and
// SetDescriptorHeaps.
template <class Proxy, class Interface>
static inline Interface* Dx12Unwrap(Interface *object)
{
	if (object && *(void**)object == Proxy::sVtbl)
		return static_cast<Proxy*>(object)->mOrig;
	return object;
}

// Finds our proxy behind an arbitrary interface pointer, which may be another
// layer's wrapper around it. The caller releases the result.
template <class Proxy>
static inline Proxy* Dx12QueryProxy(IUnknown *unknown)
{
	Proxy *proxy = NULL;

	if (!unknown || FAILED(unknown->QueryInterface(Proxy::ProxyIID, (void**)&proxy)))
		return NULL;
	return proxy;
}

// For the interface version tables of the proxies, ordered oldest first.
// Returns the index of the newest interface the object implements and that
// interface, with a reference, in *newest.
static inline int Dx12QueryNewest(IUnknown *unknown, const IID *const *iids, int count, void **newest)
{
	int i;

	for (i = count - 1; i >= 0; i--) {
		if (SUCCEEDED(unknown->QueryInterface(*iids[i], newest)))
			return i;
	}
	*newest = NULL;
	return -1;
}

static inline int Dx12FindIID(const IID *const *iids, int count, REFIID riid)
{
	int i;

	for (i = 0; i < count; i++) {
		if (IsEqualIID(*iids[i], riid))
			return i;
	}
	return -1;
}

// Counters since the last report, see Dx12FramePresented.
struct Dx12Stats {
	volatile LONG64 draws;
	volatile LONG64 dispatches;
	volatile LONG64 lists_closed;
	volatile LONG64 lists_executed;
	volatile LONG64 execute_calls;
	volatile LONG64 blas_builds;
	volatile LONG64 dispatch_rays;
	// Signals of the fence for what game lists had pinned
	volatile LONG64 pin_signals;
	// The times those lists were executed on another queue than ours,
	// which gets a fence of its own for them
	volatile LONG64 pin_lates;
	// The times such a queue was made to wait for ours, and the times its
	// lists were executed without for it not being possible, see
	// Dx12ShimQueueWaits
	volatile LONG64 queue_waits;
	volatile LONG64 queue_waits_skipped;
	// The pages Dx12ShimUpload hands out memory from
	volatile LONG64 upload_pages_created;
	volatile LONG64 upload_pages_released;
	// Resources of mods given another D3D12 resource for a write, see
	// ShimRenameResource
	volatile LONG64 resources_renamed;
	volatile LONG64 rename_allocations;
	// Presents frame generation added: those that left [Present] out, as it
	// did not use the swap chain's buffers, and those that ran it again
	volatile LONG64 present_skips;
	volatile LONG64 present_reruns;
};
extern Dx12Stats dx12_stats;

// What the resources of mods take of the memory of the GPU now, by what
// GetResourceAllocationInfo says of them
struct Dx12Memory {
	volatile LONG64 texture_bytes, buffer_bytes;
	volatile LONG textures, buffers;
	// Buffers of less than 64 KB, which take 64 KB each, and the bytes
	// they were asked for
	volatile LONG small_buffers;
	volatile LONG64 small_buffer_asked;
	// Kept by ShimRenameResource
	volatile LONG64 spare_bytes;
	volatile LONG spares, renamed;
	// Evicted by Dx12ShimEvictIdle now, and since the last report: evicted,
	// made resident again, with the time that took in performance counter
	// ticks, and left out of what was recorded as that failed
	LONG evicted;
	LONG64 evicted_bytes;
	LONG evictions, restores, restore_failures;
	LONG64 eviction_bytes, restore_bytes, restore_ticks;
	// Since the last report: the game's own Evict calls for its resources,
	// those held back (Dx12GameEvict) and those held back before that were
	// passed on, and the resources of the game lists of ours were to read
	// while it had them evicted, made resident again or left out as that
	// failed
	volatile LONG game_evictions, game_evictions_held, game_evictions_passed;
	LONG game_restores, game_restore_failures;
};
extern Dx12Memory dx12_memory;

// The last frame the game built an acceleration structure or dispatched rays
// in, 0 if never: whether it is ray tracing, which changes how it skins
extern volatile UINT dx12_raytracing_frame;

// Presents so far, for telling how long ago something happened
extern volatile UINT dx12_frame;

// A buffer range written again within this many frames, this many times in a
// row, is taken for dynamic and no longer hashed
const UINT DX12_HOT_FRAMES = 30;
const UINT DX12_HOT_LIMIT = 4;
// The same for a texture's top mip, counting writes within one frame once. A
// game may fill a texture over a few frames while it loads, then keep it, and
// a mod can only match the hash of what it ends up with.
const UINT DX12_HOT_TEXTURE_LIMIT = 16;

void Dx12FramePresented();

// local change 2026-12-05 (v16.5, not upstream; a test tool of
// D:\DX12 WIP\TRICKS-PLAN.md): TRICKS, AND ONE OF THEM ON TRIAL. Small things
// that may or may not make a game smoother, each off unless d3dx.ini names
// it. [Rendering] dx12_trick = names: on for good. dx12_trial = one name: that
// trick is switched on and off in turns of dx12_trial_seconds while the game
// runs (it starts off), and the report says at each of its 5 second lines
// which turn it is ("Tricks (v16.5)": ON, off, or failed), so that the frame
// times of the two turns can be compared within one session (the "Frame
// times (v16.3)" line; v16.5-facts\trial.py). The switching is done at a
// present, on its thread; both tricks are about that thread, the game's
// render thread:
//  mmcss  it joins a task of the Multimedia Class Scheduler (avrt.dll, loaded
//         when first wanted), which puts it above the normal priorities, and
//         leaves the task when the trick goes off. The task: dx12_mmcss_task,
//         "Games" unless set. On the PC this was written on "Games" cannot be
//         joined (error 1550: its registry "Clock Rate" is 0xFFFFFFFF, a
//         tweak, and the scheduler does not take the task); every other task
//         can. Not for a thread that is at HIGHEST or above already.
//  boost  its priority goes to THREAD_PRIORITY_ABOVE_NORMAL, one step above
//         the game's other threads, and back to what it was when the trick
//         goes off. Not for a thread that is there or above already.
// Never both at once: boost stays off while mmcss is wanted (named for good, or
// the ON turn of its trial) or is still on. So with boost named for good and
// mmcss on trial, the off turns have boost from their second present: the
// trial sets mmcss against boost (v18.1, 2026-12-06; before it boost stayed
// off for the whole trial, and an mmcss that failed kept it off too). A trick
// that could not be switched on is "failed" until the config is read again (a
// trial of it has no turns then); the report's line says what each switch
// did. A trial has no turns either if its trick is named in dx12_trick as
// well, or is boost while mmcss is named: the line then names no trial and
// says why. The turn in the line is what is in effect (ON = the trial's
// trick is on), and a switch is counted where that trick was really switched.
// A trick stays with the thread it was switched on for: if another thread
// presents for 600 presents in a row, it is given up (failed). boost is put
// back from any thread, at once; an mmcss thread can only leave its task
// itself, so asked by another thread (the 600 presents, a config reload, a
// turn's end) it stays in it, and stays listed as on, until it presents
// again and leaves. When the config is read again everything that is on
// goes off first, in that way. Once a trick has been switched the line stays
// for the rest of the run (its notes are the record).
// (Tried 2026-12-05 and taken out again: "background",
// ID3D12Device6::SetBackgroundProcessingMode(DISABLE_BACKGROUND_WORK). Windows
// hands that mode out in Developer Mode only: the call returned 0x887a002d,
// DXGI_ERROR_SDK_COMPONENT_MISSING.)
// For IniHandler, at each config load:
void Dx12SetTricks(const wchar_t *on, const wchar_t *trial, int trial_seconds, const wchar_t *mmcss_task);
// For Dx12ReportAllocations, at each of its 5 second lines: the line, if a
// trick is wanted, on, on trial, or was switched before
void Dx12TricksReport(LONG64 presents);

bool Dx12HasAvx2();

// crc32c_hw for memory that may be an upload heap. Those are write combined,
// where ordinary reads are an order of magnitude slower than the streaming
// loads this uses.
uint32_t Dx12Crc32cWriteCombined(uint32_t hash, const BYTE *src, size_t length);
