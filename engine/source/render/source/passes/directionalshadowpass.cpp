#include "directionalshadowpass.hpp"

#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/scene/camera.h>
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/math/projection.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>


namespace render {

static constexpr uint32_t kShadowMapSize = 2048;
static constexpr uint32_t kCascadeSize = kShadowMapSize / 2;
static constexpr float kCascadeBlend = 0.10f;
static constexpr float kCascadeSplitWeight = 0.65f;
static constexpr float kCasterPadding = 30.0f;

[[maybe_unused]] static constexpr std::array kCascadeZoneNames = { "Cascade 0", "Cascade 1", "Cascade 2" };
static_assert(kCascadeZoneNames.size() == kDirectionalShadowCascadeCount);


struct ShadowResolveConstants
{
	math::Matrix4x4 inverse_view_projection;
	DirectionalShadowSamplingConstants sampling;
};

// The descriptor table consumes the remaining DWORD of the D3D12 root signature.
static_assert(sizeof(ShadowResolveConstants) == 63 * sizeof(uint32_t));


static void storeProjection(DirectionalShadowSamplingConstants& constants, uint32_t cascade, const math::Matrix4x4& projection)
{
	// Orthographic clip W is always 1, so the resolve only needs three rows.
	math::Vector4 (&rows)[3] = constants.light_projection_rows[cascade];
	rows[0] = { projection.m00, projection.m01, projection.m02, projection.m03 };
	rows[1] = { projection.m10, projection.m11, projection.m12, projection.m13 };
	rows[2] = { projection.m20, projection.m21, projection.m22, projection.m23 };
}


static math::Matrix4x4 buildCascadeProjection(const scene::Camera& camera, const math::Vector3& direction,
	float near_depth, float far_depth, float& depth_range)
{
	const math::Vector3 forward = (camera.getTarget() - camera.getPosition()).normalize();
	const math::Vector3 up = std::abs(direction.y) < 0.99f ? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(0.0f, 0.0f, 1.0f);
	const math::Vector3 light_right = up.cross(direction * -1.0f).normalize();
	const math::Vector3 light_up = (direction * -1.0f).cross(light_right);
	const float half_depth = (far_depth - near_depth) * 0.5f;
	const float half_height = far_depth * std::tan(camera.getFovY() * 0.5f);
	const float half_width = half_height * camera.getAspect();
	const float sphere_radius = std::sqrt(half_width * half_width + half_height * half_height + half_depth * half_depth);
	// Leave room for texel snapping and the 3x3 filter around the frustum bounds.
	const float radius = sphere_radius * static_cast<float>(kCascadeSize) / static_cast<float>(kCascadeSize - 4);
	const float texel_size = 2.0f * radius / static_cast<float>(kCascadeSize);
	math::Vector3 center = camera.getPosition() + forward * ((near_depth + far_depth) * 0.5f);
	const float light_x = light_right.dot(center);
	const float light_y = light_up.dot(center);
	center += light_right * (std::round(light_x / texel_size) * texel_size - light_x);
	center += light_up * (std::round(light_y / texel_size) * texel_size - light_y);

	depth_range = 2.0f * radius + kCasterPadding;
	return math::orthographicLH(2.0f * radius, 2.0f * radius, 0.0f, depth_range) *
		math::lookAtLH(center + direction * (radius + kCasterPadding), center, up);
}


std::unique_ptr<DirectionalShadowPass> DirectionalShadowPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc shadow_depth_desc = {};
	shadow_depth_desc.shader_state.shader_name = "directional_shadow_depth";
	shadow_depth_desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex;
	shadow_depth_desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	shadow_depth_desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	shadow_depth_desc.output_merger_state.depth_stencil.format = kDirectionalShadowMapFormat;
	StaticMeshPipelines depth_pipelines;
	StaticMeshPipelines masked_depth_pipelines;
	StaticMeshPipelines foliage_depth_pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, shadow_depth_desc, depth_pipelines)
		|| !createMaskedDepthPipelines(pipeline_state_manager, shadow_depth_desc, masked_depth_pipelines)
		|| !createMaskedDepthPipelines(pipeline_state_manager, shadow_depth_desc, foliage_depth_pipelines, true))
	{
		return nullptr;
	}

	GraphicsPipelineDesc shadow_resolve_desc = {};
	shadow_resolve_desc.shader_state.shader_name = "shadow_resolve";
	shadow_resolve_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	shadow_resolve_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ShadowResolveConstants) / sizeof(uint32_t));
	shadow_resolve_desc.output_merger_state.addRenderTarget(kDirectionalShadowVisibilityFormat);
	shadow_resolve_desc.output_merger_state.depth_stencil.depth_enable = false;
	shadow_resolve_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* resolve_pipeline = pipeline_state_manager.createPipelineState(shadow_resolve_desc);
	ASSERT_MSG_RETURN_NULL(resolve_pipeline, "Failed to create the directional shadow resolve pipeline");

	ITexture::Desc desc = {};
	desc.width = kShadowMapSize;
	desc.height = desc.width;
	desc.format = kDirectionalShadowMapFormat;
	ITexture* shadow_map = render_device.getResourceManager().createTexture(desc);
	ASSERT_MSG_RETURN_NULL(shadow_map, "Failed to allocate the directional shadow map");
	SET_RENDER_OBJECT_DEBUG_NAME(*shadow_map, "DirectionalShadowMap");

	return std::unique_ptr<DirectionalShadowPass>(new DirectionalShadowPass(
		render_device, depth_pipelines, masked_depth_pipelines, foliage_depth_pipelines, *resolve_pipeline, *shadow_map));
}


void DirectionalShadowPass::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	ITexture::Desc desc = {};
	desc.width = width;
	desc.height = height;
	desc.format = kDirectionalShadowVisibilityFormat;
	desc.render_target = true;
	targets.allocate(output_, desc, "DirectionalShadowVisibility");
}


bool DirectionalShadowPass::execute(const scene::DirectionalLight& light, const scene::Camera& camera,
	ITexture& depth_texture, const ITexture& world_normal, bool show_shadow_map, const StaticMeshDrawList& draws)
{
#ifndef BOREAL_DEPLOY
	volume_count_ = 0;
#endif
	const bool has_shadow = light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f;
	if (!has_shadow && !show_shadow_map)
	{
		return false;
	}

	ITexture& shadow_map = getShadowMap();
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "DirectionalShadow");
	commands.setDepthStencil(shadow_map);
	commands.clearDepthStencil(shadow_map);
	if (has_shadow)
	{
		sampling_constants_ = {};
		DirectionalShadowSamplingConstants& constants = sampling_constants_;
		constants.camera_near = camera.getNearPlane();
		constants.camera_far = camera.getFarPlane();
		constants.depth_biases_and_normal_bias.w = light.shadow_normal_bias;
		const float angular_radius = std::clamp(light.shadow_light_angular_radius_degrees, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees);
		constants.light_angular_radius_tangent = light.shadow_filter == scene::EShadowFilter::kPcss
			? std::tan(math::radians(angular_radius)) : 0.0f;
		const float cascade_far = std::min(light.cascade_shadow_distance, constants.camera_far);
		if (cascade_far > constants.camera_near)
		{
			PROFILE_GPU(commands, "Shadow cascades");
			commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
			constants.split_depths_and_blend.w = kCascadeBlend;
			const math::Vector3 direction = light.direction_to_light.normalize();
			float split_near = constants.camera_near;
			float overlap_near = split_near;
			for (uint32_t cascade = 0; cascade < kDirectionalShadowCascadeCount; ++cascade)
			{
				PROFILE_GPU(commands, kCascadeZoneNames[cascade]);
				const float fraction = static_cast<float>(cascade + 1) / static_cast<float>(kDirectionalShadowCascadeCount);
				const float uniform = std::lerp(constants.camera_near, cascade_far, fraction);
				const float logarithmic = constants.camera_near * std::pow(cascade_far / constants.camera_near, fraction);
				const float split_far = cascade + 1 == kDirectionalShadowCascadeCount ? cascade_far : std::lerp(uniform, logarithmic, kCascadeSplitWeight);
				constants.split_depths_and_blend[cascade] = split_far;
				float depth_range;
				const math::Matrix4x4 projection = buildCascadeProjection(camera, direction, overlap_near, split_far, depth_range);
				storeProjection(constants, cascade, projection);
#ifndef BOREAL_DEPLOY
				volumes_[volume_count_++] = { projection, split_far };
#endif
				constants.depth_biases_and_normal_bias[cascade] = light.shadow_depth_bias / depth_range;

				const int32_t x = static_cast<int32_t>((cascade % 2) * kCascadeSize);
				const int32_t y = static_cast<int32_t>((cascade / 2) * kCascadeSize);
				commands.setViewport(static_cast<float>(x), static_cast<float>(y), kCascadeSize, kCascadeSize);
				commands.setScissorRect(x, y, x + static_cast<int32_t>(kCascadeSize), y + static_cast<int32_t>(kCascadeSize));
				drawStaticMeshDepth(commands, draws, projection, depth_pipelines_, masked_depth_pipelines_, foliage_depth_pipelines_);
				overlap_near = std::lerp(split_far, split_near, kCascadeBlend);
				split_near = split_far;
			}
		}
		else
		{
			PROFILE_GPU(commands, "Shadow map");
			const math::Matrix4x4 projection = buildLightViewProjection(light);
			storeProjection(constants, 0, projection);
#ifndef BOREAL_DEPLOY
			volumes_[volume_count_++] = { projection, 0.0f };
#endif
			constants.depth_biases_and_normal_bias.x = light.shadow_depth_bias / (2.0f * light.shadow_width);
			commands.setFullscreenViewport(shadow_map);
			drawStaticMeshDepth(commands, draws, projection, depth_pipelines_, masked_depth_pipelines_, foliage_depth_pipelines_);
		}
		commands.transitionTexture(shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);

		ITexture& visibility = getOutput();
		commands.transitionTexture(depth_texture, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		commands.transitionTexture(visibility, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		recordResolve(commands, depth_texture, world_normal, { camera.buildInverseViewProjection(camera.getPosition()), constants });
		commands.transitionTexture(visibility, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		commands.transitionTexture(depth_texture, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		commands.transitionTexture(shadow_map, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
	return has_shadow;
}


math::Matrix4x4 DirectionalShadowPass::buildLightViewProjection(const scene::DirectionalLight& light) const
{
	const float width = light.shadow_width;
	const math::Vector3 direction = light.direction_to_light.normalize();
	const math::Vector3 up = std::abs(direction.y) < 0.99f ? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(0.0f, 0.0f, 1.0f);
	const math::Vector3& center = light.shadow_center;
	return math::orthographicLH(width, width, 0.0f, 2.0f * width) * math::lookAtLH(center + direction * width, center, up);
}


void DirectionalShadowPass::recordResolve(ICommandList& commands, const ITexture& depth, const ITexture& world_normal,
	const ShadowResolveConstants& constants) const
{
	PROFILE_GPU(commands, "Shadow resolve");
	ITexture& output = getOutput();
	commands.setRenderTarget(output);
	commands.setPipelineState(resolve_pipeline_);
	commands.setFullscreenViewport(output);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&shadow_map_),
		DescriptorResource::textureSRV(&world_normal) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(ShadowResolveConstants) / sizeof(uint32_t), &constants);
	commands.draw(3, 0);
}


DirectionalShadowPass::DirectionalShadowPass(IRenderDevice& render_device, const StaticMeshPipelines& depth_pipelines,
	const StaticMeshPipelines& masked_depth_pipelines, const StaticMeshPipelines& foliage_depth_pipelines,
	IPipelineState& resolve_pipeline, ITexture& shadow_map)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
	, masked_depth_pipelines_(masked_depth_pipelines)
	, foliage_depth_pipelines_(foliage_depth_pipelines)
	, resolve_pipeline_(resolve_pipeline)
	, shadow_map_(shadow_map)
{}


}  // namespace render
