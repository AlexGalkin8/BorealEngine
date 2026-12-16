#pragma once

#include "softwaregipass.hpp"

#include <engine/math/matrix.h>
#include <engine/render/raytracestats.h>


namespace render {

class D3D12RadeonRays;
class IBuffer;
class ICommandList;
class NrdDenoiser;
struct DescriptorResource;
enum class ESoftwareGiDenoiser : uint32_t;

struct SoftwareGiTraceGeometry
{
	IBuffer& bvh;
	IBuffer& vertices;
	IBuffer& triangles;
	IBuffer& materials;
	IBuffer& surface_vertices;
	std::span<const DescriptorResource> textures;
	float distance;
	uint64_t version;
};


class SoftwareGiPixelTrace final
{
public:
	static std::unique_ptr<SoftwareGiPixelTrace> create(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& composite,
		bool specular = false);

	bool execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
		const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const SoftwareGiSky& sky,
		const RenderPassSettings& settings, const SharedPrimaryRays& primary, ITexture* composite_target, uint64_t previous_fence);
	void invalidateHistory();

	~SoftwareGiPixelTrace();

private:
	struct Buffers;
	SoftwareGiPixelTrace(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate, IPipelineState& shadow,
		IPipelineState& shade, IPipelineState& generate_bounce, IPipelineState& shade_bounce, IPipelineState& shade_with_bounces,
		IPipelineState& generate_sky,
		IPipelineState& reduce_sky, IPipelineState& history, IPipelineState& resolve, IPipelineState& composite, bool specular);

	bool resize(uint32_t width, uint32_t height, uint32_t ray_capacity, bool trace_bounces, bool trace_sky, uint64_t previous_fence);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest, ERayTraceStage stage);

private:
	IRenderDevice& device_;
	D3D12RadeonRays& tracer_;
	IPipelineState& generate_;
	IPipelineState& shadow_;
	IPipelineState& shade_;
	IPipelineState& generate_bounce_;
	IPipelineState& shade_bounce_;
	IPipelineState& shade_with_bounces_;
	IPipelineState& generate_sky_;
	IPipelineState& reduce_sky_;
	IPipelineState& history_;
	IPipelineState& resolve_;
	IPipelineState& composite_;
	const bool specular_;
	std::unique_ptr<Buffers> buffers_;
	struct Denoiser
	{
		std::unique_ptr<NrdDenoiser> nrd;
		bool creation_attempted = false;
		bool fallback_reported = false;
	};
	Denoiser nrd_[2];
	math::Matrix4x4 previous_view_ = math::Matrix4x4::identity();
	math::Matrix4x4 previous_view_projection_ = math::Matrix4x4::identity();
	SoftwareGiLights previous_lights_{};
	SoftwareGiSky previous_sky_{};
	uint64_t geometry_version_ = 0;
	uint32_t sample_offset_ = 0;
	uint32_t previous_rays_per_pixel_ = 0;
	uint32_t previous_bounce_count_ = 0;
	uint32_t history_index_ = 0;
	bool history_valid_ = false;
	bool previous_shared_primary_ = false;
	ESoftwareGiDenoiser previous_denoiser_{};
};

}  // namespace render
