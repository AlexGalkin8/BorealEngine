#include "debugmenu.h"

#include <engine/core/utility/debugstats.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/renderer.h>
#include <engine/scene/scene.h>

#include <imgui.h>

#include <algorithm>
#include <utility>


namespace engine {

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)

struct TimingNode
{
	std::string name;
	std::vector<TimingNode> children;
	const core::TimingStatistics* history = nullptr;
};


static void drawTimingNode(const TimingNode& node, core::TimingStatistics::Clock::time_point now)
{
	const core::TimingStatistics* history = node.history;
	const bool is_leaf = node.children.empty();
	const ImGuiTreeNodeFlags flags = is_leaf ? ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen : ImGuiTreeNodeFlags_None;
	const bool stale = history && !history->isActive(now);
	if (stale)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
	}
	const bool open = history
		? ImGui::TreeNodeEx(node.name.c_str(), flags, "%s  %.3f ms  (avg %.3f)", node.name.c_str(), history->getLatest(), history->getAverage())
		: ImGui::TreeNodeEx(node.name.c_str(), flags);
	if (stale)
	{
		ImGui::PopStyleColor();
	}
	if (!open || is_leaf)
	{
		return;
	}

	for (const TimingNode& child : node.children)
	{
		drawTimingNode(child, now);
	}
	ImGui::TreePop();
}


static void drawTimingTree(const core::Profiler::Timings& timings)
{
	using TimingEntry = core::Profiler::Timings::value_type;
	std::vector<const TimingEntry*> entries;
	entries.reserve(timings.size());
	for (const TimingEntry& timing : timings)
	{
		entries.push_back(&timing);
	}
	std::sort(entries.begin(), entries.end(), [](const TimingEntry* left, const TimingEntry* right)
	{
		return left->second.order < right->second.order;
	});

	TimingNode root;
	for (const TimingEntry* timing : entries)
	{
		TimingNode* node = &root;
		std::string_view path = timing->first;
		for (;;)
		{
			const size_t separator = path.find('/');
			const std::string_view name = path.substr(0, separator);
			const auto child = std::find_if(node->children.begin(), node->children.end(), [name](const TimingNode& entry)
			{
				return entry.name == name;
			});
			if (child == node->children.end())
			{
				node->children.push_back({ std::string(name), {}, nullptr });
				node = &node->children.back();
			}
			else
			{
				node = &*child;
			}

			if (separator == std::string_view::npos)
			{
				node->history = &timing->second.statistics;
				break;
			}
			path.remove_prefix(separator + 1);
		}
	}
	const core::TimingStatistics::Clock::time_point now = core::TimingStatistics::Clock::now();
	for (const TimingNode& child : root.children)
	{
		drawTimingNode(child, now);
	}
}

#endif


using render::RenderPassSettings;

struct PassControls
{
	const char* name;
	bool RenderPassSettings::* enabled;
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	const char* gpu_path = nullptr;
#endif
};

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
#define PASS_TIMING_PATH(name) , "/Render frame/Deferred renderer/" name
#else
#define PASS_TIMING_PATH(name)
#endif

static constexpr PassControls kPasses[] = {
	{ "Depth prepass", &RenderPassSettings::depth_prepass PASS_TIMING_PATH("Depth prepass") },
	{ "G-buffer", &RenderPassSettings::gbuffer PASS_TIMING_PATH("G-buffer") },
	{ "Directional shadows", &RenderPassSettings::directional_shadows PASS_TIMING_PATH("DirectionalShadow") },
	{ "SSAO", &RenderPassSettings::ambient_occlusion PASS_TIMING_PATH("Raster SSAO") },
	{ "Deferred lighting", &RenderPassSettings::deferred_lighting PASS_TIMING_PATH("DeferredLighting") },
	{ "Sky", &RenderPassSettings::sky PASS_TIMING_PATH("Sky") },
	{ "Screen-space reflections", &RenderPassSettings::screen_space_reflections PASS_TIMING_PATH("Screen-space reflections") },
	{ "Fog", &RenderPassSettings::fog },
	{ "Forward translucency", &RenderPassSettings::forward_translucency },
	{ "Postprocess", &RenderPassSettings::postprocess PASS_TIMING_PATH("Postprocess") },
	{ "TAA", &RenderPassSettings::taa PASS_TIMING_PATH("Postprocess/Raster TAA") },
	{ "Exposure", &RenderPassSettings::exposure },
	{ "Motion blur", &RenderPassSettings::motion_blur },
	{ "Depth of field", &RenderPassSettings::depth_of_field },
	{ "Bloom", &RenderPassSettings::bloom },
	{ "Lens flare", &RenderPassSettings::lens_flare },
	{ "Tone mapping", &RenderPassSettings::tone_mapping },
	{ "FXAA", &RenderPassSettings::fxaa PASS_TIMING_PATH("Postprocess/FXAA") },
};

#undef PASS_TIMING_PATH


static bool drawPassSettings(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer, RenderPassSettings& settings)
{
	bool changed = false;
	if (pass.enabled == &RenderPassSettings::directional_shadows)
	{
		scene::DirectionalLight& light = scene.getDirectionalLight();
		ImGui::DragFloat("Coverage width", &light.shadow_width, 0.1f, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Cascade distance", &light.cascade_shadow_distance, 1.0f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Zero uses a single shadow map.");
		int shadow_filter = static_cast<int>(light.shadow_filter);
		if (ImGui::Combo("Shadow filter", &shadow_filter, "PCF\0PCSS\0"))
		{
			light.shadow_filter = static_cast<scene::EShadowFilter>(shadow_filter);
		}
		if (light.shadow_filter == scene::EShadowFilter::kPcss)
		{
			ImGui::DragFloat("Light angular radius (deg)", &light.shadow_light_angular_radius_degrees,
				0.05f, 0.0f, scene::kMaxShadowLightAngularRadiusDegrees, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		}
		ImGui::DragFloat("Depth bias", &light.shadow_depth_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::DragFloat("Normal bias", &light.shadow_normal_bias, 0.0001f, 0.0f, 1.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		float center[] = { light.shadow_center.x, light.shadow_center.y, light.shadow_center.z };
		if (ImGui::DragFloat3("Coverage center", center, 0.1f))
		{
			light.shadow_center = { center[0], center[1], center[2] };
		}
	}
	else if (pass.enabled == &RenderPassSettings::ambient_occlusion)
	{
		using render::EAmbientOcclusion;
		int implementation = renderer.getRenderSettings().ambient_occlusion == EAmbientOcclusion::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setAmbientOcclusion(implementation == 1 ? EAmbientOcclusion::kCompute : EAmbientOcclusion::kRaster);
		}
		changed |= ImGui::Checkbox("Blur", &settings.ambient_occlusion_blur);
		changed |= ImGui::SliderFloat("Radius", &settings.ssao_radius, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat("Power", &settings.ssao_power, 0.5f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::deferred_lighting)
	{
		changed |= ImGui::Checkbox("Specular anti-aliasing", &settings.specular_anti_aliasing);
	}
	else if (pass.enabled == &RenderPassSettings::screen_space_reflections)
	{
		changed |= ImGui::DragFloat("Max Trace Distance", &settings.ssr_max_trace_distance, 0.05f,
			render::kMinSsrTraceDistance, render::kMaxSsrTraceDistance, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
	}
	else if (pass.enabled == &RenderPassSettings::taa)
	{
		using render::ETaaImplementation;
		int implementation = renderer.getRenderSettings().taa_implementation == ETaaImplementation::kCompute ? 1 : 0;
		if (ImGui::Combo("Implementation", &implementation, "Raster\0Compute\0"))
		{
			renderer.setTaaImplementation(implementation == 1 ? ETaaImplementation::kCompute : ETaaImplementation::kRaster);
		}
		changed |= ImGui::Checkbox("Projection jitter", &settings.taa_jitter);
		using render::ETaaDebugView;
		int debug_view = static_cast<int>(settings.taa_debug_view);
		if (ImGui::Combo("History debug view", &debug_view, "Off\0History weight\0History decision\0"))
		{
			settings.taa_debug_view = static_cast<ETaaDebugView>(debug_view);
			changed = true;
		}
		if (settings.taa_debug_view == ETaaDebugView::kHistoryDecision)
		{
			ImGui::TextUnformatted("Green: accepted | Yellow: color clamped");
			ImGui::TextUnformatted("Gray: no history | Blue: off-screen | Red: depth mismatch");
		}
	}
	else if (pass.enabled == &RenderPassSettings::exposure)
	{
		changed |= ImGui::Checkbox("Auto exposure", &settings.auto_exposure);
		const char* exposure_label = settings.auto_exposure ? "Compensation (EV)" : "Exposure (EV)";
		changed |= ImGui::SliderFloat(exposure_label, &settings.exposure_ev, scene::kMinExposureEv, scene::kMaxExposureEv,
			"%.1f", ImGuiSliderFlags_AlwaysClamp);
		if (settings.auto_exposure)
		{
			changed |= ImGui::DragFloat("Brighten (entering shade)", &settings.exposure_brighten_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure increases when entering a darker area.");
			changed |= ImGui::DragFloat("Darken (entering sun)", &settings.exposure_darken_rate, 0.05f,
				render::kMinExposureAdaptationRate, render::kMaxExposureAdaptationRate, "%.2f 1/s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Rate at which exposure decreases when entering a brighter area.");
		}
	}
	else
	{
		ImGui::TextDisabled("No adjustable parameters.");
	}
	return changed;
}


#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)

static void drawPassProfile(const char* path, const core::Profiler::Snapshot& timings)
{
	if (!path)
	{
		ImGui::TextDisabled("No separate GPU timing.");
		return;
	}

	const auto timing = std::find_if(timings.gpu.begin(), timings.gpu.end(), [path](const core::Profiler::Timings::value_type& entry)
	{
		const std::string_view recorded_path = entry.first;
		return recorded_path == std::string_view(path).substr(1) || recorded_path.ends_with(path);
	});
	if (timing == timings.gpu.end())
	{
		ImGui::TextDisabled("Waiting for a completed GPU sample.");
		return;
	}

	const core::TimingStatistics& history = timing->second.statistics;
	ImGui::Text("Current: %.3f ms", history.getLatest());
	ImGui::Text("Avg: %.3f ms", history.getAverage());
	ImGui::Text("Max: %.3f ms", history.getMaximum());
	if (!history.isActive(core::TimingStatistics::Clock::now()))
	{
		ImGui::TextDisabled("No recent GPU samples.");
	}
}

#endif


static bool drawPassWindow(const PassControls& pass, scene::Scene& scene, render::IRenderer& renderer
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	, const core::Profiler::Snapshot& timings
#endif
)
{
	bool is_open = true;
	ImGui::SetNextWindowSize(ImVec2(400.0f, 340.0f), ImGuiCond_FirstUseEver);
	if (ImGui::Begin(pass.name, &is_open))
	{
		RenderPassSettings settings = renderer.getRenderSettings().passes;
		bool changed = ImGui::Checkbox("Enabled", &(settings.*pass.enabled));
		if (changed && pass.enabled == &RenderPassSettings::taa && settings.taa)
		{
			settings.fxaa = false;
		}
		if (changed && pass.enabled == &RenderPassSettings::fxaa && settings.fxaa)
		{
			settings.taa = false;
		}
		ImGui::SeparatorText("Settings");
		changed |= drawPassSettings(pass, scene, renderer, settings);
		if (changed)
		{
			renderer.setPassSettings(settings);
		}

#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
		ImGui::SeparatorText("Profile");
		const bool compute_ssao = pass.enabled == &RenderPassSettings::ambient_occlusion
			&& renderer.getRenderSettings().ambient_occlusion == render::EAmbientOcclusion::kCompute;
		const bool compute_taa = pass.enabled == &RenderPassSettings::taa
			&& renderer.getRenderSettings().taa_implementation == render::ETaaImplementation::kCompute;
		const char* gpu_path = compute_ssao ? "/Render frame/Deferred renderer/Compute SSAO" : pass.gpu_path;
		drawPassProfile(compute_taa ? "/Render frame/Deferred renderer/Postprocess/Compute TAA" : gpu_path, timings);
#elif defined(BOREAL_PROFILING)
		ImGui::SeparatorText("Profile");
		ImGui::TextDisabled("GPU profiling is available in Debug builds.");
#endif
	}
	ImGui::End();
	return is_open;
}


static void drawDebugStats(const std::vector<core::DebugStatSample>& stats)
{
	if (stats.empty())
	{
		ImGui::TextDisabled("No counters registered.");
		return;
	}

	size_t group_start = 0;
	while (group_start < stats.size())
	{
		const std::string& group = stats[group_start].group;
		size_t group_end = group_start + 1;
		while (group_end < stats.size() && stats[group_end].group == group)
		{
			++group_end;
		}

		if (ImGui::TreeNodeEx(group.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (ImGui::BeginTable("Counters", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
			{
				ImGui::TableSetupColumn("Counter", ImGuiTableColumnFlags_WidthStretch);
				ImGui::TableSetupColumn("Value");
				ImGui::TableSetupColumn("Sample");
				ImGui::TableHeadersRow();
				for (size_t index = group_start; index < group_end; ++index)
				{
					const core::DebugStatSample& stat = stats[index];
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(stat.name.c_str());
					ImGui::TableNextColumn();
					ImGui::Text("%lld", static_cast<long long>(stat.value));
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(stat.type == core::EDebugStatType::kFrameCounter ? "Last frame" : "Current");
				}
				ImGui::EndTable();
			}
			ImGui::TreePop();
		}
		group_start = group_end;
	}
}


static void drawDescriptorStatistics(const render::DescriptorStatistics& statistics)
{
	if (ImGui::BeginTable("Descriptor heap statistics", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
	{
		ImGui::TableSetupColumn("Heap", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Capacity");
		ImGui::TableSetupColumn("Used");
		ImGui::TableSetupColumn("Free");
		ImGui::TableSetupColumn("Peak used");
		ImGui::TableHeadersRow();

		const auto draw_heap = [](const char* name, const render::DescriptorHeapStatistics& heap)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(name);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.capacity);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.used);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.capacity - heap.used);
			ImGui::TableNextColumn();
			ImGui::Text("%u", heap.peak_used);
		};
		draw_heap("RTV", statistics.rtv);
		draw_heap("DSV", statistics.dsv);
		draw_heap("CBV/SRV/UAV (CPU)", statistics.cpu_cbv_srv_uav);
		draw_heap("CBV/SRV/UAV (shader-visible)", statistics.shader_visible_cbv_srv_uav);
		ImGui::EndTable();
	}
	ImGui::Text("Largest shader-visible free range: %u", statistics.largest_shader_visible_free_range);
}


static void drawPointLights(scene::Scene& scene, bool& is_open)
{
	if (ImGui::Begin("Point lights", &is_open, ImGuiWindowFlags_AlwaysAutoResize))
	{
		std::vector<scene::PointLight>& lights = scene.getPointLights();
		for (size_t index = 0; index < lights.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			ImGui::SeparatorText(("Point light " + std::to_string(index + 1)).c_str());
			scene::PointLight& light = lights[index];
			ImGui::Checkbox("Enabled", &light.enabled);
			float position[] = { light.position.x, light.position.y, light.position.z };
			if (ImGui::DragFloat3("Position", position, 0.05f))
			{
				light.position = { position[0], position[1], position[2] };
			}
			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::DragFloat("Intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::DragFloat("Radius", &light.radius, 0.05f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			const bool remove = ImGui::Button("Remove");
			ImGui::PopID();
			if (remove)
			{
				lights.erase(lights.begin() + index);
				break;
			}
		}

		ImGui::BeginDisabled(lights.size() >= scene::kMaxPointLights);
		if (ImGui::Button("Add point light"))
		{
			lights.emplace_back();
		}
		ImGui::EndDisabled();
	}
	ImGui::End();
}


DebugMenu::DebugMenu(render::IRenderDevice& render_device, const std::vector<std::string>& scene_names,
	const std::string& active_scene_name)
	: render_device_(render_device)
	, scene_names_(scene_names)
	, active_scene_name_(active_scene_name)
{}


void DebugMenu::recordFrameTime(float seconds)
{
	if (seconds > 0.0f)
	{
		frame_times_.add(seconds * 1000.0f);
		frame_rates_.add(1.0f / seconds);
	}
}


DebugMenu::SceneRequest DebugMenu::draw(scene::Scene& scene, render::IRenderer& renderer)
{
	const render::RenderSettings& render_settings = renderer.getRenderSettings();
	SceneRequest scene_request;
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f, 5.0f));
	ImGui::PushStyleColor(ImGuiCol_MenuBarBg, ImVec4(0.08f, 0.12f, 0.15f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.13f, 0.34f, 0.35f, 1.0f));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.17f, 0.42f, 0.43f, 1.0f));
	float menu_height = ImGui::GetFrameHeight();
	if (ImGui::BeginMainMenuBar())
	{
		menu_height = ImGui::GetWindowHeight();
		if (ImGui::BeginMenu("View"))
		{
			if (ImGui::MenuItem("Hide debug interface", "F1"))
			{
				visible_ = false;
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Scene", !active_scene_name_.empty() || !scene_names_.empty()))
		{
			scene_request.restart_level = ImGui::MenuItem("Restart Level", nullptr, false, !active_scene_name_.empty());
			if (!scene_names_.empty())
			{
				ImGui::Separator();
			}
			for (const std::string& scene_name : scene_names_)
			{
				const bool active = scene_name == active_scene_name_;
				if (ImGui::MenuItem(scene_name.c_str(), nullptr, active) && !active)
				{
					scene_request.scene_name = scene_name;
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Render"))
		{
			if (ImGui::BeginMenu("Lights"))
			{
				ImGui::MenuItem("Directional Light", nullptr, &show_directional_light_);
				ImGui::MenuItem("Point lights", nullptr, &show_point_lights_);
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Environment"))
			{
				float intensity = scene.getDiffuseIblIntensity();
				if (ImGui::SliderFloat("Diffuse IBL intensity", &intensity, 0.0f, scene::kMaxDiffuseIblIntensity,
					"%.2f", ImGuiSliderFlags_AlwaysClamp))
				{
					scene.setDiffuseIblIntensity(intensity);
				}
				ImGui::EndMenu();
			}
			ImGui::MenuItem("Rendering statistics", nullptr, &show_rendering_stats_);

			if (ImGui::BeginMenu("Passes"))
			{
				for (int index = 0; index < static_cast<int>(std::size(kPasses)); ++index)
				{
					if (ImGui::MenuItem(kPasses[index].name, nullptr, selected_pass_ == index))
					{
						selected_pass_ = index;
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Anti-aliasing"))
			{
				RenderPassSettings settings = renderer.getRenderSettings().passes;
				const int current = settings.fxaa ? 1 : (settings.taa ? 2 : 0);
				const char* modes[] = { "Off", "FXAA", "TAA" };
				for (int mode = 0; mode < static_cast<int>(std::size(modes)); ++mode)
				{
					if (ImGui::MenuItem(modes[mode], nullptr, mode == current))
					{
						settings.fxaa = mode == 1;
						settings.taa = mode == 2;
						renderer.setPassSettings(settings);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Lighting model"))
			{
				using render::ELightingModel;
				struct LightingModel
				{
					const char* label;
					ELightingModel model;
				};
				static constexpr LightingModel kLightingModels[] = {
					{ "Diffuse", ELightingModel::kDiffuse },
					{ "Blinn-Phong", ELightingModel::kBlinnPhong },
					{ "PBR", ELightingModel::kPBR },
				};
				for (const LightingModel& lighting : kLightingModels)
				{
					if (ImGui::MenuItem(lighting.label, nullptr, render_settings.lighting_model == lighting.model))
					{
						renderer.setLightingModel(lighting.model);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Debug view"))
			{
				for (const render::DebugRenderViewEntry& view : render::kDebugRenderViews)
				{
					if (ImGui::MenuItem(view.label, nullptr, render_settings.debug_view == view.mode))
					{
						renderer.setDebugView(view.mode);
					}
				}
				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Engine"))
		{
			if (ImGui::MenuItem("Pause when unfocused", nullptr, pause_on_focus_lost_))
			{
				pause_on_focus_lost_ = !pause_on_focus_lost_;
			}
			ImGui::EndMenu();
		}
		if (ImGui::BeginMenu("Tools"))
		{
			ImGui::MenuItem("ImGui Metrics", nullptr, &show_imgui_metrics_);
			if (ImGui::MenuItem("Capture frame", nullptr, false, render_device_.hasFrameCapturer()))
			{
				render_device_.requestFrameCapture();
			}
			ImGui::EndMenu();
		}
		ImGui::EndMainMenuBar();
	}
	ImGui::PopStyleColor(3);
	ImGui::PopStyleVar();

	if (!visible_)
	{
		return scene_request;
	}

	if (show_directional_light_)
	{
		if (ImGui::Begin("Directional light", &show_directional_light_, ImGuiWindowFlags_AlwaysAutoResize))
		{
			scene::DirectionalLight& light = scene.getDirectionalLight();
			ImGui::Checkbox("Enabled", &light.enabled);
			float direction[] = { light.direction_to_light.x, light.direction_to_light.y, light.direction_to_light.z };
			if (ImGui::SliderFloat3("Direction to light", direction, -1.0f, 1.0f))
			{
				light.direction_to_light = { direction[0], direction[1], direction[2] };
			}

			float color[] = { light.color.x, light.color.y, light.color.z };
			if (ImGui::ColorEdit3("Color", color, ImGuiColorEditFlags_Float))
			{
				light.color = { color[0], color[1], color[2] };
			}
			ImGui::Checkbox("Use lux", &light.use_lux);
			ImGui::DragFloat(light.use_lux ? "Illuminance (lx)" : "Intensity", &light.intensity, light.use_lux ? 1.0f : 0.05f);
			if (light.intensity < 0.0f)
			{
				light.intensity = 0.0f;
			}
		}
		ImGui::End();
	}
	if (show_point_lights_)
	{
		drawPointLights(scene, show_point_lights_);
	}
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
	const bool show_profiler = selected_pass_ >= 0 || show_rendering_stats_;
	const core::Profiler::Snapshot timings = show_profiler ? core::Profiler::getSnapshot() : core::Profiler::Snapshot{};
#endif
	if (selected_pass_ >= 0)
	{
		const PassControls& pass = kPasses[selected_pass_];
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
		const bool open = drawPassWindow(pass, scene, renderer, timings);
#else
		const bool open = drawPassWindow(pass, scene, renderer);
#endif
		if (!open)
		{
			selected_pass_ = -1;
		}
	}
	if (show_rendering_stats_)
	{
		ImGui::SetNextWindowPos(ImVec2(12.0f, menu_height + 8.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(480.0f, 420.0f), ImGuiCond_FirstUseEver);
		if (ImGui::Begin("Rendering statistics", &show_rendering_stats_))
		{
			ImGui::Text("Frame time: %.2f ms (avg %.2f)", frame_times_.getLatest(), frame_times_.getAverage());
			ImGui::Text("Frame rate: %.1f FPS (avg %.1f)", frame_rates_.getLatest(), frame_rates_.getAverage());
			ImGui::Separator();
			ImGui::Text("Back buffer: %u x %u", render_settings.render_width, render_settings.render_height);
			if (ImGui::CollapsingHeader("Counters"))
			{
				drawDebugStats(core::DebugStats::getSnapshot());
			}
			if (ImGui::CollapsingHeader("Descriptor heaps"))
			{
				drawDescriptorStatistics(render_device_.getDescriptorStatistics());
			}
#if defined(BOREAL_DEBUG) && defined(BOREAL_PROFILING)
			if (ImGui::CollapsingHeader("CPU timings"))
			{
				ImGui::PushID("cpu_timings");
				drawTimingTree(timings.cpu);
				ImGui::PopID();
			}
			if (ImGui::CollapsingHeader("GPU timings (last completed)"))
			{
				ImGui::PushID("gpu_timings");
				drawTimingTree(timings.gpu);
				ImGui::PopID();
			}
#endif
		}
		ImGui::End();
	}
	if (show_imgui_metrics_)
	{
		ImGui::ShowMetricsWindow(&show_imgui_metrics_);
	}
	return scene_request;
}

}  // namespace engine
