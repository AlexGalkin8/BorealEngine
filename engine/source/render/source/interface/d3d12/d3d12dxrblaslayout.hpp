#pragma once

#include "d3d12common.hpp"
#include "interface/raytracing.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>


namespace render {

// BLAS regions are immutable for the lifetime of the arena. Only their exact starts are legal TLAS references.
class D3D12DxrBlasLayout final
{
public:
	explicit D3D12DxrBlasLayout(size_t capacity) : capacity_(capacity) {}

	bool canPlace(size_t offset, size_t size) const
	{
		constexpr size_t alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
		if (!size || offset % alignment || size % alignment || offset >= capacity_ || size > capacity_ - offset) return false;
		const auto next = regions_.lower_bound(offset);
		if (next != regions_.end() && offset + size > next->first) return false;
		return next == regions_.begin() || std::prev(next)->second.end <= offset;
	}

	void record(size_t offset, size_t size, uint32_t triangles)
	{
		regions_.emplace(offset, Region{ offset + size, triangles });
	}

	bool contains(size_t offset, uint32_t triangles) const
	{
		const auto it = regions_.find(offset);
		return it != regions_.end() && (!triangles || it->second.triangles == triangles);
	}

	bool encode(const RayTracingInstance& instance, uint64_t address, uint32_t index, D3D12_RAYTRACING_INSTANCE_DESC& desc) const
	{
		if (!address || address % D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT ||
			index >= D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_STRUCTURE ||
			!contains(instance.geometry_offset, instance.triangle_count) || instance.geometry_offset > UINT64_MAX - address) return false;

		const auto& world = instance.world;
		if (world.m30 != 0 || world.m31 != 0 || world.m32 != 0 || world.m33 != 1) return false;
		desc = {};
		// Boreal stores matrices by column. DXR consumes three rows including the translation column.
		for (uint32_t row = 0; row < 3; ++row)
		{
			for (uint32_t col = 0; col < 4; ++col)
			{
				const float element = world.at(row, col);
				if (!std::isfinite(element)) return false;
				desc.Transform[row][col] = element;
			}
		}
		desc.InstanceID = index;
		desc.InstanceMask = 0xff;
		desc.AccelerationStructure = address + instance.geometry_offset;
		return true;
	}

private:
	struct Region
	{
		size_t end;
		uint32_t triangles;
	};

	size_t capacity_;
	std::map<size_t, Region> regions_;
};


// A transform-only update must keep each instance bound to the same BLAS region.
struct D3D12DxrInstanceRef
{
	uint64_t buffer_id;
	size_t offset;

	bool matches(uint64_t id, size_t geometry_offset) const { return buffer_id == id && offset == geometry_offset; }
};

}  // namespace render
