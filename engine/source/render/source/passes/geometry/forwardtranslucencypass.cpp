#include "forwardtranslucencypass.hpp"

#include "deferredrenderformats.hpp"
#include "framecontext.hpp"
#include "geometry.hpp"
#include "passes/lighting/lighting.hpp"
#include "passes/lighting/shadows/directionalshadowpass.hpp"
#include "culling/gpumeshcullingpass.hpp"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>

#include <algorithm>
#include <unordered_map>


namespace render {

namespace {

struct ForwardLightingConstants
{
	math::Vector3 direction_to_light{};
	float diffuse_ibl_intensity = 0.0f;
	math::Vector3 light_gain{};
	uint32_t has_directional_shadows = 0;
	DirectionalShadowSamplingConstants shadow{};
};

constexpr size_t kLightingBufferSize = 256;
constexpr uint32_t kMaxGpuDraws = 1024;
constexpr uint32_t kDrawIndexRootParameter = 4;
constexpr uint32_t kMatrixWords = sizeof(math::Matrix4x4) / sizeof(uint32_t);
struct TranslucentSortConstants
{
	math::Vector3 view_forward;
	uint32_t opaque_count;
	uint32_t translucent_count;
};
static_assert(sizeof(TranslucentSortConstants) == 5 * sizeof(uint32_t));
static_assert(sizeof(ForwardLightingConstants) == 55 * sizeof(uint32_t));
static_assert(sizeof(ForwardLightingConstants) <= kLightingBufferSize);

}  // namespace


std::unique_ptr<ForwardTranslucencyPass> ForwardTranslucencyPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "forward_translucency";
	desc.shader_state.shader_stages = EGraphicsShaderStage::kVertex | EGraphicsShaderStage::kPixel;
	desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRGB32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kNormal, ETextureFormat::kRGB32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTangent, ETextureFormat::kRGBA32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 32, 0);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 4 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 4, 1 }, DescriptorRange{ DescriptorType::kCBV, 2, 1 } });
	desc.output_merger_state.addRenderTarget(kSceneLightingFormat, EBlendMode::kAlpha);
	desc.output_merger_state.depth_stencil.format = kSceneDepthFormat;
	desc.output_merger_state.depth_stencil.depth_write = false;
	desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLessEqual;
	StaticMeshPipelines pipelines;
	if (!createStaticMeshPipelines(pipeline_state_manager, desc, pipelines))
	{
		return nullptr;
	}
	std::unique_ptr<ForwardTranslucencyPass> pass(new ForwardTranslucencyPass(render_device, pipelines));
	if (render_device.getInfo().supports_unbounded_srv_tables)
	{
		desc.shader_state.addDefine(L"BOREAL_GPU_TRANSLUCENCY", L"1");
		desc.rasterizer_state.cull_mode = ECullMode::kNone;
		desc.rasterizer_state.front_counter_clockwise = false;
		desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, kMatrixWords + 1);
		desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 2, 1 },
			DescriptorRange{ DescriptorType::kSRV, 4, 1 }, DescriptorRange{ DescriptorType::kCBV, 2, 1 } });
		desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 2 } });
		desc.resource_layout_state[3] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		desc.resource_layout_state[kDrawIndexRootParameter] = RootParameter::makeConstants32Bits(3, 1);
		desc.indirect_draw_index_root_parameter = kDrawIndexRootParameter;
		pass->indirect_pipeline_ = pipeline_state_manager.createPipelineState(desc);

		ComputePipelineDesc sort_desc = {};
		sort_desc.shader_state.shader_name = "translucent_sort";
		sort_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
			DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 } });
		sort_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(TranslucentSortConstants) / sizeof(uint32_t));
		pass->sort_pipeline_ = pipeline_state_manager.createPipelineState(sort_desc);
	}

	IBuffer::Desc lighting_desc = {};
	lighting_desc.size = kLightingBufferSize;
	lighting_desc.usage = EBufferUsage::kConstant;
	GpuResourceManager& resources = render_device.getResourceManager();
	for (UniqueBuffer& buffer : pass->lighting_buffers_)
	{
		buffer = resources.createUniqueBuffer(lighting_desc, EGpuMemoryGroup::kGeometry);
		ASSERT_MSG_RETURN_NULL(buffer, "Failed to allocate forward lighting constants");
		SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "ForwardLightingConstants");
	}

	if (pass->indirect_pipeline_ && pass->sort_pipeline_)
	{
		constexpr EBufferUsage kUpload = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
		constexpr EBufferUsage kIndirect = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
		static_assert(sizeof(ForwardMaterial) == 11 * sizeof(uint32_t));
		static_assert(sizeof(IndexedGeometryDraw) == 14 * sizeof(uint32_t));
		for (IndirectFrame& frame : pass->indirect_frames_)
		{
			frame.templates = resources.createUniqueBuffer({ kMaxGpuDraws * sizeof(IndexedGeometryDraw), 0, sizeof(IndexedGeometryDraw), kUpload },
				EGpuMemoryGroup::kGeometry);
			frame.materials = resources.createUniqueBuffer({ kMaxGpuDraws * sizeof(ForwardMaterial), 0, sizeof(ForwardMaterial), kUpload },
				EGpuMemoryGroup::kGeometry);
			frame.arguments = resources.createUniqueBuffer({
				(kMaxGpuDraws + 1) * sizeof(IndexedGeometryDraw), 0, sizeof(IndexedGeometryDraw), kIndirect }, EGpuMemoryGroup::kGeometry);
			if (frame.arguments)
			{
				SET_RENDER_OBJECT_DEBUG_NAME(*frame.arguments, "Sorted Translucency Draws");
			}
		}
	}
	return pass;
}


void ForwardTranslucencyPass::execute(const FrameContext& frame, const GeometryFrame& geometry, const LightingResult& lighting)
{
	if (lighting.draw_translucency)
	{
		const auto* irradiance = frame.prepared.environment.diffuse_irradiance;
		const ForwardTranslucencyInputs inputs = {
			irradiance ? *irradiance : frame.resources.white(),
			irradiance ? frame.scene.getDiffuseIblIntensity() : 0.0f,
			frame.gbuffer.depth, lighting.scene_color,
			lighting.shadows.atlasOr(frame.resources.white()), lighting.shadows.sampling()
		};
		draw(frame.prepared.draws.translucent, frame.view.camera, frame.scene.getDirectionalLight(), inputs,
			frame.settings.passes.geometry.gpu_sorting ? geometry.gpuMeshes() : nullptr,
			frame.prepared.snapshot_version, frame.prepared.translucent_version);
	}
}


void ForwardTranslucencyPass::draw(const StaticMeshDrawList& translucent_draws, const scene::Camera& camera,
	const scene::DirectionalLight& light, const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput* culling,
	uint64_t geometry_version, uint64_t transform_version)
{
	PROFILE_CPU("Forward translucency");
#ifndef BOREAL_DEPLOY
	scheduled_gpu_sort_ = false;
#endif

	ForwardLightingConstants lighting = {};
	lighting.diffuse_ibl_intensity = inputs.diffuse_ibl_intensity;
	if (light.enabled && light.intensity > 0.0f && light.direction_to_light.lengthSq() > 0.0f)
	{
		lighting.direction_to_light = light.direction_to_light.normalize();
		lighting.light_gain = math::Vector3::max(light.color, math::Vector3{}) * light.intensity;
	}

	if (inputs.shadow_constants)
	{
		lighting.has_directional_shadows = 1;
		lighting.shadow = *inputs.shadow_constants;
	}

	const FenceValue previous_use = lighting_fences_[lighting_slot_];
	if (previous_use != 0 && !render_device_.isDirectQueueComplete(previous_use))
	{
		render_device_.waitForDirectQueue(previous_use);
	}
	IBuffer& lighting_buffer = *lighting_buffers_[lighting_slot_];
	used_this_frame_ = true;
	lighting_buffer.upload(&lighting, sizeof(lighting));

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Forward translucency");
	if (inputs.shadow_constants)
	{
		commands.requireTextureState(inputs.shadow_atlas, EResourceState::kShaderResource);
	}
	commands.requireTextureState(inputs.scene_color_hdr, EResourceState::kRenderTarget);
	commands.requireTextureState(inputs.opaque_depth, EResourceState::kDepthWrite);
	commands.setRenderTargets({ &inputs.scene_color_hdr }, &inputs.opaque_depth);
	commands.setFullscreenViewport(inputs.scene_color_hdr);
	if (!culling || !drawGpuSorted(commands, translucent_draws, camera, inputs, *culling, geometry_version))
	{
		PROFILE_GPU(commands, "Raster translucency");
		const math::Vector3 sort_axis = getViewDepthAxis(camera.getViewMatrix());
		if (fallback_snapshot_version_ != transform_version || fallback_sort_axis_ != sort_axis)
		{
			fallback_order_ = sortTranslucentDraws(translucent_draws, sort_axis);
			fallback_snapshot_version_ = transform_version;
			fallback_sort_axis_ = sort_axis;
		}
		IPipelineState* current_pipeline = nullptr;
		const math::Matrix4x4& view_projection = camera.getViewProjectionMatrix();
		for (uint32_t draw_index : fallback_order_)
		{
			const StaticMeshDraw& draw = translucent_draws[draw_index];
			IPipelineState& pipeline = pipelines_.getPipeline(draw);
			if (current_pipeline != &pipeline)
			{
				commands.setPipelineState(pipeline);
				commands.setDescriptorSet(3, {
					DescriptorResource::textureSRV(&inputs.shadow_atlas), DescriptorResource::bufferCBV(&lighting_buffer) });
				current_pipeline = &pipeline;
			}
			drawStaticMeshForward(commands, draw, view_projection, inputs.diffuse_irradiance);
		}
	}
	commands.requireTextureState(inputs.scene_color_hdr, EResourceState::kShaderResource);
	render_device_.submitCommandList(commands);
}


void ForwardTranslucencyPass::recordSubmission(FenceValue fence)
{
	if (!used_this_frame_ || fence == 0)
	{
		return;
	}
	used_this_frame_ = false;
	lighting_fences_[lighting_slot_] = fence;
	lighting_slot_ = (lighting_slot_ + 1) % kBackBufferCount;
}


ForwardTranslucencyPass::~ForwardTranslucencyPass()
{
	const FenceValue last_use = *std::max_element(lighting_fences_.begin(), lighting_fences_.end());
	if (last_use != 0 && !render_device_.isDirectQueueComplete(last_use))
	{
		render_device_.waitForDirectQueue(last_use);
	}
}


ForwardTranslucencyPass::ForwardTranslucencyPass(IRenderDevice& render_device, const StaticMeshPipelines& pipelines)
	: render_device_(render_device)
	, pipelines_(pipelines)
{}

bool ForwardTranslucencyPass::drawGpuSorted(ICommandList& commands, const StaticMeshDrawList& draws, const scene::Camera& camera,
	const ForwardTranslucencyInputs& inputs, const GpuMeshCullingOutput& culling, uint64_t geometry_version)
{
	IndirectFrame& frame = indirect_frames_[lighting_slot_];
	if (!frame.arguments || !frame.templates || !frame.materials || draws.empty() || draws.size() > kMaxGpuDraws)
	{
		return false;
	}
	if (draw_templates_.empty() || cached_geometry_version_ != geometry_version)
	{
		cacheGpuDraws(commands, draws, geometry_version);
	}
	if (frame.geometry_version != geometry_version)
	{
		frame.templates->upload(draw_templates_.data(), draw_templates_.size() * sizeof(IndexedGeometryDraw));
		frame.materials->upload(materials_.data(), materials_.size() * sizeof(ForwardMaterial));
		frame.geometry_version = geometry_version;
	}

	commands.setPipelineState(*sort_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&culling.transforms), DescriptorResource::bufferSRV(&culling.visible_indices),
		DescriptorResource::bufferSRV(frame.templates.get()), DescriptorResource::bufferUAV(frame.arguments.get()) });
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}
	const uint32_t draw_count = static_cast<uint32_t>(draws.size());
	{
		PROFILE_GPU(commands, "Sort visible translucent draws");
#ifndef BOREAL_DEPLOY
		scheduled_gpu_sort_ = true;
#endif
		const TranslucentSortConstants constants{ getViewDepthAxis(camera.getViewMatrix()), culling.opaque_count, draw_count };
		commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
		commands.requireBufferState(*frame.arguments, EResourceState::kUnorderedAccess);
		commands.dispatch(1, 1, 1);
		commands.requireBufferState(*frame.arguments, EResourceState::kIndirectArgument);
	}

	commands.setPipelineState(*indirect_pipeline_);
	commands.setDescriptorSet(1, { DescriptorResource::textureSRV(&inputs.diffuse_irradiance), DescriptorResource::textureSRV(&inputs.shadow_atlas),
		DescriptorResource::bufferCBV(lighting_buffers_[lighting_slot_].get()) });
	commands.setDescriptorSet(2, { DescriptorResource::bufferSRV(&culling.transforms), DescriptorResource::bufferSRV(frame.materials.get()) });
	commands.setDescriptorSet(3, material_textures_);
	if (commands.hasDescriptorBindingFailure())
	{
		return false;
	}
	PROFILE_GPU(commands, "Raster translucency");
	commands.setGraphicsRoot32BitConstants(0, kMatrixWords, &camera.getViewProjectionMatrix());
	commands.setGraphicsRoot32BitConstants(0, 1, &culling.opaque_count, kMatrixWords);
	commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
	commands.drawIndexedGeometryIndirect(*frame.arguments, draw_count);
	return true;
}


void ForwardTranslucencyPass::cacheGpuDraws(const ICommandList& commands, const StaticMeshDrawList& draws, uint64_t geometry_version)
{
	draw_templates_.clear();
	materials_.clear();
	material_textures_.clear();
	draw_templates_.reserve(draws.size());
	materials_.reserve(draws.size());
	std::unordered_map<const RenderMesh*, uint32_t> texture_slots;
	for (const StaticMeshDraw& draw : draws)
	{
		const RenderMesh& mesh = draw.mesh;
		const auto [slot, inserted] = texture_slots.try_emplace(&mesh, static_cast<uint32_t>(material_textures_.size()));
		if (inserted)
		{
			material_textures_.push_back(DescriptorResource::textureSRV(mesh.base_color_texture));
			material_textures_.push_back(DescriptorResource::textureSRV(mesh.emissive_texture));
			material_textures_.push_back(DescriptorResource::textureSRV(mesh.occlusion_texture));
		}
		const MaterialConstants& material = mesh.material;
		ForwardMaterial& gpu_material = materials_.emplace_back();
		std::copy_n(material.base_color_factor, gpu_material.base_color_factor.size(), gpu_material.base_color_factor.begin());
		std::copy_n(material.emissive_factor, gpu_material.emissive_factor.size(), gpu_material.emissive_factor.begin());
		gpu_material.occlusion_strength = material.occlusion_strength;
		gpu_material.flags = material.flags;
		gpu_material.first_texture = slot->second;
		gpu_material.double_sided = mesh.double_sided ? 1u : 0u;
		const IndexedGeometryArguments geometry = commands.getIndexedGeometryArguments(*mesh.vertex_buffer, mesh.vertex_stride, *mesh.index_buffer);
		draw_templates_.push_back({ geometry, static_cast<uint32_t>(draw_templates_.size()), mesh.index_count, 1, 0, 0, 0 });
	}
	cached_geometry_version_ = geometry_version;
}

}  // namespace render
