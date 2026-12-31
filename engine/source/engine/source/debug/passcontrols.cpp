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


static void setConfiguredGiMethod(render::IRenderer& renderer, RenderPassSettings& settings, GiMethod method)
{
	selectGiMethod(settings.indirect_diffuse, method);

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
	const bool blocked = configured == GiMethod::kSsgiWithSoftwareGi && !settings.indirect_diffuse.usesScreenReuse();
	const char* preview = blocked ? "SSGI + Software GI (inactive)" :
		(configured == GiMethod::kNone ? "Select mode" : getGiMethodLabel(configured, compact));
	if (!ImGui::BeginCombo(label, preview))
	{
		ImGui::SetItemTooltip("Select the global illumination mode for live rendering.");
		if (blocked)
		{
			ImGui::TextWrapped("Screen reuse needs one surface bounce and Sky Bounce. The bounce limit also affects reflections.");
			if (ImGui::SmallButton("Use 1 bounce and enable Sky Bounce"))
			{
				selectGiMethod(settings.indirect_diffuse, configured);
				return true;
			}
		}
		return false;
	}

	bool changed = false;
	for (GiMethod method : kGiMethods)
	{
		const bool selected = method == configured;
		const bool hybrid = method == GiMethod::kSsgiWithSoftwareGi;
		const bool change_bounces = hybrid && settings.indirect_diffuse.bounces != 1;
		const char* name = change_bounces ? "SSGI + Software GI (sets 1 bounce)" : getGiMethodLabel(method);
		if (ImGui::Selectable(name, selected) && (!selected || blocked))
		{
			setConfiguredGiMethod(renderer, settings, method);
			changed = true;
		}
		if (hybrid)
		{
			ImGui::SetItemTooltip("Trace in screen space first, then trace misses against scene geometry. "
				"Enables Sky Bounce and sets the shared GI and reflection bounce limit to one.");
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
	case kUsingTracedSky: return "Traced sky includes visibility";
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


// Keep graph controls available even when GPU timing collection is compiled out.
std::span<const char* const> getPassTimingPaths(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& frame)
{
	static constexpr const char* kComputeSsao[] = { "/Deferred renderer/Compute SSAO", "/Deferred renderer/Compute SSAO blur" };
	static constexpr const char* kRasterSsao[] = { "/Deferred renderer/Raster SSAO", "/Deferred renderer/Raster SSAO blur" };
	static constexpr const char* kXeGtao[] = { "/Deferred renderer/XeGTAO", "/Deferred renderer/XeGTAO horizons",
		"/Deferred renderer/XeGTAO NRD", "/Deferred renderer/XeGTAO spatial", "/Deferred renderer/XeGTAO resolve" };
	static constexpr const char* kExposure[] = { "/Deferred renderer/Exposure histogram", "/Deferred renderer/Exposure" };
	static constexpr const char* kComputeTaa[] = { "/Deferred renderer/Compute TAA" };
	static constexpr const char* kSorting[] = {
		"/Deferred renderer/Sort opaque instances",
		"/Deferred renderer/Forward translucency/Sort visible translucent draws",
		"/Deferred renderer/Point light sort/Sort point lights by distance",
	};
	static constexpr const char* kMeshCulling[] = {
		"/Deferred renderer/Scatter mesh transforms", "/Deferred renderer/Upload mesh instances",
		"/Deferred renderer/Build opaque draw commands", "/Deferred renderer/Finalize indirect arguments",
		"/Deferred renderer/GPU mesh culling", "/Deferred renderer/GPU occlusion depth hierarchy",
		"/Deferred renderer/GPU occlusion culling",
	};
	static constexpr const char* kGBuffer[] = {
		"/Deferred renderer/G-buffer", "/Deferred renderer/Upload mesh decals", "/Deferred renderer/Deferred Decals",
	};
	static constexpr const char* kSsr[] = {
		"/Deferred renderer/Screen-space reflections", "/Deferred renderer/SSR depth hierarchy",
	};
	static constexpr const char* kSsgi[] = {
		"/Deferred renderer/SSGI depth hierarchy",
		"/Deferred renderer/Screen-space global illumination", "/Deferred renderer/SSGI filter",
		"/Deferred renderer/SSGI composite",
	};
	static constexpr const char* kIndirectDiffusePixels[] = {
		"/Deferred renderer/Indirect Diffuse/Depth hierarchy", "/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/Diffuse closest hits", "/Deferred renderer/Sky misses", "/Deferred renderer/Sky denoise and resample",
		"/Deferred renderer/Indirect Diffuse/Surface Lighting", "/Deferred renderer/Diffuse bounce",
		"/Deferred renderer/Diffuse visibility", "/Deferred renderer/Diffuse shading", "/Deferred renderer/Diffuse filter",
		"/Deferred renderer/Diffuse resolve", "/Deferred renderer/Diffuse composite",
		"/Deferred renderer/Indirect Diffuse + Specular/Paired Primary",
		"/Deferred renderer/Trace paired sun shadows", "/Deferred renderer/Trace paired point shadows",
	};
	static constexpr const char* kIndirectSpecular[] = {
		"/Deferred renderer/Indirect Specular", "/Deferred renderer/Specular bounce", "/Deferred renderer/Specular visibility",
		"/Deferred renderer/Specular shading", "/Deferred renderer/Specular filter", "/Deferred renderer/Specular resolve",
	};
	static constexpr const char* kDirectional[] = {
		"/Deferred renderer/Build shadow draw commands", "/Deferred renderer/CSM receivers", "/Deferred renderer/CSM casters",
		"/Deferred renderer/DirectionalShadow", "/Deferred renderer/Shadow resolve",
	};
	static constexpr const char* kPoint[] = {
		"/Deferred renderer/Build shadow draw commands", "/Deferred renderer/PointShadow",
	};
	static constexpr const char* kDeferredLighting[] = {
		"/Deferred renderer/DeferredLighting", "/Deferred renderer/Indirect Diffuse/Primary Rays",
		"/Deferred renderer/Diffuse closest hits", "/Deferred renderer/Sky misses", "/Deferred renderer/Sky denoise and resample",
	};
	static constexpr const char* kPostprocess[] = {
		"/Deferred renderer/Postprocess", "/Deferred renderer/Raster TAA", "/Deferred renderer/Compute TAA",
		"/Deferred renderer/Exposure", "/Deferred renderer/Exposure histogram", "/Deferred renderer/FXAA",
	};

	switch (pass.pass)
	{
	case Pass::kGpuMeshCulling: return kMeshCulling;
	case Pass::kGBuffer: return kGBuffer;
	case Pass::kSsr: return kSsr;
	case Pass::kGpuSorting: return kSorting;
	case Pass::kSsgi: return kSsgi;
	// The two shadow passes share a single batch. Charge it to the sun if both passes consume it.
	case Pass::kDirectionalShadows:
		return std::span(kDirectional).subspan(wasPassScheduled(frame.get(Pass::kDirectionalShadows)) ? 0 : 1);
	case Pass::kPointShadows:
		return std::span(kPoint).subspan(wasPassScheduled(frame.get(Pass::kDirectionalShadows)) ? 1 : 0);
	case Pass::kSoftwareSpecular: return kIndirectSpecular;
	case Pass::kSoftwareGi:
		return kIndirectDiffusePixels;
	case Pass::kDeferredLighting:
		// The shared primary traversal belongs to pixel GI when it consumes the hits, and to sky lighting otherwise.
		return isSoftwarePixelGi(frame.gi_method)
			? std::span<const char* const>(kDeferredLighting).first(1) : std::span<const char* const>(kDeferredLighting);
	case Pass::kPostprocess: return kPostprocess;
	case Pass::kToneMapping:
		if (!wasPassScheduled(frame.get(Pass::kToneMapping))) return {};
		break;
	case Pass::kExposure: return kExposure;
	case Pass::kSsao:
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kXeGtao)
		{
			return kXeGtao;
		}
		if (settings.ambient_occlusion == render::EAmbientOcclusion::kCompute)
		{
			return kComputeSsao;
		}
		return kRasterSsao;
	case Pass::kTaa:
		if (settings.taa_implementation == render::ETaaImplementation::kCompute)
		{
			return kComputeTaa;
		}
		break;
	default: break;
	}
	return pass.gpu_path ? std::span<const char* const>(&pass.gpu_path, 1) : std::span<const char* const>{};
}


bool matchesGraphPass(const PassControls& pass, const render::RenderSettings& settings,
	const render::RenderPassFrameStatus& status, std::string_view node)
{
	if (node.empty()) return false;
	if (pass.pass == Pass::kGlobalIllumination)
	{
		for (Pass method : { Pass::kSsgi, Pass::kSoftwareGi })
		{
			const auto* child = findPassMapPass(method);
			if (child && (getGiMethodPasses(status.gi_method) & passMask(method)) && matchesGraphPass(*child, settings, status, node))
				return true;
		}
		return false;
	}
	for (std::string_view path : getPassTimingPaths(pass, settings, status))
	{
		constexpr std::string_view root = "/Deferred renderer/";
		if (!path.starts_with(root)) continue;
		path.remove_prefix(root.size());
		if (path == node || (path.starts_with(node) && path[node.size()] == '/')) return true;
	}
	return false;
}


Pass getGraphPassOwner(std::string_view node, const render::RenderSettings& settings, const render::RenderPassFrameStatus& status)
{
	// A container can include a nested GPU zone owned by a different control.
	if (node == "Forward translucency") return Pass::kForwardTranslucency;
	if (node == "Postprocess") return wasPassScheduled(status.get(Pass::kToneMapping)) ? Pass::kToneMapping : Pass::kPostprocess;
	if (node == "Resolve output") return Pass::kPostprocess;
	// Clears keep the owning pass accessible while its shading work is disabled.
	if (node == "Clear G-buffer") return Pass::kGBuffer;
	if (node == "Clear Scene Lighting") return Pass::kDeferredLighting;
	for (const auto& pass : kPasses)
	{
		if (pass.pass == Pass::kPostprocess || pass.pass == Pass::kGlobalIllumination) continue;
		if (matchesGraphPass(pass, settings, status, node)) return isGiPass(pass.pass) ? Pass::kGlobalIllumination : pass.pass;
	}
	return Pass::kCount;
}

}  // namespace engine
