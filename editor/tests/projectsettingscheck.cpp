#include "../source/projectdescriptor.h"

#include <engine/core/utility/utility.h>
#include <engine/settings.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>


namespace {

namespace fs = std::filesystem;


void check(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}


void write(const fs::path& path, std::string_view text)
{
	std::ofstream file(path, std::ios::binary);
	file << text;
	file.close();
	check(file.good(), "Cannot write fixture");
}


std::string read(const fs::path& path)
{
	std::ifstream file(path, std::ios::binary);
	check(file.good(), "Cannot read fixture");
	return { std::istreambuf_iterator<char>(file), {} };
}


void checkReopen(const fs::path& root)
{
	const auto project = root / "example.borealproject";
	const auto path = root / "config/settings.json";
	const auto open = [&]()
	{
		fs::path settings;
		check(editor::readProjectSettings(project, settings).empty() && settings == path, "Cannot resolve project settings");
		return engine::loadSettingsFromFile(utility::translateWStringToString(settings.wstring()));
	};

	check(fs::create_directory(path.parent_path()), "Cannot create config folder");
	check(editor::writeNewProjectDescriptor(project), "Cannot create descriptor");
	const auto descriptor = read(project);
	write(path, R"({
		"extra": {"window_width":777, "default_scene_name":"unrelated", "software_gi_bounces":6},
		"engine": [
			{"window_width":1600, "window_height":900}, {"window_name":"\u041c\u0438\u0440 \"Demo\""},
			{"data_root_path":"assets\\models"}, {"default_scene_name":"first"}, {"fullscreen":false},
			{"default_scene_name":"stale", "window_width":800}
		],
		"renderer": [{"software_gi_bounces":2}, {"software_specular_resolution":"half"}, {"screen_space_reflections":false}]
	})");
	const auto first = open();
	check(first && first->engine_settings.default_scene_name == "first", "Wrong initial level");
	const std::string level = utility::translateWStringToString(L"\u0417\u0438\u043c\u0430");
	check(editor::setStartupLevel(path, level), "Cannot set startup level");
	const auto saved = read(path);
	const auto next = open();
	check(next && next->engine_settings.default_scene_name == level, "Startup level lost on reopen");
	const auto& window = next->engine_settings;
	const auto& renderer = next->render_settings;
	check(window.window_name == L"\u041c\u0438\u0440 \"Demo\"" && window.data_root_path == "assets\\models", "Incorrect UTF-8 or escaping");
	check(window.window_width == 1600 && window.window_height == 900 && !window.fullscreen, "Wrong window settings");
	check(renderer.render_width == 1600 && renderer.render_height == 900, "Window dimensions did not propagate");
	check(renderer.passes.indirect_diffuse.bounces == 2 && !renderer.passes.indirect_specular.ssr &&
		renderer.passes.indirect_specular.resolution == render::ESoftwareGiPixelResolution::kHalf, "Lost render options");
	check(read(project) == descriptor && read(path) == saved && saved.find("unrelated") != std::string::npos, "Unrelated project data changed");

	{
		// MSVC's file stream does not share delete access. Replacing the destination must fail.
		std::ifstream held(path, std::ios::binary);
		check(held.good() && !editor::setStartupLevel(path, "blocked"), "Replaced a locked settings file");
	}
	check(read(path) == saved && open()->engine_settings.default_scene_name == level, "Failed save damaged startup settings");
	for (const auto& entry : fs::directory_iterator(path.parent_path()))
		check(entry.path() == path, "Temporary settings file left behind");

	write(path, R"({"engine":[{"window_width":42},)");
	const auto invalid = read(path);
	check(!editor::setStartupLevel(path, "bad") && read(path) == invalid, "Overwrote invalid settings");
	check(open()->engine_settings.window_width == engine::EngineSettings{}.window_width, "Partially applied a truncated file");

	write(path, R"({"engine":[{"window_width":4294967297},{"window_height":2.5},{"fullscreen":"true"},{"data_root_path":null}]})");
	check(editor::setStartupLevel(path, "inserted"), "Could not insert a missing startup option");
	const auto partial = open();
	const engine::EngineSettings defaults;
	const auto& options = partial->engine_settings;
	check(options.default_scene_name == "inserted", "Missing startup level after insertion");
	check(options.window_width == defaults.window_width && options.window_height == defaults.window_height &&
		options.fullscreen == defaults.fullscreen && options.data_root_path == defaults.data_root_path, "Invalid values changed defaults");

	write(path, R"({"engine":{"default_scene_name":"first","window_width":1000}})");
	check(editor::setStartupLevel(path, "next") && open()->engine_settings.default_scene_name == "next", "Object settings did not reopen");

	write(path, R"({"window_width":800,"fullscreen":true,"software_gi_bounces":3,"default_scene_name":"legacy"})");
	check(editor::setStartupLevel(path, "updated"), "Cannot update legacy startup level");
	const auto flat = open();
	check(flat->engine_settings.default_scene_name == "updated" && flat->engine_settings.window_width == 800 && flat->engine_settings.fullscreen &&
		flat->render_settings.passes.indirect_diffuse.bounces == 3, "Legacy flat settings failed");
}

}  // namespace


int main(int argc, char** argv) try
{
	check(argc == 2, "Pass a fresh scratch directory");
	const fs::path root(argv[1]);
	check(fs::create_directory(root), "Scratch directory must be new");
	const auto folder = root / L"\u041f\u0440\u043e\u0435\u043a\u0442";
	check(fs::create_directory(folder), "Cannot create project folder");
	checkReopen(folder);
	std::puts("PASS project settings reopen");
	return 0;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
