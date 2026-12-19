#pragma once

#include "PipelineRegistry.h"

class Dx12GraphicsCommandList;

// Frame analysis for D3D12, as far as it goes: for the frame after the
// analyse_frame key, log.txt in the FrameAnalysis folder lists the draws with
// the hashes of what they use, and with dump_tex in analyse_options the
// textures they read are written next to it under the names D3D11 frame
// analysis gives them.
//
// Local change 2026-12-08 (h1): under each draw, log.txt also has the FNV-1a
// 64 of its root signature and where that has each b register of space 0 the
// VS and the PS declare, and each shader's bytes as the game gave them are
// written once a capture to <hash>-<stage>.dxil (.dxbc if not DXIL) next to
// it, where they were kept: with hunting on or dx12_keep_shader_bytecode.
//
// A draw is seen when the game records it, which is before anything of it has
// been executed: there is nothing in its render targets to write yet, and the
// state its textures are in is only known for what has been executed. So the
// textures are remembered, and copied by a list of ours when the frame is
// presented. They are written as they are by then, the top mip of the first
// array slice of each.
//
// Not dumped: render targets, buffers, dispatches, and what the mods draw.

// For a draw of the game with its scope open, during a frame being analysed.
// With the lock of Bridge.h held, as for the next.
void Dx12FrameDumpDraw(Dx12GraphicsCommandList *list, const Dx12PipelineInfo *pipeline, bool indexed, UINT count,
		UINT instances, UINT start, INT base_vertex, UINT start_instance);

// Once per present, after what the frame recorded on our list was submitted
void Dx12FrameDumpFramePresented();

// Once per present, before input is dispatched: ends a request that recorded
// no draw within CAPTURE_WAIT_PRESENTS presents
void Dx12FrameDumpAdvanceCaptureWindow();

// The analyse_frame key pressed again before a draw was recorded
void Dx12FrameDumpCancelPending();
