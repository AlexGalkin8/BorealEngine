#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>


namespace scene {
class Camera;
struct PointLight;
}  // namespace scene


namespace render {

class D3D12RadeonRays;
class IPipelineState;
class IPipelineStateManager;
class IRenderDevice;
class ITexture;
class SoftwareGiPixelTrace;
struct RenderPassSettings;
struct StaticMeshDraw;


struct SoftwareGiReceivers
{
	ITexture& depth;
	const ITexture& normal;
	const ITexture& base_color;
	const ITexture& material;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& motion;
};

struct SoftwareGiLight
{
	math::Vector3 position;
	float radius;
	math::Vector3 gain;
	uint32_t trace_visibility;
	uint32_t rays_per_probe;
	uint32_t ray_count;

	bool operator==(const SoftwareGiLight&) const = default;
};

static_assert(sizeof(SoftwareGiLight) == 10 * sizeof(uint32_t));

class SoftwareGiPass final
{
public:
	static std::unique_ptr<SoftwareGiPass> create(IRenderDevice& device, IPipelineStateManager& pipeline_states);

	bool prepare(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, const scene::PointLight& light, uint32_t rays_per_probe,
		bool trace_pixels);
	const ITexture* resolve(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture* composite_target, bool show_probes,
		const scene::PointLight* pixel_light, const RenderPassSettings& settings);
	void invalidatePixelHistory();
	void recordSubmission(uint64_t fence);

	~SoftwareGiPass();

private:
	struct Geometry;
	SoftwareGiPass(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer, IPipelineState& shadow_rays,
		IPipelineState& reduce, IPipelineState& resolve, IPipelineState& composite, IPipelineState& probe_view);

	bool buildGeometry(std::span<const StaticMeshDraw> draws, uint64_t geometry_version);
	bool traceProbes(uint32_t rays_per_probe);
	bool updateProbes(const scene::PointLight& light);

private:
	IRenderDevice& device_;
	std::unique_ptr<D3D12RadeonRays> tracer_;
	std::unique_ptr<SoftwareGiPixelTrace> pixel_trace_;
	bool pixel_trace_initialized_ = false;
	IPipelineState& shadow_rays_pipeline_;
	IPipelineState& reduce_pipeline_;
	IPipelineState& resolve_pipeline_;
	IPipelineState& composite_pipeline_;
	IPipelineState& probe_view_pipeline_;
	std::unique_ptr<Geometry> geometry_;
	std::vector<std::unique_ptr<Geometry>> retired_;
	ITexture* indirect_ = nullptr;
	uint64_t last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
