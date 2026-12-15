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

enum class DxilPatchUse { Draw, Link, Prepare };

// The patched shader for a game draw, if a matching DXIL group made one.
// With Link, its successful groups also add their command lists and
// filter_index to the original shader's ShaderOverride. added_srv gets the
// SRV registers t0-t127 the patch declared that the original shader has not.
const Dx12ShaderInfo* DxilGameShader(const Dx12ShaderInfo *shader, DxilPatchUse use, const UINT64 **added_srv = NULL);
bool DxilRetryCachedShader(const Dx12ShaderInfo *original, const Dx12ShaderInfo *patched);
// local change 2026-12-13 (v23.0): what is left of v12.3's with his cache: notes in
// dx12_report.txt how many game shaders went to the loader's thread (see
// DxilTakeFinished) and how many were read at once from their cache files.
// Once a frame end (Dx12DrawPathFrameEnded, v15.0: at the present without
// frame generation).
void DxilReportPatches();
// local change 2026-12-13 (v23.0): v12.3/v13.1's, now for his cache: RAISE IT with
// every change to what a game shader comes to under the same ShaderRegex
// sections, OURS OR UPSTREAM'S (look at every rebase): DxilPatch.cpp, Dxc.cpp's
// disassembler and assembler calls, ShaderRegexPattern (ShaderRegex.cpp, pcre2),
// how IniHandler.cpp reads the DxilPattern and InsertDeclarations sections,
// which groups a shader is given (dx12_match_*, what PipelineRegistry.cpp
// reflects of it, DxilAtlas.cpp). It is meant to stand in his cache key
// (DxilPatchCache.cpp) for the loader's own link time, which every build of
// ours changes and so throws every cache file away (v13.1's reason).
// DxilPatchCache.cpp's key takes it with dxcompiler.dll.
// Revisions: 1 = v12.3 to v14.0. 2 = v15.0 (upstream c24e763e srv_buffer, PCRE2
// 10.49). 3 = v18.0 (upstream afa2d83b legacy material atlas groups). 4 = v23.0
// (2026-12-13): his v3.2.0 cache format, PCRE2 JIT (9b8a013f), DXIL symbols
// read directly (d747ae9f).
inline constexpr uint32_t DXIL_PATCH_REVISION = 4;
// Frees the patches of earlier configurations. With the shim lock held and
// no draw scope open, which is all that holds them.
void DxilForgetOldPatches();
// local change 2026-12-13 (v23.0): v13.3's, on his DxilGameShader: a game shader
// no cache file knows and his worker has not prepared is worked out on a
// thread of the loader's (DxilPatch.cpp, PatchJobs), and until then
// DxilGameShader says of it what it says of a shader no group changed.
// DxilTakeFinished: once a frame end, with the shim lock held: makes the
// results that came since the last call what DxilGameShader says and appends
// their shaders, for the caller to link their groups (DxilGameShader with
// DxilPatchUse::Link) and to have the filters of their pipelines worked out
// again.
void DxilTakeFinished(std::vector<const Dx12ShaderInfo*> *shaders);
// [Rendering] dx12_shader_regex_background (default 1); 0 = on the asking
// thread, as up to v13.2
void DxilSetBackground(bool on);
