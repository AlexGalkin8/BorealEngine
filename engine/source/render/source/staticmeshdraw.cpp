#include "staticmeshdraw.hpp"

#include "interface/commandlist.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "passes/gpumeshcullingpass.hpp"

#include <engine/core/utility/assert.h>
#include <engine/scene/actor.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <set>


namespace render {

namespace {

struct CameraObjectConstants
{
	math::Matrix4x4 world;
	math::Matrix4x4 view_projection;
};

struct DrawConstants
{
	math::Matrix4x4 view_projection;
	math::Matrix4x4 previous_view_projection;
	uint32_t first_instance;
	uint32_t frame_index;
	uint32_t history_valid;
};

static_assert(sizeof(DrawConstants) == 35 * sizeof(uint32_t));
static_assert(sizeof(CameraObjectConstants) == 32 * sizeof(uint32_t));
constexpr uint32_t kFoliageInstanceRegister = 5;


void bindTransform(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection)
{
	const CameraObjectConstants constants = { draw.world, view_projection };
	commands.setGraphicsRoot32BitConstants(0, sizeof(CameraObjectConstants) / sizeof(uint32_t), &constants);
}


void drawGeometry(ICommandList& commands, const RenderMesh& mesh, uint32_t instance_count = 0, const MeshLodRange* lod = nullptr)
{
	commands.setVertexBuffer(*mesh.vertex_buffer, mesh.vertex_stride);
	commands.setIndexBuffer(*mesh.index_buffer);
	const uint32_t index_count = lod ? lod->index_count : mesh.index_count;
	const uint32_t first_index = lod ? lod->first_index : 0;
	if (instance_count != 0)
	{
		commands.drawIndexedInstanced(index_count, instance_count, first_index, 0, 0);
	}
	else
	{
		commands.drawIndexed(index_count, first_index, 0);
	}
}

const MeshLodRange* chooseCameraMeshLod(const StaticMeshDraw& draw, const MeshLodView* view)
{
	const auto& lods = draw.mesh.lods;
	if (!view || draw.instance_buffer || std::ranges::none_of(lods, [](const MeshLodRange& lod) { return lod.index_count != 0; }))
	{
		return nullptr;
	}
	const GpuCullingAABB bounds = transformCullingBounds({ draw.mesh.bounds_center, draw.mesh.bounds_half_extents }, draw.world);
	const math::Vector3 axis{ view->depth_row.x, view->depth_row.y, view->depth_row.z };
	const math::Vector3 abs_axis{ std::abs(axis.x), std::abs(axis.y), std::abs(axis.z) };
	const float near_depth = axis.dot(bounds.center) + view->depth_row.w - abs_axis.dot(bounds.half_extents);
	if (near_depth <= view->near_plane)
	{
		return nullptr;
	}
	// Keep the estimated projected error at the nearest point of the bounds within one pixel.
	const float scale = getMeshErrorScale(draw.world) * view->projection_scale;
	for (size_t level = lods.size(); level > 0; --level)
	{
		const MeshLodRange& lod = lods[level - 1];
		if (lod.index_count != 0 && lod.error * scale <= near_depth)
		{
			return &lod;
		}
	}
	return nullptr;
}


bool hasMirroredWinding(const math::Matrix4x4& world)
{
	const math::Vector3 axis_x{ world.at(0, 0), world.at(1, 0), world.at(2, 0) };
	const math::Vector3 axis_y{ world.at(0, 1), world.at(1, 1), world.at(2, 1) };
	const math::Vector3 axis_z{ world.at(0, 2), world.at(1, 2), world.at(2, 2) };
	return axis_x.dot(axis_y.cross(axis_z)) < 0.0f;
}

}  // namespace


float getMeshErrorScale(const math::Matrix4x4& world)
{
	const math::Vector3 x{ world.m00, world.m10, world.m20 };
	const math::Vector3 y{ world.m01, world.m11, world.m21 };
	const math::Vector3 z{ world.m02, world.m12, world.m22 };
	const float xy = std::abs(x.dot(y));
	const float xz = std::abs(x.dot(z));
	const float yz = std::abs(y.dot(z));
	// The largest absolute row sum of A^T A bounds the squared scale, including shear.
	return std::sqrt(std::max({ x.lengthSq() + xy + xz, y.lengthSq() + xy + yz, z.lengthSq() + xz + yz }));
}


IPipelineState& StaticMeshPipelines::getPipeline(const StaticMeshDraw& draw) const
{
	return *variants[(draw.mirrored ? 2 : 0) + (draw.mesh.double_sided ? 1 : 0)];
}


StaticMeshDrawLists buildStaticMeshDrawLists(const scene::Scene& scene, RenderMeshCache& mesh_cache, const ActorWorldTransforms& previous_transforms,
	uint32_t frame_index, ActorWorldTransforms& current_transforms
#ifndef BOREAL_DEPLOY
	, const std::shared_ptr<scene::StaticMeshActor>& isolated_actor, uint32_t isolated_node,
	const std::shared_ptr<scene::StaticMeshActor>& placement_preview
#endif
)
{
	StaticMeshDrawLists draws;
	const std::vector<std::shared_ptr<scene::StaticMeshActor>>& static_mesh_actors = scene.getStaticMeshActors();
	const size_t scene_actor_count = static_mesh_actors.size();
#ifndef BOREAL_DEPLOY
	const size_t actor_count = scene_actor_count + (placement_preview ? 1u : 0u);
#else
	const size_t actor_count = scene_actor_count;
#endif
	draws.opaque.reserve(actor_count);

	for (size_t actor_index = 0; actor_index < actor_count; ++actor_index)
	{
		const std::shared_ptr<scene::StaticMeshActor>& static_mesh_actor =
#ifndef BOREAL_DEPLOY
			actor_index == scene_actor_count ? placement_preview :
#endif
			static_mesh_actors[actor_index];
		if (!static_mesh_actor || !static_mesh_actor->isVisible())
		{
			continue;
		}

#ifndef BOREAL_DEPLOY
		if (isolated_actor && static_mesh_actor != isolated_actor)
		{
			continue;
		}
#endif
		const math::Matrix4x4 actor_world = static_mesh_actor->getTransform().toMatrix4x4();
		const auto previous = previous_transforms.find(static_mesh_actor);
		const std::vector<scene::MeshSlot>& slots = static_mesh_actor->getMeshRenderer().getMeshSlots();
		std::vector<MeshWorldTransform>& current = current_transforms[static_mesh_actor];
		const size_t first_slot = current.size();
		current.resize(first_slot + slots.size());
		for (size_t slot_index = 0; slot_index < slots.size(); ++slot_index)
		{
			const scene::MeshSlot& slot = slots[slot_index];
#ifndef BOREAL_DEPLOY
			if (isolated_actor && !static_mesh_actor->isSlotInModelSubtree(slot, isolated_node))
			{
				continue;
			}
#endif
			const RenderMeshCache::MeshResult result = mesh_cache.getOrCreate(slot.mesh);
			draws.allocation_failed |= result.allocation_failed;
			if (const RenderMesh* mesh = result.mesh)
			{
				ASSERT_MSG_RETURN(mesh->base_color_texture != nullptr, draws, "Base color texture is not initialized");
				const bool translucent = mesh->alpha_mode == asset::EAlphaMode::kBlend;
				StaticMeshDrawList& draw_list = translucent ? draws.translucent : draws.opaque;
				const uint32_t draw_index = static_cast<uint32_t>(draw_list.size());
				StaticMeshDraw& draw = draw_list.emplace_back(*mesh, actor_world * slot.local_transform, MotionTransformConstants{});
#ifndef BOREAL_DEPLOY
				draw.actor_index = actor_index < scene_actor_count ? actor_index : StaticMeshDraw::kNoActor;
				draw.node_index = slot.model_node_index;
#endif
				draw.movable = static_mesh_actor->getEffectiveMobility(slot.model_node_index) == scene::EMobility::kMovable;
				draw.mirrored = hasMirroredWinding(draw.world);
				draw.transform_frame = frame_index;
				const size_t cache_index = first_slot + slot_index;
				current[cache_index] = { mesh, draw.world, slot_index, slot.model_node_index, draw_index, translucent };
				if (!translucent && previous != previous_transforms.end() && cache_index < previous->second.size())
				{
					const MeshWorldTransform& previous_slot = previous->second[cache_index];
					if (previous_slot.mesh == mesh && previous_slot.node_index == slot.model_node_index)
					{
						draw.previous_world = previous_slot.world;
						draw.motion.has_history = 1;
					}
				}
			}
		}
	}

	return draws;
}


bool updateStaticMeshTransforms(const scene::StaticMeshChanges& changes, uint64_t previous_revision, uint32_t frame_index,
	ActorWorldTransforms& transforms, StaticMeshDrawLists& draws, std::vector<StaticMeshTransformUpdate>& updates)
{
	const auto& journal = changes.transforms;
	if (journal.empty() || previous_revision < journal.front().revision - 1)
	{
		return false;
	}

	// Each actor contributes its final transform once, even if several systems edited it.
	std::set<std::weak_ptr<scene::StaticMeshActor>, std::owner_less<>> visited;
	std::vector<MeshWorldTransform*> changed_slots;
	for (auto it = journal.rbegin(); it != journal.rend() && it->revision > previous_revision; ++it)
	{
		const auto actor = it->actor.lock();
		const auto found = transforms.find(it->actor);
		if (!actor || found == transforms.end() || !visited.insert(it->actor).second)
		{
			continue;
		}
		const math::Matrix4x4 actor_world = actor->getTransform().toMatrix4x4();
		const std::vector<scene::MeshSlot>& slots = actor->getMeshRenderer().getMeshSlots();
		for (MeshWorldTransform& slot : found->second)
		{
			if (!slot.mesh)
			{
				continue;
			}
			const math::Matrix4x4 world = actor_world * slots[slot.slot_index].local_transform;
			if (world == slot.world)
			{
				continue;
			}
			const StaticMeshDrawList& list = slot.translucent ? draws.translucent : draws.opaque;
			if (list[slot.draw_index].mirrored != hasMirroredWinding(world))
			{
				updates.clear();
				return false;
			}
			updates.push_back({ slot.draw_index, slot.translucent, world });
			changed_slots.push_back(&slot);
		}
	}
	for (size_t i = 0; i < updates.size(); ++i)
	{
		const StaticMeshTransformUpdate& update = updates[i];
		StaticMeshDrawList& list = update.translucent ? draws.translucent : draws.opaque;
		StaticMeshDraw& draw = list[update.draw_index];
		draw.previous_world = draw.world;
		draw.world = update.world;
		draw.transform_frame = frame_index;
		draw.motion.has_history = 1;
		changed_slots[i]->world = update.world;
	}
	return true;
}


void appendFoliageDraws(StaticMeshDrawList& draws, const scene::StaticMeshActor& model, RenderMeshCache& mesh_cache,
	const FoliageInstances& instances, const MotionTransformConstants& motion)
{
	const math::Matrix4x4 model_transform = model.getTransform().toMatrix4x4();
	for (const scene::MeshSlot& slot : model.getMeshRenderer().getMeshSlots())
	{
		const RenderMesh* mesh = mesh_cache.getOrCreate(slot.mesh).mesh;
		if (mesh && mesh->alpha_mode != asset::EAlphaMode::kBlend)
		{
			StaticMeshDraw& draw = draws.emplace_back(*mesh, model_transform * slot.local_transform, motion);
			draw.mirrored = hasMirroredWinding(draw.world);
			draw.instance_buffer = instances.buffer;
			draw.instance_count = instances.count;
		}
	}
}


void configureStaticMeshMaterialPipeline(GraphicsPipelineDesc& desc)
{
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kNormal, ETextureFormat::kRGB32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTangent, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, kMeshMaterialTextureCount } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t), 0);
	desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, sizeof(MotionTransformConstants) / sizeof(uint32_t));
}


bool createStaticMeshPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& base_desc, StaticMeshPipelines& pipelines)
{
	GraphicsPipelineDesc desc = base_desc;
	StaticMeshPipelines new_pipelines;
	// A reflected object transform reverses the rasterized winding.
	for (size_t index = 0; index < new_pipelines.variants.size(); ++index)
	{
		desc.rasterizer_state.cull_mode = (index & 1) != 0 ? ECullMode::kNone : ECullMode::kBack;
		desc.rasterizer_state.front_counter_clockwise = (index & 2) != 0;
		IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(desc);
		if (!pipeline_state)
		{
			return false;
		}
		new_pipelines.variants[index] = pipeline_state;
	}

	pipelines = new_pipelines;
	return true;
}


bool createMaskedDepthPipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& opaque_desc,
	StaticMeshPipelines& pipelines, bool foliage, bool gpu_instances)
{
	GraphicsPipelineDesc desc = opaque_desc;
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.shader_state.addDefine(L"ALPHA_MASKED", L"1");
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	if (gpu_instances)
	{
		desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kSRV, kFoliageInstanceRegister, 2 } });
	}
	else if (foliage)
	{
		desc.shader_state.addDefine(L"BOREAL_FOLIAGE", L"1");
		desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kSRV, kFoliageInstanceRegister, 1 } });
	}
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	return createStaticMeshPipelines(pipeline_state_manager, desc, pipelines);
}


size_t getStaticMeshDepthVariant(const StaticMeshDraw& draw)
{
	return (draw.mesh.material.alpha_cutoff >= 0.0f ? 4 : 0) + (draw.mirrored ? 2 : 0) + (draw.mesh.double_sided ? 1 : 0);
}


void drawStaticMeshDepth(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& opaque_pipelines, const StaticMeshPipelines& masked_pipelines, const StaticMeshPipelines& foliage_pipelines,
	uint32_t skip_variants, const MeshLodView* lod_view)
{
	IPipelineState* current_pipeline = nullptr;
	for (const StaticMeshDraw& draw : draws)
	{
		if (skip_variants && !draw.instance_buffer && (skip_variants & (1u << getStaticMeshDepthVariant(draw))) != 0)
		{
			continue;
		}
		const bool masked = draw.mesh.material.alpha_cutoff >= 0.0f;
		const StaticMeshPipelines& pipelines = draw.instance_buffer ? foliage_pipelines : (masked ? masked_pipelines : opaque_pipelines);
		IPipelineState& pipeline = pipelines.getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		if (draw.instance_buffer)
		{
			commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
				DescriptorResource::bufferSRV(draw.instance_buffer) });
		}
		else if (masked)
		{
			commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture) });
		}
		if (draw.instance_buffer || masked)
		{
			commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		}
		drawGeometry(commands, draw.mesh, draw.instance_count, chooseCameraMeshLod(draw, lod_view));
	}
}


#ifndef BOREAL_DEPLOY
void drawStaticMeshIds(ICommandList& commands, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const MeshLodView& lod_view)
{
	IPipelineState* current_pipeline = nullptr;
	uint32_t id = 1;
	for (const StaticMeshDraw& draw : draws)
	{
		const uint32_t draw_id = id++;
		if (draw.actor_index == StaticMeshDraw::kNoActor)
		{
			// Procedural geometry occludes picks through the scene depth buffer.
			continue;
		}
		IPipelineState& pipeline = pipelines.getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture) });
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		commands.setGraphicsRoot32BitConstants(3, 1, &draw_id);
		drawGeometry(commands, draw.mesh, 0, chooseCameraMeshLod(draw, &lod_view));
	}
}
#endif


void drawStaticMeshGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines& foliage_pipelines, const MeshMotionFrame& motion_frame,
	const MeshLodView* lod_view)
{
	IPipelineState* current_pipeline = nullptr;
	for (const StaticMeshDraw& draw : draws)
	{
		IPipelineState& pipeline = (draw.instance_buffer ? foliage_pipelines : pipelines).getPipeline(draw);
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}
		bindTransform(commands, draw, view_projection);
		MotionTransformConstants motion = draw.motion;
		if (!draw.instance_buffer)
		{
			const bool use_previous = draw.transform_frame == motion_frame.frame_index;
			motion.has_history = motion_frame.history_valid && (!use_previous || draw.motion.has_history);
			if (motion.has_history)
			{
				const math::Matrix4x4& previous_world = use_previous ? draw.previous_world : draw.world;
				motion.previous_world_view_projection = motion_frame.previous_view_projection * previous_world;
			}
		}
		commands.setGraphicsRoot32BitConstants(3, sizeof(MotionTransformConstants) / sizeof(uint32_t), &motion);
		const DescriptorResource base_color = DescriptorResource::textureSRV(draw.mesh.base_color_texture);
		const DescriptorResource normal = DescriptorResource::textureSRV(draw.mesh.normal_texture);
		const DescriptorResource material = DescriptorResource::textureSRV(draw.mesh.material_texture);
		const DescriptorResource emissive = DescriptorResource::textureSRV(draw.mesh.emissive_texture);
		const DescriptorResource occlusion = DescriptorResource::textureSRV(draw.mesh.occlusion_texture);
		if (draw.instance_buffer)
		{
			commands.setDescriptorSet(1, { base_color, normal, material, emissive, occlusion, DescriptorResource::bufferSRV(draw.instance_buffer) });
		}
		else
		{
			commands.setDescriptorSet(1, { base_color, normal, material, emissive, occlusion });
		}
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
		drawGeometry(commands, draw.mesh, draw.instance_count, chooseCameraMeshLod(draw, lod_view));
	}
}

bool createGpuMeshInstancePipelines(IPipelineStateManager& pipeline_state_manager, const GraphicsPipelineDesc& depth_desc,
	const GraphicsPipelineDesc& gbuffer_desc, GpuMeshInstancePipelines& pipelines, bool supports_texture_tables)
{
	GpuMeshInstancePipelines result;
	GraphicsPipelineDesc depth = depth_desc;
	depth.shader_state.addDefine(L"BOREAL_GPU_MESH_INSTANCES", L"1");
	depth.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, sizeof(DrawConstants) / sizeof(uint32_t));
	depth.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 2 } });
	GraphicsPipelineDesc indirect_depth = depth;
	indirect_depth.indirect_draw_index_root_parameter = 0;
	indirect_depth.indirect_draw_index_root_offset = offsetof(DrawConstants, first_instance) / sizeof(uint32_t);
	if (!createStaticMeshPipelines(pipeline_state_manager, indirect_depth, result.depth) ||
		!createMaskedDepthPipelines(pipeline_state_manager, depth, result.masked_depth, false, true))
	{
		return false;
	}

	GraphicsPipelineDesc gbuffer = gbuffer_desc;
	gbuffer.shader_state.addDefine(L"BOREAL_GPU_MESH_INSTANCES", L"1");
	gbuffer.resource_layout_state = {};
	gbuffer.resource_layout_state[0] = depth.resource_layout_state[0];
	gbuffer.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 7 } });
	gbuffer.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	if (!createStaticMeshPipelines(pipeline_state_manager, gbuffer, result.gbuffer_depth_write))
	{
		return false;
	}
	gbuffer.output_merger_state.depth_stencil.depth_write = false;
	gbuffer.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	if (!createStaticMeshPipelines(pipeline_state_manager, gbuffer, result.gbuffer))
	{
		return false;
	}
	if (supports_texture_tables)
	{
		gbuffer.shader_state.addDefine(L"BOREAL_GPU_GBUFFER", L"1");
		gbuffer.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 3 } });
		gbuffer.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		gbuffer.indirect_draw_index_root_parameter = indirect_depth.indirect_draw_index_root_parameter;
		gbuffer.indirect_draw_index_root_offset = indirect_depth.indirect_draw_index_root_offset;
		StaticMeshPipelines equal_depth;
		StaticMeshPipelines write_depth;
		if (createStaticMeshPipelines(pipeline_state_manager, gbuffer, equal_depth))
		{
			gbuffer.output_merger_state.depth_stencil = gbuffer_desc.output_merger_state.depth_stencil;
			if (createStaticMeshPipelines(pipeline_state_manager, gbuffer, write_depth))
			{
				result.batched_gbuffer = equal_depth;
				result.batched_gbuffer_depth_write = write_depth;
			}
		}
	}
	pipelines = result;
	return true;
}


void drawGpuMeshInstances(ICommandList& commands, const GpuMeshCullingOutput& output, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const StaticMeshPipelines* masked_depth_pipelines,
	const StaticMeshPipelines* batched_gbuffer_pipelines)
{
	const DescriptorResource transforms = DescriptorResource::bufferSRV(&output.transforms);
	const bool depth_only = masked_depth_pipelines != nullptr;
	const DescriptorResource indices = DescriptorResource::bufferSRV(&output.sorted_opaque_indices);
	const DrawConstants shared_constants{ view_projection, output.motion_frame.previous_view_projection, 0,
		output.motion_frame.frame_index, output.motion_frame.history_valid };
	bool draw_commands_ready = false;
	const auto draw_batch = [&](const GpuMeshDrawRange& range)
	{
		IBuffer& arguments = *output.draw_commands;
		if (!draw_commands_ready)
		{
			// Keep indirect preprocessing ordered after GPU argument writes on the culling command list.
			commands.transitionBuffer(arguments, EResourceState::kIndirectArgument, EResourceState::kCopySrc);
			commands.transitionBuffer(arguments, EResourceState::kCopySrc, EResourceState::kIndirectArgument);
			draw_commands_ready = true;
		}
		commands.drawIndexedGeometryIndirect(arguments, range.draw_count, range.byte_offset);
	};
	uint32_t submitted_depth_variants = 0;
	size_t submitted_depth_draw_count = 0;
	if (depth_only && output.draw_commands)
	{
		for (size_t variant = 0; variant < output.depth_ranges.size(); ++variant)
		{
			const GpuMeshDrawRange& range = output.depth_ranges[variant];
			if (range.draw_count == 0)
			{
				continue;
			}
			commands.setPipelineState(*pipelines.variants[variant]);
			commands.setDescriptorSet(1, { transforms, indices });
			if (commands.hasDescriptorBindingFailure())
			{
				continue;
			}
			commands.setGraphicsRoot32BitConstants(0, sizeof(DrawConstants) / sizeof(uint32_t), &shared_constants);
			draw_batch(range);
			submitted_depth_variants |= 1u << variant;
			submitted_depth_draw_count += range.draw_count;
		}
		if (submitted_depth_draw_count == output.batches.size())
		{
			return;
		}
	}
	IPipelineState* current_pipeline = nullptr;
	const auto gbuffer_ranges = batched_gbuffer_pipelines && output.gbuffer_materials ? output.gbuffer_ranges
		: std::span<const GpuGBufferDrawRange>{};
	size_t range_index = 0;
	for (size_t i = 0; i < output.batches.size(); ++i)
	{
		if (range_index < gbuffer_ranges.size() && gbuffer_ranges[range_index].first_batch == i)
		{
			const GpuGBufferDrawRange& range = gbuffer_ranges[range_index++];
			commands.setPipelineState(*batched_gbuffer_pipelines->variants[range.pipeline_variant]);
			current_pipeline = nullptr;
			commands.setDescriptorSet(1, { transforms, indices, DescriptorResource::bufferSRV(output.gbuffer_materials) });
			commands.setDescriptorSet(2, output.gbuffer_textures);
			if (!commands.hasDescriptorBindingFailure())
			{
				commands.setGraphicsRoot32BitConstants(0, sizeof(DrawConstants) / sizeof(uint32_t), &shared_constants);
				draw_batch(range.commands);
				i += range.commands.draw_count - 1;
				continue;
			}
		}
		const GpuMeshCullingBatch& batch = output.batches[i];
		const RenderMesh& mesh = *batch.mesh;
		const bool masked_depth = depth_only && mesh.material.alpha_cutoff >= 0.0f;
		const size_t variant = batch.getPipelineVariant();
		if (!masked_depth && (submitted_depth_variants & (1u << variant)) != 0)
		{
			continue;
		}
		IPipelineState& pipeline = *(masked_depth ? *masked_depth_pipelines : pipelines).variants[variant];
		if (current_pipeline != &pipeline)
		{
			commands.setPipelineState(pipeline);
			current_pipeline = &pipeline;
		}

		DrawConstants constants = shared_constants;
		constants.first_instance = batch.first_instance;
		commands.setGraphicsRoot32BitConstants(0, sizeof(DrawConstants) / sizeof(uint32_t), &constants);
		const DescriptorResource base_color = DescriptorResource::textureSRV(mesh.base_color_texture);
		if (masked_depth)
		{
			commands.setDescriptorSet(1, { base_color, transforms, indices });
		}
		else if (depth_only)
		{
			commands.setDescriptorSet(1, { transforms, indices });
		}
		else
		{
			commands.setDescriptorSet(1, { base_color, DescriptorResource::textureSRV(mesh.normal_texture),
				DescriptorResource::textureSRV(mesh.material_texture), DescriptorResource::textureSRV(mesh.emissive_texture),
				DescriptorResource::textureSRV(mesh.occlusion_texture), transforms, indices });
		}
		if (!depth_only || masked_depth)
		{
			commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &mesh.material);
		}
		commands.setVertexBuffer(*mesh.vertex_buffer, mesh.vertex_stride);
		commands.setIndexBuffer(*mesh.index_buffer);
		commands.drawIndexedIndirect(output.arguments, i * GpuMeshCullingOutput::kArgumentBytes);
	}
}

void drawTerrainGBuffer(ICommandList& commands, std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection,
	const StaticMeshPipelines& pipelines, const TerrainMeshes& layers)
{
	if (draws.empty())
	{
		return;
	}
	const RenderMesh& cover = layers.cover ? *layers.cover : draws.front().mesh;
	const TerrainCoverConstants constants{ cover.material, layers.cover_uv_scale };
	commands.setPipelineState(pipelines.getPipeline(draws.front()));
	commands.setGraphicsRoot32BitConstants(0, sizeof(view_projection) / sizeof(uint32_t), &view_projection);
	commands.setGraphicsRoot32BitConstants(4, sizeof(constants) / sizeof(uint32_t), &constants);
	for (const StaticMeshDraw& draw : draws)
	{
		const RenderMesh& ground = draw.mesh;
		commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &ground.material);
		commands.setGraphicsRoot32BitConstants(3, sizeof(MotionTransformConstants) / sizeof(uint32_t), &draw.motion);
		commands.setDescriptorSet(1, { DescriptorResource::textureSRV(ground.base_color_texture),
			DescriptorResource::textureSRV(ground.normal_texture), DescriptorResource::textureSRV(ground.material_texture),
			DescriptorResource::textureSRV(ground.emissive_texture), DescriptorResource::textureSRV(ground.occlusion_texture),
			DescriptorResource::textureSRV(cover.base_color_texture), DescriptorResource::textureSRV(cover.normal_texture),
			DescriptorResource::textureSRV(cover.material_texture), DescriptorResource::textureSRV(cover.emissive_texture),
			DescriptorResource::textureSRV(cover.occlusion_texture) });
		drawGeometry(commands, ground);
	}
}


math::Vector3 getViewDepthAxis(const math::Matrix4x4& view)
{
	return { view.at(2, 0), view.at(2, 1), view.at(2, 2) };
}


std::vector<uint32_t> sortTranslucentDraws(std::span<const StaticMeshDraw> draws, const math::Vector3& view_forward)
{
	std::vector<float> depths;
	std::vector<uint32_t> order;
	depths.reserve(draws.size());
	order.reserve(draws.size());
	for (const StaticMeshDraw& draw : draws)
	{
		const math::Vector3& center = draw.mesh.bounds_center;
		const math::Vector4 world_center = draw.world * math::Vector4(center.x, center.y, center.z, 1.0f);
		const float depth = view_forward.dot({ world_center.x, world_center.y, world_center.z });
		order.push_back(static_cast<uint32_t>(depths.size()));
		depths.push_back(depth);
	}
	std::stable_sort(order.begin(), order.end(), [&depths](uint32_t a, uint32_t b) { return depths[a] > depths[b]; });
	return order;
}


void drawStaticMeshForward(ICommandList& commands, const StaticMeshDraw& draw, const math::Matrix4x4& view_projection,
	const ITexture& diffuse_irradiance)
{
	bindTransform(commands, draw, view_projection);
	commands.setDescriptorSet(1, { DescriptorResource::textureSRV(draw.mesh.base_color_texture),
		DescriptorResource::textureSRV(draw.mesh.emissive_texture), DescriptorResource::textureSRV(&diffuse_irradiance),
		DescriptorResource::textureSRV(draw.mesh.occlusion_texture) });
	commands.setGraphicsRoot32BitConstants(2, sizeof(MaterialConstants) / sizeof(uint32_t), &draw.mesh.material);
	drawGeometry(commands, draw.mesh);
}

}  // namespace render
