#include "deferredrenderer.hpp"
#include "rendermeshcache.hpp"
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

#include "interface/gpuresourcemanager.h"


#include <engine/scene/scene.h>
#include <engine/scene/camera.h>
#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>

#include "interface/pipelinestate.hpp"
#include "interface/renderdevice.h"
#include "interface/commandlist.h"
#include "interface/texture.h"
#include "interface/buffer.h"


namespace render {

static constexpr uint32_t kGBufferMaterialTextureCount = 3;


std::unique_ptr<DeferredRenderer> DeferredRenderer::create(IRenderDevice& render_device, const RenderSettings& render_settings)
{
	std::unique_ptr<DeferredRenderer> deferred_renderer(new DeferredRenderer(render_device, render_settings));
	deferred_renderer->initPipelineStates();

	deferred_renderer->directional_shadow_pass_ = DirectionalShadowPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->ambient_occlusion_pass_ = IAmbientOcclusionPass::create(
		render_device, deferred_renderer->pipeline_state_manager_, render_settings.ambient_occlusion);
	ASSERT_MSG_RETURN_NULL(deferred_renderer->ambient_occlusion_pass_, "Failed to initialize ambient occlusion pass");
	deferred_renderer->deferred_lighting_pass_  = DeferredLightingPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->sky_pass_                = ISkyPass::create(render_device, deferred_renderer->pipeline_state_manager_);
	deferred_renderer->fog_pass_ = IFogPass::create<EFogImplementation::kExponentialHeight>();
	deferred_renderer->postprocess_pass_        = PostprocessPass::create(render_device, deferred_renderer->pipeline_state_manager_);

	deferred_renderer->initTextures();
	GpuResourceManager& resource_manager = render_device.getResourceManager();
	deferred_renderer->render_mesh_cache_ = std::make_unique<RenderMeshCache>(resource_manager, *deferred_renderer->default_white_texture_);
	deferred_renderer->environment_lighting_cache_ = std::make_unique<EnvironmentLightingCache>(resource_manager);
	return deferred_renderer;
}


void DeferredRenderer::render(const scene::Scene& scene, const scene::Camera& camera, ITexture& output_target)
{
	ITexture& depth_texture = *depth_texture_;

	const EnvironmentTextures environment = environment_lighting_cache_->getOrCreate(scene.getEnvironmentPath());
	const StaticMeshDrawList draws = buildStaticMeshDrawList(scene, *render_mesh_cache_);
	const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();

	depthPrepass(draws, view_projection);
	gBufferPass(draws, view_projection);

	const bool has_shadow = directional_shadow_pass_->execute(scene.getDirectionalLight(), camera, depth_texture,
		*gbuffer_normal_, render_settings_.debug_view == EDebugRenderView::kShadowMap, draws);

	ambient_occlusion_pass_->execute(camera, depth_texture, *gbuffer_normal_);

	const DeferredLightingInputs lighting_inputs = {
		depth_texture, *gbuffer_base_color_,
		*gbuffer_normal_, *gbuffer_material_,
		ambient_occlusion_pass_->getOutput(),
		has_shadow ? directional_shadow_pass_->getOutput() : *default_white_texture_,
		*default_white_texture_,
		*default_black_cube_,
		environment.diffuse_irradiance,
		environment.specular_radiance,
		environment_lighting_cache_->getSpecularBrdfLut()
	};
	deferred_lighting_pass_->execute(scene, camera, render_settings_.lighting_model, lighting_inputs, *scene_lighting_hdr_);

	const scene::DirectionalLight* sky_sun = scene.usesDirectionalSkySun() ? &scene.getDirectionalLight() : nullptr;
	sky_pass_->execute(camera, depth_texture, *scene_lighting_hdr_, environment.radiance, sky_sun);

	const ScreenSpaceReflectionsInputs reflection_inputs = {
		*scene_lighting_hdr_, depth_texture, *gbuffer_normal_, *gbuffer_material_
	};
	ITexture& reflected_color_hdr = screen_space_reflections_pass_.execute(camera, reflection_inputs);
	ITexture& scene_color_hdr = fog_pass_->execute({ camera, scene.getDirectionalLight(), depth_texture, reflected_color_hdr });
	forward_translucency_pass_.execute({}, camera, depth_texture, scene_color_hdr);

	ITexture& shadow_debug_source = render_settings_.debug_view == EDebugRenderView::kShadowMap
		? directional_shadow_pass_->getShadowMap() : *default_white_texture_;

	const PostprocessInputs postprocess_inputs = {
		scene_color_hdr,
		depth_texture,
		*gbuffer_base_color_,
		*gbuffer_normal_,
		*gbuffer_material_,
		ambient_occlusion_pass_->getOutput(),
		shadow_debug_source
	};
	postprocess_pass_->execute(postprocess_inputs, output_target, render_settings_.debug_view);

	render_device_.executeCommandLists(ECommandListType::kDirect);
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
	desc.format = kSceneLightingFormat;
	targets.allocate(scene_lighting_hdr_, desc, "SceneLightingHDR");

	directional_shadow_pass_->resize(width, height, targets);
	ambient_occlusion_pass_->resize(width, height, targets);

	if (targets.apply())
	{
		render_settings_.render_width = width;
		render_settings_.render_height = height;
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
	depth_prepass_pipeline_state_ = &pipeline_state_manager_.createPipelineState(depth_desc);
	masked_depth_prepass_pipeline_state_ = &createMaskedDepthPipeline(pipeline_state_manager_, depth_desc);

	GraphicsPipelineDesc gbuffer_desc = depth_desc;
	gbuffer_desc.shader_state.shader_name = "gbuffer";
	gbuffer_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kNormal, ETextureFormat::kRGB32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTangent, ETextureFormat::kRGBA32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	gbuffer_desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kGBufferMaterialTextureCount } });
	gbuffer_desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t), 0);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferBaseColorFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferNormalFormat);
	gbuffer_desc.output_merger_state.addRenderTarget(kGBufferMaterialFormat);
	gbuffer_desc.output_merger_state.depth_stencil.depth_write = false;
	gbuffer_desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	gbuffer_pipeline_state_ = &pipeline_state_manager_.createPipelineState(gbuffer_desc);
}


void DeferredRenderer::depthPrepass(const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "DepthPrepass");
	command_list.setDepthStencil(depth_texture);
	command_list.clearDepthStencil(depth_texture);
	command_list.setFullscreenViewport(depth_texture);
	drawStaticMeshDepth(command_list, draws, view_projection, *depth_prepass_pipeline_state_, *masked_depth_prepass_pipeline_state_);

	render_device_.submitCommandList(command_list);
}


void DeferredRenderer::gBufferPass(const StaticMeshDrawList& draws, const math::Matrix4x4& view_projection)
{
	ITexture& depth_texture = *depth_texture_;
	ICommandList& command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "GBufferPass");
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	command_list.setRenderTargets({ gbuffer_base_color_, gbuffer_normal_, gbuffer_material_ }, &depth_texture);
	command_list.clearRenderTarget(*gbuffer_base_color_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_normal_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.clearRenderTarget(*gbuffer_material_, 0.0f, 0.0f, 0.0f, 0.0f);
	command_list.setPipelineState(*gbuffer_pipeline_state_);
	command_list.setFullscreenViewport(depth_texture);
	drawStaticMeshGBuffer(command_list, draws, view_projection);
	command_list.transitionTexture(*gbuffer_base_color_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_normal_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	command_list.transitionTexture(*gbuffer_material_, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	render_device_.submitCommandList(command_list);
}


}  // namespace render
