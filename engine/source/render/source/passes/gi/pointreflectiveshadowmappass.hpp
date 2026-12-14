#pragma once

#include "pointrsmvisibility.hpp"

#include <engine/math/matrix.h>
#include <engine/render/renderer.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>


namespace scene {
class Camera;
class Scene;
}  // namespace scene


namespace render {

class FrameTargetResize;
class ICommandList;
class IRenderDevice;
class IPipelineState;
class IPipelineStateManager;
class ITexture;
class NrdDiffuseDenoiser;
struct PointReflectiveShadowMap;
struct RenderPassSettings;
enum class EPointRsmUpdatePattern : uint32_t;

enum class EPointRsmOutput
{
	kComposite,
	kIndirect,
	kGather,
	kHistoryLength,
};


struct PointRsmInputs
{
	ITexture& depth;
	const ITexture& normal;
	const ITexture& geometric_normal;
	const ITexture& base_color;
	const ITexture& material;
	const ITexture& emissive;
	const ITexture& specular;
	const ITexture& motion;
	const math::Matrix4x4& previous_view_projection;
	uint64_t capture_geometry_revision;
};


class PointReflectiveShadowMapPass
{
public:
	static std::unique_ptr<PointReflectiveShadowMapPass> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);

	// Returns the target for execute, or null when the pass cannot run this frame.
	ITexture* prepare(std::span<const PointReflectiveShadowMap> maps, const scene::Scene* visibility_scene, ITexture& lighting_target,
		EPointRsmOutput output, const RenderPassSettings& settings);
	const ITexture& execute(const scene::Camera& camera, std::span<const PointReflectiveShadowMap> maps, const PointRsmInputs& inputs,
		ITexture& target, EPointRsmOutput output, const RenderPassSettings& settings);
	void invalidateHistory();
	void recordSubmission(FenceValue fence);
	void resize(uint32_t width, uint32_t height, FrameTargetResize& targets);

	~PointReflectiveShadowMapPass();

private:
	struct Pipelines
	{
		IPipelineState& samples;
		IPipelineState& gather_reference;
		IPipelineState& composite_reference;
		IPipelineState& gather_temporal;
		IPipelineState& gather_reblur;
		IPipelineState& resolve;
		IPipelineState& composite;
		IPipelineState& refit;
	};

	struct HistoryLight
	{
		math::Vector3 light_position;
		math::Vector3 light_gain;
		float radius = 0.0f;
		float near_plane = 0.0f;

		bool operator==(const HistoryLight&) const = default;
	};

	struct HistorySource
	{
		std::array<HistoryLight, kMaxPointRsmLights> lights{};
		uint32_t light_count = 0;
		uint64_t capture_geometry_revision = 0;
		uint64_t visibility_revision = 0;
		uint32_t samples_per_light = 0;
		EPointRsmUpdatePattern update_pattern = {};
		bool reblur = false;

		bool operator==(const HistorySource&) const = default;
	};

	PointReflectiveShadowMapPass(IRenderDevice& render_device, const Pipelines& pipelines);

	bool initTextures(uint32_t width, uint32_t height, bool needs_indirect_target, const RenderPassSettings& settings);
	void allocateLighting(uint32_t width, uint32_t height, FrameTargetResize& targets);
	void allocateHistory(uint32_t width, uint32_t height, FrameTargetResize& targets);
	const ITexture& drawIndirect(ICommandList& commands, const scene::Camera& camera, const PointRsmInputs& inputs, ITexture& target,
		EPointRsmOutput output, const RenderPassSettings& settings);

private:
	IRenderDevice& render_device_;
	const Pipelines pipelines_;
	PointRsmVisibility visibility_;
	std::unique_ptr<NrdDiffuseDenoiser> nrd_;
	ITexture* samples_ = nullptr;
	ITexture* indirect_lighting_ = nullptr;
	std::array<ITexture*, 2> history_{};
	std::array<ITexture*, 2> history_surfaces_{};
	HistorySource history_source_{};
	FenceValue last_use_ = 0;
	EPointRsmResolution history_resolution_ = EPointRsmResolution::kFull;
	uint32_t history_index_ = 0;
	uint32_t frame_index_ = 0;
	bool history_valid_ = false;
	bool nrd_initialized_ = false;
	bool nrd_fallback_reported_ = false;
};

}  // namespace render
