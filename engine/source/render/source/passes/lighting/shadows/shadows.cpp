#include "shadows.hpp"
#include "rendergraph/framegraph.hpp"
#include "renderscene.hpp"

#include "passes/geometry/culling/gpumeshcullingpass.hpp"
#include "passes/lighting/lightingplan.hpp"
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


bool Shadows::addPasses(FrameGraph& targets, const ShadowInputs& inputs, const GeometryFrame& geometry,
	const RenderPassSettings& passes, const LightingPlan& plan, ShadowFrame& frame)
{
	auto sun = inputs.lights.sun;
	sun.enabled = sun.enabled && plan.allow_direct_shadows;
	const auto limit = passes.shadows.directional_filter_limit;
	if (limit == EDirectionalFilterLimit::kHard)
	{
		sun.shadow_filter = scene::EShadowFilter::kUnfiltered;
	}
	else if (limit == EDirectionalFilterLimit::kPcf && sun.shadow_filter == scene::EShadowFilter::kPcss)
	{
		sun.shadow_filter = scene::EShadowFilter::kPcf;
	}
	const auto& lights = inputs.lights.points;
	const uint32_t budget = inputs.lights.shadow_budget;
	frame.use_point_shadows = passes.shadows.point && passes.shadows.point_strength_percent > 0 &&
		plan.draw_deferred && passes.geometry.gbuffer && plan.allow_direct_shadows;
	if (frame.use_point_shadows && budget > 0)
	{
		buildPointLightOrder(lights, inputs.camera.getPosition(), point_order_, true);
	}

	const bool casts_sun = passes.shadows.directional && sun.enabled && sun.intensity > 0.0f && sun.direction_to_light.lengthSq() > 0.0f;
	const bool cull_cascades = casts_sun && std::min(sun.cascade_shadow_distance, inputs.camera.getFarPlane()) > inputs.camera.getNearPlane()
		&& directional_->supportsCascadeCulling();
	const bool casts_points = frame.use_point_shadows && budget > 0 && !point_order_.empty();
	// Only the persistent mesh prefix is batched. Terrain and foliage remain in the full caster list.
	const auto casters = targets.graph.createValue("Shadow draw batch");
	if ((casts_sun || casts_points) && !targets.graph.addPass("Build shadow draw commands", [&](RenderGraphBuilder& builder)
	{
		if (cull_cascades && !draws_.hasCachedBatch(inputs.mesh_version, true)) builder.allowParallelRecording();
		builder.write(casters);
	}, [this, inputs, &frame, cull_cascades](RenderGraphContext& context)
	{
		frame.batch = draws_.prepare(context.commands, std::span(inputs.opaque).first(inputs.mesh_count), inputs.mesh_version, cull_cascades);
	})) return false;

	if (passes.shadows.directional && !directional_->addPasses(targets, casters, sun, inputs, geometry,
		plan.view == EDebugRenderView::kShadowMap, passes.geometry.gbuffer, frame.batch, frame)) return false;
	return !frame.use_point_shadows || point_->addPass(targets.graph, casters, lights, point_order_, inputs.opaque,
		budget, frame.batch, frame.points, targets.point_shadows);
}


void Shadows::recordSubmission(FenceValue fence)
{
	draws_.recordSubmission(fence);
}

}  // namespace render
