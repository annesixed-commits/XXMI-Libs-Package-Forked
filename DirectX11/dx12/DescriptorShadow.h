#pragma once

#include "Dx12DescriptorHeap.h"

// D3D12 cannot be asked what a descriptor refers to, so every heap proxy keeps
// a record per descriptor of the view that was created in it or copied to it.
// With the heap and slot encoded in the CPU handles the game uses, keeping the
// records up to date takes no searching.
//
// Records are written by whichever thread the game writes the descriptor on
// and read without a lock, like the descriptors themselves: the game already
// has to keep a slot still while a draw uses it.

enum Dx12ViewKind : UINT8 {
	DX12_VIEW_NONE,
	DX12_VIEW_CBV,
	DX12_VIEW_SRV,
	DX12_VIEW_UAV,
	DX12_VIEW_RTV,
	DX12_VIEW_DSV,
};

struct Dx12DescriptorSlot {
	// A key for ResourceTracker.h, the resource may be gone. NULL for a
	// CBV, which is created from an address.
	ID3D12Resource *resource;
	// CBV: GPU virtual address. Buffer SRV/UAV: first element.
	union {
		UINT64 offset;
		struct { UINT16 first_mip, min_mip; UINT component_mapping; } texture;
		struct { UINT16 mip, slice, slices, plane; } target;
	};
	// CBV: bytes. Buffer SRV/UAV: element count. Texture2D SRV: mip count. DSV: flags.
	UINT32 size;
	// DXGI_FORMAT of the view, 0 if it was created without a description
	UINT16 format;
	UINT8 kind;
	// D3D12_SRV_DIMENSION, D3D12_UAV_DIMENSION, ... depending on kind
	UINT8 dimension;
};

// local change 2026-11-20 (v10.7): the slot a byte offset into the heap is at,
// by a shift where the descriptor size allows (see mIncrementShift)
static inline UINT64 Dx12HeapSlotOf(const Dx12DescriptorHeap *heap, UINT64 bytes)
{
	return heap->mIncrementShift != 0xFF ? bytes >> heap->mIncrementShift : bytes / heap->mIncrement;
}

#ifdef _WIN64

// Returns the records of count descriptors starting at a handle the game got
// from a heap proxy, or NULL.
static inline Dx12DescriptorSlot* Dx12SlotsFromCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT count)
{
	const Dx12HeapEntry *heap;
	Dx12DescriptorSlot *slots;
	UINT64 bytes, slot;

	if ((handle.ptr >> DX12_HEAP_TAG_SHIFT) != DX12_HEAP_HANDLE_TAG)
		return NULL;

	// v11.6: from the heap's entry, one load, see Dx12HeapEntry
	heap = &dx12_heap_entries[(handle.ptr >> DX12_HEAP_OFFSET_BITS) & ((1 << DX12_HEAP_INDEX_BITS) - 1)];
	slots = heap->slots;
	if (!slots)
		return NULL;

	bytes = handle.ptr & (((SIZE_T)1 << DX12_HEAP_OFFSET_BITS) - 1);
	slot = heap->shift != 0xFF ? bytes >> heap->shift : bytes / heap->increment;
	if (slot + count > heap->count)
		return NULL;

	return &slots[slot];
}

// The handle a number of descriptors after one the game got from a heap proxy
static inline D3D12_CPU_DESCRIPTOR_HANDLE Dx12AdvanceCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT descriptors)
{
	if ((handle.ptr >> DX12_HEAP_TAG_SHIFT) != DX12_HEAP_HANDLE_TAG)
		return handle;

	// v11.6: from the heap's entry, see Dx12HeapEntry (increment 0 = no proxy)
	handle.ptr += (SIZE_T)descriptors
		* dx12_heap_entries[(handle.ptr >> DX12_HEAP_OFFSET_BITS) & ((1 << DX12_HEAP_INDEX_BITS) - 1)].increment;
	return handle;
}

#else

static inline Dx12DescriptorSlot* Dx12SlotsFromCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT count)
{
	return NULL;
}

static inline D3D12_CPU_DESCRIPTOR_HANDLE Dx12AdvanceCpuHandle(D3D12_CPU_DESCRIPTOR_HANDLE handle, UINT descriptors)
{
	return handle;
}

#endif

// Returns the record of the descriptor index slots after a GPU handle into a
// shader visible heap, or NULL.
static inline Dx12DescriptorSlot* Dx12SlotFromGpuHandle(Dx12DescriptorHeap *heap, UINT64 handle, UINT index)
{
	UINT64 slot;

	if (!heap || !heap->mSlots || !heap->mGpuStart || handle < heap->mGpuStart)
		return NULL;

	slot = Dx12HeapSlotOf(heap, handle - heap->mGpuStart) + index;
	if (slot >= heap->mCount)
		return NULL;

	return &heap->mSlots[slot];
}

// local change 2026-11-22 (v11.16): true if dest has a record, which then
// holds all of the CBV's description (see Dx12DescriptorHeap::mMirror)
bool Dx12ShadowConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest);
void Dx12ShadowShaderResourceView(ID3D12Resource *resource, const D3D12_SHADER_RESOURCE_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest);
void Dx12ShadowUnorderedAccessView(ID3D12Resource *resource, const D3D12_UNORDERED_ACCESS_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest);
void Dx12ShadowRenderTargetView(ID3D12Resource *resource, const D3D12_RENDER_TARGET_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest);
void Dx12ShadowDepthStencilView(ID3D12Resource *resource, const D3D12_DEPTH_STENCIL_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest);

// The handles are the ones the game passed, before Dx12OrigCpuHandle.
// local change 2026-11-20 (v10.8): a copy of descriptors in two steps, so that
// the records it copies are on their way from memory while the driver copies
// the descriptors themselves: Fetch before the driver's CopyDescriptors,
// Finish after it, with the same ranges (see DescriptorShadow.cpp).
// v11.4: 32 (was 64), for a smaller CopyDescriptors frame; a copy with more
// source ranges takes the one-by-one loop, as one with more than 64 did
static const UINT DX12_SHADOW_FETCHED_RANGES = 32;
struct Dx12ShadowCopy {
	// Where each source range's records are, NULL for a range not wholly in
	// a heap we know; not filled in for more ranges than this
	Dx12DescriptorSlot *src_slots[DX12_SHADOW_FETCHED_RANGES];
};
void Dx12ShadowCopyDescriptorsFetch(Dx12ShadowCopy *copy, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges,
		const UINT *src_sizes);
void Dx12ShadowCopyDescriptorsFinish(const Dx12ShadowCopy *copy, UINT dest_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *dest_ranges,
		const UINT *dest_sizes, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges, const UINT *src_sizes);
void Dx12ShadowCopyDescriptorsSimple(UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dest, D3D12_CPU_DESCRIPTOR_HANDLE src);
