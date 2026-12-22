#pragma once

#include <engine/core/utility/utility.h>
#include "interface/gpuresourcemanager.h"

#include <cstdint>


namespace render {

class FrameTargetResize;


// A borrowed view of the current targets. Reacquire it after a successful resize.
struct GBufferTargets
{
	ITexture& depth;
	ITexture& base_color;
	ITexture& normal;
	ITexture& material;
	ITexture& motion;
	ITexture& geometric_normal;
	ITexture& emissive;
	ITexture& specular;
};


// Owns the shared targets for passes that borrow them during the frame.
class FrameResources final : public utility::NonCopyable
{
public:
	void stageResize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool applyResize(FrameTargetResize& targets);

	GBufferTargets getGBuffer() const;
	ITexture& depth() const { return *depth_texture_; }
	ITexture& lighting() const { return *scene_lighting_hdr_; }
	ITexture& white() const { return *default_white_texture_; }
	ITexture& black() const { return *default_black_texture_; }
	ITexture& blackCube() const { return *default_black_cube_; }

private:
	UniqueTexture depth_texture_;
	UniqueTexture gbuffer_base_color_;
	UniqueTexture gbuffer_normal_;
	UniqueTexture gbuffer_material_;
	UniqueTexture gbuffer_motion_;
	UniqueTexture gbuffer_emissive_;
	UniqueTexture gbuffer_specular_;
	UniqueTexture gbuffer_geometric_normal_;
	UniqueTexture scene_lighting_hdr_;
	UniqueTexture default_white_texture_;
	UniqueTexture default_black_texture_;
	UniqueTexture default_black_cube_;
};

}  // namespace render
