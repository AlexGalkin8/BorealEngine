#pragma once

#include "../../../../../../shaders/shared/gi_lighting.hlsli"

#include "hitlightingcache.hpp"
#include "interface/gpuresourcemanager.h"
#include "rendergraph/transientresourcepool.hpp"

#include <engine/math/vector.h>

#include <cstdint>
#include <memory>
#include <span>


namespace scene {
class Camera;
struct DirectionalLight;
struct PointLight;
}  // namespace scene


namespace render {
struct GiGraph;
struct DiffusePrimaryBatches;

class RayTracingScene;
class IPipelineState;
class IPipelineStateManager;
class ICommandList;
class IRenderDevice;
class RayTracedGi;
class DirectionalShadowPass;
struct RenderPassSettings;
enum class ERayTracingGeometryLod : uint32_t;
struct SharedPrimaryRays;
struct SharedRayRange;
struct PairedPrimaryRays;
struct RayTracedGiGeometry;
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
	const ITexture* geometric_normal = nullptr;
	const ITexture* specular_response = nullptr;
	const DirectionalShadowPass* sun_shadow = nullptr;
	const ITexture* ssr_hits = nullptr;
	const ITexture* ssr_source_lighting = nullptr;
	const ITexture* diffuse_screen_source = nullptr;
	const ITexture* depth_pyramid = nullptr;
	bool ssr_hierarchical = false;
};


struct SoftwareGiSky
{
	const ITexture* environment = nullptr;
	float intensity = 0.0f;
	bool isolate = false;

	bool active() const { return environment && intensity > 0.0f; }
	bool allowsHitCache(const RenderPassSettings& settings) const;
	bool operator==(const SoftwareGiSky&) const = default;
};
static_assert(sizeof(SoftwareGiLights) == 16 * sizeof(uint32_t));
static_assert(sizeof(SoftwareGiLightingConstants) == 20 * sizeof(uint32_t));

class SkyBounceCache final
{
public:
	bool prepare(GpuResourceManager& resources, bool brdf);
	void recordSubmission(DeferredReleaseQueue& releases, FenceValue fence);
	bool beginBatch(ICommandList& commands, const ITexture& environment, bool terminal);
	void finishFrame() { batch_ = 0; }

	uint32_t batch() const { return batch_; }
	uint32_t mask() const { return kCapacity - 1; }
	IBuffer& owners() const { return *owners_; }
	IBuffer& keys() const { return *keys_; }
	IBuffer& lighting() const { return *lighting_; }

private:
	static constexpr uint32_t kCapacity = 1u << 20;
	TracingCacheLifetime owners_lifetime_;
	TracingCacheLifetime lighting_lifetime_;
	UniqueBuffer owners_;
	UniqueBuffer keys_;
	UniqueBuffer lighting_;
	const ITexture* environment_ = nullptr;
	bool terminal_ = false;
	uint32_t batch_ = 0;
};

class SoftwareGiPass final
{
public:
	static std::unique_ptr<SoftwareGiPass> create(IRenderDevice& device, IPipelineStateManager& pipeline_states, const ITexture& white_texture,
		RayTracingScene& ray_scene);

	static SoftwareGiLights makeLights(const scene::PointLight* point, const scene::DirectionalLight& sun, bool sun_shadows);
	bool prepareScene(std::span<const StaticMeshDraw> draws, uint64_t geometry_version, uint64_t mesh_snapshot, ERayTracingGeometryLod lod);
	bool prepareDiffuse(const GiGraph& gi);
	bool addTrace(GiGraph& gi, bool specular, const DiffusePrimaryBatches* batches = nullptr);
	bool addPairedPrimary(GiGraph& gi);
	bool addPairedShadows(GiGraph& gi);
	void invalidateHistory();
#ifndef BOREAL_DEPLOY
	void retryFailedPipelines();
#endif
	void invalidatePixelHistory();
	void invalidateSpecularHistory();
	bool usedScreenTrace() const;
	void recordSubmission(uint64_t fence);

	~SoftwareGiPass();

private:
	struct TracePath
	{
		explicit TracePath(bool specular);
		~TracePath();
		void invalidateHistory();

		const bool specular;
		bool initialized = false;
		bool mesh_decals = false;
		std::unique_ptr<RayTracedGi> trace;
	};

	SoftwareGiPass(IRenderDevice& device, const ITexture& white_texture, RayTracingScene& ray_scene, IPipelineState& composite);

	bool prepareTrace(TracePath& path, const GiGraph& gi);
	RayTracedGiGeometry getTraceGeometry() const;
	friend class RayTracedGi;
	HitLightingCache* prepareHitCache(bool specular, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		bool shared, bool local, uint64_t version);

private:
	IRenderDevice& device_;
	const ITexture& white_texture_;
	RayTracingScene& ray_scene_;
	TracePath diffuse_;
	TracePath specular_;
	SkyBounceCache sky_bounce_cache_;
	HitLightingCache hit_lighting_cache_;
	SoftwareGiLights cached_hit_lights_;
	SoftwareGiSky cached_hit_sky_;
	uint64_t cached_hit_geometry_version_ = 0;
	bool hit_lighting_cache_ready_ = false;
	IPipelineState& composite_pipeline_;
	uint64_t last_use_ = 0;
	bool used_this_frame_ = false;
};

}  // namespace render
