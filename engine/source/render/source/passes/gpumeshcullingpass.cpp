#include "gpumeshcullingpass.hpp"

#include "gpucullingpass.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>


namespace render {

namespace {

constexpr uint32_t kGroupSize = 64;
constexpr uint32_t kMaxWorkGroups = 65535;

struct CullingConstants
{
	GpuCullingFrustum frustum;
	uint32_t opaque_group_count;
	uint32_t opaque_count;
	uint32_t batch_count;
	uint32_t translucent_count;
};

struct DepthSortConstants
{
	math::Vector3 view_forward;
	uint32_t merge_width;
	uint32_t source_offset;
	uint32_t destination_offset;
};

GpuCullingFrustum extractFrustum(const math::Matrix4x4& view_projection)
{
	std::array<math::Vector4, 4> rows;
	for (uint32_t i = 0; i < rows.size(); ++i)
	{
		rows[i] = { view_projection.at(i, 0), view_projection.at(i, 1), view_projection.at(i, 2), view_projection.at(i, 3) };
	}
	// D3D clip depth is [0, w]. The plane test is invariant to plane normalization.
	return { rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1], rows[2], rows[3] - rows[2] };
}


GpuCullingAABB transformBounds(const StaticMeshDraw& draw)
{
	const math::Vector3& center = draw.mesh.bounds_center;
	const math::Vector4 world_center = draw.world * math::Vector4(center.x, center.y, center.z, 1.0f);
	GpuCullingAABB bounds = { { world_center.x, world_center.y, world_center.z }, {} };
	for (uint32_t i = 0; i < 3; ++i)
	{
		const math::Vector3& extent = draw.mesh.bounds_half_extents;
		bounds.half_extents[i] = std::abs(draw.world.at(i, 0)) * extent.x +
			std::abs(draw.world.at(i, 1)) * extent.y + std::abs(draw.world.at(i, 2)) * extent.z;
	}
	return bounds;
}


bool reserveBuffer(GpuResourceManager& resources, IBuffer*& buffer, size_t size, uint32_t stride, EBufferUsage usage, const char* name = nullptr)
{
	if (buffer && buffer->getDesc().size >= size)
	{
		return true;
	}

	const size_t grown_size = buffer ? std::max(size, buffer->getDesc().size * 2) : size;
	IBuffer* replacement = resources.createBuffer({ grown_size, 0, stride, usage });
	if (!replacement)
	{
		return false;
	}
	if (buffer)
	{
		resources.releaseBuffer(*buffer);
	}
	if (name)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "{}", name);
	}
	buffer = replacement;
	return true;
}

}  // namespace


std::unique_ptr<GpuMeshCullingPass> GpuMeshCullingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc culling_desc = {};
	culling_desc.shader_state.shader_name = "gpu_mesh_instance_culling";
	culling_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	culling_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(CullingConstants) / sizeof(uint32_t));
	IPipelineState* culling_pipeline = pipeline_state_manager.createPipelineState(culling_desc);
	if (!culling_pipeline)
	{
		return nullptr;
	}

	ComputePipelineDesc depth_sort_desc = {};
	depth_sort_desc.shader_state.shader_name = "gpu_mesh_depth_sort";
	depth_sort_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	depth_sort_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(DepthSortConstants) / sizeof(uint32_t));
	IPipelineState* depth_sort_pipeline = pipeline_state_manager.createPipelineState(depth_sort_desc);
	if (!depth_sort_pipeline)
	{
		return nullptr;
	}
	return std::unique_ptr<GpuMeshCullingPass>(new GpuMeshCullingPass(render_device, *culling_pipeline, *depth_sort_pipeline));
}


std::optional<GpuMeshCullingOutput> GpuMeshCullingPass::execute(std::span<const StaticMeshDraw> opaque,
	std::span<const StaticMeshDraw> translucent, const math::Matrix4x4& view, const math::Matrix4x4& view_projection,
	const MeshMotionFrame& motion_frame, uint64_t snapshot_version, bool sort_depth)
{
	PROFILE_CPU("GPU mesh culling");
	static_assert(sizeof(Instance) == 39 * sizeof(uint32_t));
	static_assert(sizeof(BatchWork) == 5 * sizeof(uint32_t));
	active_frame_ = nullptr;
	const size_t instance_count = opaque.size() + translucent.size();
#ifndef BOREAL_DEPLOY
	if (instance_count == 0)
	{
		resetStats();
		stats_ = GpuMeshCullingStats{};
	}
	else
	{
		collectStats();
	}
#endif
	if (instance_count == 0 || instance_count > kMaxWorkGroups * kGroupSize)
	{
		return std::nullopt;
	}
	const auto frame_it = std::find_if(frames_.begin(), frames_.end(), [this](const Frame& frame) {
		return frame.fence == 0 || render_device_.isDirectQueueComplete(frame.fence);
	});
	if (frame_it == frames_.end())
	{
		return std::nullopt;
	}

	const bool snapshot_changed = snapshot_version_ != snapshot_version;
	if (snapshot_changed)
	{
		updateOpaqueLayout(opaque);
	}
	const size_t group_count = work_.size() + (translucent.empty() ? 0 : 1);
	if (group_count > kMaxWorkGroups)
	{
		return std::nullopt;
	}

	Frame& frame = *frame_it;
	GpuResourceManager& resources = render_device_.getResourceManager();
	constexpr EBufferUsage kUpload = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	constexpr EBufferUsage kIndices = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	constexpr EBufferUsage kArguments = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	if (!frame.instances || frame.instances->getDesc().size < instance_count * sizeof(Instance))
	{
		frame.uploaded_instances.clear();
		frame.instance_version = 0;
	}
	// The final argument slot stores the compacted translucent count.
	const size_t draw_count = batches_.size() + (translucent.empty() ? 0 : 1);
	if (!reserveBuffer(resources, frame.instances, instance_count * sizeof(Instance), sizeof(Instance), kUpload) ||
		!reserveBuffer(resources, frame.work, std::max(size_t{ 1 }, work_.size()) * sizeof(BatchWork), sizeof(BatchWork), kUpload) ||
		!reserveBuffer(resources, frame.indices, (instance_count + 1) * sizeof(uint32_t), sizeof(uint32_t), kIndices) ||
		!reserveBuffer(resources, frame.arguments, draw_count * GpuMeshCullingOutput::kArgumentBytes, 0, kArguments))
	{
		return std::nullopt;
	}

	if (frame.instance_version != snapshot_version)
	{
		updateInstances(frame, opaque, translucent);
		frame.instance_version = snapshot_version;
	}

	if (frame.work_version != work_version_)
	{
		if (!work_.empty())
		{
			frame.work->upload(work_.data(), work_.size() * sizeof(BatchWork));
		}
		frame.work_version = work_version_;
	}

	const math::Vector3 sort_axis = getViewDepthAxis(view);
	snapshot_version_ = snapshot_version;

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "GPU mesh culling");
	active_frame_ = &frame;
	commands.setPipelineState(culling_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(frame.instances), DescriptorResource::bufferSRV(frame.work),
		DescriptorResource::bufferUAV(frame.indices), DescriptorResource::bufferUAV(frame.arguments) });
	if (commands.hasDescriptorBindingFailure())
	{
		render_device_.submitCommandList(commands);
		return std::nullopt;
	}

	// GPU-local buffers decay to COMMON when the previous direct queue submission completes.
	commands.transitionBuffer(*frame.arguments, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	if (!commands.clearBufferUavUint(*frame.arguments, 0))
	{
		render_device_.submitCommandList(commands);
		return std::nullopt;
	}
	commands.bufferUavBarrier(*frame.arguments);
	commands.transitionBuffer(*frame.indices, EResourceState::kCommon, EResourceState::kUnorderedAccess);

	const CullingConstants constants{ extractFrustum(view_projection), static_cast<uint32_t>(work_.size()),
		static_cast<uint32_t>(opaque.size()), static_cast<uint32_t>(batches_.size()), static_cast<uint32_t>(translucent.size()) };
	commands.setComputeRoot32BitConstants(1, sizeof(CullingConstants) / sizeof(uint32_t), &constants);
	commands.dispatch(static_cast<uint32_t>(group_count), 1, 1);
	commands.transitionBuffer(*frame.indices, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	EResourceState arguments_state = EResourceState::kUnorderedAccess;
	const IBuffer* sorted_opaque_indices = frame.indices;
	if (sort_depth && max_batch_size_ > 1)
	{
		commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kShaderResource);
		arguments_state = EResourceState::kShaderResource;
		if (sortDepthInstances(commands, frame, sort_axis, static_cast<uint32_t>(opaque.size())))
		{
			sorted_opaque_indices = frame.sorted_opaque_indices;
		}
	}
#ifndef BOREAL_DEPLOY
	const size_t readback_size = draw_count * GpuMeshCullingOutput::kArgumentBytes;
	if (reserveBuffer(resources, frame.readback, readback_size, 0, EBufferUsage::kCpuRead))
	{
		commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kCopySrc);
		arguments_state = EResourceState::kCopySrc;
		commands.copyBufferToReadback(*frame.arguments, *frame.readback, readback_size);
		frame.readback_batch_count = static_cast<uint32_t>(draw_count);
		frame.readback_instance_count = static_cast<uint32_t>(instance_count);
	}
#endif
	commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kIndirectArgument);
	render_device_.submitCommandList(commands);
	return GpuMeshCullingOutput{ *frame.instances, *frame.indices, *sorted_opaque_indices, *frame.arguments, batches_, motion_frame,
		static_cast<uint32_t>(opaque.size()) };
}



void GpuMeshCullingPass::recordSubmission(FenceValue fence)
{
	if (active_frame_ && fence != 0)
	{
		active_frame_->fence = fence;
	}
	active_frame_ = nullptr;
}


#ifndef BOREAL_DEPLOY
void GpuMeshCullingPass::resetStats()
{
	stats_.reset();
	for (Frame& frame : frames_)
	{
		frame.readback_batch_count = 0;
	}
}
#endif


GpuMeshCullingPass::~GpuMeshCullingPass()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (const Frame& frame : frames_)
	{
		if (frame.fence != 0)
		{
			render_device_.waitForDirectQueue(frame.fence);
		}
#ifndef BOREAL_DEPLOY
		if (frame.readback)
		{
			resources.releaseBuffer(*frame.readback);
		}
#endif
		for (IBuffer* buffer : { frame.instances, frame.work, frame.indices, frame.sorted_opaque_indices,
			frame.depth_sort_scratch, frame.arguments })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
}


GpuMeshCullingPass::GpuMeshCullingPass(IRenderDevice& render_device, IPipelineState& culling_pipeline, IPipelineState& depth_sort_pipeline)
	: render_device_(render_device)
	, culling_pipeline_(culling_pipeline)
	, depth_sort_pipeline_(depth_sort_pipeline)
{}


void GpuMeshCullingPass::updateOpaqueLayout(std::span<const StaticMeshDraw> draws)
{
	const bool same_layout = draws.size() == mesh_keys_.size() &&
		std::equal(draws.begin(), draws.end(), mesh_keys_.begin(), [](const StaticMeshDraw& draw, const auto& key)
		{
			return key.first == &draw.mesh && key.second == draw.mirrored;
		});
	if (same_layout)
	{
		return;
	}

	++work_version_;
	batches_.clear();
	mesh_keys_.clear();
	work_.clear();
	max_batch_size_ = 0;
	std::array<std::unordered_map<const RenderMesh*, uint32_t>, 2> batch_lookup;
	std::vector<uint32_t> batch_sizes;
	std::vector<uint32_t> instance_batches(draws.size());
	for (size_t i = 0; i < draws.size(); ++i)
	{
		const StaticMeshDraw& draw = draws[i];
		const auto [batch, inserted] = batch_lookup[draw.mirrored].try_emplace(&draw.mesh, static_cast<uint32_t>(batches_.size()));
		if (inserted)
		{
			batches_.push_back({ &draw.mesh, 0, draw.mirrored });
			batch_sizes.push_back(0);
		}
		mesh_keys_.emplace_back(&draw.mesh, draw.mirrored);
		instance_batches[i] = batch->second;
		++batch_sizes[batch->second];
	}

	std::vector<uint32_t> next_instance;
	next_instance.reserve(batches_.size());
	uint32_t first_instance = 0;
	for (uint32_t batch_index = 0; batch_index < batches_.size(); ++batch_index)
	{
		GpuMeshCullingBatch& batch = batches_[batch_index];
		batch.first_instance = first_instance;
		next_instance.push_back(first_instance);
		const uint32_t count = batch_sizes[batch_index];
		max_batch_size_ = std::max(max_batch_size_, count);
		for (uint32_t offset = 0; offset < count; offset += kGroupSize)
		{
			work_.push_back({ first_instance + offset, std::min(kGroupSize, count - offset), first_instance,
				batch_index, batch.mesh->index_count });
		}
		first_instance += count;
	}
	opaque_draw_indices_.resize(draws.size());
	for (uint32_t i = 0; i < draws.size(); ++i)
	{
		opaque_draw_indices_[next_instance[instance_batches[i]]++] = i;
	}
}


bool GpuMeshCullingPass::sortDepthInstances(ICommandList& commands, Frame& frame, const math::Vector3& view_forward, uint32_t opaque_count) const
{
	constexpr uint32_t kEntryStride = sizeof(float) + sizeof(uint32_t);
	constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	GpuResourceManager& resources = render_device_.getResourceManager();
	// Tile-only sorts bind a placeholder; merge passes alternate between two halves of the scratch buffer.
	const size_t scratch_count = max_batch_size_ > kGroupSize ? 2 * static_cast<size_t>(opaque_count) : 1;
	if (!reserveBuffer(resources, frame.sorted_opaque_indices, static_cast<size_t>(opaque_count) * sizeof(uint32_t),
			sizeof(uint32_t), kUsage, "Depth Sorted Opaque Instance Indices") ||
		!reserveBuffer(resources, frame.depth_sort_scratch, scratch_count * kEntryStride, kEntryStride, kUsage, "Depth Instance Sort Scratch"))
	{
		return false;
	}

	commands.setPipelineState(depth_sort_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(frame.instances), DescriptorResource::bufferSRV(frame.work),
		DescriptorResource::bufferSRV(frame.indices), DescriptorResource::bufferSRV(frame.arguments),
		DescriptorResource::bufferUAV(frame.depth_sort_scratch), DescriptorResource::bufferUAV(frame.sorted_opaque_indices) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}

	PROFILE_GPU(commands, "Sort opaque instances by depth");
	commands.transitionBuffer(*frame.sorted_opaque_indices, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	commands.transitionBuffer(*frame.depth_sort_scratch, EResourceState::kCommon, EResourceState::kUnorderedAccess);

	const uint32_t group_count = static_cast<uint32_t>(work_.size());
	DepthSortConstants constants{ view_forward, 0, 0, opaque_count };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch(group_count, 1, 1);
	for (uint32_t width = kGroupSize; width < max_batch_size_; width *= 2)
	{
		commands.bufferUavBarrier(*frame.depth_sort_scratch);
		commands.bufferUavBarrier(*frame.sorted_opaque_indices);
		constants.merge_width = width;
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.dispatch(group_count, 1, 1);
		std::swap(constants.source_offset, constants.destination_offset);
	}
	commands.transitionBuffer(*frame.sorted_opaque_indices, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	return true;
}


void GpuMeshCullingPass::updateInstances(Frame& frame, std::span<const StaticMeshDraw> opaque, std::span<const StaticMeshDraw> translucent)
{
	const size_t instance_count = opaque.size() + translucent.size();
	// Frame slots can be read by the GPU until their fence completes. Each slot keeps the values it already uploaded.
	const size_t uploaded_count = frame.uploaded_instances.size();
	frame.uploaded_instances.resize(instance_count);
	frame.uploaded_meshes.resize(instance_count);
	size_t dirty_start = instance_count;
	for (size_t i = 0; i < instance_count; ++i)
	{
		const StaticMeshDraw& draw = i < opaque.size() ? opaque[opaque_draw_indices_[i]] : translucent[i - opaque.size()];
		Instance& uploaded = frame.uploaded_instances[i];
		const bool world_changed = i >= uploaded_count || std::memcmp(&draw.world, &uploaded.world, sizeof(draw.world)) != 0;
		const bool dirty = world_changed || draw.motion.has_history != uploaded.has_history ||
			std::memcmp(&draw.previous_world, &uploaded.previous_world, sizeof(draw.previous_world)) != 0 ||
			frame.uploaded_meshes[i] != &draw.mesh;
		if (dirty)
		{
			if (world_changed || frame.uploaded_meshes[i] != &draw.mesh)
			{
				uploaded.bounds = transformBounds(draw);
			}
			frame.uploaded_meshes[i] = &draw.mesh;
			uploaded.world = draw.world;
			uploaded.previous_world = draw.previous_world;
			uploaded.has_history = draw.motion.has_history;
			dirty_start = std::min(dirty_start, i);
		}
		else if (dirty_start != instance_count)
		{
			frame.instances->upload(frame.uploaded_instances.data() + dirty_start, (i - dirty_start) * sizeof(Instance),
				dirty_start * sizeof(Instance));
			dirty_start = instance_count;
		}
	}
	if (dirty_start != instance_count)
	{
		frame.instances->upload(frame.uploaded_instances.data() + dirty_start, (instance_count - dirty_start) * sizeof(Instance),
			dirty_start * sizeof(Instance));
	}
}


#ifndef BOREAL_DEPLOY
void GpuMeshCullingPass::collectStats()
{
	Frame* latest = nullptr;
	for (Frame& frame : frames_)
	{
		if (frame.readback_batch_count == 0 || frame.fence == 0 || !render_device_.isDirectQueueComplete(frame.fence))
		{
			continue;
		}
		if (!latest || frame.fence > latest->fence)
		{
			latest = &frame;
		}
	}
	if (!latest)
	{
		return;
	}

	readback_words_.resize(static_cast<size_t>(latest->readback_batch_count) * GpuMeshCullingOutput::kArgumentWords);
	if (latest->readback->read(readback_words_.data(), readback_words_.size() * sizeof(uint32_t)))
	{
		constexpr uint32_t kInstanceCountWord = 1;
		uint32_t visible_instances = 0;
		for (size_t i = kInstanceCountWord; i < readback_words_.size(); i += GpuMeshCullingOutput::kArgumentWords)
		{
			visible_instances += readback_words_[i];
		}
		stats_ = GpuMeshCullingStats{ latest->readback_instance_count, visible_instances };
	}

	for (Frame& frame : frames_)
	{
		if (frame.fence <= latest->fence)
		{
			frame.readback_batch_count = 0;
		}
	}
}
#endif

}  // namespace render
