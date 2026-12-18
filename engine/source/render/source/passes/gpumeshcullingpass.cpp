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

struct ScatterConstants
{
	uint32_t byte_offset;
	uint32_t count;
	uint32_t frame_index;
};

struct ScatterTransform
{
	uint32_t instance;
	math::Matrix4x4 world;
	GpuCullingAABB local_bounds;
};

static_assert(sizeof(ScatterTransform) == 23 * sizeof(uint32_t));

struct CullingConstants
{
	GpuCullingFrustum frustum;
	math::Matrix4x4 view_projection;
	uint32_t opaque_group_count;
	uint32_t opaque_count;
	uint32_t batch_count;
	uint32_t translucent_count;
	MeshLodView lod_view;
	uint32_t occlusion_width;
	uint32_t occlusion_height;
	uint32_t occlusion_mips;
};

static_assert(sizeof(CullingConstants) == 53 * sizeof(uint32_t));

struct DepthSortConstants
{
	math::Vector3 view_forward;
	uint32_t merge_width;
	uint32_t source_offset;
	uint32_t destination_offset;
	uint32_t work_offset;
};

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
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	culling_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(CullingConstants) / sizeof(uint32_t));
	IPipelineState* culling_pipeline = pipeline_state_manager.createPipelineState(culling_desc);
	if (!culling_pipeline)
	{
		return nullptr;
	}

	ComputePipelineDesc scatter_desc = {};
	scatter_desc.shader_state.shader_name = "gpu_mesh_transform_scatter";
	scatter_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	scatter_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ScatterConstants) / sizeof(uint32_t));
	IPipelineState* scatter_pipeline = pipeline_state_manager.createPipelineState(scatter_desc);
	if (!scatter_pipeline)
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
	ComputePipelineDesc draw_commands_desc = {};
	draw_commands_desc.shader_state.shader_name = "gpu_mesh_draw_commands";
	draw_commands_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	draw_commands_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 1);
	IPipelineState* draw_commands_pipeline = pipeline_state_manager.createPipelineState(draw_commands_desc);
	return std::unique_ptr<GpuMeshCullingPass>(new GpuMeshCullingPass(render_device, *culling_pipeline, *scatter_pipeline,
		*depth_sort_pipeline, draw_commands_pipeline));
}


std::optional<GpuMeshCullingOutput> GpuMeshCullingPass::execute(std::span<const StaticMeshDraw> opaque,
	std::span<const StaticMeshDraw> translucent, const math::Matrix4x4& view_projection, const MeshLodView& lod_view,
	const MeshMotionFrame& motion_frame, uint64_t snapshot_version, uint64_t instance_version,
	std::span<const StaticMeshTransformUpdate> transform_updates, const GpuMeshDrawSettings& draw_settings,
	const ITexture& fallback_depth, const ITexture* occlusion_depth)
{
	PROFILE_CPU("GPU mesh culling");
	static_assert(sizeof(Instance) == 40 * sizeof(uint32_t));
	static_assert(sizeof(BatchWork) == 5 * sizeof(uint32_t));
	static_assert(sizeof(BatchLod) == 4 * sizeof(uint32_t));
	if (!occlusion_depth)
	{
		active_frame_ = nullptr;
		prepass_frame_ = nullptr;
	}
	const size_t instance_count = opaque.size() + translucent.size();
#ifndef BOREAL_DEPLOY
	if (instance_count == 0)
	{
		resetStats();
		stats_ = GpuMeshCullingStats{};
	}
	else if (!occlusion_depth)
	{
		collectStats();
	}
#endif
	if (instance_count == 0 || instance_count > kMaxWorkGroups * kGroupSize)
	{
		return std::nullopt;
	}
	const auto frame_it = std::find_if(frames_.begin(), frames_.end(), [this](const Frame& frame) {
		return &frame != active_frame_ && (frame.fence == 0 || render_device_.isDirectQueueComplete(frame.fence));
	});
	if (frame_it == frames_.end())
	{
		return std::nullopt;
	}

	const bool snapshot_changed = snapshot_version_ != snapshot_version;
	if (snapshot_changed)
	{
		updateOpaqueLayout(opaque, static_cast<uint32_t>(translucent.size()));
	}
	const size_t group_count = work_.size() + (translucent.empty() ? 0 : 1);
	if (group_count > kMaxWorkGroups)
	{
		return std::nullopt;
	}

	Frame& frame = *frame_it;
#ifndef BOREAL_DEPLOY
	frame.readback_batch_count = 0;
#endif
	GpuResourceManager& resources = render_device_.getResourceManager();
	constexpr EBufferUsage kUpload = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	constexpr EBufferUsage kIndices = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	constexpr EBufferUsage kArguments = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	const size_t depth_sort_groups = depth_sort_work_.empty() ? work_.size() : depth_sort_work_.size();
	const bool depth_sort_requested = draw_settings.sort_depth && max_batch_size_ > 1;
	const bool can_sort_depth = depth_sort_requested && depth_sort_groups <= kMaxWorkGroups;
	const size_t work_count = work_.size() + depth_sort_work_.size();
	// The final argument slot stores the compacted translucent count.
	const size_t draw_count = batches_.size() + (translucent.empty() ? 0 : 1);
	if (!reserveInstances(instance_count * sizeof(Instance)) ||
		!reserveBuffer(resources, frame.work, std::max(size_t{ 1 }, work_count) * sizeof(BatchWork), sizeof(BatchWork), kUpload) ||
		!reserveBuffer(resources, frame.batch_lods, std::max(size_t{ 1 }, batch_lods_.size()) * sizeof(BatchLod), sizeof(BatchLod), kUpload,
			"Mesh LOD Batches") ||
		!reserveBuffer(resources, frame.indices, static_cast<size_t>(visible_index_capacity_) * sizeof(uint32_t), sizeof(uint32_t), kIndices) ||
		!reserveBuffer(resources, frame.arguments, draw_count * GpuMeshCullingOutput::kArgumentBytes, 0, kArguments))
	{
		return std::nullopt;
	}

	if (frame.work_version != work_version_)
	{
		if (!work_.empty())
		{
			frame.work->upload(work_.data(), work_.size() * sizeof(BatchWork));
			frame.batch_lods->upload(batch_lods_.data(), batch_lods_.size() * sizeof(BatchLod));
		}
		if (!depth_sort_work_.empty())
		{
			frame.work->upload(depth_sort_work_.data(), depth_sort_work_.size() * sizeof(BatchWork), work_.size() * sizeof(BatchWork));
		}
		frame.work_version = work_version_;
	}

	const math::Vector3 sort_axis{ lod_view.depth_row.x, lod_view.depth_row.y, lod_view.depth_row.z };
	snapshot_version_ = snapshot_version;

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect,
		occlusion_depth ? "GPU occlusion culling" : "GPU mesh culling");
	if (occlusion_depth)
	{
		prepass_frame_ = active_frame_;
	}
	active_frame_ = &frame;
	if (uploaded_snapshot_version_ != snapshot_version || uploaded_instance_version_ != instance_version)
	{
		const bool can_scatter = uploaded_snapshot_version_ == snapshot_version &&
			uploaded_instance_version_ + 1 == instance_version && !transform_updates.empty();
		const bool updated = can_scatter
			? scatterTransforms(commands, opaque, translucent, transform_updates, motion_frame.frame_index)
			: uploadInstances(commands, opaque, translucent);
		if (!updated)
		{
			render_device_.submitCommandList(commands);
			return std::nullopt;
		}
		uploaded_snapshot_version_ = snapshot_version;
		uploaded_instance_version_ = instance_version;
	}

	commands.setPipelineState(culling_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(instances_), DescriptorResource::bufferSRV(frame.work),
		DescriptorResource::bufferSRV(frame.batch_lods), DescriptorResource::textureSRV(occlusion_depth ? occlusion_depth : &fallback_depth),
		DescriptorResource::bufferUAV(frame.indices),
		DescriptorResource::bufferUAV(frame.arguments) });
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

	const CullingConstants constants{ extractCullingFrustum(view_projection), view_projection, static_cast<uint32_t>(work_.size()),
		static_cast<uint32_t>(opaque.size()), static_cast<uint32_t>(batches_.size()), static_cast<uint32_t>(translucent.size()), lod_view,
		occlusion_depth ? occlusion_depth->getWidth() : 0u, occlusion_depth ? occlusion_depth->getHeight() : 0u,
		occlusion_depth ? occlusion_depth->getDesc().mipCount : 0u };
	commands.setComputeRoot32BitConstants(1, sizeof(CullingConstants) / sizeof(uint32_t), &constants);
	{
		PROFILE_GPU(commands, occlusion_depth ? "Hi-Z test and frustum culling" : "Frustum culling");
		commands.dispatch(static_cast<uint32_t>(group_count), 1, 1);
	}
	commands.transitionBuffer(*frame.indices, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	EResourceState arguments_state = EResourceState::kUnorderedAccess;
	const IBuffer* sorted_opaque_indices = frame.indices;
	if (can_sort_depth)
	{
		commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kShaderResource);
		arguments_state = EResourceState::kShaderResource;
		if (sortDepthInstances(commands, frame, sort_axis))
		{
			sorted_opaque_indices = frame.sorted_opaque_indices;
		}
	}
	bool has_draw_commands = false;
	if ((draw_settings.batch_depth || draw_settings.batch_gbuffer) && draw_commands_pipeline_ && !batches_.empty())
	{
		if (draw_layout_work_version_ != work_version_ || batch_depth_ != draw_settings.batch_depth || batch_gbuffer_ != draw_settings.batch_gbuffer)
		{
			rebuildDrawTemplates(commands, draw_settings.batch_depth, draw_settings.batch_gbuffer);
			draw_layout_work_version_ = work_version_;
			batch_depth_ = draw_settings.batch_depth;
			batch_gbuffer_ = draw_settings.batch_gbuffer;
			++draw_template_version_;
		}
		if (!draw_templates_.empty())
		{
			if (arguments_state != EResourceState::kShaderResource)
			{
				commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kShaderResource);
				arguments_state = EResourceState::kShaderResource;
			}
			has_draw_commands = buildDrawCommands(commands, frame);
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
		frame.occlusion_filtered = occlusion_depth != nullptr;
	}
#endif
	commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kIndirectArgument);
	render_device_.submitCommandList(commands);
	return GpuMeshCullingOutput{ *instances_, *frame.indices, *sorted_opaque_indices, *frame.arguments, batches_,
		has_draw_commands ? frame.draw_commands : nullptr, depth_ranges_,
		has_draw_commands && !gbuffer_ranges_.empty() ? frame.gbuffer_materials : nullptr, gbuffer_ranges_, gbuffer_textures_, motion_frame,
		static_cast<uint32_t>(opaque.size())
#ifndef BOREAL_DEPLOY
		, depth_sort_requested
#endif
	};
}



void GpuMeshCullingPass::recordSubmission(FenceValue fence)
{
	if (active_frame_ && fence != 0)
	{
		active_frame_->fence = fence;
		instances_fence_ = fence;
	}
	if (prepass_frame_ && fence != 0)
	{
		prepass_frame_->fence = fence;
	}
	active_frame_ = nullptr;
	prepass_frame_ = nullptr;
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
		for (IBuffer* buffer : { frame.work, frame.batch_lods, frame.indices, frame.sorted_opaque_indices, frame.depth_sort_scratch, frame.arguments,
			frame.draw_templates, frame.draw_commands, frame.gbuffer_materials })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
	if (instances_)
	{
		resources.releaseBuffer(*instances_);
	}
	for (const auto& [buffer, fence] : retired_instances_)
	{
		render_device_.waitForDirectQueue(fence);
		resources.releaseBuffer(*buffer);
	}
}


GpuMeshCullingPass::GpuMeshCullingPass(IRenderDevice& render_device, IPipelineState& culling_pipeline, IPipelineState& scatter_pipeline,
	IPipelineState& depth_sort_pipeline, IPipelineState* draw_commands_pipeline)
	: render_device_(render_device)
	, culling_pipeline_(culling_pipeline)
	, scatter_pipeline_(scatter_pipeline)
	, depth_sort_pipeline_(depth_sort_pipeline)
	, draw_commands_pipeline_(draw_commands_pipeline)
{}


void GpuMeshCullingPass::updateOpaqueLayout(std::span<const StaticMeshDraw> draws, uint32_t translucent_count)
{
	const bool same_layout = translucent_count_ == translucent_count && draws.size() == mesh_keys_.size() &&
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
	depth_sort_work_.clear();
	batch_lods_.clear();
	translucent_count_ = translucent_count;
	max_batch_size_ = 0;
	std::vector<std::pair<const RenderMesh*, bool>> meshes;
	std::array<std::unordered_map<const RenderMesh*, uint32_t>, 2> batch_lookup;
	std::vector<uint32_t> batch_sizes;
	std::vector<uint32_t> instance_batches(draws.size());
	for (size_t i = 0; i < draws.size(); ++i)
	{
		const StaticMeshDraw& draw = draws[i];
		const auto [batch, inserted] = batch_lookup[draw.mirrored].try_emplace(&draw.mesh, static_cast<uint32_t>(meshes.size()));
		if (inserted)
		{
			meshes.emplace_back(&draw.mesh, draw.mirrored);
			batch_sizes.push_back(0);
		}
		mesh_keys_.emplace_back(&draw.mesh, draw.mirrored);
		instance_batches[i] = batch->second;
		++batch_sizes[batch->second];
	}

	std::vector<uint32_t> next_instance;
	next_instance.reserve(meshes.size());
	uint32_t first_instance = 0;
	// Leave the translucent list and its count at their original offsets.
	uint32_t extra_visible_begin = static_cast<uint32_t>(draws.size()) + translucent_count + 1;
	for (uint32_t mesh_index = 0; mesh_index < meshes.size(); ++mesh_index)
	{
		const auto& [mesh, mirrored] = meshes[mesh_index];
		next_instance.push_back(first_instance);
		const uint32_t count = batch_sizes[mesh_index];
		max_batch_size_ = std::max(max_batch_size_, count);
		const uint32_t batch_index = static_cast<uint32_t>(batches_.size());
		const auto append_lod = [&](const MeshLodRange& lod, uint32_t visible_begin)
		{
			const uint32_t lod_batch = static_cast<uint32_t>(batches_.size());
			batches_.push_back({ mesh, visible_begin, mirrored });
			batch_lods_.push_back({ lod, visible_begin });
			for (uint32_t offset = 0; offset < count; offset += kGroupSize)
			{
				depth_sort_work_.push_back({ visible_begin + offset, std::min(kGroupSize, count - offset), visible_begin, lod_batch, 0 });
			}
		};
		append_lod({ 0, mesh->index_count, 0.0f }, first_instance);
		for (const MeshLodRange& lod : mesh->lods)
		{
			if (lod.index_count != 0)
			{
				append_lod(lod, extra_visible_begin);
				extra_visible_begin += count;
			}
		}
		const uint32_t lod_count = static_cast<uint32_t>(batches_.size()) - batch_index;
		for (uint32_t offset = 0; offset < count; offset += kGroupSize)
		{
			work_.push_back({ first_instance + offset, std::min(kGroupSize, count - offset), first_instance,
				batch_index, lod_count });
		}
		first_instance += count;
	}
	visible_index_capacity_ = extra_visible_begin;
	if (batches_.size() == meshes.size())
	{
		depth_sort_work_.clear();
	}
	opaque_draw_indices_.resize(draws.size());
	opaque_instance_indices_.resize(draws.size());
	for (uint32_t i = 0; i < draws.size(); ++i)
	{
		const uint32_t instance = next_instance[instance_batches[i]]++;
		opaque_draw_indices_[instance] = i;
		opaque_instance_indices_[i] = instance;
	}
}


bool GpuMeshCullingPass::buildDrawCommands(ICommandList& commands, Frame& frame)
{
	constexpr uint32_t kStride = sizeof(IndexedGeometryDraw);
	static_assert(kStride == 14 * sizeof(uint32_t));
	static_assert(sizeof(GBufferDraw) == 20 * sizeof(uint32_t));
	const size_t size = draw_templates_.size() * kStride;
	const size_t material_size = gbuffer_materials_.size() * sizeof(GBufferDraw);
	GpuResourceManager& resources = render_device_.getResourceManager();
	constexpr EBufferUsage kTemplates = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	constexpr EBufferUsage kCommands = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	if (!reserveBuffer(resources, frame.draw_templates, size, kStride, kTemplates, "Opaque Draw Templates") ||
		!reserveBuffer(resources, frame.draw_commands, size, kStride, kCommands, "Opaque Indirect Commands") ||
		(material_size != 0 && !reserveBuffer(resources, frame.gbuffer_materials, material_size, sizeof(GBufferDraw), EBufferUsage::kStructured,
			"GBuffer Draw Materials")))
	{
		return false;
	}
	if (frame.draw_template_version != draw_template_version_)
	{
		if (material_size != 0 && !commands.uploadBuffer(*frame.gbuffer_materials, gbuffer_materials_.data(), material_size))
		{
			return false;
		}
		frame.draw_templates->upload(draw_templates_.data(), size);
		frame.draw_template_version = draw_template_version_;
	}

	commands.setPipelineState(*draw_commands_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(frame.draw_templates), DescriptorResource::bufferSRV(frame.arguments),
		DescriptorResource::bufferUAV(frame.draw_commands) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}
	const uint32_t record_count = static_cast<uint32_t>(draw_templates_.size());
	commands.setComputeRoot32BitConstants(1, 1, &record_count);
	commands.transitionBuffer(*frame.draw_commands, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	{
		PROFILE_GPU(commands, "Build opaque draw commands");
		commands.dispatch((record_count + kGroupSize - 1) / kGroupSize, 1, 1);
	}
	commands.transitionBuffer(*frame.draw_commands, EResourceState::kUnorderedAccess, EResourceState::kIndirectArgument);
	return true;
}


void GpuMeshCullingPass::rebuildDrawTemplates(const ICommandList& commands, bool batch_depth, bool batch_gbuffer)
{
	draw_templates_.clear();
	depth_ranges_ = {};
	gbuffer_ranges_.clear();
	gbuffer_materials_.clear();
	gbuffer_textures_.clear();
	if (batch_depth)
	{
		appendDepthDrawTemplates(commands);
	}
	if (batch_gbuffer)
	{
		appendGBufferDrawTemplates(commands);
	}
}


void GpuMeshCullingPass::appendDepthDrawTemplates(const ICommandList& commands)
{
	for (size_t variant = 0; variant < depth_ranges_.size(); ++variant)
	{
		const size_t header_index = draw_templates_.size();
		draw_templates_.emplace_back();
		for (uint32_t index = 0; index < batches_.size(); ++index)
		{
			const GpuMeshCullingBatch& batch = batches_[index];
			const RenderMesh& mesh = *batch.mesh;
			if (mesh.material.alpha_cutoff >= 0.0f || variant != batch.getPipelineVariant())
			{
				continue;
			}
			const IndexedGeometryArguments geometry =
				commands.getIndexedGeometryArguments(*mesh.vertex_buffer, mesh.vertex_stride, *mesh.index_buffer);
			// The compute pass uses the batch index to load the selected geometry and instance count.
			draw_templates_.push_back({ geometry, batch.first_instance, 0, index, 0, 0, 0 });
		}
		const uint32_t count = static_cast<uint32_t>(draw_templates_.size() - header_index - 1);
		if (count < 2)
		{
			draw_templates_.resize(header_index);
			continue;
		}
		IndexedGeometryDraw& header = draw_templates_[header_index];
		header.geometry.words[0] = count;
		header.instance_count = UINT32_MAX;
		depth_ranges_[variant] = { header_index * sizeof(IndexedGeometryDraw), count };
	}
}


void GpuMeshCullingPass::appendGBufferDrawTemplates(const ICommandList& commands)
{
	std::unordered_map<const ITexture*, uint32_t> texture_indices;
	for (uint32_t first = 0; first < batches_.size();)
	{
		const size_t variant = batches_[first].getPipelineVariant();
		uint32_t end = first + 1;
		while (end < batches_.size() && batches_[end].getPipelineVariant() == variant)
		{
			++end;
		}
		// Preserve the original draw order for surfaces that pass the same depth test.
		if (end - first > 1)
		{
			const GpuMeshDrawRange range{ draw_templates_.size() * sizeof(IndexedGeometryDraw), end - first };
			IndexedGeometryDraw& header = draw_templates_.emplace_back();
			header.geometry.words[0] = range.draw_count;
			header.instance_count = UINT32_MAX;
			for (uint32_t index = first; index < end; ++index)
			{
				const GpuMeshCullingBatch& batch = batches_[index];
				const RenderMesh& mesh = *batch.mesh;
				const IndexedGeometryArguments geometry =
					commands.getIndexedGeometryArguments(*mesh.vertex_buffer, mesh.vertex_stride, *mesh.index_buffer);
				const uint32_t material_index = static_cast<uint32_t>(gbuffer_materials_.size());
				draw_templates_.push_back({ geometry, material_index, 0, index, 0, 0, 0 });
				GBufferDraw& material = gbuffer_materials_.emplace_back(GBufferDraw{ mesh.material, batch.first_instance, {} });
				const std::array<const ITexture*, kMeshMaterialTextureCount> textures{
					mesh.base_color_texture, mesh.normal_texture, mesh.material_texture, mesh.emissive_texture, mesh.occlusion_texture };
				for (size_t slot = 0; slot < textures.size(); ++slot)
				{
					const auto [entry, inserted] = texture_indices.try_emplace(textures[slot], static_cast<uint32_t>(gbuffer_textures_.size()));
					if (inserted)
					{
						gbuffer_textures_.push_back(DescriptorResource::textureSRV(textures[slot]));
					}
					material.textures[slot] = entry->second;
				}
			}
			gbuffer_ranges_.push_back({ range, first, variant });
		}
		first = end;
	}
}


bool GpuMeshCullingPass::sortDepthInstances(ICommandList& commands, Frame& frame, const math::Vector3& view_forward) const
{
	constexpr uint32_t kEntryStride = sizeof(float) + sizeof(uint32_t);
	constexpr EBufferUsage kUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	GpuResourceManager& resources = render_device_.getResourceManager();
	// Tile-only sorts bind a placeholder; merge passes alternate between two halves of the scratch buffer.
	const size_t scratch_count = max_batch_size_ > kGroupSize ? 2 * static_cast<size_t>(visible_index_capacity_) : 1;
	if (!reserveBuffer(resources, frame.sorted_opaque_indices, static_cast<size_t>(visible_index_capacity_) * sizeof(uint32_t),
			sizeof(uint32_t), kUsage, "Depth Sorted Opaque Instance Indices") ||
		!reserveBuffer(resources, frame.depth_sort_scratch, scratch_count * kEntryStride, kEntryStride, kUsage, "Depth Instance Sort Scratch"))
	{
		return false;
	}

	commands.setPipelineState(depth_sort_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(instances_), DescriptorResource::bufferSRV(frame.work),
		DescriptorResource::bufferSRV(frame.indices), DescriptorResource::bufferSRV(frame.arguments),
		DescriptorResource::bufferUAV(frame.depth_sort_scratch), DescriptorResource::bufferUAV(frame.sorted_opaque_indices) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}

	PROFILE_GPU(commands, "Sort opaque instances by depth");
	commands.transitionBuffer(*frame.sorted_opaque_indices, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	commands.transitionBuffer(*frame.depth_sort_scratch, EResourceState::kCommon, EResourceState::kUnorderedAccess);

	const uint32_t group_count = static_cast<uint32_t>(depth_sort_work_.empty() ? work_.size() : depth_sort_work_.size());
	const uint32_t work_offset = depth_sort_work_.empty() ? 0 : static_cast<uint32_t>(work_.size());
	DepthSortConstants constants{ view_forward, 0, 0, visible_index_capacity_, work_offset };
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


bool GpuMeshCullingPass::reserveInstances(size_t size)
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	std::erase_if(retired_instances_, [&](const auto& retired)
	{
		if (!render_device_.isDirectQueueComplete(retired.second))
		{
			return false;
		}
		resources.releaseBuffer(*retired.first);
		return true;
	});
	if (instances_ && instances_->getDesc().size >= size)
	{
		return true;
	}

	const size_t capacity = instances_ ? std::max(size, instances_->getDesc().size * 2) : size;
	IBuffer* replacement = resources.createBuffer({ capacity, 0, sizeof(Instance), EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	if (!replacement)
	{
		return false;
	}
	if (instances_)
	{
		if (instances_fence_ != 0 && !render_device_.isDirectQueueComplete(instances_fence_))
		{
			retired_instances_.emplace_back(instances_, instances_fence_);
		}
		else
		{
			resources.releaseBuffer(*instances_);
		}
	}
	instances_ = replacement;
	SET_RENDER_OBJECT_DEBUG_NAME(*instances_, "Scene Mesh Instances");
	instances_fence_ = 0;
	uploaded_snapshot_version_ = 0;
	uploaded_instance_version_ = 0;
	return true;
}


bool GpuMeshCullingPass::uploadInstances(ICommandList& commands, std::span<const StaticMeshDraw> opaque,
	std::span<const StaticMeshDraw> translucent) const
{
	std::vector<Instance> instances;
	instances.reserve(opaque.size() + translucent.size());
	const auto append = [&instances](const StaticMeshDraw& draw)
	{
		const GpuCullingAABB bounds = transformCullingBounds({ draw.mesh.bounds_center, draw.mesh.bounds_half_extents }, draw.world);
		instances.push_back({ draw.world, draw.previous_world, draw.motion.has_history, draw.transform_frame, bounds });
	};
	for (uint32_t draw_index : opaque_draw_indices_)
	{
		append(opaque[draw_index]);
	}
	for (const StaticMeshDraw& draw : translucent)
	{
		append(draw);
	}
	return commands.uploadBuffer(*instances_, instances.data(), instances.size() * sizeof(Instance));
}


bool GpuMeshCullingPass::scatterTransforms(ICommandList& commands, std::span<const StaticMeshDraw> opaque,
	std::span<const StaticMeshDraw> translucent, std::span<const StaticMeshTransformUpdate> updates, uint32_t frame_index) const
{
	PROFILE_CPU("Scatter mesh transforms");
	const UploadAllocation upload = commands.allocateUpload(updates.size() * sizeof(ScatterTransform));
	if (!upload.isValid())
	{
		return false;
	}
	std::byte* destination = upload.data;
	for (const StaticMeshTransformUpdate& update : updates)
	{
		const RenderMesh& mesh = (update.translucent ? translucent[update.draw_index] : opaque[update.draw_index]).mesh;
		const uint32_t instance_index = update.translucent
			? static_cast<uint32_t>(opaque.size()) + update.draw_index : opaque_instance_indices_[update.draw_index];
		const ScatterTransform record{ instance_index, update.world, { mesh.bounds_center, mesh.bounds_half_extents } };
		std::memcpy(destination, &record, sizeof(record));
		destination += sizeof(record);
	}

	commands.setPipelineState(scatter_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(upload.buffer), DescriptorResource::bufferUAV(instances_) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}
	const ScatterConstants constants{ static_cast<uint32_t>(upload.offset), static_cast<uint32_t>(updates.size()), frame_index };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	// All writes and reads use the direct queue. Buffers decay to COMMON between submissions.
	commands.transitionBuffer(*instances_, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	{
		PROFILE_GPU(commands, "Scatter mesh transforms");
		commands.dispatch((constants.count + kGroupSize - 1) / kGroupSize, 1, 1);
	}
	commands.transitionBuffer(*instances_, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	return true;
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
		if (!latest || frame.fence > latest->fence || (frame.fence == latest->fence && frame.occlusion_filtered))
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
		uint32_t occluded_instances = 0;
		if (latest->occlusion_filtered)
		{
			for (Frame& frame : frames_)
			{
				if (frame.fence == latest->fence && !frame.occlusion_filtered && frame.readback_batch_count == latest->readback_batch_count &&
					frame.readback->read(readback_words_.data(), readback_words_.size() * sizeof(uint32_t)))
				{
					uint32_t before_occlusion = 0;
					for (size_t i = kInstanceCountWord; i < readback_words_.size(); i += GpuMeshCullingOutput::kArgumentWords)
					{
						before_occlusion += readback_words_[i];
					}
					occluded_instances = before_occlusion > visible_instances ? before_occlusion - visible_instances : 0;
					break;
				}
			}
		}
		stats_ = GpuMeshCullingStats{ latest->readback_instance_count, visible_instances, occluded_instances };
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
