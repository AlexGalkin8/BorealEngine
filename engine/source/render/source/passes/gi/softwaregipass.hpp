#pragma once

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>


namespace scene {
class Camera;
struct DirectionalLight;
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

struct SoftwareGiLights
{
	math::Vector3 point_position{};
	float point_radius = 0.0f;
	math::Vector3 point_gain{};
	uint32_t point_shadows = 0;
	math::Vector3 sun_direction{};
	uint32_t sun_shadows = 0;
	math::Vector3 sun_gain{};
	float sun_trace_distance = 0.0f;

	bool active() const { return point_radius > 0.0f || sun_direction.lengthSq() > 0.0f; }
	bool operator==(const SoftwareGiLights&) const = default;
};

struct SoftwareGiLightingConstants
{
	SoftwareGiLights lights;
	uint32_t rays_per_probe = 0;
	uint32_t ray_count = 0;
	uint32_t trace_sun = 0;
	uint32_t padding = 0;
};

static_assert(sizeof(SoftwareGiLights) == 16 * sizeof(uint32_t));
static_assert(sizeof(SoftwareGiLightingConstants) == 20 * sizeof(uint32_t));

class SoftwareGiPass final
{
public:
	static std::unique_ptr<SoftwareGiPass> create(IRenderDevice& device, IPipelineStateManager& pipeline_states, const ITexture& white_texture);

	static SoftwareGiLights makeLights(const scene::PointLight* point, const scene::DirectionalLight& sun, bool sun_shadows);
	bool prepare(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, SoftwareGiLights lights, uint32_t rays_per_probe,
		bool trace_pixels);
	const ITexture* resolve(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture* composite_target, bool show_probes,
		const SoftwareGiLights* pixel_lights, const RenderPassSettings& settings);
	void invalidatePixelHistory();
	void recordSubmission(uint64_t fence);

	~SoftwareGiPass();

private:
	struct Geometry;
	SoftwareGiPass(IRenderDevice& device, const ITexture& white_texture, std::unique_ptr<D3D12RadeonRays> tracer, IPipelineState& shadow_rays,
		IPipelineState& reduce, IPipelineState& resolve, IPipelineState& composite, IPipelineState& probe_view);

	bool buildGeometry(std::span<const StaticMeshDraw> draws, uint64_t geometry_version);
	bool traceProbes(uint32_t rays_per_probe);
	bool updateProbes(SoftwareGiLights lights);

private:
	IRenderDevice& device_;
	const ITexture& white_texture_;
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
