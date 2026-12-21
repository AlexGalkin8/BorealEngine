#include "../debugmenu.h"
#include "passcontrols.hpp"
#include <imgui_internal.h>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <span>
#include <type_traits>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")


namespace engine {

static constexpr char kDebugLayoutSettingsType[] = "BorealDebug";
static constexpr char kRenderQualityName[] = "Render Quality";
static constexpr char kProfileModeSettingsName[] = "Profile Stats Mode";
static constexpr char kPassMapSettingsName[] = "Pass Map View";


static std::string getDebugLayoutPath(const std::string& settings_file_name)
{
	namespace fs = std::filesystem;
	PWSTR local_app_data = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)))
	{
		return {};
	}
	const fs::path layout_dir = fs::path(local_app_data) / L"BorealEngine" / L"DebugMenu";
	CoTaskMemFree(local_app_data);
	std::error_code error;
	fs::create_directories(layout_dir, error);
	if (error)
	{
		return {};
	}

	const fs::path project_settings = fs::weakly_canonical(utility::translateStringToWString(settings_file_name), error);
	if (error)
	{
		return {};
	}
	const std::string key = utility::translateWStringToString(project_settings.generic_wstring());
	uint64_t hash = 14695981039346656037ull;
	for (unsigned char byte : key)
	{
		hash = (hash ^ byte) * 1099511628211ull;
	}
	const fs::path path = layout_dir / std::format(L"{:016x}.ini", hash);
	return utility::translateWStringToString(path.wstring());
}


static void readPassMapCanvasSettings(std::string_view text, PassMapCanvasView& view)
{
	std::array<float, 3> values{};
	for (float& value : values)
	{
		const size_t separator = text.find(' ');
		const std::string_view field = text.substr(0, separator);
		const char* end = field.data() + field.size();
		const auto result = std::from_chars(field.data(), end, value);
		if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value))
		{
			return;
		}
		text.remove_prefix(separator == std::string_view::npos ? text.size() : separator + 1);
	}
	if (text.empty())
	{
		view.zoom = std::clamp(values[0], kPassMapMinimumZoom, kPassMapMaximumZoom);
		view.offset_x = values[1];
		view.offset_y = values[2];
	}
}


static void readPassMapSettings(PassMapNavigation& navigation, std::string_view line)
{
	const size_t separator = line.find('=');
	if (separator == std::string_view::npos)
	{
		return;
	}
	const std::string_view key = line.substr(0, separator);
	const std::string_view value = line.substr(separator + 1);
	const auto read_option = [value](auto& option, const auto& names)
	{
		const auto found = std::ranges::find(names, value);
		if (found != std::end(names))
		{
			option = static_cast<std::remove_reference_t<decltype(option)>>(found - std::begin(names));
		}
	};
	if (key == "ActiveTab")
	{
		read_option(navigation.active_tab, kPassMapTabNames);
		navigation.requested_tab = navigation.active_tab;
	}
	else if (key == "FrameCanvas")
	{
		readPassMapCanvasSettings(value, navigation.getView(EPassMapTab::kFrame));
	}
	else if (key == "PostprocessCanvas")
	{
		readPassMapCanvasSettings(value, navigation.getView(EPassMapTab::kPostprocess));
	}
	else if (key == "StatusFilter")
	{
		read_option(navigation.status_filter, kPassMapStatusNames);
	}
	else if (key == "DependencyDirection")
	{
		read_option(navigation.dependency_mode, kPassMapDependencyNames);
	}
	else if (key == "GiExpanded")
	{
		navigation.gi_expanded = value == "1";
	}
	else if ((key == "ColorGpuLoad" || key == "HighlightGpuTop") && (value == "0" || value == "1"))
	{
		navigation.color_gpu_load = value == "1";
	}
}


static void writePassMapSettings(const PassMapNavigation& navigation, ImGuiTextBuffer& output)
{
	const PassMapCanvasView& frame = navigation.views[static_cast<size_t>(EPassMapTab::kFrame)];
	const PassMapCanvasView& postprocess = navigation.views[static_cast<size_t>(EPassMapTab::kPostprocess)];
	const std::string settings = std::format(
		"[{}][{}]\nActiveTab={}\nFrameCanvas={} {} {}\nPostprocessCanvas={} {} {}\nStatusFilter={}\n"
		"DependencyDirection={}\nColorGpuLoad={}\nGiExpanded={}\n\n",
		kDebugLayoutSettingsType, kPassMapSettingsName, kPassMapTabNames[static_cast<size_t>(navigation.active_tab)],
		frame.zoom, frame.offset_x, frame.offset_y, postprocess.zoom, postprocess.offset_x, postprocess.offset_y,
		kPassMapStatusNames[static_cast<size_t>(navigation.status_filter)],
		kPassMapDependencyNames[static_cast<size_t>(navigation.dependency_mode)], navigation.color_gpu_load ? 1 : 0, navigation.gi_expanded ? 1 : 0);
	output.append(settings.data(), settings.data() + settings.size());
}


void DebugMenu::configureLayout(const std::string& settings_file_name)
{
	layout_ini_path_ = getDebugLayoutPath(settings_file_name);
	if (layout_ini_path_.empty())
	{
		return;
	}

	ImGuiSettingsHandler handler;
	handler.TypeName = kDebugLayoutSettingsType;
	handler.TypeHash = ImHashStr(handler.TypeName);
	handler.UserData = this;
	handler.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, const char* name) -> void*
	{
		DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		if (std::string_view(name) == kRenderQualityName)
		{
			return &menu.quality_preferences_;
		}
		if (std::string_view(name) == kProfileModeSettingsName)
		{
			return menu.statistics_.get();
		}
		if (std::string_view(name) == kPassMapSettingsName)
		{
			return &menu.pass_map_navigation_;
		}
		return menu.findWindowState(name);
	};
	handler.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, void* entry, const char* text)
	{
		DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		const std::string_view line = text;
		if (entry == &menu.quality_preferences_)
		{
			menu.quality_preferences_.read(line);
			return;
		}
		if (entry == menu.statistics_.get())
		{
			if (line == "Advanced=0" || line == "Advanced=1")
			{
				menu.setProfileAdvanced(line.back() == '1');
			}
			return;
		}
		if (entry == &menu.pass_map_navigation_)
		{
			readPassMapSettings(menu.pass_map_navigation_, line);
			return;
		}
		WindowState& window = *static_cast<WindowState*>(entry);
		if (line == "Open=0" || line == "Open=1")
		{
			window.open = line.back() == '1';
		}
		else if (line == "Pinned=0" || line == "Pinned=1")
		{
			window.pinned = line.back() == '1';
		}
		else if (line == "AdvancedSettings=0" || line == "AdvancedSettings=1")
		{
			window.advanced_settings = line.back() == '1';
		}
	};
	handler.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* settings, ImGuiTextBuffer* output)
	{
		const DebugMenu& menu = *static_cast<DebugMenu*>(settings->UserData);
		output->appendf("[%s][%s]\n", kDebugLayoutSettingsType, kRenderQualityName);
		for (const auto& entry : menu.quality_preferences_.entries)
		{
			if (entry.quality != ERenderQuality::kCustom)
			{
				output->appendf("%s=%s\n", entry.key, RenderQualityPreferences::kLabels[static_cast<size_t>(entry.quality)]);
			}
		}
		output->append("\n");
		const auto write_window = [output](const char* name, const WindowState& window)
		{
			output->appendf("[%s][%s]\nOpen=%d\nPinned=%d\n", kDebugLayoutSettingsType, name, window.open, window.open && window.pinned);
			if (window.advanced_settings)
			{
				output->appendf("AdvancedSettings=1\n");
			}
			output->append("\n");
		};
		write_window("Directional light", menu.directional_light_);
		write_window("Point lights", menu.point_lights_);
		write_window("Pass Map", menu.pass_map_);
		writePassMapSettings(menu.pass_map_navigation_, *output);
		write_window("Profile Stats", menu.profile_stats_);
#ifdef BOREAL_PROFILING
		write_window("CPU Map", menu.cpu_map_window_);
#endif
		write_window("ImGui Metrics", menu.imgui_metrics_);
		for (size_t index = 0; index < menu.pass_windows_.size(); ++index)
		{
			if (!isGiPass(kPasses[index].pass))
			{
				write_window(kPasses[index].name, menu.pass_windows_[index]);
			}
		}
		output->appendf("[%s][%s]\nAdvanced=%d\n\n", kDebugLayoutSettingsType, kProfileModeSettingsName, menu.isProfileAdvanced());
	};
	ImGui::AddSettingsHandler(&handler);
	ImGui::GetIO().IniFilename = layout_ini_path_.c_str();
	ImGui::LoadIniSettingsFromDisk(layout_ini_path_.c_str());
	const std::pair<const char*, const char*> renamed_windows[] = {
		{ "Global Illumination", "Indirect Diffuse" },
		{ "Software Specular Reflections", "Indirect Specular" },
	};
	for (const auto& [old_name, new_name] : renamed_windows)
	{
		const ImGuiWindowSettings* previous = ImGui::FindWindowSettingsByID(ImHashStr(old_name));
		if (previous && !ImGui::FindWindowSettingsByID(ImHashStr(new_name)))
		{
			// Creating an entry can relocate the settings storage.
			const ImGuiWindowSettings saved = *previous;
			ImGuiWindowSettings& current = *ImGui::CreateNewWindowSettings(new_name);
			current.Pos = saved.Pos;
			current.Size = saved.Size;
			current.Collapsed = saved.Collapsed;
		}
	}
}


DebugMenu::WindowState* DebugMenu::findWindowState(std::string_view name)
{
	const std::pair<std::string_view, WindowState*> windows[] = {
		{ "Directional light", &directional_light_ },
		{ "Point lights", &point_lights_ },
		{ "Pass Map", &pass_map_ },
		{ "Profile Stats", &profile_stats_ },
#ifdef BOREAL_PROFILING
		{ "CPU Map", &cpu_map_window_ },
#endif
		{ "ImGui Metrics", &imgui_metrics_ },
	};
	for (const auto& [label, window] : windows)
	{
		if (label == name)
		{
			return window;
		}
	}
	for (size_t index = 0; index < pass_windows_.size(); ++index)
	{
		const PassControls& pass = kPasses[index];
		if (!isGiPass(pass.pass) && (pass.name == name || (pass.pass == Pass::kSsao && name == "SSAO") ||
			(pass.pass == Pass::kGlobalIllumination && name == "Global Illumination") ||
			(pass.pass == Pass::kSoftwareSpecular && name == "Software Specular Reflections")))
		{
			return &pass_windows_[index];
		}
	}
	return nullptr;
}

}  // namespace engine
