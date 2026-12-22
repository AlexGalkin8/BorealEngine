#pragma once

#include <engine/math/matrix.h>

#include <cstdint>
#include <span>


namespace scene {
class Camera;
}  // namespace scene


namespace render {
struct GiGraph;
enum class ELightingModel : uint32_t;
class FrameTargetResize;
class ITexture;
struct IndirectDiffuseSettings;


class IGlobalIlluminationPass
{
public:
	virtual ~IGlobalIlluminationPass() = default;

	virtual const ITexture& getOutput(bool raw) const = 0;
	virtual void resize(uint32_t width, uint32_t height, FrameTargetResize& targets) = 0;
	virtual void invalidateHistory() = 0;
	virtual bool addPasses(GiGraph& gi, ELightingModel model) = 0;
	virtual bool prepareTargets(const ITexture& lighting, bool needed) = 0;
};

}  // namespace render
