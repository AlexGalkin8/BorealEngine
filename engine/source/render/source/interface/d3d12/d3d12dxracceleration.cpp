#include "d3d12dxracceleration.hpp"

#include "d3d12buffer.hpp"
#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "interface/raytracingselection.hpp"
#include "raytracing/raytracinggeometry.hpp"

#include <algorithm>
#include <cstring>
#include <utility>


namespace render {

namespace {

using Inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS;
using Geometry = D3D12_RAYTRACING_GEOMETRY_DESC;
using InstanceDesc = D3D12_RAYTRACING_INSTANCE_DESC;
constexpr size_t kAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;

struct Sizes
{
	size_t result;
	size_t scratch;
	size_t update;
};


bool querySizes(D3D12RenderDevice& device, const Inputs& inputs, Sizes& sizes)
{
	if (*dxrSupportFailure(device.getInfo().ray_tracing)) return false;
	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
	device.getD3D12Device()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
	const auto align = [](uint64_t bytes) { return (bytes + kAlignment - 1) & ~(kAlignment - 1); };
	constexpr size_t kMaxSize = SIZE_MAX - (kAlignment - 1);
	if (!info.ResultDataMaxSizeInBytes || info.ResultDataMaxSizeInBytes > kMaxSize ||
		info.ScratchDataSizeInBytes > kMaxSize || info.UpdateScratchDataSizeInBytes > kMaxSize) return false;
	sizes = { align(info.ResultDataMaxSizeInBytes), align(info.ScratchDataSizeInBytes), align(info.UpdateScratchDataSizeInBytes) };
	return true;
}


bool validInput(const IBuffer& buffer, uint32_t count, size_t stride)
{
	const auto& desc = buffer.getDesc();
	constexpr auto fixed = EBufferUsage::kCpuWrite | EBufferUsage::kCpuRead | EBufferUsage::kConstant | EBufferUsage::kCopyUpload;
	return count && desc.stride == stride && count <= desc.size / stride && (desc.usage & fixed) == EBufferUsage(0);
}


bool bottomLevelInputs(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	Geometry& geometry, Inputs& inputs)
{
	if (vertex_count < 3 || triangle_count > D3D12_RAYTRACING_MAX_PRIMITIVES_PER_BOTTOM_LEVEL_ACCELERATION_STRUCTURE ||
		!validInput(vertices, vertex_count, 3 * sizeof(float)) || !validInput(indices, 3 * triangle_count, sizeof(uint32_t))) return false;

	geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
	geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
	auto& triangles = geometry.Triangles;
	triangles.VertexBuffer = { getBufferGpuAddress(vertices), vertices.getDesc().stride };
	triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
	triangles.VertexCount = vertex_count;
	triangles.IndexBuffer = getBufferGpuAddress(indices);
	triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
	triangles.IndexCount = 3 * triangle_count;
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
	inputs.NumDescs = 1;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.pGeometryDescs = &geometry;
	return true;
}


Inputs topLevelInputs(uint32_t count)
{
	Inputs inputs{};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
	inputs.NumDescs = count;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	return inputs;
}


bool validScratch(const IBuffer& buffer, size_t bytes)
{
	return buffer.getDesc().size >= bytes && (buffer.getDesc().usage & EBufferUsage::kUnorderedAccess) != EBufferUsage(0) &&
		getBufferGpuAddress(buffer) % kAlignment == 0;
}


bool uploadInstances(D3D12CommandList& commands, std::span<const RayTracingInstance> instances, Inputs& inputs)
{
	const auto upload = commands.allocateUpload(instances.size() * sizeof(InstanceDesc), D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
	if (!upload.isValid()) return false;
	for (size_t i = 0; i < instances.size(); ++i)
	{
		const auto& instance = instances[i];
		auto* blas = instance.geometry;
		if (!blas || blas->getDesc().usage != EBufferUsage::kBottomLevelAS || !RayTracingGeometry::isValidInstanceTransform(instance.world))
			return false;
		const auto* layout = static_cast<D3D12Buffer&>(*blas).getBlasLayout();
		InstanceDesc desc{};
		if (!layout || !layout->encode(instance, getBufferGpuAddress(*blas), static_cast<uint32_t>(i), desc)) return false;
		std::memcpy(upload.data + i * sizeof(InstanceDesc), &desc, sizeof(desc));
		commands.trackAccelerationStructure(*blas);
	}
	inputs.InstanceDescs = getBufferGpuAddress(*upload.buffer) + upload.offset;
	return true;
}


bool recordBuild(D3D12CommandList& commands, const Inputs& inputs, IBuffer& result, size_t offset, IBuffer* scratch)
{
	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
	build.Inputs = inputs;
	build.DestAccelerationStructureData = getBufferGpuAddress(result) + offset;
	commands.trackAccelerationStructure(result);
	if (inputs.Flags & D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE)
	{
		// In-place updates must wait for earlier traversal reads as well as previous writes.
		commands.bufferUavBarrier(result);
		build.SourceAccelerationStructureData = build.DestAccelerationStructureData;
	}
	if (scratch)
	{
		commands.requireBufferState(*scratch, EResourceState::kUnorderedAccess);
		build.ScratchAccelerationStructureData = getBufferGpuAddress(*scratch);
	}

	Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> list;
	D3D12_ASSERT_RETURN(commands.getD3D12CommandList()->QueryInterface(IID_PPV_ARGS(&list)), false);
	list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
	commands.bufferUavBarrier(result);
	if (scratch) commands.bufferUavBarrier(*scratch);
	return true;
}

}  // namespace


D3D12DxrAcceleration::~D3D12DxrAcceleration()
{
	if (!scenes_.empty()) device_.waitForDirectRelease(last_submission_);
}


bool D3D12DxrAcceleration::getBLASBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, uint32_t triangle_count,
	size_t& result, size_t& scratch) const
{
	Geometry geometry{};
	Inputs inputs{};
	Sizes sizes{};
	if (!bottomLevelInputs(vertices, indices, vertex_count, triangle_count, geometry, inputs) || !querySizes(device_, inputs, sizes))
		return false;
	result = sizes.result;
	scratch = sizes.scratch;
	return true;
}


bool D3D12DxrAcceleration::buildBLAS(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count,
	uint32_t triangle_count, IBuffer& result, IBuffer& scratch, size_t result_offset)
{
	auto& list = static_cast<D3D12CommandList&>(commands);
	Geometry geometry{};
	Inputs inputs{};
	Sizes sizes{};
	auto* layout = static_cast<D3D12Buffer&>(result).getBlasLayout();
	if (list.getType() != ECommandListType::kDirect || !layout || &vertices == &scratch || &indices == &scratch ||
		!bottomLevelInputs(vertices, indices, vertex_count, triangle_count, geometry, inputs) || !querySizes(device_, inputs, sizes) ||
		!layout->canPlace(result_offset, sizes.result) || (sizes.scratch && !validScratch(scratch, sizes.scratch))) return false;

	list.requireBufferState(vertices, EResourceState::kShaderResource);
	list.requireBufferState(indices, EResourceState::kShaderResource);
	if (!recordBuild(list, inputs, result, result_offset, sizes.scratch ? &scratch : nullptr)) return false;
	layout->record(result_offset, sizes.result, triangle_count);
	return true;
}


bool D3D12DxrAcceleration::getTLASBuildSizes(uint32_t instance_count, size_t& result, size_t& scratch) const
{
	Sizes sizes{};
	if (!instance_count || instance_count > D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_STRUCTURE ||
		!querySizes(device_, topLevelInputs(instance_count), sizes)) return false;
	result = sizes.result;
	scratch = sizes.scratch;
	return true;
}


bool D3D12DxrAcceleration::buildTLAS(ICommandList& commands, std::span<const RayTracingInstance> instances,
	IBuffer& result, IBuffer& scratch, IBuffer* hit_remap, IBuffer* primitive_remap)
{
	auto& list = static_cast<D3D12CommandList&>(commands);
	if (list.getType() != ECommandListType::kDirect || result.getDesc().usage != EBufferUsage::kTopLevelAS || scenes_.contains(&result) ||
		instances.empty() || instances.size() > D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_STRUCTURE) return false;

	auto inputs = topLevelInputs(static_cast<uint32_t>(instances.size()));
	Sizes sizes{};
	if (!querySizes(device_, inputs, sizes) || result.getDesc().size < sizes.result ||
		(sizes.scratch && !validScratch(scratch, sizes.scratch)) || !uploadInstances(list, instances, inputs)) return false;
	if (!recordBuild(list, inputs, result, 0, sizes.scratch ? &scratch : nullptr)) return false;

	auto& scene = scenes_[&result];
	scene.bindings = { hit_remap, primitive_remap, static_cast<uint32_t>(instances.size()) };
	scene.update_bytes = sizes.update;
	scene.instances.reserve(instances.size());
	for (const auto& instance : instances)
		scene.instances.push_back({ instance.geometry->getID(), instance.geometry_offset });
	return true;
}


bool D3D12DxrAcceleration::updateTLAS(ICommandList& commands, IBuffer& scene, std::span<const RayTracingInstance> instances)
{
	auto& list = static_cast<D3D12CommandList&>(commands);
	const auto it = scenes_.find(&scene);
	if (list.getType() != ECommandListType::kDirect || it == scenes_.end() || instances.size() != it->second.instances.size()) return false;
	auto& state = it->second;
	for (size_t i = 0; i < instances.size(); ++i)
	{
		const auto& instance = instances[i];
		const auto& source = state.instances[i];
		if (!instance.geometry || !source.matches(instance.geometry->getID(), instance.geometry_offset)) return false;
	}

	auto inputs = topLevelInputs(static_cast<uint32_t>(instances.size()));
	inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
	if (!uploadInstances(list, instances, inputs)) return false;
	if (state.update_bytes && !state.update_scratch)
	{
		const IBuffer::Desc desc{ state.update_bytes, 0, sizeof(uint32_t), EBufferUsage::kUnorderedAccess };
		state.update_scratch = device_.getResourceManager().createUniqueBuffer(desc, EGpuMemoryGroup::kBVH);
		if (!state.update_scratch) return false;
		SET_RENDER_OBJECT_DEBUG_NAME(*state.update_scratch, "DXR TLAS update scratch");
	}
	return recordBuild(list, inputs, scene, 0, state.update_scratch.get());
}


const D3D12DxrAcceleration::Bindings* D3D12DxrAcceleration::find(IBuffer& scene) const
{
	const auto it = scenes_.find(&scene);
	return it == scenes_.end() ? nullptr : &it->second.bindings;
}


#ifndef BOREAL_DEPLOY
const IBuffer* D3D12DxrAcceleration::getUpdateScratch(IBuffer& scene) const
{
	const auto it = scenes_.find(&scene);
	return it == scenes_.end() ? nullptr : it->second.update_scratch.get();
}
#endif


void D3D12DxrAcceleration::releaseScene(IBuffer& scene)
{
	// The owner has retired this TLAS. Its scratch need not wait for newer, unrelated submissions.
	scenes_.erase(&scene);
}


void D3D12DxrAcceleration::recordSubmission(FenceValue fence)
{
	if (fence) last_submission_ = fence;
}

}  // namespace render
