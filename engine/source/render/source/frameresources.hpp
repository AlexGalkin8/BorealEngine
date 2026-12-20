#pragma once

#include <engine/core/utility/utility.h>

#include <cstdint>


namespace render {

class FrameTargetResize;
class GpuResourceManager;
class ITexture;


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


// Shared textures are managed by the device and must outlive all passes borrowing them.
class FrameResources final : public utility::NonCopyable
{
public:
	explicit FrameResources(GpuResourceManager& resources) : resources_(resources) {}
	~FrameResources();

	void stageResize(uint32_t width, uint32_t height, FrameTargetResize& targets);
	bool applyResize(FrameTargetResize& targets);

	GBufferTargets getGBuffer() const;
	ITexture& depth() const { return *depth_texture_; }
	ITexture& lighting() const { return *scene_lighting_hdr_; }
	ITexture& white() const { return *default_white_texture_; }
	ITexture& black() const { return *default_black_texture_; }
	ITexture& blackCube() const { return *default_black_cube_; }
#ifndef BOREAL_DEPLOY
	ITexture* getOrCreatePickingTarget();
#endif

private:
	GpuResourceManager& resources_;
	ITexture* depth_texture_ = nullptr;
	ITexture* gbuffer_base_color_ = nullptr;
	ITexture* gbuffer_normal_ = nullptr;
	ITexture* gbuffer_material_ = nullptr;
	ITexture* gbuffer_motion_ = nullptr;
	ITexture* gbuffer_emissive_ = nullptr;
	ITexture* gbuffer_specular_ = nullptr;
	ITexture* gbuffer_geometric_normal_ = nullptr;
	ITexture* scene_lighting_hdr_ = nullptr;
	ITexture* default_white_texture_ = nullptr;
	ITexture* default_black_texture_ = nullptr;
	ITexture* default_black_cube_ = nullptr;
#ifndef BOREAL_DEPLOY
	ITexture* picking_target_ = nullptr;
#endif
};

}  // namespace render
