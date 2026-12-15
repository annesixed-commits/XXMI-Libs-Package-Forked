#pragma once

// v23.1 (ours, not upstream): the mods' texture files made before their first
// draw. A mod texture is made the first time a draw uses it, which stalls that
// frame by 5-11 ms for each 8 MB texture (a character that appears with
// many of them: up to 100 ms). The files earlier sessions used are in the
// dev's prefetch list (d3dx_resource_prefetch.txt, ResourceLoading.cpp); this
// makes the plain .dds textures of that list one at a time at a present, in
// time the frame limiter would have slept.
//
// [Rendering] dx12_resources_ahead = 0 off / 1 (default) one a frame when the
// last frames left 6 ms or more of spare time in Present and local video
// memory use is under 80% of its budget / 2 one a frame without the
// spare-time rule (the harness, a PC without a limiter).
//
// v23.2: what is made ahead since the last config load stays within 8% of
// the local video memory budget (about 1.2 GB on a 16 GB card, 0.6 GB on an
// 8 GB one); [Rendering] dx12_resources_ahead_mb = N sets that limit in MB
// instead (0 = the 8%). A file that would pass it is made at its first use.
// A file counts once when its sections share one texture (share_duplicate_
// resources), else once a section; at least 64 KB. The report counts sections.
//
// What qualifies (checked when the queue is built and again when an entry is
// taken): a customResources section with a .dds file in the history, a
// texture type, not written by a command list, bind flags none or
// SHADER_RESOURCE at parse time and no misc flags, no override_bind_flags or
// override_misc_flags, not made yet. The call is CustomResource::
// SubstantiateAhead; first use is as before (a first use that asks for more
// flags makes the texture again). The queue holds section NAMES, dropped
// before a config reload and built again after one that succeeded. The
// report's line: "Mod resources made ahead (v23.1)" (session_report.py).
//
// Accepted: a .dds replaced on disk after it was made ahead and before its
// first use shows its old content until F10 (d3dx.ini says so).
//
// No standard headers here, so that the new file stays clear of his
// "using namespace std".

#include <windows.h>

// True while SubstantiateAhead makes a texture, on that thread: the creation
// is timed as MOD_RESOURCE_AHEAD, and RecordResourceFileUse does not write
// the file down as used
extern thread_local bool ResourcesAheadSpeculative;

// StartResourceFilePrefetch (ResourceLoading.cpp): our own copy of the
// history's paths, in its order (most recently used first), once
void ResourcesAheadHistoryAdd(const wchar_t *path);

// FramePresentBegin (FrameDriver.cpp), a new frame only, mods not disabled
void ResourcesAheadPump();
// Before / after ReloadConfig in FrameReloadConfig: the queue is dropped
// before, built again (at the next pump) after a load that succeeded
void ResourcesAheadConfigReloading();
void ResourcesAheadConfigReloaded(bool succeeded);
// Dx12NotePresentCall (ResourceTracker.cpp): the ticks one original Present took
void ResourcesAheadNotePresent(LONG64 ticks);

// CustomResource::Substantiate (CommandList.cpp)
INT64 ResourcesAheadClock();
// A first use that made a texture from a file itself, with its ticks
void ResourcesAheadNoteOnUse(INT64 ticks);
// A made-ahead texture met its first real use: kept / made again (for other
// flags, or for another device: CustomResource::expire)
void ResourcesAheadNoteUsed();
void ResourcesAheadNoteRemade();
