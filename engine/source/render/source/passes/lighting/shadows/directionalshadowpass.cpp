#include "directionalshadowpass.hpp"

#include "deferredrenderformats.hpp"

#include "frametargetresize.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"

#include <engine/scene/camera.h>
#include "pipelinestatemanager.hpp"
#include "passes/geometry/culling/gpucullingpass.hpp"

#include <engine/core/utility/assert.h>
#include <engine/math/projection.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>


namespace render {

static constexpr uint32_t kShadowMapSize = 2048;
static constexpr uint32_t kCascadeSize = kShadowMapSize / 2;
static constexpr float kCascadeBlend = 0.10f;
static constexpr float kCascadeSplitWeight = 0.65f;
static constexpr float kCasterPadding = 30.0f;
static constexpr float kUnfilteredShadowRadius = -1.0f;
static constexpr uint32_t kCullGroupSize = 64;
static constexpr uint32_t kMaxDispatchGroups = 65535;
static constexpr uint32_t kReceiverGroupSize = 16;
// One uint stores a complete row of the light-space grid.
static constexpr uint32_t kReceiverRowsPerCascade = 32;
static constexpr size_t kReceiverMaskBytes = kDirectionalShadowCascadeCount * kReceiverRowsPerCascade * sizeof(uint32_t);

[[maybe_unused]] static constexpr std::array kCascadeZoneNames = { "Cascade 0", "Cascade 1", "Cascade 2" };
static_assert(kCascadeZoneNames.size() == kDirectionalShadowCascadeCount);
static_assert(kDirectionalShadowCascadeCount * kShadowDrawRangeCount <= kCullGroupSize);

struct CascadeCullUpload
{
	std::array<GpuCullingFrustum, kDirectionalShadowCascadeCount> frustums;
	std::array<uint32_t, kShadowDrawRangeCount> range_headers;
};

struct CascadeCullConstants
{
	uint32_t upload_offset;
	uint32_t candidate_count;
	uint32_t argument_count;
	uint32_t reset_counts;
	uint32_t use_receiver_mask;
	float far_lod_error;
};

static_assert(sizeof(CascadeCullUpload) == (kDirectionalShadowCascadeCount * 24 + kShadowDrawRangeCount) * sizeof(uint32_t));
static_assert(sizeof(CascadeCullConstants) == 6 * sizeof(uint32_t));


struct ShadowResolveConstants
{
	math::Matrix4x4 inverse_view_projection;
	DirectionalShadowSamplingConstants sampling;
};

// The descriptor table consumes the remaining DWORD of the D3D12 root signature.
static_assert(sizeof(ShadowResolveConstants) == 63 * sizeof(uint32_t));


struct TranslucentReceiverConstants
{
	math::Vector4 view_depth_row;
	uint32_t instance_begin;
	uint32_t instance_count;
	uint32_t padding[2];
	DirectionalShadowSamplingConstants sampling;
};

static_assert(sizeof(TranslucentReceiverConstants) == 55 * sizeof(uint32_t));


struct ShadowReceiverMaskInputs
{
	const ITexture& depth;
	const ITexture& world_normal;
	const ShadowResolveConstants& resolve;
	const scene::Camera& camera;
	const TranslucentShadowReceivers& translucent;
};


static void storeProjection(DirectionalShadowSamplingConstants& constants, uint32_t cascade, const math::Matrix4x4& projection)
{
	// Orthographic clip W is always 1, so the resolve only needs three rows.
	math::Vector4 (&rows)[3] = constants.light_projection_rows[cascade];
	rows[0] = { projection.m00, projection.m01, projection.m02, projection.m03 };
	rows[1] = { projection.m10, projection.m11, projection.m12, projection.m13 };
	rows[2] = { projection.m20, projection.m21, projection.m22, projection.m23 };
}


static math::Matrix4x4 buildCascadeProjection(const scene::Camera& camera, const math::Vector3& direction,
	float near_depth, float far_depth, float& depth_range, float& texel_size)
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
	texel_size = 2.0f * radius / static_cast<float>(kCascadeSize);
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
	ShadowDepthPipelines depth_pipelines;
	if (!createShadowDepthPipelines(pipeline_state_manager, kDirectionalShadowMapFormat,
		render_device.getInfo().supports_unbounded_srv_tables, depth_pipelines))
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

	ComputePipelineDesc culling_desc{};
	culling_desc.shader_state.shader_name = "csm_caster_culling";
	culling_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 4 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
	culling_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(CascadeCullConstants) / sizeof(uint32_t));
	IPipelineState* culling_pipeline = pipeline_state_manager.createPipelineState(culling_desc);

	IPipelineState* receiver_mask_pipeline = nullptr;
	IPipelineState* translucent_receiver_pipeline = nullptr;
	if (culling_pipeline && render_device.getInfo().supports_wave_operations)
	{
		ComputePipelineDesc receiver_mask_desc{};
		receiver_mask_desc.shader_state.shader_name = "csm_receiver_mask";
		receiver_mask_desc.shader_state.addDefine(L"CSM_RECEIVER_GROUP_SIZE", std::to_wstring(kReceiverGroupSize));
		receiver_mask_desc.shader_state.addDefine(L"CSM_CASCADE_SIZE", std::to_wstring(kCascadeSize));
		receiver_mask_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
		receiver_mask_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(ShadowResolveConstants) / sizeof(uint32_t));
		receiver_mask_pipeline = pipeline_state_manager.createPipelineState(receiver_mask_desc);

		ComputePipelineDesc translucent_receiver_desc{};
		translucent_receiver_desc.shader_state.shader_name = "csm_translucent_receivers";
		translucent_receiver_desc.shader_state.addDefine(L"CSM_CULL_GROUP_SIZE", std::to_wstring(kCullGroupSize));
		translucent_receiver_desc.shader_state.addDefine(L"CSM_CASCADE_SIZE", std::to_wstring(kCascadeSize));
		translucent_receiver_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 1 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
		translucent_receiver_desc.resource_layout_state[1] =
			RootParameter::makeConstants32Bits(0, sizeof(TranslucentReceiverConstants) / sizeof(uint32_t));
		translucent_receiver_pipeline = pipeline_state_manager.createPipelineState(translucent_receiver_desc);
	}

	ITexture::Desc desc = {};
	desc.width = kShadowMapSize;
	desc.height = desc.width;
	desc.format = kDirectionalShadowMapFormat;
	ITexture* shadow_map = render_device.getResourceManager().createTexture(desc);
	ASSERT_MSG_RETURN_NULL(shadow_map, "Failed to allocate the directional shadow map");
	SET_RENDER_OBJECT_DEBUG_NAME(*shadow_map, "DirectionalShadowMap");

	return std::unique_ptr<DirectionalShadowPass>(new DirectionalShadowPass(
		render_device, depth_pipelines, *resolve_pipeline, *shadow_map, culling_pipeline, receiver_mask_pipeline, translucent_receiver_pipeline));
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
	ITexture& depth_texture, const ITexture& world_normal, bool show_shadow_map, bool allow_receiver_culling,
	const StaticMeshDrawList& draws, const ShadowDrawBatchView& batch, const TranslucentShadowReceivers& translucent)
{
	receiver_coverage_ = nullptr;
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
		commands.transitionTexture(depth_texture, EResourceState::kDepthWrite, EResourceState::kShaderResource);
		const math::Matrix4x4 inverse_view_projection = camera.buildInverseViewProjection(camera.getPosition());
		sampling_constants_ = {};
		DirectionalShadowSamplingConstants& constants = sampling_constants_;
		constants.camera_near = camera.getNearPlane();
		constants.camera_far = camera.getFarPlane();
		constants.depth_biases_and_normal_bias.w = light.shadow_normal_bias;
		const float angular_radius = std::clamp(light.shadow_light_angular_radius_degrees, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees);
		switch (light.shadow_filter)
		{
		case scene::EShadowFilter::kUnfiltered:
			constants.light_angular_radius_tangent = kUnfilteredShadowRadius;
			break;
		case scene::EShadowFilter::kPcss:
			constants.light_angular_radius_tangent = std::tan(math::radians(angular_radius));
			break;
		case scene::EShadowFilter::kPcf:
			break;
		}
		const float cascade_far = std::min(light.cascade_shadow_distance, constants.camera_far);
		if (cascade_far > constants.camera_near)
		{
			std::array<math::Matrix4x4, kDirectionalShadowCascadeCount> projections;
			constants.split_depths_and_blend.w = kCascadeBlend;
			const math::Vector3 direction = light.direction_to_light.normalize();
			float split_near = constants.camera_near;
			float overlap_near = split_near;
			float far_texel_size = 0.0f;
			for (uint32_t cascade = 0; cascade < kDirectionalShadowCascadeCount; ++cascade)
			{
				const float fraction = static_cast<float>(cascade + 1) / static_cast<float>(kDirectionalShadowCascadeCount);
				const float uniform = std::lerp(constants.camera_near, cascade_far, fraction);
				const float logarithmic = constants.camera_near * std::pow(cascade_far / constants.camera_near, fraction);
				const float split_far = cascade + 1 == kDirectionalShadowCascadeCount ? cascade_far
					: std::lerp(uniform, logarithmic, kCascadeSplitWeight);
				constants.split_depths_and_blend[cascade] = split_far;
				float depth_range;
				math::Matrix4x4& projection = projections[cascade];
				projection = buildCascadeProjection(camera, direction, overlap_near, split_far, depth_range, far_texel_size);
				storeProjection(constants, cascade, projection);
#ifndef BOREAL_DEPLOY
				volumes_[volume_count_++] = { projection, split_far };
#endif
				constants.depth_biases_and_normal_bias[cascade] = light.shadow_depth_bias / depth_range;
				overlap_near = std::lerp(split_far, split_near, kCascadeBlend);
				split_near = split_far;
			}

			const ShadowResolveConstants resolve{ inverse_view_projection, constants };
			const ShadowReceiverMaskInputs receivers{ depth_texture, world_normal, resolve, camera, translucent };
			const IBuffer* culled_arguments = prepareCascadeDraws(commands, projections, batch,
				allow_receiver_culling && !show_shadow_map ? &receivers : nullptr, far_texel_size);
			PROFILE_GPU(commands, "Shadow cascades");
			commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
			for (uint32_t cascade = 0; cascade < projections.size(); ++cascade)
			{
				PROFILE_GPU(commands, kCascadeZoneNames[cascade]);
				const int32_t x = static_cast<int32_t>((cascade % 2) * kCascadeSize);
				const int32_t y = static_cast<int32_t>((cascade / 2) * kCascadeSize);
				commands.setViewport(static_cast<float>(x), static_cast<float>(y), kCascadeSize, kCascadeSize);
				commands.setScissorRect(x, y, x + static_cast<int32_t>(kCascadeSize), y + static_cast<int32_t>(kCascadeSize));
				ShadowDrawBatchView cascade_batch = batch;
				if (culled_arguments)
				{
					cascade_batch.arguments = culled_arguments;
					for (ShadowDrawRange& range : cascade_batch.ranges)
					{
						range.byte_offset += cascade * static_cast<size_t>(batch.argument_count) * sizeof(IndexedGeometryDraw);
					}
				}
				drawShadowDepth(commands, draws, projections[cascade], depth_pipelines_, cascade_batch);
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
			drawShadowDepth(commands, draws, projection, depth_pipelines_, batch);
		}
		commands.transitionTexture(shadow_map, EResourceState::kDepthWrite, EResourceState::kShaderResource);

		ITexture& visibility = getOutput();
		commands.transitionTexture(visibility, EResourceState::kShaderResource, EResourceState::kRenderTarget);
		recordResolve(commands, depth_texture, world_normal, { inverse_view_projection, constants });
		commands.transitionTexture(visibility, EResourceState::kRenderTarget, EResourceState::kShaderResource);
		commands.transitionTexture(depth_texture, EResourceState::kShaderResource, EResourceState::kDepthWrite);
		commands.transitionTexture(shadow_map, EResourceState::kShaderResource, EResourceState::kDepthWrite);
	}
	render_device_.submitCommandList(commands);
	return has_shadow;
}


void DirectionalShadowPass::recordSubmission(FenceValue fence)
{
	if (active_culling_frame_)
	{
		active_culling_frame_->fence = fence;
		active_culling_frame_ = nullptr;
	}
}


DirectionalShadowPass::~DirectionalShadowPass()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (CullingFrame& frame : culling_frames_)
	{
		if (frame.fence && !render_device_.isDirectQueueComplete(frame.fence))
		{
			render_device_.waitForDirectQueue(frame.fence);
		}
		if (frame.arguments)
		{
			resources.releaseBuffer(*frame.arguments);
		}
		if (frame.receiver_rows)
		{
			resources.releaseBuffer(*frame.receiver_rows);
		}
	}
}


math::Matrix4x4 DirectionalShadowPass::buildLightViewProjection(const scene::DirectionalLight& light) const
{
	const float width = light.shadow_width;
	const math::Vector3 direction = light.direction_to_light.normalize();
	const math::Vector3 up = std::abs(direction.y) < 0.99f ? math::Vector3(0.0f, 1.0f, 0.0f) : math::Vector3(0.0f, 0.0f, 1.0f);
	const math::Vector3& center = light.shadow_center;
	return math::orthographicLH(width, width, 0.0f, 2.0f * width) * math::lookAtLH(center + direction * width, center, up);
}


const IBuffer* DirectionalShadowPass::prepareCascadeDraws(ICommandList& commands,
	const std::array<math::Matrix4x4, kDirectionalShadowCascadeCount>& projections,
	const ShadowDrawBatchView& batch, const ShadowReceiverMaskInputs* receivers, float far_lod_error)
{
	if (!culling_pipeline_ || !batch.arguments || !batch.culling_candidates ||
		batch.candidate_count == 0 || batch.candidate_count > kCullGroupSize * kMaxDispatchGroups)
	{
		return nullptr;
	}
	const auto available = std::ranges::find_if(culling_frames_, [this](const CullingFrame& frame)
	{
		return frame.fence == 0 || render_device_.isDirectQueueComplete(frame.fence);
	});
	if (available == culling_frames_.end())
	{
		return nullptr;
	}
	CullingFrame& frame = *available;
	if (!frame.receiver_rows)
	{
		constexpr EBufferUsage kMaskUsage = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
		frame.receiver_rows = render_device_.getResourceManager().createBuffer({ kReceiverMaskBytes, 0, 0, kMaskUsage });
		if (!frame.receiver_rows)
		{
			return nullptr;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*frame.receiver_rows, "CSM Receiver Mask");
	}
	active_culling_frame_ = &frame;
	const bool use_receiver_mask = receivers && receiver_mask_pipeline_ && buildReceiverMask(commands, *receivers, *frame.receiver_rows);
	const IBuffer* arguments = cullCascadeCasters(commands, projections, batch, frame, use_receiver_mask, far_lod_error);
	if (arguments && use_receiver_mask)
	{
		receiver_coverage_ = frame.receiver_rows;
	}
	return arguments;
}


const IBuffer* DirectionalShadowPass::cullCascadeCasters(ICommandList& commands,
	const std::array<math::Matrix4x4, kDirectionalShadowCascadeCount>& projections,
	const ShadowDrawBatchView& batch, CullingFrame& frame, bool use_receiver_mask, float far_lod_error)
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	const size_t size = static_cast<size_t>(batch.argument_count) * sizeof(IndexedGeometryDraw) * projections.size();
	if (!frame.arguments || frame.arguments->getDesc().size < size)
	{
		constexpr EBufferUsage kCullOutputUsage = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		IBuffer* arguments = resources.createBuffer({ size, 0, sizeof(IndexedGeometryDraw), kCullOutputUsage });
		if (!arguments)
		{
			return nullptr;
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*arguments, "CSM Culled Indirect Commands");
		if (frame.arguments)
		{
			resources.releaseBuffer(*frame.arguments);
		}
		frame.arguments = arguments;
	}

	const UploadAllocation upload = commands.allocateUpload(sizeof(CascadeCullUpload));
	if (!upload.isValid() || upload.offset > UINT32_MAX - sizeof(CascadeCullUpload))
	{
		return nullptr;
	}
	CascadeCullUpload data{};
	for (size_t cascade = 0; cascade < projections.size(); ++cascade)
	{
		data.frustums[cascade] = extractCullingFrustum(projections[cascade]);
	}
	for (size_t range = 0; range < batch.ranges.size(); ++range)
	{
		const ShadowDrawRange& source = batch.ranges[range];
		data.range_headers[range] = source.draw_count ? static_cast<uint32_t>(source.byte_offset / sizeof(IndexedGeometryDraw)) : UINT32_MAX;
	}
	std::memcpy(upload.data, &data, sizeof(data));

	IBuffer& arguments = *frame.arguments;
	commands.setPipelineState(*culling_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(batch.arguments), DescriptorResource::bufferSRV(batch.culling_candidates),
		DescriptorResource::bufferSRV(upload.buffer), DescriptorResource::bufferSRV(frame.receiver_rows),
		DescriptorResource::bufferUAV(&arguments) });
	if (commands.hasDescriptorBindingFailure())
	{
		return nullptr;
	}
	PROFILE_GPU(commands, "Cull cascade casters");
	commands.transitionBuffer(arguments, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	const CascadeCullConstants constants{
		static_cast<uint32_t>(upload.offset), batch.candidate_count, batch.argument_count, 1, use_receiver_mask, far_lod_error };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.dispatch(1, 1, 1);
	commands.bufferUavBarrier(arguments);
	const uint32_t reset_counts = 0;
	commands.setComputeRoot32BitConstants(1, 1, &reset_counts, 3);
	commands.dispatch((batch.candidate_count + kCullGroupSize - 1) / kCullGroupSize, kDirectionalShadowCascadeCount, 1);
	commands.transitionBuffer(arguments, EResourceState::kUnorderedAccess, EResourceState::kIndirectArgument);
	return &arguments;
}


bool DirectionalShadowPass::buildReceiverMask(ICommandList& commands, const ShadowReceiverMaskInputs& receivers, IBuffer& receiver_rows) const
{
	const TranslucentShadowReceivers& translucent = receivers.translucent;
	if (translucent.count != 0 &&
		(!translucent.instances || !translucent_receiver_pipeline_ || translucent.count > kCullGroupSize * kMaxDispatchGroups))
	{
		return false;
	}

	PROFILE_GPU(commands, "Build shadow receiver mask");
	commands.setPipelineState(*receiver_mask_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&receivers.depth), DescriptorResource::textureSRV(&receivers.world_normal),
		DescriptorResource::bufferUAV(&receiver_rows) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}
	commands.transitionBuffer(receiver_rows, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	bool mask_complete = commands.clearBufferUavUint(receiver_rows, 0);
	if (mask_complete)
	{
		commands.bufferUavBarrier(receiver_rows);
		commands.setComputeRoot32BitConstants(1, sizeof(receivers.resolve) / sizeof(uint32_t), &receivers.resolve);
		commands.dispatch((receivers.depth.getWidth() + kReceiverGroupSize - 1) / kReceiverGroupSize,
			(receivers.depth.getHeight() + kReceiverGroupSize - 1) / kReceiverGroupSize, 1);
	}
	if (mask_complete && translucent.count != 0)
	{
		commands.setPipelineState(*translucent_receiver_pipeline_);
		commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(translucent.instances), DescriptorResource::bufferUAV(&receiver_rows) });
		mask_complete = !commands.hasDescriptorBindingFailure();
		if (mask_complete)
		{
			const math::Matrix4x4& view = receivers.camera.getViewMatrix();
			const TranslucentReceiverConstants constants{ { view.m20, view.m21, view.m22, view.m23 },
				translucent.begin, translucent.count, {}, receivers.resolve.sampling };
			commands.bufferUavBarrier(receiver_rows);
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch((translucent.count + kCullGroupSize - 1) / kCullGroupSize, kDirectionalShadowCascadeCount, 1);
		}
	}
	commands.transitionBuffer(receiver_rows, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	return mask_complete;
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


DirectionalShadowPass::DirectionalShadowPass(IRenderDevice& render_device, const ShadowDepthPipelines& depth_pipelines,
	IPipelineState& resolve_pipeline, ITexture& shadow_map, IPipelineState* culling_pipeline,
	IPipelineState* receiver_mask_pipeline, IPipelineState* translucent_receiver_pipeline)
	: render_device_(render_device)
	, depth_pipelines_(depth_pipelines)
	, resolve_pipeline_(resolve_pipeline)
	, shadow_map_(shadow_map)
	, culling_pipeline_(culling_pipeline)
	, receiver_mask_pipeline_(receiver_mask_pipeline)
	, translucent_receiver_pipeline_(translucent_receiver_pipeline)
{}


}  // namespace render
