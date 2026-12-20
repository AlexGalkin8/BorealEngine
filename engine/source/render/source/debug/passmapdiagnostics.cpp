#include "passmapdiagnostics.hpp"

#include "lightingplan.hpp"
#include "passes/deferredlightingpass.hpp"
#include "passes/gi/globalilluminationpass.hpp"
#include "passes/gpumeshcullingpass.hpp"
#include "passes/postprocesspass.hpp"
#include "passes/shadows/pointshadowpass.hpp"

#include <engine/render/interface/buffer.h>
#include <engine/render/interface/texture.h>
#include <engine/scene/scene.h>


namespace render {

bool PassMapFrameInputs::sortedOpaque() const
{
	return gpu_meshes && &gpu_meshes->sorted_opaque_indices != &gpu_meshes->visible_indices;
}


namespace {

using Resource = EPassMapResource;
using Pass = ERenderPass;
using State = ERenderPassStatus;


PostprocessPass::PassMapTextures collectTextures(const PassMapFrameInputs& frame, Resource reflection_color)
{
	const auto& inputs = frame.inputs;
	const auto& paths = frame.paths;
	PostprocessPass::PassMapTextures textures = frame.postprocess.getPassMapTextures();
	const auto add_texture = [&textures](Resource id, const ITexture* texture)
	{
		textures[static_cast<size_t>(id)] = texture;
	};
	add_texture(Resource::kDepth, &inputs.depth);
	add_texture(Resource::kGBufferAlbedo, &inputs.albedo);
	add_texture(Resource::kGBufferNormal, &inputs.world_normal);
	add_texture(Resource::kGBufferMaterial, &inputs.material);
	add_texture(Resource::kGBufferMotion, &inputs.motion_vectors);
	add_texture(Resource::kShadowVisibility, frame.shadow_visibility);
	add_texture(Resource::kPointShadowDepth, frame.point_shadows.maps.front().texture);
	add_texture(Resource::kSsao, frame.ambient_visibility);
	add_texture(Resource::kDiffuseSkyIrradiance, frame.sky_irradiance);
	add_texture(Resource::kSsgiSource, paths.output_ssgi_source ? &frame.lighting.getSsgiSourceLighting() : nullptr);
	add_texture(Resource::kLightingHdr, &frame.lighting_hdr);
	add_texture(Resource::kSsgiIndirect, paths.use_ssgi && !frame.plan.show_ssgi_raw ? &frame.ssgi.getOutput(false) : nullptr);
	add_texture(Resource::kSsgiRaw, paths.use_ssgi ? &frame.ssgi.getOutput(true) : nullptr);
	add_texture(Resource::kSoftwareGiIndirect, frame.software_gi_output);
	add_texture(Resource::kReflectionHits, frame.reflection_hits);
	add_texture(Resource::kSoftwareSpecular, frame.software_specular);
	if (paths.output_reflection_inputs)
	{
		add_texture(Resource::kSpecularIbl, &frame.lighting.getSpecularIbl());
		add_texture(Resource::kSpecularResponse, &frame.lighting.getSpecularResponse());
	}
	add_texture(reflection_color, frame.reflection_output);

	return textures;
}


void recordResources(PassMapResourceInfos& resources, const PassMapFrameInputs& frame, const PostprocessPass::PassMapTextures& textures)
{
	for (size_t index = 0; index < textures.size(); ++index)
	{
		PassMapResourceInfo& info = resources[index];
		info = {};
		if (const ITexture* texture = textures[index])
		{
			const ITexture::Desc& desc = texture->getDesc();
			info.format = desc.format;
			info.width = desc.width;
			info.height = desc.height;
			info.layers = desc.cube ? 6 : desc.depth;
		}
	}
	const auto record_buffer = [&resources](Resource id, const IBuffer* buffer, uint32_t stride, bool indirect_arguments = false)
	{
		if (buffer)
		{
			PassMapResourceInfo& info = resources[static_cast<size_t>(id)];
			info.buffer_bytes = buffer->getDesc().size;
			info.buffer_stride = stride != 0 ? stride : buffer->getDesc().stride;
			info.indirect_arguments = indirect_arguments;
		}
	};
	if (const auto* gpu_meshes = frame.gpu_meshes)
	{
		record_buffer(Resource::kVisibleInstances, &gpu_meshes->visible_indices, 0);
		record_buffer(Resource::kOpaqueDrawIndices, &gpu_meshes->sorted_opaque_indices, 0);
		record_buffer(Resource::kDrawArguments, &gpu_meshes->arguments, GpuMeshCullingOutput::kArgumentBytes, true);
	}
	if (frame.settings.passes.deferred_lighting)
	{
		record_buffer(Resource::kPointLightTiles, frame.lighting.getPointLightTileMasks(), sizeof(uint32_t));
	}
}


void previewTexture(const PassMapFrameInputs& frame, Resource preview_resource, const PostprocessPass::PassMapTextures& textures,
	ITexture& output_target, ERenderOutput output)
{
	const size_t index = static_cast<size_t>(preview_resource);
	if (preview_resource == Resource::kNone || index >= textures.size() || !textures[index])
	{
		return;
	}
	const ITexture& texture = *textures[index];
	using Mode = PostprocessPass::PreviewMode;
	Mode mode = Mode::kHdr;
	math::Vector2 depth_range{ frame.inputs.near_plane, frame.inputs.far_plane };
	if (isDepthTextureFormat(texture.getDesc().format))
	{
		mode = Mode::kDepth;
		if (preview_resource == Resource::kPointShadowDepth)
		{
			const PointShadowMap& shadow = frame.point_shadows.maps.front();
			depth_range = { shadow.near_plane, shadow.light->radius };
		}
	}
	else if (preview_resource == Resource::kAutoExposure)
	{
		mode = Mode::kExposure;
	}
	else if (preview_resource == Resource::kToneMappedColor)
	{
		mode = Mode::kLdr;
	}
	ITexture* depth_write_source = &texture == &frame.inputs.depth ? &frame.inputs.depth : nullptr;
	frame.postprocess.previewResource(texture, output_target, output, mode, depth_range, depth_write_source);
}


void recordStatuses(RenderPassFrameStatus& statuses, const PassMapFrameInputs& frame)
{
	const auto& passes = frame.settings.passes;
	const auto& plan = frame.plan;
	const auto& paths = frame.paths;
	const auto* gpu_meshes = frame.gpu_meshes;
	const auto debug_view = plan.view;
	const bool has_deferred_inputs = passes.gbuffer && passes.deferred_lighting;
	const bool pbr = frame.settings.lighting_model == ELightingModel::kPBR;
	const State deferred_blocker = has_deferred_inputs ? State::kDebugView : State::kNeedsDeferredInputs;

	State mesh_culling_status = State::kScheduled;
	if (!frame.use_gpu_culling)
	{
		mesh_culling_status = frame.gpu_culling_available ? State::kNoConsumers : State::kGpuFallback;
	}
	else if (frame.mesh_instance_count == 0 && !frame.has_translucent_draws)
	{
		mesh_culling_status = State::kNoInstances;
	}
	else if (!gpu_meshes)
	{
		mesh_culling_status = State::kGpuFallback;
	}
	statuses.set(Pass::kGpuMeshCulling, passes.gpu_mesh_culling, mesh_culling_status);

	const State point_sort = passes.deferred_lighting ? frame.lighting.getPointLightSortStatus() : State::kNothingToSort;
	State sorting_status = State::kNothingToSort;
	if (frame.sortedOpaque() || frame.sorted_translucent || point_sort == State::kScheduled)
	{
		sorting_status = State::kScheduled;
	}
	else if (point_sort == State::kGpuFallback || (gpu_meshes && gpu_meshes->depth_sort_requested) ||
		(frame.draw_translucency && gpu_meshes) || (frame.use_gpu_culling && mesh_culling_status == State::kGpuFallback))
	{
		sorting_status = State::kGpuFallback;
	}
	else if (!passes.gpu_mesh_culling && (frame.draw_translucency || ((passes.depth_prepass || passes.gbuffer) && frame.mesh_instance_count > 1)))
	{
		sorting_status = State::kNeedsGpuCulling;
	}
	statuses.set(Pass::kGpuSorting, passes.gpu_sorting, sorting_status);

	statuses.set(Pass::kDepthPrepass, passes.depth_prepass);
	statuses.set(Pass::kGBuffer, passes.gbuffer);
	const State directional_shadow_status = frame.shadow_visibility ? State::kScheduled :
		(debug_view == EDebugRenderView::kShadowMap ? State::kDebugOutput : State::kNoActiveLight);
	statuses.set(Pass::kDirectionalShadows, passes.directional_shadows, directional_shadow_status);
	const State point_shadow_status = frame.use_point_shadows ? frame.point_shadows.status :
		(!has_deferred_inputs || debug_view == EDebugRenderView::kDiffuseIblOnly ? deferred_blocker : State::kShadowStrengthZero);
	statuses.set(Pass::kPointShadows, passes.point_shadows, point_shadow_status);

	const State ao_status = debug_view == EDebugRenderView::kAmbientOcclusion || frame.use_screen_ao ? State::kScheduled : State::kNoConsumers;
	statuses.set(Pass::kSsao, passes.ambient_occlusion, ao_status);
	statuses.ao_method = frame.settings.ambient_occlusion;
	statuses.ao_nrd_active = frame.ao_nrd_active;
	const State light_culling_status = passes.deferred_lighting ? frame.lighting.getPointLightCullingStatus()
		: State::kNeedsDeferredLighting;
	statuses.set(Pass::kPointLightCulling, passes.tiled_point_lights, light_culling_status);
	statuses.set(Pass::kDeferredLighting, passes.deferred_lighting);

	const State ssgi_blocker = paths.use_software_gi ? State::kUsingSoftwareGi : deferred_blocker;
	const State ssgi_status = paths.use_ssgi ? State::kScheduled : ssgi_blocker;
	statuses.set(Pass::kSsgi, passes.global_illumination && passes.screen_space_global_illumination, ssgi_status);
	State software_status = deferred_blocker;
	if (frame.software_gi_output)
	{
		software_status = State::kScheduled;
	}
	else if (plan.use_indirect && !plan.show_ssgi_raw && !frame.isolated_actor)
	{
		software_status = pbr ? State::kPreparationFailed : State::kNeedsPbr;
	}
	statuses.set(Pass::kSoftwareGi, passes.global_illumination && plan.software_requested, software_status);
	using GiMethod = EGlobalIlluminationMethod;
	GiMethod& gi_method = statuses.gi_method;
	gi_method = GiMethod::kNone;
	if (frame.software_gi_output)
	{
		gi_method = frame.hybrid_diffuse_active ? GiMethod::kSsgiWithSoftwareGi :
			GiMethod::kSoftwarePixels;
	}
	else if (paths.use_ssgi)
	{
		gi_method = GiMethod::kSsgi;
	}
	const State gi_blocker = passes.software_gi ? software_status : ssgi_status;
	const bool any_gi_enabled = plan.software_requested || passes.screen_space_global_illumination;
	statuses.set(Pass::kGlobalIllumination, passes.global_illumination && any_gi_enabled,
		gi_method != GiMethod::kNone ? State::kScheduled : gi_blocker);

	const State sky_status = plan.isolate_lighting ? State::kDebugView : (frame.sky_radiance ? State::kScheduled : State::kNoEnvironment);
	statuses.set(Pass::kSky, passes.sky, sky_status);
	State reflection_blocker = deferred_blocker;
	if (has_deferred_inputs && debug_view == EDebugRenderView::kFinal)
	{
		reflection_blocker = pbr ? State::kNeedsSpecularBrdf : State::kNeedsPbr;
	}
	const State ssr_status = frame.reflection_hits ? (plan.show_reflections ? State::kDebugOutput : State::kScheduled) :
		(paths.trace_reflections ? State::kPreparationFailed : reflection_blocker);
	statuses.set(Pass::kSsr, passes.screen_space_reflections || plan.show_reflections, ssr_status);

	State software_specular_status = reflection_blocker;
	if (frame.software_specular)
	{
		software_specular_status = State::kScheduled;
	}
	else if (plan.wants_software_specular)
	{
		software_specular_status = State::kPreparationFailed;
	}
	else if (plan.can_composite_reflections)
	{
		software_specular_status = frame.isolated_actor ? State::kDebugView : State::kNoEnvironment;
	}
	statuses.set(Pass::kSoftwareSpecular, passes.software_specular_reflections, software_specular_status);
	const State composite_status = plan.show_reflection_debug ? State::kDebugOutput :
		(frame.reflection_output ? State::kScheduled : State::kNoReflectionInputs);
	statuses.set(Pass::kReflectionComposite, composite_status);

	const bool debug_composite_bypass = plan.show_reflection_color || plan.show_reflection_debug || plan.isolate_lighting;
	const State translucency_status = debug_composite_bypass ? State::kDebugView :
		(frame.draw_translucency ? State::kScheduled : State::kNoTranslucency);
	statuses.set(Pass::kForwardTranslucency, passes.forward_translucency, translucency_status);

	const RenderPassFrameStatus& postprocess_status = frame.postprocess.getFrameStatus();
	for (size_t index = static_cast<size_t>(Pass::kPostprocess); index < kRenderPassCount; ++index)
	{
		statuses.statuses[index] = postprocess_status.statuses[index];
	}
}


void recordConnections(PassMapFrameGraph& graph, const PassMapFrameInputs& frame, Resource reflection_color)
{
	const auto& passes = frame.settings.passes;
	const auto& plan = frame.plan;
	const auto& paths = frame.paths;
	const auto* gpu_meshes = frame.gpu_meshes;
	const bool sorted_opaque = frame.sortedOpaque();
	graph.reset();
	if (gpu_meshes && (passes.depth_prepass || passes.gbuffer))
	{
		graph.write(Pass::kGpuMeshCulling, { Resource::kVisibleInstances, Resource::kDrawArguments });
		if (sorted_opaque)
		{
			graph.read(Pass::kGpuSorting, { Resource::kVisibleInstances, Resource::kDrawArguments });
		}
		graph.write(sorted_opaque ? Pass::kGpuSorting : Pass::kGpuMeshCulling, { Resource::kOpaqueDrawIndices });
	}
	if (passes.depth_prepass)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kDepthPrepass, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		graph.write(Pass::kDepthPrepass, { Resource::kDepth });
	}
	if (passes.gbuffer)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kGBuffer, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		if (passes.depth_prepass)
		{
			graph.read(Pass::kGBuffer, { Resource::kDepth });
		}
		else
		{
			graph.write(Pass::kGBuffer, { Resource::kDepth });
		}
		graph.write(Pass::kGBuffer, { Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial, Resource::kGBufferMotion });
	}
	if (frame.shadow_visibility)
	{
		graph.read(Pass::kDirectionalShadows, { Resource::kDepth, Resource::kGBufferNormal });
		graph.write(Pass::kDirectionalShadows, { Resource::kShadowVisibility });
	}
	if (frame.point_shadows.maps.front().texture && passes.point_shadow_strength_percent > 0)
	{
		graph.write(Pass::kPointShadows, { Resource::kPointShadowDepth });
	}
	if (frame.ambient_visibility)
	{
		graph.read(Pass::kSsao, { Resource::kDepth, Resource::kGBufferNormal });
		if (frame.ao_nrd_active)
		{
			graph.read(Pass::kSsao, { Resource::kGBufferMotion });
		}
		graph.write(Pass::kSsao, { Resource::kSsao });
	}
	if (passes.deferred_lighting)
	{
		if (frame.lighting.getPointLightTileMasks())
		{
			graph.write(Pass::kPointLightCulling, { Resource::kPointLightTiles });
			graph.read(Pass::kDeferredLighting, { Resource::kPointLightTiles });
		}
		graph.read(Pass::kDeferredLighting, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (frame.shadow_visibility)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kShadowVisibility });
		}
		if (frame.point_shadows.maps.front().texture && passes.point_shadow_strength_percent > 0)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kPointShadowDepth });
		}
		if (frame.use_screen_ao && frame.ambient_visibility)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kSsao });
		}
		if (frame.sky_irradiance)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kDiffuseSkyIrradiance });
			if (paths.use_diffuse_ibl)
			{
				graph.read(Pass::kDeferredLighting, { Resource::kDiffuseSkyIrradiance });
			}
		}
		graph.write(Pass::kDeferredLighting, { Resource::kLightingHdr });
		if (paths.output_reflection_inputs)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kSpecularIbl, Resource::kSpecularResponse });
		}
		if (paths.output_ssgi_source)
		{
			graph.write(Pass::kDeferredLighting, { Resource::kSsgiSource });
		}
	}

	Resource scene_color = Resource::kLightingHdr;
	if (paths.use_ssgi)
	{
		graph.read(Pass::kSsgi, { Resource::kSsgiSource, Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal,
			Resource::kGBufferMaterial });
		if (passes.ssgi_temporal)
		{
			graph.read(Pass::kSsgi, { Resource::kGBufferMotion });
		}
		graph.write(Pass::kSsgi, { Resource::kSsgiRaw, Resource::kSsgiIndirect });
		if (!plan.show_indirect)
		{
			graph.read(Pass::kSsgi, { scene_color });
			graph.write(Pass::kSsgi, { scene_color });
		}
	}
	if (frame.software_gi_output)
	{
		graph.read(Pass::kSoftwareGi, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (frame.hybrid_diffuse_active)
		{
			graph.read(Pass::kSoftwareGi, { Resource::kSsgiSource });
		}
		graph.write(Pass::kSoftwareGi, { Resource::kSoftwareGiIndirect });
		if (!plan.show_indirect)
		{
			graph.read(Pass::kSoftwareGi, { scene_color });
			graph.write(Pass::kSoftwareGi, { scene_color });
		}
	}
	if (passes.sky && !plan.isolate_lighting && frame.sky_radiance)
	{
		graph.read(Pass::kSky, { scene_color, Resource::kDepth });
		graph.write(Pass::kSky, { scene_color });
	}
	if (frame.reflection_hits)
	{
		graph.read(Pass::kSsr, { Resource::kDepth, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		graph.write(Pass::kSsr, { Resource::kReflectionHits });
	}
	if (frame.software_specular)
	{
		graph.read(Pass::kSoftwareSpecular, { Resource::kDepth, Resource::kGBufferAlbedo,
			Resource::kGBufferNormal, Resource::kGBufferMaterial, Resource::kGBufferMotion, Resource::kSpecularResponse });
		if (frame.early_ssr_ready)
		{
			graph.read(Pass::kSoftwareSpecular, { Resource::kReflectionHits, scene_color });
		}
		graph.write(Pass::kSoftwareSpecular, { Resource::kSoftwareSpecular });
	}
	if (frame.reflection_output)
	{
		if (!plan.show_reflection_debug)
		{
			graph.read(Pass::kReflectionComposite, { scene_color });
		}
		if (paths.output_reflection_inputs && !plan.show_software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSpecularIbl });
		}
		if (frame.composite_ssr)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kReflectionHits });
			if (!plan.show_reflection_debug)
			{
				graph.read(Pass::kReflectionComposite, { Resource::kSpecularResponse });
			}
		}
		if (frame.software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSoftwareSpecular });
		}
		scene_color = reflection_color;
		graph.write(Pass::kReflectionComposite, { scene_color });
	}
	if (frame.draw_translucency)
	{
		graph.read(Pass::kForwardTranslucency, { scene_color, Resource::kDepth });
		graph.write(Pass::kForwardTranslucency, { scene_color });
	}
	if (plan.show_indirect && frame.software_gi_output)
	{
		scene_color = Resource::kSoftwareGiIndirect;
	}
	else if (plan.show_indirect)
	{
		scene_color = plan.show_ssgi_raw ? Resource::kSsgiRaw : Resource::kSsgiIndirect;
	}
	else if (plan.show_reflection_color)
	{
		graph.read(Pass::kPostprocess, { Resource::kReflectionHits });
	}
	frame.postprocess.recordPassMapConnections(graph, scene_color, frame.settings.debug_view);
}

}  // namespace


void PassMapDiagnostics::record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ERenderOutput output)
{
	const Resource reflection_color = frame.plan.show_reflection_sources ? Resource::kReflectionSources :
		(frame.plan.show_software_specular ? Resource::kSoftwareSpecularContribution : Resource::kOpaqueColor);
	const auto textures = collectTextures(frame, reflection_color);
	recordResources(resources, frame, textures);
	previewTexture(frame, preview, textures, output_target, output);
	recordStatuses(statuses, frame);
	recordConnections(graph, frame, reflection_color);
}

}  // namespace render
