#include "shadows.hpp"

#include "passes/geometry/culling/gpumeshcullingpass.hpp"
#include "passes/lighting/pointlightorder.hpp"

#include <engine/scene/camera.h>

#include <algorithm>
#include <utility>


namespace render {

std::unique_ptr<Shadows> Shadows::create(IRenderDevice& device, IPipelineStateManager& pipelines)
{
	auto directional = DirectionalShadowPass::create(device, pipelines);
	if (!directional)
	{
		return nullptr;
	}
	auto point = PointShadowPass::create(device, pipelines);
	if (!point)
	{
		return nullptr;
	}
	return std::unique_ptr<Shadows>(new Shadows(device, std::move(directional), std::move(point)));
}


Shadows::Shadows(IRenderDevice& device, std::unique_ptr<DirectionalShadowPass> directional, std::unique_ptr<PointShadowPass> point)
	: draws_(device)
	, directional_(std::move(directional))
	, point_(std::move(point))
{}


ShadowFrame Shadows::execute(const ShadowInputs& inputs, const RenderPassSettings& passes, EDebugRenderView view)
{
	ShadowFrame frame;
	auto sun = inputs.scene.getDirectionalLight();
	const auto limit = passes.shadows.directional_filter_limit;
	if (limit == EDirectionalFilterLimit::kHard)
	{
		sun.shadow_filter = scene::EShadowFilter::kUnfiltered;
	}
	else if (limit == EDirectionalFilterLimit::kPcf && sun.shadow_filter == scene::EShadowFilter::kPcss)
	{
		sun.shadow_filter = scene::EShadowFilter::kPcf;
	}
	const auto& lights = inputs.scene.getPointLights();
	const uint32_t budget = inputs.scene.getPointShadowMapBudget();
	frame.use_point_shadows = passes.shadows.point && passes.shadows.point_strength_percent > 0 &&
		passes.direct.enabled && passes.geometry.gbuffer && view != EDebugRenderView::kDiffuseIblOnly;
	if (frame.use_point_shadows)
	{
		buildPointLightOrder(lights, inputs.camera.getPosition(), point_order_, true);
	}

	const bool casts_sun = passes.shadows.directional && sun.enabled && sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	const bool cull_cascades = casts_sun && std::min(sun.cascade_shadow_distance, inputs.camera.getFarPlane()) > inputs.camera.getNearPlane()
		&& directional_->supportsCascadeCulling();
	const bool casts_points = frame.use_point_shadows && budget > 0 && !point_order_.empty();
	// Only the persistent mesh prefix is batched. Terrain and foliage remain in the full caster list.
	const auto batch = casts_sun || casts_points
		? draws_.prepare(std::span(inputs.opaque).first(inputs.mesh_count), inputs.mesh_version, cull_cascades)
		: ShadowDrawBatchView{};

	if (passes.shadows.directional)
	{
		const auto* gpu = inputs.gpu_meshes;
		const TranslucentShadowReceivers receivers{ gpu ? &gpu->transforms : nullptr, gpu ? gpu->opaque_count : 0u, inputs.translucent_count };
		const bool preview = view == EDebugRenderView::kShadowMap;
		if (directional_->execute(sun, inputs.camera, inputs.depth, inputs.normal, preview, passes.geometry.gbuffer, inputs.opaque, batch, receivers))
		{
			frame.sun = directional_.get();
		}
		// The atlas is cleared for preview even when the sun is disabled.
		frame.preview = preview ? &directional_->getShadowMap() : nullptr;
	}
	if (frame.use_point_shadows)
	{
		frame.points = point_->execute(lights, point_order_, inputs.opaque, budget, batch);
	}
	return frame;
}


void Shadows::resize(uint32_t width, uint32_t height, FrameTargetResize& targets)
{
	directional_->resize(width, height, targets);
}


void Shadows::recordSubmission(FenceValue fence)
{
	draws_.recordSubmission(fence);
	directional_->recordSubmission(fence);
	point_->recordSubmission(fence);
}

}  // namespace render
