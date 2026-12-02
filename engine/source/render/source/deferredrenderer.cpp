#include "deferredrenderer.hpp"
#include "rendermeshcache.hpp"
#include "modeluploadtimings.hpp"
#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "pipelinestatemanager.hpp"
#include "environmentlightingcache.hpp"
#include "passes/deferredlightingpass.hpp"
#include "passes/ambientocclusionpass.hpp"
#include "passes/directionalshadowpass.hpp"
#include "passes/skypass.hpp"
#include "passes/fogpass.hpp"
#include "passes/postprocesspass.hpp"
#include "passes/screenspacereflectionspass.hpp"

#include "interface/gpuresourcemanager.h"

#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include "interface/pipelinestate.hpp"
#include "interface/renderdevice.h"
#include "interface/commandlist.h"
#include "interface/texture.h"
#include "interface/buffer.h"

#include <chrono>


namespace render {

static constexpr uint32_t kGBufferMaterialTextureCount = 5;


std::unique_ptr<DeferredRenderer> DeferredRenderer::create(IRenderDevice& render_device, const RenderSettings& render_settings)
{
	std::unique_ptr<DeferredRenderer> deferred_renderer(new DeferredRenderer(render_device, render_settings));
	deferred_renderer->initPipelineStates();

	deferred_renderer->directional_shadow_pass_ = DirectionalShadowPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->ambient_occlusion_pass_ = IAmbientOcclusionPass::create(render_device, deferred_renderer->pipeline_state_manager_, render_settings.ambient_occlusion);
	deferred_renderer->deferred_lighting_pass_ = DeferredLightingPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->sky_pass_ = ISkyPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->screen_space_reflections_pass_ =
		ScreenSpaceReflectionsPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->fog_pass_ = IFogPass::create<EFogImplementation::kExponentialHeight>();
	deferred_renderer->forward_translucency_pass_ = ForwardTranslucencyPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->postprocess_pass_ = PostprocessPass::create(render_device, deferred_renderer->pipeline_state_manager_, render_settings.taa_implementation);

	deferred_renderer->initTextures();
	GpuResourceManager& resource_manager = render_device.getResourceManager();
	deferred_renderer->render_mesh_cache_ = std::make_unique<RenderMeshCache>(resource_manager, *deferred_renderer->default_white_texture_);
	deferred_renderer->environment_lighting_cache_ = std::make_unique<EnvironmentLightingCache>(resource_manager);

	return deferred_renderer;
}


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& scene_camera, ITexture& output_target, ERenderOutput output,
	float delta_seconds)
{
	PROFILE_CPU("Deferred renderer");
	ITexture& depth_texture = *depth_texture_;
	const RenderPassSettings& passes = render_settings_.passes;
	const bool use_jitter = passes.taa_jitter && PostprocessPass::isTaaActive(render_settings_.debug_view, passes);
	if (use_jitter != used_taa_jitter_)
	{
		invalidateMotionHistory();
		used_taa_jitter_ = use_jitter;
	}

	scene::Camera jittered_camera = scene_camera;
	const math::Vector2 jitter_pixels = use_jitter ? postprocess_pass_->getTaaJitterPixels() : math::Vector2{};
	if (use_jitter)
	{
		jittered_camera.setProjectionJitter({
			2.0f * jitter_pixels.x / static_cast<float>(render_settings_.render_width),
			-2.0f * jitter_pixels.y / static_cast<float>(render_settings_.render_height)
			});
	}
	const scene::Camera& camera = use_jitter ? jittered_camera : scene_camera;

	const EnvironmentTextures environment = environment_lighting_cache_->getOrCreate(scene.getEnvironmentPath());
	const ITexture* specular_brdf_lut = environment_lighting_cache_->getSpecularBrdfLut();
	const bool isolate_lighting = render_settings_.debug_view == EDebugRenderView::kDirectOnly ||
		render_settings_.debug_view == EDebugRenderView::kDiffuseIblOnly;
	const bool composite_reflections = passes.screen_space_reflections && passes.deferred_lighting && passes.gbuffer && specular_brdf_lut &&
		render_settings_.lighting_model == ELightingModel::kPBR && render_settings_.debug_view == EDebugRenderView::kFinal;
#ifndef BOREAL_DEPLOY
	ModelUploadTimings upload_timings;
	ModelUploadTimings* previous_timings = ModelUploadTimings::current;
	ModelUploadTimings::current = &upload_timings;
	const std::chrono::steady_clock::time_point prepare_start = std::chrono::steady_clock::now();
#endif
	[[maybe_unused]] const FenceValue upload_fence = render_mesh_cache_->prepareModels(scene.getResourceManager(), render_device_);
	ActorWorldTransforms current_actor_transforms;
	const StaticMeshDrawLists draws = buildStaticMeshDrawLists(
		scene, *render_mesh_cache_, previous_actor_transforms_, previous_view_projection_, current_actor_transforms
#ifndef BOREAL_DEPLOY
		, isolated_actor_.lock(), isolated_node_
#endif
	);
#ifndef BOREAL_DEPLOY
	ModelUploadTimings::current = previous_timings;
	if (upload_fence != 0)
	{
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - prepare_start).count();
		LOG_INFO("Render", "Prepared model resources and draw lists for '{}' in {:.2f} ms.", scene.getName(), milliseconds);
		LOG_INFO("Render", "Model upload for '{}': pixel packing {:.2f} ms, mips {:.2f} ms, texture creation {:.2f} ms, "
			"buffer creation {:.2f} ms, buffer upload {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms, "
			"synchronous texture wait {:.2f} ms (fence wait {:.2f} ms).", scene.getName(), upload_timings.pixel_packing_ms,
			upload_timings.mip_generation_ms, upload_timings.texture_creation_ms, upload_timings.buffer_creation_ms,
			upload_timings.buffer_upload_ms, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms,
			upload_timings.texture_wait_ms, upload_timings.fence_wait_ms);
	}
#endif
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();

	if (passes.depth_prepass)
	{
		depthPrepass(draws.opaque, view_projection);
	}
	gBufferPass(draws.opaque, view_projection);
#ifndef BOREAL_DEPLOY
	if (pick_x_ != UINT32_MAX && passes.gbuffer)
	{
		pickMesh(scene, draws.opaque, view_projection);
	}
#endif

	const bool has_shadow = passes.directional_shadows && directional_shadow_pass_->execute(
		scene.getDirectionalLight(),
		camera,
		depth_texture,
		*gbuffer_normal_,
		render_settings_.debug_view == EDebugRenderView::kShadowMap,
		draws.opaque);

	const ITexture* ambient_visibility = default_white_texture_;
	if (passes.ambient_occlusion)
	{
		ambient_occlusion_pass_->execute(camera, depth_texture, *gbuffer_normal_, passes);
		ambient_visibility = &ambient_occlusion_pass_->getOutput(passes.ambient_occlusion_blur);
	}


	if (passes.deferred_lighting)
	{
		const DeferredLightingInputs lighting_inputs = {
			depth_texture, *gbuffer_base_color_,
			*gbuffer_normal_, *gbuffer_material_, *gbuffer_geometric_normal_, *gbuffer_emissive_, *gbuffer_specular_,
			*ambient_visibility,
			has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_,
			*default_white_texture_,
			*default_black_cube_,
			environment.diffuse_irradiance,
			environment.specular_radiance,
			specular_brdf_lut
		};

		deferred_lighting_pass_->execute(
			scene, camera, render_settings_.lighting_model, lighting_inputs,
			*scene_lighting_hdr_, passes.specular_anti_aliasing, composite_reflections, render_settings_.debug_view);
	}
	else
	{
		ITexture& lighting = *scene_lighting_hdr_;
		ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Clear Scene Lighting");
		commands.transitionTexture(lighting, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		commands.clearRenderTarget(lighting, 0.0f, 0.0f, 0.0f, 0.0f);
		commands.transitionTexture(lighting, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		render_device_.submitCommandList(commands);
	}

	const scene::DirectionalLight* sky_sun = scene.usesDirectionalSkySun() ? &scene.getDirectionalLight() : nullptr;
	if (passes.sky && !isolate_lighting)
	{
		sky_pass_->execute(camera, depth_texture, *scene_lighting_hdr_, environment.radiance, sky_sun);
	}

	const bool show_reflection_color = render_settings_.debug_view == EDebugRenderView::kScreenSpaceReflectionColor;
	const bool show_reflections = show_reflection_color || render_settings_.debug_view == EDebugRenderView::kScreenSpaceReflectionHits;
	const bool trace_reflections = show_reflections || composite_reflections;
	if (trace_reflections)
	{
		screen_space_reflections_pass_->execute(camera, { depth_texture, *gbuffer_normal_, *gbuffer_material_ }, passes.ssr_max_trace_distance);
	}
	ITexture& opaque_color_hdr = composite_reflections
		? screen_space_reflections_pass_->composite(*scene_lighting_hdr_, deferred_lighting_pass_->getSpecularIbl(),
			deferred_lighting_pass_->getSpecularResponse())
		: *scene_lighting_hdr_;
	ITexture& scene_color_hdr = passes.fog && !show_reflection_color && !isolate_lighting
		? fog_pass_->execute({ camera, scene.getDirectionalLight(), depth_texture, opaque_color_hdr }) : opaque_color_hdr;
	// Reflection hits were traced against opaque depth, so their preview must sample opaque lighting.
	const bool draw_translucency = passes.forward_translucency && !show_reflection_color && !isolate_lighting && !draws.translucent.empty();
	if (draw_translucency)
	{
		const ForwardTranslucencyInputs inputs = {
			environment.diffuse_irradiance ? *environment.diffuse_irradiance : *default_white_texture_,
			environment.diffuse_irradiance ? scene.getDiffuseIblIntensity() : 0.0f,
			depth_texture, scene_color_hdr,
			has_shadow ? directional_shadow_pass_->getShadowMap() : *default_white_texture_,
			has_shadow ? &directional_shadow_pass_->getSamplingConstants() : nullptr
		};
		forward_translucency_pass_->execute(draws.translucent, camera, scene.getDirectionalLight(), inputs);
	}

	ITexture& shadow_visibility = has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_;
	const bool show_shadow_map = passes.directional_shadows && render_settings_.debug_view == EDebugRenderView::kShadowMap;
	ITexture& shadow_debug_source = show_shadow_map ? directional_shadow_pass_->getShadowMap() : shadow_visibility;

	const PostprocessInputs postprocess_inputs = {
		scene_color_hdr,
		depth_texture,
		*gbuffer_base_color_,
		*gbuffer_normal_,
		*gbuffer_material_,
		*ambient_visibility,
		*gbuffer_motion_,
		shadow_debug_source,
		show_reflections ? screen_space_reflections_pass_->getHitTexture() : *scene_lighting_hdr_,
		jitter_pixels,
		camera.getNearPlane(),
		camera.getFarPlane()
	};
	postprocess_pass_->execute(postprocess_inputs, output_target, render_settings_.debug_view, passes, output, delta_seconds);

	const FenceValue frame_fence = render_device_.executeCommandLists(ECommandListType::kDirect);
	if (draw_translucency)
	{
		forward_translucency_pass_->recordSubmission(frame_fence);
	}
	previous_view_projection_ = view_projection;
	if (passes.gbuffer)
	{
		previous_actor_transforms_.swap(current_actor_transforms);
	}
	else
	{
		invalidateMotionHistory();
	}
}


FenceValue DeferredRenderer::prepareSceneResources(const scene::Scene& scene)
{
#ifndef BOREAL_DEPLOY
	ModelUploadTimings upload_timings;
	ModelUploadTimings* previous_timings = ModelUploadTimings::current;
	ModelUploadTimings::current = &upload_timings;
	const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
#endif
	const FenceValue fence = render_mesh_cache_->prepareModels(scene.getResourceManager(), render_device_);
#ifndef BOREAL_DEPLOY
	ModelUploadTimings::current = previous_timings;
	if (fence != 0)
	{
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		LOG_INFO("Render", "Upload batch for '{}': CPU {:.2f} ms, texture staging {:.2f} ms, recording and submission {:.2f} ms.",
			scene.getName(), milliseconds, upload_timings.texture_staging_ms, upload_timings.texture_submit_ms);
	}
#endif
	return fence;
}


bool DeferredRenderer::hasModelResources(const std::string& path) const
{
	return render_mesh_cache_->hasFile(path);
}


void DeferredRenderer::setAmbientOcclusion(EAmbientOcclusion implementation)
{
	if (render_settings_.ambient_occlusion == implementation)
	{
		return;
	}

	std::unique_ptr<IAmbientOcclusionPass> replacement = IAmbientOcclusionPass::create(render_device_, pipeline_state_manager_, implementation);
	ASSERT_MSG_RETURN_VOID(replacement, "Failed to create the requested ambient occlusion pass");

	GpuResourceManager& resources = render_device_.getResourceManager();
	FrameTargetResize targets(resources);
	replacement->resize(render_settings_.render_width, render_settings_.render_height, targets);
	ASSERT_MSG_RETURN_VOID(targets.apply(), "Failed to allocate the requested ambient occlusion target");

	render_device_.waitGpuIdle();
	ambient_occlusion_pass_->releaseTargets();
	ambient_occlusion_pass_ = std::move(replacement);
	render_settings_.ambient_occlusion = implementation;
}


void DeferredRenderer::setTaaImplementation(ETaaImplementation implementation)
{
	if (implementation != render_settings_.taa_implementation)
	{
		if (postprocess_pass_->setTaaImplementation(pipeline_state_manager_, implementation, render_settings_.render_width, render_settings_.render_height))
		{
			render_settings_.taa_implementation = implementation;
			invalidateMotionHistory();
		}
	}
}


void DeferredRenderer::invalidateMotionHistory()
{
	previous_actor_transforms_.clear();
	postprocess_pass_->invalidateTaaHistory();
}


void DeferredRenderer::invalidateExposureHistory()
{
	postprocess_pass_->invalidateExposureHistory();
}


void DeferredRenderer::resize(uint32_t width, uint32_t height)
{
	ASSERT_MSG_RETURN_VOID(width > 0 && height > 0, "Renderer resize requires a nonzero output size");

	if (render_settings_.render_width == width && render_settings_.render_height == height)
	{
		return;
	}

	initResizableTextures(width, height);
	if (render_settings_.render_width != width || render_settings_.render_height != height)
	{
		LOG_WARNING("DeferredRenderer", "Resize to {}x{} skipped: failed to allocate the replacement frame targets.", width, height);
	}
}


#ifndef BOREAL_DEPLOY
std::span<const DirectionalShadowVolume> DeferredRenderer::getDirectionalShadowVolumes() const
{
	return render_settings_.passes.directional_shadows ? directional_shadow_pass_->getVolumes() : std::span<const DirectionalShadowVolume>{};
}


ViewportPick DeferredRenderer::renderViewport(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target,
	const ViewportRenderSettings& settings, float delta_seconds)
{
	const uint32_t isolated_node = settings.isolated_actor ? settings.isolated_node : UINT32_MAX;
	if (settings.isolated_actor != isolated_actor_.lock() || isolated_node != isolated_node_ ||
		settings.debug_view != previous_viewport_debug_view_)
	{
		invalidateMotionHistory();
	}
	isolated_actor_ = settings.isolated_actor;
	isolated_node_ = isolated_node;
	previous_viewport_debug_view_ = settings.debug_view;

	const EDebugRenderView saved_view = render_settings_.debug_view;
	render_settings_.debug_view = settings.debug_view;
	pick_x_ = settings.pick_x;
	pick_y_ = settings.pick_y;
	pick_result_ = {};
	render(scene, camera, output_target, ERenderOutput::kTexture, delta_seconds);
	pick_x_ = UINT32_MAX;
	pick_y_ = UINT32_MAX;
	render_settings_.debug_view = saved_view;
	return std::move(pick_result_);
}
#endif


DeferredRenderer::~DeferredRenderer()
{}


DeferredRenderer::DeferredRenderer(IRenderDevice& render_device, const RenderSettings& render_settings)
	: IRenderer(render_device, render_settings)
{}


void DeferredRenderer::initTextures()
{
	GpuResourceManager& resource_manager = render_device_.getResourceManager();
	ITexture::Desc white_desc = {};
	white_desc.width = 1;
	white_desc.height = 1;
	white_desc.format = ETextureFormat::kRGBA8_Unorm;
	ITexture* white_texture = resource_manager.createTexture(white_desc);
	if (!white_texture)
	{
		return;
	}

	initResizableTextures(render_settings_.render_width, render_settings_.render_height);
	if (!depth_texture_)
	{
		resource_manager.releaseTexture(*white_texture);
		return;
	}

	static constexpr uint8_t kWhitePixel[4] = { 255, 255, 255, 255 };
	white_texture->uploadPixels(kWhitePixel, sizeof(kWhitePixel));
	default_white_texture_ = white_texture;

	ITexture::Desc cube_desc = white_desc;
	cube_desc.cube = true;
	default_black_cube_ = resource_manager.createTexture(cube_desc);
	if (default_black_cube_)
	{
		static constexpr uint8_t kBlackFaces[6 * 4] = {};
		default_black_cube_->uploadPixels(kBlackFaces, sizeof(kBlackFaces));
	}
}


void DeferredRenderer::initResizableTextures(uint32_t width, uint32_t height)
{
	FrameTargetResize targets(render_device_.getResourceManager());

	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kSceneDepthFormat;
	targets.allocate(depth_texture_, desc, "DepthPrepassDepth");

	desc.render_target = true;
	desc.format = kGBufferBaseColorFormat;
	targets.allocate(gbuffer_base_color_, desc, "GBufferAlbedo");
	desc.format = kGBufferNormalFormat;
	targets.allocate(gbuffer_normal_, desc, "GBufferWorldNormal");
	desc.format = kGBufferMaterialFormat;
	targets.allocate(gbuffer_material_, desc, "GBufferMaterial");
	desc.format = kGBufferMotionFormat;
	targets.allocate(gbuffer_motion_, desc, "GBufferMotion");
	desc.format = kGBufferGeometricNormalFormat;
	targets.allocate(gbuffer_geometric_normal_, desc, "GBufferGeometricNormal");
	desc.format = kGBufferEmissiveFormat;
	targets.allocate(gbuffer_emissive_, desc, "GBufferEmissive");
	desc.format = kGBufferSpecularFormat;
	targets.allocate(gbuffer_specular_, desc, "GBufferSpecular");
	desc.format = kSceneLightingFormat;
	targets.allocate(scene_lighting_hdr_, desc, "SceneLightingHDR");

	directional_shadow_pass_->resize(width, height, targets);
	ambient_occlusion_pass_->resize(width, height, targets);
	deferred_lighting_pass_->resize(width, height, targets);
	screen_space_reflections_pass_->resize(width, height, targets);
	postprocess_pass_->resize(width, height, targets);

	if (targets.apply())
	{
		render_settings_.render_width = width;
		render_settings_.render_height = height;
		invalidateMotionHistory();
	}
}


void DeferredRenderer::initPipelineStates()
{
	GraphicsPipelineDesc depth_desc = {};
	depth_desc.shader_state.shader_name = "depth_prepass";
	depth_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	depth_desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	depth_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	depth_desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	depth_prepass_pipelines_ = createStaticMeshPipelines(pipeline_state_manager_, depth_desc);
	masked_depth_prepass_pipelines_ = createMaskedDepthPipelines(pipeline_state_manager_, depth_desc);
#ifndef BOREAL_DEPLOY
	GraphicsPipelineDesc picking_desc = depth_desc;
	picking_desc.shader_state.addDefine(L"OBJECT_PICKING", L"1");
	picking_desc.output_merger_state.addRenderTarget(ETextureFormat::kR32_Float);
	picking_desc.output_merger_state.depth_stencil.depth_write = false;
	picking_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	picking_desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, 1, 0);
	picking_pipelines_ = createMaskedDepthPipelines(pipeline_state_manager_, picking_desc);
#endif

	GraphicsPipelineDesc gbuffer_desc = depth_desc;
	gbuffer_desc.shader_state.shader_name = "gbuffer";
	gbuffer_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kNormal, ETextureFormat::kRGB32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTangent, ETextureFormat::kRGBA32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kGBufferMaterialTextureCount } });
	gbuffer_desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t), 0);
	gbuffer_desc.resource_layout_state[3] = RootParameter::makeConstants32Bits(2, sizeof(MotionTransformConstants) / sizeof(uint32_t));
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferBaseColorFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferNormalFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferMaterialFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferMotionFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferGeometricNormalFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferEmissiveFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferSpecularFormat);
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = false;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	gbuffer_pipelines_ = createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc);
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = true;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLess;
	gbuffer_depth_write_pipelines_ = createStaticMeshPipelines(pipeline_state_manager_, gbuffer_desc);
}


void DeferredRenderer::depthPrepass(const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	PROFILE_CPU("Depth prepass");
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "Depth prepass");
	command_list.setDepthStencil(depth_texture);
	command_list.clearDepthStencil(depth_texture);
	command_list.setFullscreenViewport(depth_texture);
	drawStaticMeshDepth(command_list, draws, view_projection, depth_prepass_pipelines_, masked_depth_prepass_pipelines_);

	render_device_.submitCommandList(command_list);
}


void DeferredRenderer::gBufferPass(const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	PROFILE_CPU("G-buffer");
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "G-buffer");
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_motion_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_geometric_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_emissive_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_specular_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.setRenderTargets(
		{ gbuffer_base_color_, gbuffer_normal_, gbuffer_material_, gbuffer_motion_, gbuffer_geometric_normal_, gbuffer_emissive_, gbuffer_specular_ },
		&depth_texture);
	command_list.clearRenderTarget(*gbuffer_base_color_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_normal_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_material_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_motion_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_geometric_normal_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_emissive_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_specular_, 0.0f, 0.0f, 0.0f, 0.0f);
	const RenderPassSettings& passes = render_settings_.passes;
	if (!passes.depth_prepass)
	{
		command_list.clearDepthStencil(depth_texture);
	}
	if (passes.gbuffer)
	{
		const StaticMeshPipelines& pipelines = passes.depth_prepass ? gbuffer_pipelines_ : gbuffer_depth_write_pipelines_;
		command_list.setFullscreenViewport(depth_texture);
		drawStaticMeshGBuffer(command_list, draws, view_projection, pipelines);
	}
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_motion_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_geometric_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_emissive_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_specular_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(command_list);
}


#ifndef BOREAL_DEPLOY
void DeferredRenderer::pickMesh(const scene::Scene& scene, const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	ITexture& depth = *depth_texture_;
	if (draws.empty() || pick_x_ >= depth.getWidth() || pick_y_ >= depth.getHeight())
	{
		return;
	}
	ASSERT_MSG_RETURN_VOID(draws.size() < (1u << 24), "Too many draws for exact float picking IDs");

	if (!picking_target_ || picking_target_->getWidth() != depth.getWidth() || picking_target_->getHeight() != depth.getHeight())
	{
		GpuResourceManager& resources = render_device_.getResourceManager();
		ITexture::Desc desc = {};
		desc.width = depth.getWidth();
		desc.height = depth.getHeight();
		desc.format = ETextureFormat::kR32_Float;
		desc.render_target = true;
		ITexture* target = resources.createTexture(desc);
		ASSERT_MSG_RETURN_VOID(target, "Failed to allocate the object ID target");
		if (picking_target_)
		{
			resources.releaseTexture(*picking_target_);
		}
		picking_target_ = target;
	}

	ITexture& target = *picking_target_;
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Viewport object IDs");
	commands.transitionTexture(target, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	commands.setRenderTarget(target, &depth);
	commands.clearRenderTarget(target, 0.0f, 0.0f, 0.0f, 0.0f);
	commands.setFullscreenViewport(target);
	const int32_t x = static_cast<int32_t>(pick_x_);
	const int32_t y = static_cast<int32_t>(pick_y_);
	commands.setScissorRect(x, y, x + 1, y + 1);
	drawStaticMeshIds(commands, draws, view_projection, picking_pipelines_);
	commands.transitionTexture(target, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);

	const float id = render_device_.readFloatTexturePixel(target, pick_x_, pick_y_);
	if (id >= 1.0f && id <= static_cast<float>(draws.size()))
	{
		const StaticMeshDraw& draw = draws[static_cast<size_t>(id) - 1];
		pick_result_ = { scene.getStaticMeshActors()[draw.actor_index], draw.node_index };
	}
}
#endif


}  // namespace render
