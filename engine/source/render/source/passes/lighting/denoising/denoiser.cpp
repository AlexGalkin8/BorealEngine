#include "denoiser.hpp"

#include "passes/lighting/diffuse/softwaregipass.hpp"

#include <engine/core/utility/log.h>
#include <engine/render/renderer.h>


namespace render {

namespace {

using Method = ESoftwareGiDenoiser;

Method selectMethod(Denoiser::Signal signal, const RenderPassSettings& settings)
{
	switch (signal)
	{
	case Denoiser::Signal::kDiffuse: return settings.indirect_diffuse.denoiser;
	case Denoiser::Signal::kSpecular: return Method::kReblur;
	case Denoiser::Signal::kSky: return settings.indirect_diffuse.sky_nrd_relax ? Method::kRelax : Method::kTemporalBilateral;
	case Denoiser::Signal::kXeGtao:
		return settings.ambient_occlusion.xegtao_denoise == EXeGtaoDenoise::kNrdRelax ? Method::kRelax : Method::kTemporalBilateral;
	}
	return Method::kTemporalBilateral;
}

}  // namespace


void Denoiser::recordSubmission(uint64_t fence)
{
	if (!fence) return;

	// Keep shader pipelines and the NRD instance warm across debug view changes.
	constexpr uint32_t kIdleFrames = 30;
	for (auto* slot : { &reblur_, &relax_ })
	{
		if (slot->prepared)
		{
			slot->last_use = fence;
			slot->idle_frames = 0;
			slot->prepared = false;
		}
		else if (slot->last_use && ++slot->idle_frames >= kIdleFrames)
		{
			if (active_ == slot->instance.get()) active_ = nullptr;
			slot->instance->releaseTextures(slot->last_use);
			slot->last_use = 0;
		}
	}
}


bool Denoiser::prepare(IRenderDevice& device, uint32_t width, uint32_t height, float far_plane, uint64_t previous_fence,
	const RenderPassSettings& settings, bool inputs_ready)
{
	active_ = nullptr;
	requested_ = selectMethod(signal_, settings);
	const auto method = requested_;
	if (method != Method::kReblur && method != Method::kRelax)
	{
		return false;
	}

	Slot& slot = method == Method::kRelax ? relax_ : reblur_;
	if (!slot.attempted)
	{
		slot.attempted = true;
		switch (signal_)
		{
		case Signal::kDiffuse: slot.instance = NrdDenoiser::createForPixelGi(device, method); break;
		case Signal::kSpecular: slot.instance = NrdDenoiser::createForSoftwareSpecular(device); break;
		case Signal::kSky: slot.instance = NrdDenoiser::createForSky(device); break;
		case Signal::kXeGtao: slot.instance = NrdDenoiser::createForXeGtao(device); break;
		}
		if (!slot.instance && signal_ == Signal::kSky)
		{
			LOG_WARNING("Diffuse Sky", "NRD RELAX is unavailable for sky lighting.");
		}
	}
	const auto& profiles = settings.denoising;
	const auto tuning = signal_ == Signal::kSpecular ? profiles.specular :
		signal_ == Signal::kSky ? profiles.sky :
		signal_ == Signal::kXeGtao ? profiles.ao :
		method == Method::kRelax ? profiles.gi_relax : profiles.getGiReblurTuning(settings.indirect_diffuse.resolution);
	if (inputs_ready && slot.instance && slot.instance->configure(tuning) && slot.instance->resize(width, height, far_plane, previous_fence))
	{
		slot.prepared = true;
		active_ = slot.instance.get();
	}
	return active_ != nullptr;
}


const ITexture* Denoiser::filterTexture(ICommandList& commands, const scene::Camera& camera, const NrdGuides& guides,
	const ITexture& input, bool use_history)
{
	return active_ ? active_->execute(commands, camera, guides, input, use_history) : nullptr;
}


const ITexture* Denoiser::filterRays(ICommandList& commands, const scene::Camera& camera, const SoftwareGiReceivers& receivers,
	IBuffer& radiance, ITexture& surface, uint32_t samples, bool use_history, const SoftwareGiLights& previous,
	const SoftwareGiLights& current, bool specular_anti_aliasing)
{
	using History = NrdDenoiser::History;
	const auto history = !use_history || previous_method_ != rayMethod() ? History::kReset :
		(previous != current ? History::kResponsive : History::kContinue);
	const ITexture* filtered = active_
		? active_->execute(commands, camera, receivers, radiance, surface, samples, history, previous, current, specular_anti_aliasing)
		: nullptr;
	if (!filtered && (requested_ == Method::kReblur || requested_ == Method::kRelax))
	{
		active_ = nullptr;
		Slot& slot = requested_ == Method::kRelax ? relax_ : reblur_;
		if (!slot.warned)
		{
			LOG_WARNING(signal_ == Signal::kSpecular ? "Software Specular" : "Software GI",
				"NRD {} is unavailable, using temporal accumulation and bilateral filtering", requested_ == Method::kReblur ? "REBLUR" : "RELAX");
			slot.warned = true;
		}
	}
	previous_method_ = rayMethod();
	return filtered;
}


ESoftwareGiDenoiser Denoiser::rayMethod() const
{
	return active_ ? requested_ : Method::kTemporalBilateral;
}


uint32_t Denoiser::bilateralHistoryLimit(const RenderPassSettings& settings, bool use_history, bool camera_moved, bool light_changed) const
{
	// Receiver motion cannot reproject a moving mirror reflection. Point light changes need a shorter history.
	if (!use_history || previous_method_ != Method::kTemporalBilateral || (signal_ == Signal::kSpecular && camera_moved))
	{
		return 0;
	}
	const auto& tuning = settings.denoising;
	return light_changed ? std::min(tuning.bilateral_moving_samples, tuning.bilateral_samples) : tuning.bilateral_samples;
}

}  // namespace render
