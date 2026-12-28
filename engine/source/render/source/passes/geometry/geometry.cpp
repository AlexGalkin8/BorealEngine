#include "geometry.hpp"

#include "depthprepass.hpp"
#include "gbufferpass.hpp"
#include "meshdecalpass.hpp"
#include "interface/renderdevice.h"
#include "framecontext.hpp"
#include "rendergraph/framegraph.hpp"
#include "interface/texture.h"
#include "passes/depthpyramids.hpp"

#include <engine/render/rendersettings.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>


namespace render {

namespace {

size_t recordingLists(const GpuMeshCullingOutput* gpu, size_t direct_count, bool depth)
{
	// Estimate CPU submissions, not instances. A packed range costs one
	// ExecuteIndirect even when it contains thousands of visible meshes.
	size_t draws = direct_count;
	if (gpu)
	{
		draws = gpu->batches.size();
		if (depth && gpu->draw_commands)
		{
			for (const auto& range : gpu->depth_ranges)
				if (range.draw_count) draws -= range.draw_count - 1;
		}
		else if (!depth && gpu->gbuffer_materials) draws = gpu->gbuffer_draw_calls;
	}
	char mode[8]{};
	size_t size = 0;
	if (getenv_s(&size, mode, sizeof(mode), "BOREAL_GEOMETRY_RECORDING") == 0)
	{
		if (std::string_view(mode) == "off") return 1;
		if (std::string_view(mode) == "2") return 2;
		if (std::string_view(mode) == "4") return 4;
	}
	// On the measured direct path, a second list paid off on Sponza.
	// More lists increased recording latency. Keep wider splits opt-in.
	constexpr size_t kMinParallelDraws = 256;
	return draws >= kMinParallelDraws ? 2 : 1;
}


MeshLodView makeLodView(const FrameContext& inputs)
{
	const math::Matrix4x4& view = inputs.view.camera.getViewMatrix();
	const math::Matrix4x4& projection = inputs.view.camera.getProjectionMatrix();
	const float projection_scale_x = std::abs(projection.m00) * static_cast<float>(inputs.settings.render_width);
	const float projection_scale_y = std::abs(projection.m11) * static_cast<float>(inputs.settings.render_height);
	const auto& geometry = inputs.settings.passes.geometry;
	// CPU and GPU LOD selection compare projected error against a unit threshold.
	const float lod_scale = 0.5f * std::max(projection_scale_x, projection_scale_y) / std::clamp(geometry.lod_error_pixels, 1.0f, 4.0f);
	return { { view.m20, view.m21, view.m22, view.m23 }, lod_scale, inputs.view.camera.getNearPlane() };
}

}  // namespace


std::unique_ptr<Geometry> Geometry::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	auto depth = DepthPrepass::create(device, pipelines);
	if (!depth)
	{
		return nullptr;
	}
	auto gbuffer = GBufferPass::create(device, pipelines);
	if (!gbuffer)
	{
		return nullptr;
	}
	std::unique_ptr<GpuMeshCullingPass> mesh_culling;
	if (depth->supportsGpuInstances() && gbuffer->supportsGpuInstances())
	{
		mesh_culling = GpuMeshCullingPass::create(device, pipelines);
	}
	auto decals = std::make_unique<MeshDecalPass>(device.getResourceManager(), pipelines);
	return std::unique_ptr<Geometry>(new Geometry(std::move(depth), std::move(gbuffer), std::move(mesh_culling), std::move(decals)));
}


Geometry::Geometry(std::unique_ptr<DepthPrepass> depth, std::unique_ptr<GBufferPass> gbuffer,
	std::unique_ptr<GpuMeshCullingPass> mesh_culling, std::unique_ptr<MeshDecalPass> decals)
	: depth_(std::move(depth))
	, gbuffer_(std::move(gbuffer))
	, mesh_culling_(std::move(mesh_culling))
	, decals_(std::move(decals))
{}


Geometry::~Geometry() = default;


bool Geometry::addPasses(FrameGraph& frame_graph, const FrameContext& inputs, GeometryFrame& frame)
{
	const auto& prepared = inputs.prepared;
	const auto& settings = inputs.settings.passes.geometry;
	const auto view_projection = inputs.view.camera.getViewProjectionMatrix();
	const std::span<const StaticMeshDraw> opaque = prepared.draws.opaque;
	frame.lod_view = makeLodView(inputs);
	frame.use_gpu_culling = mesh_culling_ && settings.gpu_mesh_culling &&
		(settings.depth_prepass || settings.gbuffer || (settings.forward_translucency && !prepared.draws.translucent.empty()));
#ifndef BOREAL_DEPLOY
	if (mesh_culling_ && !frame.use_gpu_culling)
	{
		mesh_culling_->resetStats();
	}
#endif
	const GpuMeshDrawSettings draw_settings{
		.sort_depth = settings.gpu_sorting && (settings.depth_prepass || settings.gbuffer),
		.batch_depth = settings.depth_prepass,
		.batch_gbuffer = settings.gbuffer && gbuffer_->supportsBatching(),
	};
	const auto add_culling = [&](bool occlusion)
	{
		return mesh_culling_->addPasses(frame_graph, frame.culling, opaque.first(prepared.opaque_mesh_count), prepared.draws.translucent,
			view_projection, frame.lod_view, prepared.motion, prepared.snapshot_version, prepared.instance_version, prepared.transform_updates,
			draw_settings, inputs.resources.white(), occlusion);
	};
	if (frame.use_gpu_culling && !add_culling(false)) return false;

	// GPU culling can fall back to direct draws during execution.
	const auto camera_draws = [&, opaque]
	{
		return frame.gpuMeshes() ? opaque.subspan(prepared.opaque_mesh_count) : opaque;
	};
	if (settings.depth_prepass && !frame_graph.graph.addPass("Depth prepass", [&](RenderGraphBuilder& builder)
	{
		if (frame.use_gpu_culling) frame_graph.readDraws(builder);
		builder.splitRaster([&frame, camera_draws] { return recordingLists(frame.gpuMeshes(), camera_draws().size(), true); });
		builder.write(frame_graph.depth, EResourceState::kDepthWrite);
	}, [&, this, camera_draws, view_projection](RenderGraphContext& context)
	{
		depth_->record({ context.list_index, context.list_count }, context.commands,
			context.getTexture(frame_graph.depth), camera_draws(), view_projection, frame.gpuMeshes(), frame.lod_view);
	})) return false;

	if (frame.use_gpu_culling && settings.depth_prepass && settings.gbuffer && settings.gpu_occlusion_culling)
	{
		if (!inputs.depth_pyramids.addOcclusion(frame_graph)) return false;
		if (frame_graph.occlusion_pyramid && !add_culling(true)) return false;
	}

	if (!frame_graph.graph.addPass(settings.gbuffer ? "G-buffer" : "Clear G-buffer", [&](RenderGraphBuilder& builder)
	{
		if (frame.use_gpu_culling) frame_graph.readDraws(builder);
		if (settings.gbuffer)
			builder.splitRaster([&frame, camera_draws] { return recordingLists(frame.gpuMeshes(), camera_draws().size(), false); });
		if (settings.depth_prepass) builder.read(frame_graph.depth);
		builder.write(frame_graph.depth, EResourceState::kDepthWrite);
		for (auto color : frame_graph.colors) builder.write(color, EResourceState::kRenderTarget);
	}, [&, this, camera_draws, view_projection](RenderGraphContext& context)
	{
		gbuffer_->record({ context.list_index, context.list_count }, context.commands, inputs.resources.getGBuffer(),
			camera_draws(), prepared.terrain, view_projection,
			frame.gpuMeshes(), prepared.motion, frame.lod_view, settings);
	})) return false;
	return decals_->addPasses(frame_graph, inputs, settings.gbuffer);
}


void Geometry::recordSubmission(FenceValue fence)
{
	decals_->recordSubmission(fence);
	if (mesh_culling_)
	{
		mesh_culling_->recordSubmission(fence);
	}
}


#ifndef BOREAL_DEPLOY
std::optional<GpuMeshCullingStats> Geometry::getCullingStats() const
{
	return mesh_culling_ ? mesh_culling_->getStats() : std::nullopt;
}
#endif

}  // namespace render
