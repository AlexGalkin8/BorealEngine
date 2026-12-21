#include "gbufferpass.hpp"

#include "deferredrenderformats.hpp"
#include "frameresources.hpp"
#include "rendermeshcache.hpp"
#include "renderer.h"
#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/profiler.h>


namespace render {

namespace {

bool createDepthVariants(IPipelineStateManager& pipeline_state_manager, GraphicsPipelineDesc desc,
	StaticMeshPipelines& equal_depth, StaticMeshPipelines& write_depth)
{
	desc.output_merger_state.depth_stencil.depth_write = false;
	desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kEqual;
	if (!createStaticMeshPipelines(pipeline_state_manager, desc, equal_depth))
	{
		return false;
	}
	desc.output_merger_state.depth_stencil.depth_write = true;
	desc.output_merger_state.depth_stencil.depth_func = EDepthFunc::kLess;
	return createStaticMeshPipelines(pipeline_state_manager, desc, write_depth);
}

}  // namespace


std::unique_ptr<GBufferPass> GBufferPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	std::unique_ptr<GBufferPass> pass(new GBufferPass(render_device));
	Pipelines& equal = pass->equal_depth_;
	Pipelines& write = pass->write_depth_;
	GraphicsPipelineDesc desc = makeStaticMeshPipelineDesc("gbuffer");
	configureStaticMeshMaterialPipeline(desc);
	desc.output_merger_state.addRenderTarget(kGBufferBaseColorFormat);
	desc.output_merger_state.addRenderTarget(kGBufferNormalFormat);
	desc.output_merger_state.addRenderTarget(kGBufferMaterialFormat);
	desc.output_merger_state.addRenderTarget(kGBufferMotionFormat);
	desc.output_merger_state.addRenderTarget(kGBufferGeometricNormalFormat);
	desc.output_merger_state.addRenderTarget(kGBufferEmissiveFormat);
	desc.output_merger_state.addRenderTarget(kGBufferSpecularFormat);
	if (!createDepthVariants(pipeline_state_manager, desc, equal.meshes, write.meshes))
	{
		return nullptr;
	}

	GraphicsPipelineDesc foliage = desc;
	foliage.shader_state.addDefine(L"BOREAL_FOLIAGE", L"1");
	foliage.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, kMeshMaterialTextureCount + 1 } });
	if (!createDepthVariants(pipeline_state_manager, foliage, equal.foliage, write.foliage))
	{
		return nullptr;
	}

	GraphicsPipelineDesc terrain = desc;
	terrain.shader_state.shader_name = "gbuffer_terrain";
	terrain.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, sizeof(math::Matrix4x4) / sizeof(uint32_t), 0);
	terrain.resource_layout_state[1] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 * kMeshMaterialTextureCount } });
	terrain.resource_layout_state[4] = RootParameter::makeConstants32Bits(3, sizeof(TerrainCoverConstants) / sizeof(uint32_t), 0);
	if (!createDepthVariants(pipeline_state_manager, terrain, equal.terrain, write.terrain))
	{
		return nullptr;
	}

	if (!render_device.getInfo().supports_wave_operations)
	{
		return pass;
	}
	desc.resource_layout_state = {};
	configureGpuMeshConstants(desc);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 7 } });
	desc.resource_layout_state[2] = RootParameter::makeConstants32Bits(1, sizeof(MaterialConstants) / sizeof(uint32_t));
	pass->gpu_instances_ = createDepthVariants(pipeline_state_manager, desc, equal.gpu_meshes, write.gpu_meshes);
	if (pass->gpu_instances_ && render_device.getInfo().supports_unbounded_srv_tables)
	{
		desc.shader_state.addDefine(L"BOREAL_GPU_GBUFFER", L"1");
		desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 5, 3 } });
		desc.resource_layout_state[2] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 8, UINT32_MAX } });
		configureIndirectMeshDraw(desc);
		pass->batching_ = createDepthVariants(pipeline_state_manager, desc, equal.batched, write.batched);
	}
	return pass;
}


void GBufferPass::execute(const GBufferTargets& targets, std::span<const StaticMeshDraw> draws, const TerrainMeshes& terrain,
	const math::Matrix4x4& view_projection, const GpuMeshCullingOutput* gpu_meshes, const MeshMotionFrame& motion_frame,
	const MeshLodView& lod_view, const GeometrySettings& geometry)
{
	const char* name = geometry.gbuffer ? "G-buffer" : "Clear G-buffer";
	PROFILE_CPU(name);
	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, name);
	const auto colors = { &targets.base_color, &targets.normal, &targets.material, &targets.motion,
		&targets.geometric_normal, &targets.emissive, &targets.specular };
	for (ITexture* color : colors)
	{
		commands.transitionTexture(*color, EResourceState::kShaderResource, EResourceState::kRenderTarget);
	}
	commands.setRenderTargets(colors, &targets.depth);
	for (ITexture* color : colors)
	{
		commands.clearRenderTarget(*color, 0.0f, 0.0f, 0.0f, 0.0f);
	}
	if (!geometry.depth_prepass)
	{
		commands.clearDepthStencil(targets.depth);
	}
	if (geometry.gbuffer)
	{
		const Pipelines& pipelines = geometry.depth_prepass ? equal_depth_ : write_depth_;
		commands.setFullscreenViewport(targets.depth);
		if (gpu_meshes)
		{
			drawGpuMeshInstances(commands, *gpu_meshes, view_projection, pipelines.gpu_meshes, nullptr, batching_ ? &pipelines.batched : nullptr);
		}
		const size_t terrain_count = terrain.meshes.size();
		drawStaticMeshGBuffer(commands, draws.first(draws.size() - terrain_count), view_projection, pipelines.meshes, pipelines.foliage,
			motion_frame, &lod_view);
		drawTerrainGBuffer(commands, draws.last(terrain_count), view_projection, pipelines.terrain, terrain);
	}
	for (ITexture* color : colors)
	{
		commands.transitionTexture(*color, EResourceState::kRenderTarget, EResourceState::kShaderResource);
	}
	render_device_.submitCommandList(commands);
}

}  // namespace render
