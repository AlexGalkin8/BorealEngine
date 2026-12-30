#include "passmapdiagnostics.hpp"

#include "passes/lighting/lighting.hpp"
#include "passes/lighting/ambientocclusion/ambientocclusion.hpp"
#include "passes/lighting/diffuse/indirectdiffuse.hpp"
#include "passes/lighting/direct/directlighting.hpp"
#include "passes/lighting/shadows/shadows.hpp"
#include "passes/lighting/direct/deferredlightingpass.hpp"
#include "framecontext.hpp"
#include "rendergraph/framegraph.hpp"
#include "passes/geometry/geometry.hpp"
#include "passes/postprocess/postprocessinputs.hpp"

#include <engine/render/interface/buffer.h>
#include <engine/render/interface/texture.h>
#include <engine/scene/scene.h>
#include <engine/render/interface/renderdevice.h>
#include <algorithm>
#include <cstring>
#include <utility>


namespace render {

bool PassMapFrameInputs::sortedOpaque() const
{
	const auto* gpu_meshes = geometry.gpuMeshes();
	return gpu_meshes && &gpu_meshes->sorted_opaque_indices != &gpu_meshes->visible_indices;
}


namespace {

using Resource = EPassMapResource;
using Pass = ERenderPass;
using State = ERenderPassStatus;
using PassMapTextures = std::array<const ITexture*, kPassMapResourceCount>;


PassMapTextures collectTargets(const FrameContext& frame, const LightingResult& lighting)
{
	const auto& gbuffer = frame.resources.getGBuffer();
	const auto& paths = lighting.paths;
	const auto& debug = lighting.debug;
	PassMapTextures textures{};
	const auto add_texture = [&textures](Resource id, const ITexture* texture)
	{
		textures[static_cast<size_t>(id)] = texture;
	};
	add_texture(Resource::kPostprocessInput, &lighting.postprocess_color);
	add_texture(Resource::kDepth, &gbuffer.depth);
	add_texture(Resource::kGBufferAlbedo, &gbuffer.base_color);
	add_texture(Resource::kGBufferNormal, &gbuffer.normal);
	add_texture(Resource::kGBufferMaterial, &gbuffer.material);
	add_texture(Resource::kGBufferMotion, &gbuffer.motion);
	add_texture(Resource::kGBufferGeometricNormal, &gbuffer.geometric_normal);
	add_texture(Resource::kGBufferEmissive, &gbuffer.emissive);
	add_texture(Resource::kGBufferSpecular, &gbuffer.specular);
	add_texture(Resource::kShadowVisibility, lighting.shadows.visibility());
	add_texture(Resource::kPointShadowDepth, lighting.shadows.points.maps.front().texture);
	add_texture(Resource::kSsao, lighting.ao.visibility);
	add_texture(Resource::kDiffuseSkyIrradiance, debug.sky_irradiance);
	add_texture(Resource::kSsgiSource, debug.deferred.getSsgiSourceLighting());
	add_texture(Resource::kLightingHdr, &debug.lighting_hdr);
	add_texture(Resource::kSsgiIndirect, paths.use_ssgi && !lighting.plan.show_ssgi_raw ? &debug.indirect_diffuse.screenOutput(false) : nullptr);
	add_texture(Resource::kSsgiRaw, paths.use_ssgi ? &debug.indirect_diffuse.screenOutput(true) : nullptr);
	add_texture(Resource::kSoftwareGiIndirect, debug.software_gi_output);
	add_texture(Resource::kReflectionHits, debug.reflection_hits);
	add_texture(Resource::kSoftwareSpecular, debug.software_specular);
	add_texture(Resource::kSpecularIbl, debug.deferred.getSpecularIbl());
	add_texture(Resource::kSpecularResponse, debug.deferred.getSpecularResponse());

	return textures;
}


void recordResources(PassMapResourceInfos& resources, const PassMapFrameInputs& frame, const PassMapTextures& textures)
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
	if (const auto* gpu_meshes = frame.geometry.gpuMeshes())
	{
		record_buffer(Resource::kVisibleInstances, &gpu_meshes->visible_indices, 0);
		record_buffer(Resource::kOpaqueDrawIndices, &gpu_meshes->sorted_opaque_indices, 0);
		record_buffer(Resource::kDrawArguments, &gpu_meshes->arguments, GpuMeshCullingOutput::kArgumentBytes, true);
	}
	if (frame.lighting.plan.draw_deferred)
	{
		record_buffer(Resource::kPointLightTiles, frame.lighting.debug.direct_lighting.getPointLightTileMasks(), sizeof(uint32_t));
	}
}


void previewTexture(const PassResourcePreview& preview, const PassMapFrameInputs& frame, Resource preview_resource,
	const PassMapTextures& textures, ITexture& output_target, ICommandList* commands)
{
	const size_t index = static_cast<size_t>(preview_resource);
	if (!commands || preview_resource == Resource::kNone || index >= textures.size() || !textures[index])
	{
		return;
	}
	const ITexture& texture = *textures[index];
	using Mode = PassResourcePreview::Mode;
	Mode mode = PassMapDiagnostics::previewMode(preview_resource);
	math::Vector2 depth_range{ frame.context.view.camera.getNearPlane(), frame.context.view.camera.getFarPlane() };
	if (isDepthTextureFormat(texture.getDesc().format))
	{
		mode = Mode::kDepth;
		if (preview_resource == Resource::kPointShadowDepth)
		{
			const PointShadowMap& shadow = frame.lighting.shadows.points.maps.front();
			depth_range = { shadow.near_plane, frame.context.prepared.lights.points[shadow.light_index].radius };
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
	preview.draw(*commands, texture, output_target, mode, depth_range, textures[static_cast<size_t>(Resource::kGBufferAlbedo)]);
}


void recordPostprocessStatuses(RenderPassFrameStatus& statuses, const RenderPassSettings& passes, const PostprocessResult& result)
{
	const auto& settings = passes.postprocess;
	const bool use_taa = result.temporal_color != nullptr;
	const bool debug_output = result.view != EDebugRenderView::kFinal;
	const bool taa_output = use_taa && settings.anti_aliasing.taa_debug_view != ETaaDebugView::kOff;
	State blocker = State::kScheduled;
	if (!settings.enabled)
	{
		blocker = State::kNeedsPostprocess;
	}
	else if (debug_output)
	{
		blocker = State::kDebugView;
	}
	else if (taa_output)
	{
		blocker = State::kTaaDebugView;
	}

	statuses.set(Pass::kPostprocess, settings.enabled, debug_output ? State::kDebugView : State::kScheduled);
	State taa_status = blocker;
	if (use_taa)
	{
		taa_status = State::kScheduled;
	}
	else if (blocker == State::kScheduled)
	{
		taa_status = settings.anti_aliasing.fxaa ? State::kUsingFxaa :
			(passes.geometry.gbuffer ? State::kPreparationFailed : State::kNeedsGBuffer);
	}
	statuses.set(Pass::kTaa, settings.anti_aliasing.taa, taa_status);

	State exposure_status = blocker;
	if (result.exposure.debug_lighting || (blocker == State::kScheduled && settings.tone_mapping.enabled))
	{
		exposure_status = result.exposure.adapted ? State::kScheduled : State::kManualExposure;
	}
	else if (blocker == State::kScheduled)
	{
		exposure_status = State::kNeedsToneMapping;
	}
	statuses.set(Pass::kExposure, settings.exposure.enabled, exposure_status);

	statuses.set(Pass::kToneMapping, settings.tone_mapping.enabled, blocker);
	if (blocker == State::kScheduled && !settings.tone_mapping.enabled) blocker = State::kNeedsToneMapping;
	const State fxaa_status = blocker == State::kScheduled && !result.fxaa_applied ? State::kPreparationFailed : blocker;
	statuses.set(Pass::kFxaa, settings.anti_aliasing.fxaa || result.fxaa_applied, fxaa_status);
}


void recordStatuses(RenderPassFrameStatus& statuses, const PassMapFrameInputs& frame)
{
	const auto& passes = frame.context.settings.passes;
	const auto& plan = frame.lighting.plan;
	const auto& paths = frame.lighting.paths;
	const auto& debug = frame.lighting.debug;
	const auto* gpu_meshes = frame.geometry.gpuMeshes();
	const auto& prepared = frame.context.prepared;
	const auto debug_view = plan.view;
	const bool has_deferred_inputs = passes.geometry.gbuffer && passes.direct.enabled;
	const bool pbr = frame.context.settings.lighting_model == ELightingModel::kPBR;
	const State deferred_blocker = has_deferred_inputs ? State::kDebugView : State::kNeedsDeferredInputs;

	State mesh_culling_status = State::kScheduled;
	if (!frame.geometry.use_gpu_culling)
	{
		mesh_culling_status = frame.gpu_culling_available ? State::kNoConsumers : State::kGpuFallback;
	}
	else if (prepared.opaque_mesh_count == 0 && prepared.draws.translucent.empty())
	{
		mesh_culling_status = State::kNoInstances;
	}
	else if (!gpu_meshes)
	{
		mesh_culling_status = State::kGpuFallback;
	}
	statuses.set(Pass::kGpuMeshCulling, passes.geometry.gpu_mesh_culling, mesh_culling_status);

	const State point_sort = plan.draw_deferred ? debug.direct_lighting.getPointLightSortStatus() : State::kNothingToSort;
	State sorting_status = State::kNothingToSort;
	if (frame.sortedOpaque() || frame.sorted_translucent || point_sort == State::kScheduled)
	{
		sorting_status = State::kScheduled;
	}
	else if (point_sort == State::kGpuFallback || (gpu_meshes && gpu_meshes->depth_sort_requested) ||
		(frame.lighting.draw_translucency && gpu_meshes) || (frame.geometry.use_gpu_culling && mesh_culling_status == State::kGpuFallback))
	{
		sorting_status = State::kGpuFallback;
	}
	else if (!passes.geometry.gpu_mesh_culling &&
		(frame.lighting.draw_translucency || ((passes.geometry.depth_prepass || passes.geometry.gbuffer) && prepared.opaque_mesh_count > 1)))
	{
		sorting_status = State::kNeedsGpuCulling;
	}
	statuses.set(Pass::kGpuSorting, passes.geometry.gpu_sorting, sorting_status);

	statuses.set(Pass::kDepthPrepass, passes.geometry.depth_prepass);
	statuses.set(Pass::kGBuffer, passes.geometry.gbuffer);
	const State directional_shadow_status = !plan.allow_direct_shadows ? State::kDebugView :
		frame.lighting.shadows.visibility() ? State::kScheduled :
		frame.lighting.shadows.preview ? State::kDebugOutput : State::kNoActiveLight;
	statuses.set(Pass::kDirectionalShadows, passes.shadows.directional, directional_shadow_status);
	const State point_shadow_status = !plan.allow_direct_shadows ? State::kDebugView :
		frame.lighting.shadows.use_point_shadows ? frame.lighting.shadows.points.status :
		!has_deferred_inputs ? deferred_blocker : State::kShadowStrengthZero;
	statuses.set(Pass::kPointShadows, passes.shadows.point, point_shadow_status);

	const State ao_status = frame.lighting.ao.visibility ? (plan.preview_ao ? State::kDebugOutput : State::kScheduled) :
		!passes.geometry.gbuffer ? State::kNeedsGBuffer :
		debug.sky_irradiance && paths.use_diffuse_ibl ? State::kUsingTracedSky : State::kNoConsumers;
	statuses.set(Pass::kSsao, passes.ambient_occlusion.enabled, ao_status);
	statuses.ao_method = frame.context.settings.ambient_occlusion;
	statuses.ao_nrd_active = frame.lighting.ao.nrd_active;
	const State light_culling_status = plan.draw_deferred ? debug.direct_lighting.getPointLightCullingStatus() :
		(plan.show_gi_sky ? State::kDebugView : State::kNeedsDeferredLighting);
	statuses.set(Pass::kPointLightCulling, passes.direct.tiled_point_lights, light_culling_status);
	statuses.set(Pass::kDeferredLighting, passes.direct.enabled, plan.draw_deferred ? State::kScheduled : State::kDebugView);

	const State ssgi_blocker = paths.use_software_gi ? State::kUsingSoftwareGi : deferred_blocker;
	const State ssgi_status = paths.use_ssgi ? State::kScheduled : ssgi_blocker;
	statuses.set(Pass::kSsgi, passes.indirect_diffuse.enabled && passes.indirect_diffuse.ssgi, ssgi_status);
	State software_status = deferred_blocker;
	if (debug.software_gi_output)
	{
		software_status = State::kScheduled;
	}
	else if (plan.use_indirect && !plan.show_ssgi_raw && !prepared.isolated)
	{
		software_status = pbr ? State::kPreparationFailed : State::kNeedsPbr;
	}
	statuses.set(Pass::kSoftwareGi, passes.indirect_diffuse.enabled && plan.software_requested, software_status);
	using GiMethod = EGlobalIlluminationMethod;
	GiMethod& gi_method = statuses.gi_method;
	gi_method = GiMethod::kNone;
	if (debug.software_gi_output)
	{
		gi_method = debug.hybrid_diffuse_active ? GiMethod::kSsgiWithSoftwareGi :
			GiMethod::kSoftwarePixels;
	}
	else if (paths.use_ssgi)
	{
		gi_method = GiMethod::kSsgi;
	}
	const State gi_blocker = passes.indirect_diffuse.software_gi ? software_status : ssgi_status;
	const bool any_gi_enabled = plan.software_requested || passes.indirect_diffuse.ssgi;
	statuses.set(Pass::kGlobalIllumination, passes.indirect_diffuse.enabled && any_gi_enabled,
		gi_method != GiMethod::kNone ? State::kScheduled : gi_blocker);

	const State sky_status = plan.isolate_lighting ? State::kDebugView : (debug.sky_radiance ? State::kScheduled : State::kNoEnvironment);
	statuses.set(Pass::kSky, passes.geometry.sky, sky_status);
	State reflection_blocker = deferred_blocker;
	if (has_deferred_inputs && debug_view == EDebugRenderView::kFinal)
	{
		reflection_blocker = pbr ? State::kNeedsSpecularBrdf : State::kNeedsPbr;
	}
	const State ssr_status = debug.reflection_hits ? (plan.show_reflections ? State::kDebugOutput : State::kScheduled) :
		(paths.trace_reflections ? State::kPreparationFailed : reflection_blocker);
	statuses.set(Pass::kSsr, passes.indirect_specular.ssr || plan.show_reflections, ssr_status);

	State software_specular_status = reflection_blocker;
	if (debug.software_specular)
	{
		software_specular_status = State::kScheduled;
	}
	else if (plan.wants_software_specular)
	{
		software_specular_status = State::kPreparationFailed;
	}
	else if (plan.can_composite_reflections)
	{
		software_specular_status = prepared.isolated ? State::kDebugView : State::kNoEnvironment;
	}
	statuses.set(Pass::kSoftwareSpecular, passes.indirect_specular.software_specular, software_specular_status);
	statuses.ray_pairing = debug.ray_pairing;
	// A standalone SSR debug view can produce hits without compositing reflections.
	statuses.reflection_method = getReflectionMethod(debug.composite_ssr, debug.software_specular != nullptr, debug.early_ssr);
	const State composite_status = plan.show_reflection_debug ? State::kDebugOutput :
		(debug.reflection_composite ? State::kScheduled : State::kNoReflectionInputs);
	statuses.set(Pass::kReflectionComposite, composite_status);

	const bool debug_composite_bypass = plan.show_reflection_color || plan.show_reflection_debug || plan.isolate_lighting;
	const State translucency_status = debug_composite_bypass ? State::kDebugView :
		(frame.lighting.draw_translucency ? State::kScheduled : State::kNoTranslucency);
	statuses.set(Pass::kForwardTranslucency, passes.geometry.forward_translucency, translucency_status);

	recordPostprocessStatuses(statuses, passes, frame.postprocess);
}


void recordPostprocessConnections(PassMapFrameGraph& graph, const RenderPassFrameStatus& statuses, Resource hdr_input, EDebugRenderView debug_view)
{
	using View = EDebugRenderView;
	const auto scheduled = [&statuses](Pass pass) { return statuses.get(pass) == ERenderPassStatus::kScheduled; };
	if (debug_view != View::kFinal)
	{
		switch (debug_view)
		{
		case View::kAlbedo: hdr_input = Resource::kGBufferAlbedo; break;
		case View::kDepth: hdr_input = Resource::kDepth; break;
		case View::kGeometricNormal: hdr_input = Resource::kGBufferGeometricNormal; break;
		case View::kEmissive:
		case View::kMaterialOcclusion: hdr_input = Resource::kGBufferEmissive; break;
		case View::kMaterialSpecular: hdr_input = Resource::kGBufferSpecular; break;
		case View::kDiffuseSkyRaw:
		case View::kDiffuseSkyHdr: hdr_input = Resource::kDiffuseSkyIrradiance; break;
		case View::kFilteredRoughness:
		case View::kWorldNormal: hdr_input = Resource::kGBufferNormal; break;
		case View::kRoughness:
		case View::kMetallic: hdr_input = Resource::kGBufferMaterial; break;
		case View::kAmbientOcclusion: hdr_input = Resource::kSsao; break;
		case View::kShadowVisibility: hdr_input = Resource::kShadowVisibility; break;
		case View::kMotionVectors: hdr_input = Resource::kGBufferMotion; break;
		case View::kScreenSpaceReflectionHits: hdr_input = Resource::kReflectionHits; break;
		default: break;
		}
		graph.read(Pass::kPostprocess, { hdr_input });
		return;
	}

	if (scheduled(Pass::kTaa))
	{
		graph.read(Pass::kTaa, { hdr_input, Resource::kDepth, Resource::kGBufferMotion });
		graph.write(Pass::kTaa, { Resource::kTemporalColor });
		hdr_input = Resource::kTemporalColor;
	}
	if (scheduled(Pass::kExposure))
	{
		graph.read(Pass::kExposure, { hdr_input });
		graph.write(Pass::kExposure, { Resource::kAutoExposure });
	}
	if (scheduled(Pass::kToneMapping))
	{
		graph.read(Pass::kToneMapping, { hdr_input });
		if (scheduled(Pass::kExposure))
		{
			graph.read(Pass::kToneMapping, { Resource::kAutoExposure });
		}
		graph.write(Pass::kToneMapping, { Resource::kToneMappedColor });
		if (scheduled(Pass::kFxaa))
		{
			graph.read(Pass::kFxaa, { Resource::kToneMappedColor });
		}
	}
	else if (!scheduled(Pass::kTaa))
	{
		graph.read(Pass::kPostprocess, { hdr_input });
	}
}


void recordConnections(PassMapFrameGraph& graph, const RenderPassFrameStatus& statuses, const PassMapFrameInputs& frame,
	Resource reflection_color)
{
	const auto& passes = frame.context.settings.passes;
	const auto& plan = frame.lighting.plan;
	const auto& paths = frame.lighting.paths;
	const auto& debug = frame.lighting.debug;
	const auto* gpu_meshes = frame.geometry.gpuMeshes();
	const bool sorted_opaque = frame.sortedOpaque();
	graph.reset();
	if (gpu_meshes && (passes.geometry.depth_prepass || passes.geometry.gbuffer))
	{
		graph.write(Pass::kGpuMeshCulling, { Resource::kVisibleInstances, Resource::kDrawArguments });
		if (sorted_opaque)
		{
			graph.read(Pass::kGpuSorting, { Resource::kVisibleInstances, Resource::kDrawArguments });
		}
		graph.write(sorted_opaque ? Pass::kGpuSorting : Pass::kGpuMeshCulling, { Resource::kOpaqueDrawIndices });
	}
	if (passes.geometry.depth_prepass)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kDepthPrepass, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		graph.write(Pass::kDepthPrepass, { Resource::kDepth });
	}
	if (passes.geometry.gbuffer)
	{
		if (gpu_meshes)
		{
			graph.read(Pass::kGBuffer, { Resource::kOpaqueDrawIndices, Resource::kDrawArguments });
		}
		if (passes.geometry.depth_prepass)
		{
			graph.read(Pass::kGBuffer, { Resource::kDepth });
		}
		else
		{
			graph.write(Pass::kGBuffer, { Resource::kDepth });
		}
		graph.write(Pass::kGBuffer, { Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial,
			Resource::kGBufferMotion, Resource::kGBufferGeometricNormal, Resource::kGBufferEmissive, Resource::kGBufferSpecular });
	}
	if (frame.lighting.shadows.visibility())
	{
		graph.read(Pass::kDirectionalShadows, { Resource::kDepth, Resource::kGBufferNormal });
		graph.write(Pass::kDirectionalShadows, { Resource::kShadowVisibility });
	}
	if (frame.lighting.shadows.points.maps.front().texture && passes.shadows.point_strength_percent > 0)
	{
		graph.write(Pass::kPointShadows, { Resource::kPointShadowDepth });
	}
	if (frame.lighting.ao.visibility)
	{
		graph.read(Pass::kSsao, { Resource::kDepth, Resource::kGBufferNormal });
		if (frame.lighting.ao.nrd_active)
		{
			graph.read(Pass::kSsao, { Resource::kGBufferMotion });
		}
		graph.write(Pass::kSsao, { Resource::kSsao });
	}
	if (passes.direct.enabled)
	{
		if (debug.direct_lighting.getPointLightTileMasks())
		{
			graph.write(Pass::kPointLightCulling, { Resource::kPointLightTiles });
			graph.read(Pass::kDeferredLighting, { Resource::kPointLightTiles });
		}
		graph.read(Pass::kDeferredLighting, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (frame.lighting.shadows.visibility())
		{
			graph.read(Pass::kDeferredLighting, { Resource::kShadowVisibility });
		}
		if (frame.lighting.shadows.points.maps.front().texture && passes.shadows.point_strength_percent > 0)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kPointShadowDepth });
		}
		if (frame.lighting.ao.used_for_lighting)
		{
			graph.read(Pass::kDeferredLighting, { Resource::kSsao });
		}
		if (debug.sky_irradiance)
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
		if (passes.indirect_diffuse.ssgi_temporal)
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
	if (debug.software_gi_output)
	{
		graph.read(Pass::kSoftwareGi, { Resource::kDepth, Resource::kGBufferAlbedo, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		if (debug.hybrid_diffuse_active)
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
	if (passes.geometry.sky && !plan.isolate_lighting && debug.sky_radiance)
	{
		graph.read(Pass::kSky, { scene_color, Resource::kDepth });
		graph.write(Pass::kSky, { scene_color });
	}
	if (debug.reflection_hits)
	{
		graph.read(Pass::kSsr, { Resource::kDepth, Resource::kGBufferNormal, Resource::kGBufferMaterial });
		graph.write(Pass::kSsr, { Resource::kReflectionHits });
	}
	if (debug.software_specular)
	{
		graph.read(Pass::kSoftwareSpecular, { Resource::kDepth, Resource::kGBufferAlbedo,
			Resource::kGBufferNormal, Resource::kGBufferMaterial, Resource::kGBufferMotion, Resource::kSpecularResponse });
		if (debug.early_ssr)
		{
			graph.read(Pass::kSoftwareSpecular, { Resource::kReflectionHits, scene_color });
		}
		graph.write(Pass::kSoftwareSpecular, { Resource::kSoftwareSpecular });
	}
	if (debug.reflection_composite)
	{
		if (!plan.show_reflection_debug)
		{
			graph.read(Pass::kReflectionComposite, { scene_color });
		}
		if (paths.output_reflection_inputs && !plan.show_software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSpecularIbl });
		}
		if (debug.composite_ssr)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kReflectionHits });
			if (!plan.show_reflection_debug)
			{
				graph.read(Pass::kReflectionComposite, { Resource::kSpecularResponse });
			}
		}
		if (debug.software_specular)
		{
			graph.read(Pass::kReflectionComposite, { Resource::kSoftwareSpecular });
		}
		scene_color = reflection_color;
		graph.write(Pass::kReflectionComposite, { scene_color });
	}
	if (frame.lighting.draw_translucency)
	{
		graph.read(Pass::kForwardTranslucency, { scene_color, Resource::kDepth });
		graph.write(Pass::kForwardTranslucency, { scene_color });
	}
	if (plan.show_indirect && debug.software_gi_output)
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
	recordPostprocessConnections(graph, statuses, scene_color, frame.context.settings.debug_view);
}

}  // namespace


bool PassMapDiagnostics::initialize(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	preview_ = PassResourcePreview::create(device, pipelines);
	return preview_ != nullptr;
}


PassResourcePreview::Mode PassMapDiagnostics::previewMode(EPassMapResource resource)
{
	using Mode = PassResourcePreview::Mode;
	switch (resource)
	{
	case Resource::kDepth: return Mode::kDepth;
	case Resource::kSsao:
	case Resource::kShadowVisibility: return Mode::kVisibility;
	case Resource::kGBufferNormal: return Mode::kWorldNormal;
	case Resource::kGBufferGeometricNormal: return Mode::kEncodedNormal;
	case Resource::kGBufferMotion: return Mode::kMotion;
	case Resource::kGBufferAlbedo: return Mode::kAlbedo;
	case Resource::kGBufferMaterial: return Mode::kLdr;
	default: return Mode::kHdr;
	}
}


// Extend only the selected intermediate beyond its ordinary last consumer.
// The regular frame dependencies already cover G-buffer, HDR and lighting outputs.
void PassMapDiagnostics::readPreview(RenderGraphBuilder& builder, FrameGraph& targets, const PostprocessResult& postprocess,
	EPassMapResource preview)
{
	const auto read = [&](const std::optional<GraphTextureHandle>& input)
	{
		if (input) builder.read(*input);
	};
	switch (preview)
	{
	case Resource::kSpecularIbl: read(targets.reflection_ibl); break;
	case Resource::kSpecularResponse: read(targets.reflection_response); break;
	case Resource::kSsgiSource: read(targets.ssgi_source); break;
	case Resource::kToneMappedColor: read(targets.fxaa_input); break;
	case Resource::kPointShadowDepth:
		if (!targets.point_shadows.empty()) builder.read(targets.point_shadows.front());
		break;
	case Resource::kTemporalColor:
		if (postprocess.temporal_color) targets.graph.read(builder, "TAA color", *postprocess.temporal_color);
		break;
	case Resource::kAutoExposure:
		if (postprocess.exposure.adapted) targets.graph.read(builder, "Adapted exposure", *postprocess.exposure.adapted);
		break;
	default: break;
	}
}


bool PassMapDiagnostics::addTargetPreviews(FrameGraph& targets, GpuResourceManager& manager, const FrameContext& frame,
	const std::optional<LightingResult>& lighting, std::vector<IRenderer::TargetPreview>& previews)
{
	RenderGraph& graph = targets.graph;
	struct PreviewDraw
	{
		GraphTextureHandle source;
		GraphTextureHandle target;
		Resource id;
		const char* label;
	};
	std::vector<PreviewDraw> draws;
	draws.reserve(19);
	const auto add = [&](Resource id, const char* label, std::optional<GraphTextureHandle> source)
	{
		if (!source) return;
		UniqueTexture& image = target_images_[static_cast<size_t>(id)];
		if (!image) image = manager.createUniqueTexture({ 192, 108, 1, 1, kBackBufferFormat, true });
		if (!image) return;
		const GraphTextureHandle target = graph.importTexture(std::string("Preview ") + label, *image);
		draws.push_back({ *source, target, id, label });
	};
	add(Resource::kLightingHdr, "Lighting HDR", targets.hdr);
	add(Resource::kDiffuseSkyIrradiance, "Diffuse Sky HDR", targets.indirect_outputs[0]);
	add(Resource::kSoftwareGiIndirect, "Software GI", targets.indirect_outputs[2]);
	add(Resource::kSsgiRaw, "SSGI Raw", targets.indirect_outputs[1]);
	add(Resource::kSsgiSource, "SSGI Source", targets.ssgi_source);
	add(Resource::kSsao, "Ambient Occlusion", targets.ambient_occlusion);
	add(Resource::kShadowVisibility, "Shadow Visibility", targets.shadow_visibility);
	add(Resource::kSoftwareSpecular, "Software Specular", targets.indirect_outputs[3]);
	add(Resource::kReflectionHits, "SSR Hits", targets.reflection_hits);
	add(Resource::kSpecularIbl, "Specular IBL", targets.reflection_ibl);
	add(Resource::kSpecularResponse, "Specular Response", targets.reflection_response);
	add(Resource::kDepth, "Depth", targets.depth);
	add(Resource::kGBufferAlbedo, "Base Color", targets.colors[0]);
	add(Resource::kGBufferNormal, "World Normal", targets.colors[1]);
	add(Resource::kGBufferMaterial, "Material", targets.colors[2]);
	add(Resource::kGBufferMotion, "Motion", targets.colors[3]);
	add(Resource::kGBufferGeometricNormal, "Geometric Normal", targets.colors[4]);
	add(Resource::kGBufferEmissive, "Emissive", targets.colors[5]);
	add(Resource::kGBufferSpecular, "Specular", targets.colors[6]);

	if (draws.empty()) return true;
	return graph.addPass("Render target previews", [&](RenderGraphBuilder& builder)
	{
		builder.read(targets.scene_color);
		for (const PreviewDraw& draw : draws)
		{
			builder.read(draw.source, EResourceState::kShaderResource);
			builder.write(draw.target, EResourceState::kRenderTarget);
			builder.finish(draw.target, EResourceState::kShaderResource);
		}
		builder.setSideEffect();
	}, [this, draws, &frame, &lighting, &previews](RenderGraphContext& context)
	{
		// Conditional passes can reserve a transient without ever writing it.
		const PassMapTextures textures = collectTargets(frame, *lighting);
		const auto& camera = frame.view.camera;
		for (const PreviewDraw& draw : draws)
		{
			const ITexture* source = textures[static_cast<size_t>(draw.id)];
			if (!source || source != context.tryGetTexture(draw.source)) continue;
			ITexture& target = context.getTexture(draw.target);
			preview_->draw(context.commands, *source, target, previewMode(draw.id),
				{ camera.getNearPlane(), camera.getFarPlane() }, textures[static_cast<size_t>(Resource::kGBufferAlbedo)]);
			previews.push_back({ draw.id, draw.label, source->getName(), &target });
		}
	});
}


void PassMapDiagnostics::releaseTargetPreviews(GpuResourceManager& manager)
{
	DeferredReleaseQueue& releases = manager.deferredReleases();
	const FenceValue last_use = releases.lastSubmission();
	for (UniqueTexture& image : target_images_)
	{
		if (image) releases.retire(std::move(image), last_use);
	}
}


void PixelInspector::collect(IRenderDevice& device, std::optional<IRenderer::PixelSample>& result)
{
	if (!fence || !device.isDirectQueueComplete(fence)) return;
	fence = 0;
	const bool output = pending.resource == EPassMapResource::kNone;
	auto& buffer = output ? display : raw;
	const auto mapping = buffer->map();
	if (!mapping.data) return;
	if (output)
	{
		for (size_t i = 0; i < 4; ++i) pending.rgba[i] = static_cast<float>(mapping.data[i]) / 255.f;
	}
	else std::memcpy(pending.rgba, mapping.data, sizeof(pending.rgba));
	buffer->unmap();
	result = pending;
}


void PixelInspector::sample(const PassResourcePreview& preview, ICommandList& commands, const ITexture& source, const ITexture& output)
{
	// Match the preview shader's aspect fit and the 3x2 layout of cube faces.
	const bool cube = source.getDesc().cube;
	pending.width = source.getWidth();
	pending.height = source.getHeight();
	const float aspect = float(pending.width) / pending.height * (cube ? 1.5f : 1.f);
	const float display_aspect = float(output.getWidth()) / output.getHeight();
	const float u = (cursor.x - 0.5f) / (std::min)(aspect / display_aspect, 1.f) + 0.5f;
	const float v = (cursor.y - 0.5f) / (std::min)(display_aspect / aspect, 1.f) + 0.5f;
	if (u < 0 || v < 0 || u >= 1 || v >= 1)
	{
		pending.width = 0;
		return;
	}
	const uint32_t width = pending.width * (cube ? 3 : 1);
	const uint32_t height = pending.height * (cube ? 2 : 1);
	const auto x = static_cast<uint32_t>(u * width);
	const auto y = static_cast<uint32_t>(v * height);
	pending.x = x % pending.width;
	pending.y = y % pending.height;
	if (cube) pending.face = static_cast<int>(3 * (y / pending.height) + x / pending.width);
	preview.draw(commands, source, *texel, PassResourcePreview::Mode::kPixel, { (x + 0.5f) / width, (y + 0.5f) / height });
}


void PassMapDiagnostics::record(const PassMapFrameInputs& frame, EPassMapResource preview, ITexture& output_target, ICommandList* commands)
{
	const Resource reflection_color = frame.lighting.plan.show_reflection_sources ? Resource::kReflectionSources :
		(frame.lighting.plan.show_software_specular ? Resource::kSoftwareSpecularContribution : Resource::kOpaqueColor);
	PassMapTextures textures = collectTargets(frame.context, frame.lighting);
	textures[static_cast<size_t>(reflection_color)] = frame.lighting.debug.reflection_composite;
	textures[static_cast<size_t>(Resource::kTemporalColor)] = frame.postprocess.temporal_color;
	textures[static_cast<size_t>(Resource::kAutoExposure)] = frame.postprocess.exposure.adapted;
	textures[static_cast<size_t>(Resource::kToneMappedColor)] = frame.postprocess.tone_mapped_color;
	recordResources(resources, frame, textures);
	previewTexture(*preview_, frame, preview, textures, output_target, commands);
	const size_t index = static_cast<size_t>(preview);
	if (inspector.sampling && commands && index < textures.size() && textures[index])
		inspector.sample(*preview_, *commands, *textures[index], output_target);
	recordStatuses(statuses, frame);
	recordConnections(graph, statuses, frame, reflection_color);
}

}  // namespace render
