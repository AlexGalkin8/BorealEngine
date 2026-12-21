#include "geometry.hpp"

#include "depthprepass.hpp"
#include "gbufferpass.hpp"
#include "frameresources.hpp"
#include "interface/texture.h"
#include "passes/screenspacedepthpyramid.hpp"

#include <engine/render/rendersettings.h>
#include <engine/scene/camera.h>

#include <algorithm>
#include <cmath>
#include <utility>


namespace render {

namespace {

MeshLodView makeLodView(const GeometryInputs& inputs)
{
	const math::Matrix4x4& view = inputs.camera.getViewMatrix();
	const math::Matrix4x4& projection = inputs.camera.getProjectionMatrix();
	const float projection_scale_x = std::abs(projection.m00) * static_cast<float>(inputs.gbuffer.depth.getWidth());
	const float projection_scale_y = std::abs(projection.m11) * static_cast<float>(inputs.gbuffer.depth.getHeight());
	const auto& geometry = inputs.settings;
	// CPU and GPU LOD selection compare projected error against a unit threshold.
	const float lod_scale = 0.5f * std::max(projection_scale_x, projection_scale_y) / std::clamp(geometry.lod_error_pixels, 1.0f, 4.0f);
	return { { view.m20, view.m21, view.m22, view.m23 }, lod_scale, inputs.camera.getNearPlane() };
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
	return std::unique_ptr<Geometry>(new Geometry(device, std::move(depth), std::move(gbuffer), std::move(mesh_culling)));
}


Geometry::Geometry(IRenderDevice& device, std::unique_ptr<DepthPrepass> depth, std::unique_ptr<GBufferPass> gbuffer,
	std::unique_ptr<GpuMeshCullingPass> mesh_culling)
	: device_(device)
	, depth_(std::move(depth))
	, gbuffer_(std::move(gbuffer))
	, mesh_culling_(std::move(mesh_culling))
{}


Geometry::~Geometry() = default;


const ITexture* Geometry::buildOcclusionDepth(ITexture& depth)
{
	if (!occlusion_initialized_)
	{
		occlusion_depth_ = ScreenSpaceDepthPyramid::create(device_, true);
		occlusion_initialized_ = true;
	}
	return occlusion_depth_ ? occlusion_depth_->execute(depth, "GPU occlusion depth hierarchy") : nullptr;
}


void Geometry::execute(const GeometryInputs& inputs, GeometryFrame& frame)
{
	const auto& settings = inputs.settings;
	const auto& view_projection = inputs.camera.getViewProjectionMatrix();
	const std::span<const StaticMeshDraw> opaque = inputs.draws.opaque;
	frame.lod_view = makeLodView(inputs);
	frame.culling.reset();
	frame.use_gpu_culling = mesh_culling_ && settings.gpu_mesh_culling &&
		(settings.depth_prepass || settings.gbuffer || (settings.forward_translucency && !inputs.draws.translucent.empty()));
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
	const auto cull = [&](const ITexture* hierarchy)
	{
		const auto result = mesh_culling_->execute(opaque.first(inputs.opaque_mesh_count), inputs.draws.translucent,
			view_projection, frame.lod_view, inputs.motion, inputs.snapshot_version, inputs.instance_version, inputs.transform_updates,
			draw_settings, inputs.fallback_depth, hierarchy);
		// Keep the frustum result if the optional occlusion pass fails.
		if (result)
		{
			frame.culling.emplace(*result);
		}
	};
	if (frame.use_gpu_culling)
	{
		cull(nullptr);
	}

	// Foliage and terrain follow the GPU instance range and still use direct draws.
	const auto camera_draws = frame.gpuMeshes() ? opaque.subspan(inputs.opaque_mesh_count) : opaque;
	if (settings.depth_prepass)
	{
		depth_->execute(inputs.gbuffer.depth, camera_draws, view_projection, frame.gpuMeshes(), frame.lod_view);
	}
	if (frame.gpuMeshes() && settings.depth_prepass && settings.gbuffer && settings.gpu_occlusion_culling)
	{
		if (const auto* hierarchy = buildOcclusionDepth(inputs.gbuffer.depth))
		{
			cull(hierarchy);
		}
	}
	gbuffer_->execute(inputs.gbuffer, camera_draws, inputs.terrain, view_projection, frame.gpuMeshes(), inputs.motion, frame.lod_view, settings);
}


void Geometry::recordSubmission(FenceValue fence)
{
	if (occlusion_depth_)
	{
		occlusion_depth_->recordSubmission(fence);
	}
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
