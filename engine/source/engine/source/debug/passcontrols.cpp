#include "passcontrols.hpp"
#include <imgui.h>
#include <algorithm>
#include <array>


namespace engine {

bool drawPassEnabled(const char* label, const PassControls& pass, RenderPassSettings& settings)
{
	if (!ImGui::Checkbox(label, &pass.enabled(settings)))
	{
		return false;
	}
	if (pass.pass == Pass::kGlobalIllumination && settings.indirect_diffuse.enabled &&
		!settings.indirect_diffuse.software_gi && !settings.indirect_diffuse.ssgi)
	{
		settings.indirect_diffuse.ssgi = true;
	}
	if (settings.postprocess.anti_aliasing.taa && settings.postprocess.anti_aliasing.fxaa)
	{
		if (pass.pass == Pass::kTaa)
		{
			settings.postprocess.anti_aliasing.fxaa = false;
		}
		else if (pass.pass == Pass::kFxaa)
		{
			settings.postprocess.anti_aliasing.taa = false;
		}
	}
	return true;
}


bool isGiPass(Pass pass)
{
	return (kGiPasses & passMask(pass)) != 0;
}


static constexpr std::array kGiMethods = { GiMethod::kSsgi,
	GiMethod::kSoftwarePixels, GiMethod::kSsgiWithSoftwareGi };


bool isSoftwarePixelGi(GiMethod method)
{
	return method == GiMethod::kSoftwarePixels || method == GiMethod::kSsgiWithSoftwareGi;
}


const char* getGiMethodLabel(GiMethod method, bool compact)
{
	using enum GiMethod;
	switch (method)
	{
	case kNone: return "Off";
	case kSsgi: return "SSGI";
	case kSoftwarePixels: return compact ? "Pixel Rays" : "Software GI (Pixel Rays)";
	case kSsgiWithSoftwareGi: return "SSGI + Software GI";
	}
	return "";
}


PassMask getGiMethodPasses(GiMethod method)
{
	switch (method)
	{
	case GiMethod::kSsgi: return passMask(Pass::kSsgi);
	case GiMethod::kSoftwarePixels:
	case GiMethod::kSsgiWithSoftwareGi: return passMask(Pass::kSoftwareGi);
	case GiMethod::kNone: return 0;
	}
	return 0;
}


GiMethod getConfiguredGiMethod(const RenderPassSettings& settings)
{
	if (settings.indirect_diffuse.software_gi)
	{
		return settings.indirect_diffuse.ssgi_fallback ? GiMethod::kSsgiWithSoftwareGi : GiMethod::kSoftwarePixels;
	}
	return settings.indirect_diffuse.ssgi ? GiMethod::kSsgi : GiMethod::kNone;
}


static void setConfiguredGiMethod(render::IRenderer& renderer, RenderPassSettings& settings, GiMethod method)
{
	const PassMask passes = getGiMethodPasses(method);
	settings.indirect_diffuse.software_gi = (passes & passMask(Pass::kSoftwareGi)) != 0;
	settings.indirect_diffuse.ssgi = settings.indirect_diffuse.software_gi || (passes & passMask(Pass::kSsgi)) != 0;
	settings.indirect_diffuse.ssgi_fallback = method == GiMethod::kSsgiWithSoftwareGi;

	const DebugView view = renderer.getRenderSettings().debug_view;
	if (view == DebugView::kSsgiRaw || view == DebugView::kSoftwareGiRaw || view == DebugView::kSoftwareGiSkyBounce)
	{
		renderer.setDebugView(DebugView::kIndirectOnly);
	}
	const Resource preview = renderer.getPassResourcePreview();
	if (preview == Resource::kSsgiIndirect || preview == Resource::kSsgiRaw ||
		preview == Resource::kSsgiSource || preview == Resource::kSoftwareGiIndirect)
	{
		renderer.setDebugView(DebugView::kFinal);
	}
}


bool drawGiMethodPicker(const char* label, render::IRenderer& renderer, RenderPassSettings& settings, bool compact)
{
	const GiMethod configured = getConfiguredGiMethod(settings);
	const char* preview = configured == GiMethod::kNone ? "Select mode" : getGiMethodLabel(configured, compact);
	if (!ImGui::BeginCombo(label, preview))
	{
		ImGui::SetItemTooltip("Select the global illumination mode for live rendering.");
		return false;
	}

	bool changed = false;
	for (GiMethod method : kGiMethods)
	{
		const bool selected = method == configured;
		if (ImGui::Selectable(getGiMethodLabel(method), selected) && !selected)
		{
			setConfiguredGiMethod(renderer, settings, method);
			changed = true;
		}
		if (method == GiMethod::kSsgiWithSoftwareGi)
		{
			ImGui::SetItemTooltip("Trace diffuse rays in screen space first, then use Radeon Rays for misses. "
				"Available with one bounce and Sky Bounce.");
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
	return changed;
}


static constexpr const char* kAoMethodLabels[] = { "Raster SSAO", "Compute SSAO", "XeGTAO" };
static_assert(std::size(kAoMethodLabels) == static_cast<size_t>(AoMethod::kXeGtao) + 1);

const char* getAoMethodLabel(AoMethod method)
{
	return kAoMethodLabels[static_cast<size_t>(method)];
}


void drawAoMethodPicker(const char* label, render::IRenderer& renderer)
{
	const AoMethod current = renderer.getRenderSettings().ambient_occlusion;
	if (!ImGui::BeginCombo(label, getAoMethodLabel(current)))
	{
		ImGui::SetItemTooltip("Select the ambient occlusion mode for live rendering.");
		return;
	}
	for (size_t index = 0; index < std::size(kAoMethodLabels); ++index)
	{
		const auto method = static_cast<AoMethod>(index);
		const bool selected = method == current;
		if (ImGui::Selectable(kAoMethodLabels[index], selected) && !selected)
		{
			renderer.setAmbientOcclusion(method);
		}
		if (selected)
		{
			ImGui::SetItemDefaultFocus();
		}
	}
	ImGui::EndCombo();
}


bool wasPassScheduled(render::ERenderPassStatus status)
{
	using State = render::ERenderPassStatus;
	return status == State::kScheduled || status == State::kDebugOutput;
}


const char* getPassStatusLabel(render::ERenderPassStatus state)
{
	using enum render::ERenderPassStatus;
	switch (state)
	{
	case kPending: return "Awaiting frame";
	case kDisabled: return "Disabled";
	case kScheduled: return "Scheduled";
	case kDebugOutput: return "Debug output";
	case kManualExposure: return "Manual exposure";
	case kDebugView: return "Debug view";
	case kTaaDebugView: return "TAA debug view";
	case kNeedsDeferredInputs: return "Needs deferred inputs";
	case kNeedsDeferredLighting: return "Needs deferred light";
	case kNeedsGBuffer: return "Needs G-buffer";
	case kNeedsGpuCulling: return "Needs GPU culling";
	case kNeedsPostprocess: return "Needs postprocess";
	case kNeedsToneMapping: return "Needs tone mapping";
	case kNeedsPbr: return "Needs PBR";
	case kNeedsPointShadows: return "Needs point shadows";
	case kNeedsSpecularBrdf: return "Needs specular BRDF";
	case kUsingFxaa: return "FXAA selected";
	case kUsingSoftwareGi: return "Software GI selected";
	case kPreparationFailed: return "Preparation failed";
	case kNoConsumers: return "No consumers";
	case kNoInstances: return "No instances";
	case kNoActiveLight: return "No directional light";
	case kNoShadowLights: return "No shadow-casting lights";
	case kShadowBudgetZero: return "Shadow budget is zero";
	case kShadowStrengthZero: return "Shadow strength is zero";
	case kTooFewLights: return "Too few point lights";
	case kNothingToSort: return "Nothing to sort";
	case kGpuFallback: return "GPU work unavailable";
	case kNoEnvironment: return "No sky environment";
	case kNoReflectionInputs: return "No reflection inputs";
	case kNoTranslucency: return "No translucent draws";
	}
	return "";
}


const PassControls* findPassMapPass(Pass pass)
{
	const auto found = std::ranges::find(kPasses, pass, &PassControls::pass);
	return found == std::end(kPasses) ? nullptr : found;
}

}  // namespace engine
