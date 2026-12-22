#pragma once

#include "interface/gpuresourcemanager.h"
#include "passes/lighting/shadows/pointshadowpass.hpp"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>


namespace render {

struct FrameGraph;
class PointLightCullingPass;
struct PointLightConstants;

constexpr uint32_t kPointShadowSlotsPerWord = 4;
constexpr uint32_t kPointShadowSlotBits = 8;
constexpr uint32_t kPointShadowSlotWords = scene::kMaxPointLights / kPointShadowSlotsPerWord;
using PointShadowSlots = std::array<uint32_t, kPointShadowSlotWords>;

using PointShadowValues = std::array<float, scene::kMaxPointShadowMaps>;

struct DirectionalLightConstants
{
	float direction_to_light[3];
	ELightingModel lighting_model;
	float light_gain[3];
	uint32_t has_directional_light;
};

struct DirectLightingBindings
{
	const IBuffer& lights;
	const IBuffer* indices;
	const IBuffer* masks;
	uint32_t count;
	uint32_t tile_columns;
	const PointShadowMaps& shadows;
	DirectionalLightConstants directional{};
	PointShadowSlots slots{};
	PointShadowValues near_planes{};
	PointShadowValues source_radii{};
};


class DirectLighting final : public utility::NonCopyable
{
public:
	static std::unique_ptr<DirectLighting> create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager);
	~DirectLighting();

	DirectLightingBindings prepare(const scene::DirectionalLight& sun, std::span<const scene::PointLight> lights,
		const PointShadowMaps& shadows, const scene::Camera& camera,
		const RenderPassSettings& passes, ELightingModel lighting_model, bool diffuse_ibl_only);
	bool addPasses(FrameGraph& targets, std::optional<DirectLightingBindings>& bindings, const scene::Camera& camera,
		std::span<const scene::PointLight> lights, const RenderPassSettings& passes, bool diffuse_ibl_only);
	void recordSubmission(FenceValue fence);

#ifndef BOREAL_DEPLOY
	std::optional<PointLightCullingStats> getPointLightCullingStats() const;
	ERenderPassStatus getPointLightCullingStatus() const { return point_light_culling_status_; }
	ERenderPassStatus getPointLightSortStatus() const { return point_light_sort_status_; }
	const IBuffer* getPointLightTileMasks() const { return point_light_tile_masks_; }
#endif

private:
	explicit DirectLighting(IRenderDevice& render_device);
	uint32_t updateLights(std::span<const scene::PointLight> lights, const PointShadowMaps& shadows, PointShadowSlots& slots);
	void uploadOrder(std::span<const scene::PointLight> lights, const math::Vector3& eye);

	IRenderDevice& render_device_;
	std::array<UniqueBuffer, kBackBufferCount> point_light_buffers_{};
	std::array<UniqueBuffer, kBackBufferCount> point_light_index_buffers_{};
	IPipelineState* point_light_sort_pipeline_ = nullptr;
	std::unique_ptr<PointLightCullingPass> point_light_culling_pass_;
	UniqueBuffer point_tile_fallback_;
	std::vector<PointLightConstants> point_lights_;
	std::vector<PointLightConstants> uploaded_point_lights_;
	std::vector<uint32_t> fallback_point_light_order_;
	std::array<FenceValue, kBackBufferCount> point_light_fences_{};
	uint32_t point_light_slot_ = 0;
	// Indices and tile masks rotate every submission, even when the light data stays unchanged.
	std::array<FenceValue, kBackBufferCount> frame_fences_{};
	uint32_t frame_slot_ = 0;
	bool used_this_frame_ = false;
#ifndef BOREAL_DEPLOY
	ERenderPassStatus point_light_culling_status_ = ERenderPassStatus::kPending;
	ERenderPassStatus point_light_sort_status_ = ERenderPassStatus::kPending;
	const IBuffer* point_light_tile_masks_ = nullptr;
#endif
};

}  // namespace render
