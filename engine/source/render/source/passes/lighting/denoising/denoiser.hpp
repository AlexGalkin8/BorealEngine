#pragma once

#include "nrddenoiser.hpp"


namespace render {

struct RenderPassSettings;


// Each signal owns independent history, including when two signals use the same NRD method.
class Denoiser final
{
public:
	enum class Signal { kDiffuse, kSpecular, kSky, kXeGtao };

	explicit Denoiser(Signal signal) : signal_(signal) {}

	bool prepare(IRenderDevice& device, uint32_t width, uint32_t height, uint64_t previous_fence,
		const RenderPassSettings& settings, bool inputs_ready = true);

	const ITexture* filterTexture(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
		const ITexture& input, bool use_history);
	const ITexture* filterRays(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
		IBuffer& radiance, ITexture& surface, uint32_t samples, bool use_history, const SoftwareGiLights& previous,
		const SoftwareGiLights& current, bool specular_anti_aliasing);

	// Ray shading and resolve must agree on the radiance encoding, including the bilateral fallback.
	ESoftwareGiDenoiser rayMethod() const;
	uint32_t bilateralHistoryLimit(bool use_history, bool camera_moved, bool light_changed) const;

private:
	struct Slot
	{
		std::unique_ptr<NrdDenoiser> instance;
		bool attempted = false;
		bool warned = false;
	};

	Signal signal_;
	Slot reblur_;
	Slot relax_;
	NrdDenoiser* active_ = nullptr;
	ESoftwareGiDenoiser requested_{};
	ESoftwareGiDenoiser previous_method_{};
};

}  // namespace render
