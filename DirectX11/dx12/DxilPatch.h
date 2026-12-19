#pragma once

#include <span>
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
	std::span<const Dx12RawRead> raw_reads;
	std::vector<BYTE> bytecode;
	UINT64 srv[2] = {};
	BYTE srv_dimension[128] = {};
	UINT16 srv_buffer[128] = {};
	UINT64 uav = 0;
	UINT samplers = 0;
	std::vector<const ShaderRegexGroup*> groups;
};

struct DxilPatchState {
	std::atomic<struct DxilShaderPlan*> plan{};
	std::atomic<bool> base_possible{true};
};

void DxilCompilePatchRules();
bool DxilMayPatchBase(const Dx12ShaderInfo *shader);

enum class DxilPatchUse { Draw, Link, Prepare };

// The patched shader for a game draw, if a matching DXIL group made one.
// added_srv gets the SRV registers t0-t127 added by the patch.
const Dx12ShaderInfo* DxilGameShader(const Dx12ShaderInfo *shader, DxilPatchUse use, const UINT64 **added_srv = NULL,
		MaterialSlots materials = {});
std::span<const std::wstring> DxilMatchedGroups(const Dx12ShaderInfo *shader);
void DxilBeginMaterialCallbacks(const Dx12ShaderInfo *shader, MaterialSlots materials, MaterialDrawCallbacks &callbacks, DrawCallInfo &info);
bool DxilRetryCachedShader(const Dx12ShaderInfo *original, const Dx12ShaderInfo *patched);
// local change 2026-12-13 (v23.0): what is left of v12.3's with his cache: notes in
// dx12_report.txt how many game shaders went to the loader's thread (see
// DxilTakeFinished) and how many were read at once from their cache files.
// Once a frame end (Dx12DrawPathFrameEnded, v15.0: at the present without
// frame generation).
void DxilReportPatches();
// Frees the patches of earlier configurations. With the shim lock held and
// no draw scope open, which is all that holds them.
void DxilForgetOldPatches();
// local change 2026-12-18 (v24.0): defer only retained DXIL bases. Draw
// and Link see no pending result until the shim takes it at frame end.
// Return the original shaders so the caller can link DxilMatchedGroups
// even without replacement bytecode and invalidate the affected filters.
void DxilTakeFinished(std::vector<const Dx12ShaderInfo*> *shaders);
// [Rendering] dx12_shader_regex_background (default 1); 0 = on the asking
// thread, as up to v13.2
void DxilSetBackground(bool on);
