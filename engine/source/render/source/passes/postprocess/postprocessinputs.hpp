#pragma once

#include "exposure.hpp"

#include <engine/math/vector.h>

#include <cstdint>


namespace render {

class ITexture;
enum class EDebugRenderView : uint32_t;


// Outputs are borrowed for the current frame. Skipped stages leave their textures null.
struct PostprocessResult
{
	EDebugRenderView view;
	ExposureFrame exposure;
	const ITexture* temporal_color = nullptr;
	const ITexture* tone_mapped_color = nullptr;
	bool fxaa_applied = false;
};


struct PostprocessInputs
{
	const ITexture& lighting_hdr;
	ITexture& depth;
	const ITexture& albedo;
	const ITexture& world_normal;
	const ITexture& material;
	const ITexture& ambient_occlusion;
	const ITexture& motion_vectors;
	ITexture& shadow_debug_source;
	const ITexture& reflection_hits;
	math::Vector2 jitter_pixels;
	float near_plane;
	float far_plane;
};

}  // namespace render
