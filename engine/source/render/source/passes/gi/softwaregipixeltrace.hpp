#pragma once

#include "softwaregipass.hpp"

#include <engine/math/matrix.h>


namespace render {

class IBuffer;
class ICommandList;
class NrdDiffuseDenoiser;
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
	static std::unique_ptr<SoftwareGiPixelTrace> create(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& composite);

	bool execute(const scene::Camera& camera, const SoftwareGiReceivers& receivers, ITexture& result,
		const SoftwareGiTraceGeometry& geometry, const SoftwareGiLights& lights, const RenderPassSettings& settings, ITexture* composite_target,
		uint64_t previous_fence);
	void invalidateHistory();

	~SoftwareGiPixelTrace();

private:
	struct Buffers;
	SoftwareGiPixelTrace(IRenderDevice& device, D3D12RadeonRays& tracer, IPipelineState& generate, IPipelineState& shadow,
		IPipelineState& shade, IPipelineState& history, IPipelineState& resolve, IPipelineState& composite);

	bool resize(uint32_t width, uint32_t height, uint32_t ray_capacity, uint64_t previous_fence);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, uint32_t ray_count, bool closest);

private:
	IRenderDevice& device_;
	D3D12RadeonRays& tracer_;
	IPipelineState& generate_;
	IPipelineState& shadow_;
	IPipelineState& shade_;
	IPipelineState& history_;
	IPipelineState& resolve_;
	IPipelineState& composite_;
	std::unique_ptr<Buffers> buffers_;
	struct Denoiser
	{
		std::unique_ptr<NrdDiffuseDenoiser> nrd;
		bool creation_attempted = false;
		bool fallback_reported = false;
	};
	Denoiser nrd_[2];
	math::Matrix4x4 previous_view_projection_ = math::Matrix4x4::identity();
	SoftwareGiLights previous_lights_{};
	uint64_t geometry_version_ = 0;
	uint32_t sample_offset_ = 0;
	uint32_t previous_rays_per_pixel_ = 0;
	uint32_t history_index_ = 0;
	bool history_valid_ = false;
	ESoftwareGiDenoiser previous_denoiser_{};
};

}  // namespace render
