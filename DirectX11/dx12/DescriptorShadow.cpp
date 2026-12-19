#include "DescriptorShadow.h"

#include <intrin.h>

#include "ResourceTracker.h"
#include <cmath>

// Null where dest has no record (v11.16; local change 2026-12-18 (v24.0): his slot pointer, which
// Dx12ShadowConstantBufferView below still returns as a bool)
static Dx12DescriptorSlot *write_slot(D3D12_CPU_DESCRIPTOR_HANDLE dest, UINT8 kind, ID3D12Resource *resource,
		DXGI_FORMAT format, UINT dimension, UINT64 offset, UINT size)
{
	Dx12DescriptorSlot *slot = Dx12SlotsFromCpuHandle(dest, 1);

	if (!slot)
		return nullptr;

	slot->resource = resource;
	slot->offset = offset;
	slot->size = size;
	slot->format = (UINT16)format;
	slot->kind = kind;
	slot->dimension = (UINT8)dimension;
	return slot;
}

bool Dx12ShadowConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	// A record of offset 0 is a null CBV, see copy_from_mirror in DrawPath.cpp
	if (desc)
		return write_slot(dest, DX12_VIEW_CBV, NULL, DXGI_FORMAT_UNKNOWN, 0, desc->BufferLocation, desc->SizeInBytes);
	return write_slot(dest, DX12_VIEW_CBV, NULL, DXGI_FORMAT_UNKNOWN, 0, 0, 0);
}

void Dx12ShadowShaderResourceView(ID3D12Resource *resource, const D3D12_SHADER_RESOURCE_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	UINT64 offset = 0;
	UINT size = 0;

	if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
		offset = desc->Buffer.FirstElement;
		size = desc->Buffer.NumElements;
	}

	if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D) {
		size = desc->Texture2D.MipLevels;
	}

	if (resource && desc && (desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURECUBE
	    || desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURECUBEARRAY))
		Dx12MarkCubeTexture(resource);

	auto *slot = write_slot(dest, DX12_VIEW_SRV, resource, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
		desc ? desc->ViewDimension : 0, offset, size);
	if (slot && desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D) {
		const auto &view = desc->Texture2D;
		slot->texture.first_mip = UINT16(view.MostDetailedMip);
		if (view.ResourceMinLODClamp != 0)
			slot->texture.min_mip = view.ResourceMinLODClamp > 0 && view.ResourceMinLODClamp < D3D12_REQ_MIP_LEVELS
				? UINT16(std::ceil(view.ResourceMinLODClamp)) : D3D12_REQ_MIP_LEVELS;
		slot->texture.component_mapping = view.PlaneSlice ? 0 : desc->Shader4ComponentMapping;
	}
}

void Dx12ShadowUnorderedAccessView(ID3D12Resource *resource, const D3D12_UNORDERED_ACCESS_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	UINT64 offset = 0;
	UINT size = 0;

	if (desc && desc->ViewDimension == D3D12_UAV_DIMENSION_BUFFER) {
		offset = desc->Buffer.FirstElement;
		size = desc->Buffer.NumElements;
	}

	auto *slot = write_slot(dest, DX12_VIEW_UAV, resource, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
		desc ? desc->ViewDimension : 0, offset, size);
	if (slot && desc && desc->ViewDimension == D3D12_UAV_DIMENSION_TEXTURE2D)
		slot->target = {UINT16(desc->Texture2D.MipSlice), 0, 1, UINT16(desc->Texture2D.PlaneSlice)};
}

void Dx12ShadowRenderTargetView(ID3D12Resource *resource, const D3D12_RENDER_TARGET_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	auto *slot = write_slot(dest, DX12_VIEW_RTV, resource, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
		desc ? desc->ViewDimension : 0, 0, 0);
	if (!slot || !desc)
		return;
	switch (desc->ViewDimension) {
	case D3D12_RTV_DIMENSION_TEXTURE2D:
		slot->target = { (UINT16)desc->Texture2D.MipSlice, 0, 1, (UINT16)desc->Texture2D.PlaneSlice };
		break;
	case D3D12_RTV_DIMENSION_TEXTURE2DARRAY:
		slot->target = { (UINT16)desc->Texture2DArray.MipSlice, (UINT16)desc->Texture2DArray.FirstArraySlice,
			(UINT16)desc->Texture2DArray.ArraySize, (UINT16)desc->Texture2DArray.PlaneSlice };
		break;
	case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY:
		slot->target = { 0, (UINT16)desc->Texture2DMSArray.FirstArraySlice, (UINT16)desc->Texture2DMSArray.ArraySize, 0 };
		break;
	}
}

void Dx12ShadowDepthStencilView(ID3D12Resource *resource, const D3D12_DEPTH_STENCIL_VIEW_DESC *desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
{
	auto *slot = write_slot(dest, DX12_VIEW_DSV, resource, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
		desc ? desc->ViewDimension : 0, 0, desc ? desc->Flags : 0);
	if (!slot || !desc)
		return;
	switch (desc->ViewDimension) {
	case D3D12_DSV_DIMENSION_TEXTURE2D:
		slot->target = { (UINT16)desc->Texture2D.MipSlice, 0, 1, 0 };
		break;
	case D3D12_DSV_DIMENSION_TEXTURE2DARRAY:
		slot->target = { (UINT16)desc->Texture2DArray.MipSlice, (UINT16)desc->Texture2DArray.FirstArraySlice,
			(UINT16)desc->Texture2DArray.ArraySize, 0 };
		break;
	case D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY:
		slot->target = { 0, (UINT16)desc->Texture2DMSArray.FirstArraySlice, (UINT16)desc->Texture2DMSArray.ArraySize, 0 };
		break;
	}
}

static void copy_slots(D3D12_CPU_DESCRIPTOR_HANDLE dest, D3D12_CPU_DESCRIPTOR_HANDLE src, UINT count)
{
	Dx12DescriptorSlot *dest_slots = Dx12SlotsFromCpuHandle(dest, count);
	Dx12DescriptorSlot *src_slots;

	if (!dest_slots)
		return;

	// Copied from a heap we know nothing about
	src_slots = Dx12SlotsFromCpuHandle(src, count);
	if (!src_slots) {
		memset(dest_slots, 0, count * sizeof(Dx12DescriptorSlot));
		return;
	}

	memmove(dest_slots, src_slots, count * sizeof(Dx12DescriptorSlot));
}

void Dx12ShadowCopyDescriptorsSimple(UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dest, D3D12_CPU_DESCRIPTOR_HANDLE src)
{
	copy_slots(dest, src, count);
}

#ifdef _WIN64

// local change 2026-11-20 (v10.7): engines fill a table per draw from
// descriptors all over their heaps, mostly in ranges of one, and every record
// was a memmove of its own whose read missed the cache, one after the other
// (CPU sample of the game: about 2% of the render thread, memcpy in its 16 to
// 32 byte path). Up to DX12_SHADOW_FETCHED_RANGES source ranges are each looked
// up once, their records fetched ahead all together, then copied, a lone
// record by assignment. Longer lists take the loop below as before.
// v10.8: the fetching (Dx12ShadowCopyDescriptorsFetch) comes before the
// driver's own CopyDescriptors and the copying (...Finish) after it, as the
// copy still waited for the records (CPU sample 3: 0.40% of the render
// thread on the assignment).

// The source ranges taken together are copied to the destination ranges taken
// together, the ranges of the two sides need not line up.
static void copy_ranges_one_by_one(UINT dest_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *dest_ranges, const UINT *dest_sizes,
		UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges, const UINT *src_sizes)
{
	UINT dest_range = 0, src_range = 0, dest_done = 0, src_done = 0;
	UINT dest_size, src_size, count;

	while (dest_range < dest_range_count && src_range < src_range_count) {
		dest_size = dest_sizes ? dest_sizes[dest_range] : 1;
		src_size = src_sizes ? src_sizes[src_range] : 1;

		count = dest_size - dest_done;
		if (count > src_size - src_done)
			count = src_size - src_done;

		if (count) {
			copy_slots(Dx12AdvanceCpuHandle(dest_ranges[dest_range], dest_done),
				Dx12AdvanceCpuHandle(src_ranges[src_range], src_done), count);
		}

		dest_done += count;
		src_done += count;
		if (dest_done >= dest_size) {
			dest_range++;
			dest_done = 0;
		}
		if (src_done >= src_size) {
			src_range++;
			src_done = 0;
		}
	}
}

// Where each source range's records are, asked for from memory all together:
// up to 4 cache lines of each, the hardware prefetcher follows a longer one
void Dx12ShadowCopyDescriptorsFetch(Dx12ShadowCopy *copy, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges,
		const UINT *src_sizes)
{
	UINT src_size, i;
	const char *line, *end;

	if (src_range_count > DX12_SHADOW_FETCHED_RANGES)
		return;

	for (i = 0; i < src_range_count; i++) {
		src_size = src_sizes ? src_sizes[i] : 1;
		copy->src_slots[i] = src_size ? Dx12SlotsFromCpuHandle(src_ranges[i], src_size) : NULL;
		if (!copy->src_slots[i])
			continue;
		line = (const char*)copy->src_slots[i];
		end = line + (size_t)(src_size < 10 ? src_size : 10) * sizeof(Dx12DescriptorSlot);
		for (; line < end; line += 64)
			_mm_prefetch(line, _MM_HINT_T0);
		_mm_prefetch(end - 1, _MM_HINT_T0);
	}
}

// The same as copy_ranges_one_by_one, except where a range is not entirely in
// its heap (which D3D12 does not allow): then the whole range counts as one of
// a heap we know nothing about rather than the part in the heap being copied.
void Dx12ShadowCopyDescriptorsFinish(const Dx12ShadowCopy *copy, UINT dest_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *dest_ranges,
		const UINT *dest_sizes, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges, const UINT *src_sizes)
{
	Dx12DescriptorSlot *dest_slots = NULL, *dest, *src;
	UINT dest_range = 0, src_range = 0, dest_done = 0, src_done = 0;
	UINT dest_size, src_size, count;

	if (src_range_count > DX12_SHADOW_FETCHED_RANGES) {
		copy_ranges_one_by_one(dest_range_count, dest_ranges, dest_sizes, src_range_count, src_ranges, src_sizes);
		return;
	}

	while (dest_range < dest_range_count && src_range < src_range_count) {
		dest_size = dest_sizes ? dest_sizes[dest_range] : 1;
		src_size = src_sizes ? src_sizes[src_range] : 1;
		if (!dest_done)
			dest_slots = dest_size ? Dx12SlotsFromCpuHandle(dest_ranges[dest_range], dest_size) : NULL;

		count = dest_size - dest_done;
		if (count > src_size - src_done)
			count = src_size - src_done;

		if (count && dest_slots) {
			dest = dest_slots + dest_done;
			src = copy->src_slots[src_range];
			// Copied from a heap we know nothing about
			if (!src)
				memset(dest, 0, count * sizeof(Dx12DescriptorSlot));
			else if (count == 1)
				*dest = src[src_done];
			else
				memmove(dest, src + src_done, count * sizeof(Dx12DescriptorSlot));
		}

		dest_done += count;
		src_done += count;
		if (dest_done >= dest_size) {
			dest_range++;
			dest_done = 0;
		}
		if (src_done >= src_size) {
			src_range++;
			src_done = 0;
		}
	}
}

#else

void Dx12ShadowCopyDescriptorsFetch(Dx12ShadowCopy *copy, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges,
		const UINT *src_sizes)
{
}

void Dx12ShadowCopyDescriptorsFinish(const Dx12ShadowCopy *copy, UINT dest_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *dest_ranges,
		const UINT *dest_sizes, UINT src_range_count, const D3D12_CPU_DESCRIPTOR_HANDLE *src_ranges, const UINT *src_sizes)
{
}

#endif
