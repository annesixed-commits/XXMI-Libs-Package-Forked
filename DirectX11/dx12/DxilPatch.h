#pragma once

#include <string>
#include <vector>

#include "PipelineRegistry.h"
#include "../ShaderRegex.h"

enum class DxilPatchOutcome {
	NO_MATCH,
	MATCH,
	PATCHED,
	FAILED,
};

struct DxilPatched {
	std::vector<BYTE> bytecode;
	UINT64 srv[2] = {};
	BYTE srv_dimension[128] = {};
	UINT16 srv_buffer[128] = {};
	UINT64 uav = 0;
	UINT samplers = 0;
	std::vector<const ShaderRegexGroup*> groups;
};

DxilPatchOutcome DxilPatchShader(const Dx12ShaderInfo *shader, const std::vector<const ShaderRegexGroup*> &groups,
		DxilPatched *patched, std::string *why);

// The patched shader for a game draw, if a matching DXIL group made one.
// With link_groups, its successful groups also add their command lists and
// filter_index to the original shader's ShaderOverride. added_srv gets the
// SRV registers t0-t127 the patch declared that the original shader has not.
const Dx12ShaderInfo* DxilGameShader(const Dx12ShaderInfo *shader, bool link_groups, const char **why,
		const UINT64 **added_srv = NULL);
// local change 2026-11-23 (v12.3): what a game shader came to is kept in
// cache_directory with cache_shaders and read from there at the next start
// (DxilPatch.cpp, DXIL_PATCH_REVISION). This notes in dx12_report.txt how many
// shaders came from files and how long the others took. Once a frame end
// (Dx12DrawPathFrameEnded, v15.0: at the present without frame generation).
void DxilReportPatches();
// Frees the patches of earlier configurations. With the shim lock held and
// no draw scope open, which is all that holds them.
void DxilForgetOldPatches();
// local change 2026-11-23 (v13.3): a game shader no cache file knows is worked
// out on a thread of the loader's (DxilPatch.cpp, PatchJobs), and until then
// DxilGameShader says of it what it says of a shader no group changed.
// DxilTakeFinished: once a frame end, with the shim lock held: makes the
// results that came since the last call what DxilGameShader says and appends
// their shaders, for the caller to link their groups (DxilGameShader with
// link_groups) and to have the filters of their pipelines worked out again.
void DxilTakeFinished(std::vector<const Dx12ShaderInfo*> *shaders);
// [Rendering] dx12_shader_regex_background (default 1); 0 = on the asking
// thread, as up to v13.2
void DxilSetBackground(bool on);
