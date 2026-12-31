#include "../../source/render/source/interface/d3d12/d3d12dxrblaslayout.hpp"
#include "../../source/render/source/interface/d3d12/d3d12raybatch.hpp"

#include <cstdio>
#include <limits>
#include <stdexcept>


namespace {

using namespace render;
constexpr size_t kBlock = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


void checkArena()
{
	D3D12DxrBlasLayout arena(6 * kBlock);
	check(!arena.canPlace(1, kBlock) && !arena.canPlace(0, kBlock - 1), "Accepted unaligned BLAS");
	check(!arena.canPlace(0, 0) && !arena.canPlace(kBlock, 6 * kBlock), "Accepted empty or oversized BLAS");
	check(!arena.canPlace(2 * kBlock, SIZE_MAX - kBlock + 1), "Accepted wrapped end address");
	check(arena.canPlace(2 * kBlock, 2 * kBlock), "Rejected a valid BLAS");
	arena.record(2 * kBlock, 2 * kBlock, 7);
	check(!arena.canPlace(kBlock, 2 * kBlock) && !arena.canPlace(3 * kBlock, kBlock), "Accepted overlapping BLAS");
	check(!arena.canPlace(2 * kBlock, kBlock), "Accepted a duplicate BLAS");
	check(arena.canPlace(0, 2 * kBlock) && arena.canPlace(4 * kBlock, 2 * kBlock), "Rejected adjacent BLAS");
	check(!arena.contains(0, 7) && !arena.contains(3 * kBlock, 7), "Accepted the prefix or interior of a BLAS");
	check(arena.contains(2 * kBlock, 7) && arena.contains(2 * kBlock, 0) && !arena.contains(2 * kBlock, 8), "Wrong triangle count");
}


void checkInstances()
{
	D3D12DxrBlasLayout arena(2 * kBlock);
	arena.record(kBlock, kBlock, 1);
	constexpr uint64_t address = 0x123456780000ull;
	constexpr uint32_t limit = D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_STRUCTURE;
	auto world = math::Matrix4x4::identity();
	world.m00 = -2.0f;
	world.m01 = 0.25f;
	world.m11 = 3.0f;
	world.m03 = -4.0f;
	world.m13 = 1.5f;
	world.m23 = 2.0f;
	RayTracingInstance instance{ nullptr, world, 1, kBlock };
	D3D12_RAYTRACING_INSTANCE_DESC desc{};
	check(arena.encode(instance, address, limit - 1, desc), "Rejected mirrored affine transform");
	check(desc.InstanceID == limit - 1 && desc.InstanceMask == 0xff && !desc.Flags && !desc.InstanceContributionToHitGroupIndex,
		"Wrong DXR instance fields");
	check(desc.AccelerationStructure == address + kBlock, "Wrong 64-bit BLAS address");
	constexpr float rows[3][4] = { { -2, 0.25f, 0, -4 }, { 0, 3, 0, 1.5f }, { 0, 0, 1, 2 } };
	for (size_t row = 0; row < 3; ++row)
		for (size_t col = 0; col < 4; ++col)
			check(desc.Transform[row][col] == rows[row][col], "Transposed or truncated transform");

	check(!arena.encode(instance, address, limit, desc), "Accepted truncated instance ID");
	check(!arena.encode(instance, 0, 0, desc) && !arena.encode(instance, address + 1, 0, desc), "Accepted invalid base address");
	check(!arena.encode(instance, UINT64_MAX - kBlock + 1, 0, desc), "Accepted wrapped BLAS address");
	instance.geometry_offset = 0;
	check(!arena.encode(instance, address, 0, desc), "Accepted aligned but unbuilt range");
	instance.geometry_offset = kBlock;
	instance.world.m30 = 1.0f;
	check(!arena.encode(instance, address, 0, desc), "Accepted projective transform");
	instance.world = world;
	instance.world.m13 = std::numeric_limits<float>::quiet_NaN();
	check(!arena.encode(instance, address, 0, desc), "Accepted non-finite translation");

	const D3D12DxrInstanceRef binding{ 42, kBlock };
	check(binding.matches(42, kBlock) && !binding.matches(42, 0) && !binding.matches(43, kBlock), "Incorrect TLAS update binding");
}


void checkRanges()
{
	constexpr auto usage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	constexpr uint32_t count = 1027;
	constexpr uint32_t first = 3;
	constexpr uint32_t prefix = 514;
	const IBuffer::Desc rays{ (first + count) * sizeof(RayTracingRay), 0, sizeof(RayTracingRay), usage };
	const IBuffer::Desc closest{ (first + count) * sizeof(RayTracingHit), 0, sizeof(RayTracingHit), usage };
	const IBuffer::Desc any{ (first + count) * sizeof(uint32_t), 0, sizeof(uint32_t), usage };
	IBuffer::Desc csm{ prefix * sizeof(uint32_t), 0, sizeof(uint32_t), EBufferUsage::kStructured };
	const D3D12RayBatchRange range{ first, count, count - prefix };
	check(range.groups() == 17, "Final partial group is missing");
	check(range.fits(rays, closest, true, nullptr) && range.fits(rays, any, false, &csm), "Valid mixed batch rejected");
	check(!range.fits(rays, any, true, nullptr) && !range.fits(rays, closest, false, nullptr), "Wrong output stride accepted");
	csm.size -= sizeof(uint32_t);
	check(!range.fits(rays, any, false, &csm), "CSM prefix exceeds its buffer");
	check(!D3D12RayBatchRange{ first + 1, count, 0 }.fits(rays, any, false, nullptr), "Partial buffer overflow");
	check(!D3D12RayBatchRange{ UINT32_MAX, 2, 0 }.fits(rays, any, false, nullptr), "Index overflow");
	check(!D3D12RayBatchRange{ first, count, count }.fits(rays, any, false, nullptr), "Empty first stage");
	check(!D3D12RayBatchRange{ 0, 0, 0 }.fits(rays, any, false, nullptr), "Empty dispatch");

	constexpr uint32_t limit = D3D12RayBatchRange::kMaxRays;
	const IBuffer::Desc large_rays{ (limit + 1) * sizeof(RayTracingRay), 0, sizeof(RayTracingRay), usage };
	const IBuffer::Desc large_hits{ (limit + 1) * sizeof(uint32_t), 0, sizeof(uint32_t), usage };
	check(D3D12RayBatchRange{ 0, limit, 0 }.fits(large_rays, large_hits, false, nullptr), "Maximum dispatch rejected");
	check(!D3D12RayBatchRange{ 0, limit + 1, 0 }.fits(large_rays, large_hits, false, nullptr), "Exceeded group limit");
}

}  // namespace


int main()
try
{
	checkArena();
	checkInstances();
	checkRanges();
	std::puts("PASS DXR BLAS ranges, TLAS descriptors, update bindings and ray batches (CPU only)");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
