#pragma once

#include <engine/core/utility/utility.h>
#include "interface/gpuresourcemanager.h"

#include <cstdint>


namespace render {

class FrameTargetResize;


// A borrowed view of the current targets. Reacquire it for each recording.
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


// Owns immutable defaults. Frame attachments are borrowed from the active graph until submission.
class FrameResources final : public utility::NonCopyable
{
public:
	void stageDefaults(FrameTargetResize& targets);
	bool applyResize(FrameTargetResize& targets);

	GBufferTargets getGBuffer() const;
	ITexture& depth() const { return *depth_texture_; }
	ITexture& lighting() const { return *scene_lighting_hdr_; }
	ITexture& white() const { return *default_white_texture_; }
	ITexture& black() const { return *default_black_texture_; }
	ITexture& blackCube() const { return *default_black_cube_; }

private:
	friend struct FrameGraph;
	ITexture* depth_texture_ = nullptr;
	ITexture* gbuffer_base_color_ = nullptr;
	ITexture* gbuffer_normal_ = nullptr;
	ITexture* gbuffer_material_ = nullptr;
	ITexture* gbuffer_motion_ = nullptr;
	ITexture* gbuffer_emissive_ = nullptr;
	ITexture* gbuffer_specular_ = nullptr;
	ITexture* gbuffer_geometric_normal_ = nullptr;
	ITexture* scene_lighting_hdr_ = nullptr;
	UniqueTexture default_white_texture_;
	UniqueTexture default_black_texture_;
	UniqueTexture default_black_cube_;
};

}  // namespace render
