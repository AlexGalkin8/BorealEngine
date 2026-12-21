#include "shadowdrawbatch.hpp"

#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "passes/geometry/culling/gpucullingpass.hpp"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>


namespace render {

namespace {

constexpr uint32_t kViewProjectionWords = sizeof(math::Matrix4x4) / sizeof(uint32_t);

struct ShadowDrawData
{
	math::Matrix4x4 world;
	float alpha_cutoff;
	float alpha_factor;
	uint32_t material_flags;
	uint32_t texture_index;
};

static_assert(sizeof(ShadowDrawData) == 20 * sizeof(uint32_t));

struct ShadowCullCandidate
{
	GpuCullingAABB bounds;
	uint32_t command_index;
	uint32_t range_begin;
	std::array<MeshLodRange, asset::kMeshLodCount> lods;
};

static_assert(asset::kMeshLodCount == 2);
static_assert(sizeof(MeshLodRange) == 3 * sizeof(uint32_t));
static_assert(sizeof(ShadowCullCandidate) == 14 * sizeof(uint32_t));

bool reserveBuffer(GpuResourceManager& resources, IBuffer*& buffer, size_t size, uint32_t stride, const char* name)
{
	if (buffer && buffer->getDesc().size >= size)
	{
		return true;
	}
	IBuffer* replacement = resources.createBuffer({ size, 0, stride, EBufferUsage::kStructured });
	if (!replacement)
	{
		return false;
	}
	if (buffer)
	{
		resources.releaseBuffer(*buffer);
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "{}", name);
	buffer = replacement;
	return true;
}

}  // namespace


ShadowDrawBatch::ShadowDrawBatch(IRenderDevice& render_device)
	: render_device_(render_device)
{}


ShadowDrawBatch::~ShadowDrawBatch()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (Frame& frame : frames_)
	{
		if (frame.last_use && !render_device_.isDirectQueueComplete(frame.last_use))
		{
			render_device_.waitForDirectQueue(frame.last_use);
		}
		for (IBuffer* buffer : { frame.arguments, frame.instances, frame.culling_candidates })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
}


ShadowDrawBatchView ShadowDrawBatch::prepare(std::span<const StaticMeshDraw> draws, uint64_t version, bool cull_cascades)
{
	if (draws.size() < 2 || draws.size() > UINT32_MAX)
	{
		return {};
	}
	const auto cached = std::ranges::find_if(frames_, [version, cull_cascades](const Frame& frame)
	{
		return frame.ready && frame.version == version && (!cull_cascades || frame.culling_requested);
	});
	if (cached != frames_.end())
	{
		active_frame_ = &*cached;
	}
	else
	{
		const auto available = std::ranges::find_if(frames_, [this](const Frame& frame)
		{
			return frame.last_use == 0 || render_device_.isDirectQueueComplete(frame.last_use);
		});
		if (available == frames_.end())
		{
			return {};
		}
		active_frame_ = &*available;
		available->ready = upload(*available, draws, cull_cascades);
		if (!available->ready)
		{
			return {};
		}
		available->version = version;
		available->culling_requested = cull_cascades;
	}
	const Frame& frame = *active_frame_;
	return { frame.arguments, frame.instances, frame.textures, frame.ranges, draws.size(), frame.culling_candidates,
		frame.candidate_count, frame.argument_count };
}


void ShadowDrawBatch::recordSubmission(FenceValue fence)
{
	if (active_frame_)
	{
		active_frame_->last_use = fence;
		active_frame_ = nullptr;
	}
}


bool ShadowDrawBatch::upload(Frame& frame, std::span<const StaticMeshDraw> draws, bool cull_cascades)
{
	PROFILE_CPU("Prepare shadow draw commands");
	const bool supports_texture_tables = render_device_.getInfo().supports_unbounded_srv_tables;
	std::array<std::vector<const StaticMeshDraw*>, kShadowDrawRangeCount> groups;
	for (const StaticMeshDraw& draw : draws)
	{
		const size_t variant = getStaticMeshDepthVariant(draw);
		if (supports_texture_tables || variant < kShadowRasterizerVariantCount)
		{
			groups[variant].push_back(&draw);
		}
	}
	frame.ranges = {};
	frame.textures.clear();
	frame.candidate_count = 0;
	frame.argument_count = 0;
	if (std::ranges::all_of(groups, [](const auto& group) { return group.empty(); }))
	{
		return true;
	}
	std::unordered_map<const ITexture*, uint32_t> texture_indices;
	std::vector<IndexedGeometryDraw> arguments;
	std::vector<ShadowDrawData> instances;
	std::vector<ShadowCullCandidate> candidates;
	arguments.reserve(draws.size() + kShadowDrawRangeCount);
	instances.reserve(draws.size());
	if (cull_cascades)
	{
		candidates.reserve(draws.size());
	}
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Build shadow draw commands");
	for (size_t variant = 0; variant < groups.size(); ++variant)
	{
		if (groups[variant].empty())
		{
			continue;
		}
		ShadowDrawRange& range = frame.ranges[variant];
		const uint32_t range_begin = static_cast<uint32_t>(arguments.size());
		range = { arguments.size() * sizeof(IndexedGeometryDraw), static_cast<uint32_t>(groups[variant].size()) };
		arguments.emplace_back().geometry.words[0] = range.draw_count;
		for (const StaticMeshDraw* draw : groups[variant])
		{
			const RenderMesh& mesh = draw->mesh;
			const IndexedGeometryArguments geometry =
				commands.getIndexedGeometryArguments(*mesh.vertex_buffer, mesh.vertex_stride, *mesh.index_buffer);
			const uint32_t index = static_cast<uint32_t>(instances.size());
			if (cull_cascades)
			{
				GpuCullingAABB bounds = transformCullingBounds({ mesh.bounds_center, mesh.bounds_half_extents }, draw->world);
				// Retain casters along clip boundaries despite rounding in the vertex transform and plane test.
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					bounds.half_extents[axis] += 0.0001f + 0.000002f * (std::abs(bounds.center[axis]) + bounds.half_extents[axis]);
				}
				ShadowCullCandidate candidate{ bounds, static_cast<uint32_t>(arguments.size()), range_begin, mesh.lods };
				if (std::ranges::any_of(candidate.lods, [](const MeshLodRange& lod) { return lod.index_count != 0; }))
				{
					const float scale = getMeshErrorScale(draw->world);
					for (MeshLodRange& lod : candidate.lods)
					{
						lod.error *= scale;
					}
				}
				candidates.push_back(candidate);
			}
			arguments.push_back({ geometry, index, mesh.index_count, 1, 0, 0, 0 });
			ShadowDrawData& instance = instances.emplace_back(ShadowDrawData{
				draw->world, mesh.material.alpha_cutoff, mesh.material.base_color_factor[3], mesh.material.flags, 0 });
			if (variant >= kShadowRasterizerVariantCount)
			{
				const auto [entry, inserted] = texture_indices.try_emplace(mesh.base_color_texture, static_cast<uint32_t>(frame.textures.size()));
				if (inserted)
				{
					frame.textures.push_back(DescriptorResource::textureSRV(mesh.base_color_texture));
				}
				instance.texture_index = entry->second;
			}
		}
	}

	GpuResourceManager& resources = render_device_.getResourceManager();
	const size_t argument_size = arguments.size() * sizeof(IndexedGeometryDraw);
	const size_t instance_size = instances.size() * sizeof(ShadowDrawData);
	const bool uploaded = reserveBuffer(resources, frame.arguments, argument_size, sizeof(IndexedGeometryDraw), "Shadow Indirect Commands")
		&& reserveBuffer(resources, frame.instances, instance_size, sizeof(ShadowDrawData), "Shadow Draw Instances")
		&& commands.uploadBuffer(*frame.arguments, arguments.data(), argument_size)
		&& commands.uploadBuffer(*frame.instances, instances.data(), instance_size);
	if (uploaded)
	{
		frame.argument_count = static_cast<uint32_t>(arguments.size());
		const size_t candidate_size = candidates.size() * sizeof(ShadowCullCandidate);
		if (candidate_size && reserveBuffer(resources, frame.culling_candidates, candidate_size, sizeof(ShadowCullCandidate),
			"Shadow Caster AABBs") && commands.uploadBuffer(*frame.culling_candidates, candidates.data(), candidate_size))
		{
			frame.candidate_count = static_cast<uint32_t>(candidates.size());
		}
		const EResourceState argument_state = frame.candidate_count ? EResourceState::kShaderResourceIndirectArgument
			: EResourceState::kIndirectArgument;
		commands.transitionBuffer(*frame.arguments, EResourceState::kShaderResource, argument_state);
	}
	render_device_.submitCommandList(commands);
	return uploaded;
}


bool createShadowDepthPipelines(IPipelineStateManager& pipeline_state_manager, ETextureFormat format, bool supports_texture_tables,
	ShadowDepthPipelines& pipelines)
{
	GraphicsPipelineDesc depth{};
	depth.shader_state.shader_name = "directional_shadow_depth";
	depth.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	depth.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	depth.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kViewProjectionWords * 2);
	depth.output_merger_state.depth_stencil.format = format;
	if (!createStaticMeshPipelines(pipeline_state_manager, depth, pipelines.opaque)
		|| !createMaskedDepthPipelines(pipeline_state_manager, depth, pipelines.masked)
		|| !createMaskedDepthPipelines(pipeline_state_manager, depth, pipelines.foliage, true))
	{
		return false;
	}

	depth.shader_state.addDefine(L"BOREAL_BATCHED_SHADOWS", L"1");
	depth.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kViewProjectionWords + 1);
	depth.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 1 } });
	depth.indirect_draw_index_root_parameter = 0;
	depth.indirect_draw_index_root_offset = kViewProjectionWords;
	createStaticMeshPipelines(pipeline_state_manager, depth, pipelines.indirect_opaque);
	if (supports_texture_tables)
	{
		depth.shader_state.addDefine(L"ALPHA_MASKED", L"1");
		depth.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
		depth.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
		depth.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
		depth.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		createStaticMeshPipelines(pipeline_state_manager, depth, pipelines.indirect_masked);
	}
	return true;
}


void drawShadowDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const ShadowDepthPipelines& pipelines, const ShadowDrawBatchView& batch)
{
	uint32_t submitted_variants = 0;
	size_t submitted_draws = 0;
	if (batch.arguments)
	{
		for (size_t variant = 0; variant < batch.ranges.size(); ++variant)
		{
			const ShadowDrawRange& range = batch.ranges[variant];
			const bool masked = variant >= kShadowRasterizerVariantCount;
			const StaticMeshPipelines& variants = masked ? pipelines.indirect_masked : pipelines.indirect_opaque;
			IPipelineState* pipeline = variants.variants[variant % kShadowRasterizerVariantCount];
			if (!pipeline || range.draw_count == 0)
			{
				continue;
			}
			commands.setPipelineState(*pipeline);
			commands.setDescriptorSet(1, { DescriptorResource::bufferSRV(batch.instances) });
			if (masked)
			{
				commands.setDescriptorSet(2, batch.textures);
			}
			if (commands.hasDescriptorBindingFailure())
			{
				continue;
			}
			commands.setGraphicsRoot32BitConstants(0, kViewProjectionWords, &view_projection);
			commands.drawIndexedGeometryIndirect(*batch.arguments, range.draw_count, range.byte_offset);
			submitted_variants |= 1u << variant;
			submitted_draws += range.draw_count;
		}
	}
	if (submitted_variants == 0)
	{
		drawStaticMeshDepth(commands, draws, view_projection, pipelines.opaque, pipelines.masked, pipelines.foliage);
		return;
	}
	if (submitted_draws != batch.mesh_count)
	{
		drawStaticMeshDepth(commands, draws.first(batch.mesh_count), view_projection, pipelines.opaque, pipelines.masked, pipelines.foliage,
			submitted_variants);
	}
	drawStaticMeshDepth(commands, draws.subspan(batch.mesh_count), view_projection, pipelines.opaque, pipelines.masked, pipelines.foliage);
}

}  // namespace render
