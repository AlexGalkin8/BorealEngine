#include "../../source/engine/source/renderquality.hpp"

#include <cstdio>


int main()
{
	using namespace engine;
	using Quality = ERenderQuality;
	using Pass = render::ERenderPass;
	using Ao = render::EAmbientOcclusion;
	using Limit = render::EDirectionalFilterLimit;

	for (auto ao : { Ao::kRaster, Ao::kCompute, Ao::kXeGtao })
	{
		for (bool software : { false, true })
		{
			for (auto quality : { Quality::kLow, Quality::kMedium, Quality::kHigh })
			{
				render::RenderPassSettings settings{};
				settings.indirect_diffuse.software_gi = software;
				settings.postprocess.exposure_ev = -1.5f;
				settings.postprocess.taa = true;
				settings.postprocess.fxaa = false;
				settings.shadows.directional = false;
				const RenderQualityScope all{ Pass::kGlobalIllumination, ao, true };
				applyRenderQuality(settings, all, quality);
				if (getRenderQuality(settings, all) != quality || settings.indirect_diffuse.software_gi != software ||
					settings.postprocess.exposure_ev != -1.5f || !settings.postprocess.taa || settings.postprocess.fxaa || settings.shadows.directional)
				{
					return 1;
				}
				const bool low = quality == Quality::kLow;
				const bool high = quality == Quality::kHigh;
				if (settings.geometry.lod_error_pixels != (low ? 4.0f : high ? 1.0f : 2.0f) ||
					settings.postprocess.fxaa_search_steps != (low ? 4u : high ? 8u : 6u) ||
					settings.shadows.directional_filter_limit != (low ? Limit::kHard : high ? Limit::kScene : Limit::kPcf))
				{
					return 2;
				}
				const auto other = low ? Quality::kHigh : Quality::kLow;
				applyRenderQuality(settings, { Pass::kGBuffer, ao }, other);
				if (getRenderQuality(settings, { Pass::kDepthPrepass, ao }) != other || getRenderQuality(settings, all) != Quality::kCustom ||
					getRenderQuality(settings, { Pass::kDirectionalShadows, ao }) != quality)
				{
					return 3;
				}
				applyRenderQuality(settings, { Pass::kDepthPrepass, ao }, quality);
				if (getRenderQuality(settings, all) != quality)
				{
					return 4;
				}
				applyRenderQuality(settings, { Pass::kFxaa, ao }, other);
				if (getRenderQuality(settings, { Pass::kPostprocess, ao }) != other ||
					getRenderQuality(settings, { Pass::kGBuffer, ao }) != quality)
				{
					return 5;
				}
			}
		}
	}
	std::puts("PASS render quality");
	return 0;
}
