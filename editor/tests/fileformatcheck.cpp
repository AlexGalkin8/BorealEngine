#include "../source/levelstorage.h"
#include "../source/projectdescriptor.h"
#include "../source/projectgenerator.h"

#include <engine/core/utility/buildinfo.h>
#include <engine/asset/sceneasset.h>
#include <engine/settings.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneformat.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/terrain.h>

#define JSON_NOEXCEPTION
#include <json.hpp>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>


namespace {

namespace fs = std::filesystem;


void require(bool result, const char* message)
{
	if (!result)
	{
		std::fprintf(stderr, "FAILED: %s\n", message);
		std::exit(EXIT_FAILURE);
	}
}


std::string read(const fs::path& path)
{
	std::ifstream input(path, std::ios::binary);
	require(input.good(), "open fixture");
	return { std::istreambuf_iterator<char>(input), {} };
}


void write(const fs::path& path, std::string_view text)
{
	std::ofstream output(path, std::ios::binary);
	output << text;
	output.close();
	require(output.good(), "write fixture");
}


void checkProject()
{
	const fs::path project = "test.borealproject";
	fs::path settings;
	write("config/settings.json", "{}");
	require(editor::writeNewProjectDescriptor(project), "create descriptor");
	require(editor::readProjectSettings(project, settings).empty() && settings == "config/settings.json", "resolve settings");
	require(read(project).find(core::getEngineVersion().text) != std::string::npos, "record engine version");
	write("data/settings.json", "{}");
	constexpr auto kLegacy = "BorealProject 1\ndata/settings.json\n";
	write(project, kLegacy);
	require(editor::readProjectSettings(project, settings).empty() && read(project) == kLegacy, "read legacy descriptor without edits");
	for (const auto* header : { "BorealProject 2", "BorealProject 1x", "BorealProject 0", "Other 1" })
	{
		const std::string invalid = std::string(header) + "\ndata/settings.json\n";
		write(project, invalid);
		require(!editor::readProjectSettings(project, settings).empty() && settings.empty(), "reject unsupported descriptor");
		require(!editor::writeNewProjectDescriptor(project) && read(project) == invalid, "keep descriptor intact");
	}
}


void checkScene()
{
	const fs::path path = "data/scenes/box/box.json";
	require(editor::createLevelFile(path, "box"), "create scene");
	const std::string writer(core::getEngineVersion().text);
	const auto created = nlohmann::json::parse(read(path));
	require(created.at("format_version") == 1 && created.at("engine_version") == writer, "stamp new scene");
	constexpr auto kLegacy = R"({"name":"box","models":[],"camera":null,"directional_light":null,"exposure_ev":1.5,"custom":{"id":7}})";
	write(path, kLegacy);
	const auto load = []() { return scene::SceneLoader::loadFromFile("box", "data"); };
	auto level = load();
	require(level && level->getExposureEv() == 1.5f && read(path) == kLegacy, "read legacy scene without edits");
	level->setExposureEv(-2.f);
	std::string error;
	auto layout = editor::loadOutlinerLayout(path, *level);
	require(editor::saveLevel(path, *level, layout, error), "upgrade on explicit save");
	auto saved = nlohmann::json::parse(read(path));
	require(saved.at("format_version") == 1 && saved.at("engine_version") == writer, "stamp saved scene");
	require(saved.at("custom").at("id") == 7, "preserve unknown root fields");
	saved["engine_version"] = "99.0.0";
	write(path, saved.dump());
	auto reopened = load();
	require(reopened && reopened->getExposureEv() == -2.f, "load by schema regardless of writer version");

	const auto reject_models = [&](std::string_view models)
	{
		const std::string invalid = R"({"models":)" + std::string(models) + "}";
		write(path, invalid);
		require(!load(), "reject malformed model entries before import");
		require(!editor::saveLevel(path, *level, layout, error) && !error.empty() && read(path) == invalid,
			"keep externally replaced models intact");
	};
	for (const char* models : { "null", "{}", "[null]", "[1]", R"([{"path":"test.glb","mesh_id":"123"}])",
		R"([{"batch_slot":0}])", R"([{"batch_slot":"0"}])", R"([{"mesh_id":1}])", R"([{"material_id":1}])", R"([{"mesh_id":0,"material_id":1}])" })
	{
		reject_models(models);
	}
	for (const char* value : { "4294967296", "-1", "1.0", "true", "null", R"("1")" })
	{
		reject_models(std::string(R"([{"mesh_id":)") + value + R"(,"material_id":0}])");
		reject_models(std::string(R"([{"mesh_id":1,"material_id":)") + value + "}]");
	}
	reject_models(R"([{"render_role":"mesh_decal"}])");
	reject_models(R"([{"mesh_id":1,"material_id":2,"render_role":"unknown"}])");
	reject_models(R"([{"mesh_id":1,"material_id":2,"render_role":true}])");
	const auto decal = nlohmann::json::parse(R"({"models":[{"mesh_id":1,"material_id":2,"render_role":"mesh_decal"}]})");
	require(scene::getSceneFormatError(decal).empty(), "accept explicit mesh decals");
	const auto products = nlohmann::json::parse(R"({"models":[{"mesh_id":4294967295,"material_id":0},{"mesh_id":1,"material_id":4294967295}]})");
	require(scene::getSceneFormatError(products).empty(), "accept maximum product IDs and a mesh without a material");

	// Fixed samples for the first three nested terrain formats, independent of the current writer.
	for (unsigned version : { 1u, 2u, 3u })
	{
		auto fixture = nlohmann::json::parse(kLegacy);
		auto& terrain = fixture["terrain"];
		terrain = { { "version", version }, { "chunks_per_axis", 4 }, { "cells_per_chunk", 64 }, { "cell_size", 0.25 } };
		if (version >= 2)
		{
			terrain["samples"] = { { 1, 1.5f } };
		}
		if (version == 3)
		{
			terrain["exposure"] = { { 2, 128 } };
		}
		write(path, fixture.dump());
		auto original = load();
		require(original && original->getTerrain(), "load legacy terrain");
		auto original_layout = editor::loadOutlinerLayout(path, *original);
		require(editor::saveLevel(path, *original, original_layout, error), "save terrain");
		require(nlohmann::json::parse(read(path)).at("terrain") == terrain, "preserve terrain schema and samples");
		auto restored = load();
		require(restored && restored->getTerrain() && restored->getTerrain()->getHeights()[1] == (version >= 2 ? 1.5f : 0.f) &&
			restored->getTerrain()->getExposure()[2] == (version == 3 ? 128 : 0), "recover heights and exposure");
	}

	for (const auto* value : { "4", "4294967297", "1.0", "true", "null", "\"1\"" })
	{
		for (const auto* prefix : { "{", "{\"format_version\":1," })
		{
			const auto invalid = std::string(prefix) + "\"models\":[],\"terrain\":{\"version\":" + value + "}}";
			write(path, invalid);
			require(!load(), "reject unsupported terrain schema");
			require(!editor::saveLevel(path, *level, layout, error) && !error.empty() && read(path) == invalid,
				"keep externally replaced terrain intact");
		}
	}

	for (const auto* value : { "2", "4294967297", "0", "-1", "1.0", "true", "null", "\"1\"" })
	{
		const std::string invalid = std::string("{\"models\":[],\"format_version\":") + value + "}";
		write(path, invalid);
		require(!load(), "reject unsupported or malformed scene version");
		require(!editor::saveLevel(path, *level, layout, error) && !error.empty(), "reject external format change before save");
		require(read(path) == invalid, "keep unsupported scene intact");
	}
}


// Make a portable project with the real editor writers. A later build can check
// a copy of the published files without running its writers on the originals.
void checkNewProjects(const fs::path& source)
{
	// Relative installation paths isolate engine discovery from the actual source tree.
	const fs::path install = "local/editor";
	fs::create_directories(install / "config");
	fs::create_directory(install / "templates");
	for (const auto* name : { "settings.json", "input.json" })
	{
		fs::copy_file(source / "config" / name, install / "config" / name);
	}
	fs::copy_file(source / "templates/gitignore.in", install / "templates/gitignore.in");

	const fs::path portable = L"\u0421\u043d\u0435\u0433 1";
	const fs::path project = portable / (portable.wstring() + L".borealproject");
	require(!editor::canGenerateSolution(install), "detect the standalone editor");
	require(editor::generateProject(project, install).empty(), "create a standalone project");
	fs::path settings;
	require(editor::readProjectSettings(project, settings).empty() && settings == portable / "config/settings.json", "standalone descriptor");
	for (const auto* name : { "config/settings.json", "config/input.json" })
	{
		require(read(portable / name) == read(install / name), "standalone config matches installation");
	}
	require(read(portable / ".gitignore") == read(install / "templates/gitignore.in"), "standalone ignore rules");
	require(!fs::exists(portable / "source") && !fs::exists(fs::path(project).replace_extension(".slnx")) &&
		!fs::exists(fs::path(project).replace_extension(".vcxproj")), "no standalone C++ project");
	const auto base = fs::current_path();
	fs::current_path(portable);
	auto level = scene::SceneLoader::loadFromFile("empty", "data");
	require(level != nullptr, "load standalone startup level");
	const fs::path scene = "data/scenes/empty.bscene";
	const auto id = asset::inspectSceneAsset(scene);
	level->setExposureEv(-0.75f);
	auto layout = editor::loadOutlinerLayout(scene, *level);
	std::string error;
	require(id && editor::saveLevel(scene, *level, layout, error), "save standalone project level");
	fs::current_path(base);
	require(!editor::generateProject(project, install).empty(), "refuse existing project");
	fs::rename(portable, "Moved");
	fs::current_path("Moved");
	level = scene::SceneLoader::loadFromFile("empty", "data");
	require(level && level->getExposureEv() == -0.75f && asset::inspectSceneAsset(scene) == id, "reopen moved project with edits");
	fs::current_path(base);

	fs::create_directory("local/engine");
	write("local/engine/BorealEngine.slnx", "<Solution/>");
	require(editor::canGenerateSolution(install), "detect an engine checkout");
	const fs::path native = "Game & Test/Game & Test.borealproject";
	require(!editor::generateProject(native, install).empty(), "refuse missing C++ templates");
	require(!fs::exists(native.parent_path()), "no partial C++ project");
	for (const auto* name : { "game.slnx.in", "game.vcxproj.in", "main.cpp.in", "NuGet.Config.in" })
	{
		fs::copy_file(source / "templates" / name, install / "templates" / name);
	}
	require(editor::generateProject(native, install).empty(), "create C++ project");
	const auto solution = read("Game & Test/Game & Test.slnx");
	require(solution.find("Game &amp; Test.vcxproj") != std::string::npos && solution.find("../local/engine/") != std::string::npos,
		"solution with escaped name and relative engine path");
	require(read("Game & Test/Game & Test.vcxproj").find("@PROJECT_GUID@") == std::string::npos, "solution project ID");
	require(fs::is_regular_file("Game & Test/source/main.cpp") && fs::is_regular_file("Game & Test/NuGet.Config"), "C++ project files");

	if (editor::canGenerateSolution(source))
	{
		const auto real = fs::absolute("Game Sample/Game Sample.borealproject");
		require(editor::generateProject(real, source).empty(), "generate a solution against the real checkout");
		require(fs::is_regular_file("Game Sample/Game Sample.slnx"), "solution for build validation");
	}

	fs::rename(install / "config/input.json", install / "config/missing.json");
	require(!editor::generateProject("Incomplete/Incomplete.borealproject", install).empty(), "missing starter settings");
	require(!fs::exists("Incomplete"), "no incomplete project");
	for (const auto& entry : fs::directory_iterator("."))
	{
		require(!entry.path().filename().wstring().starts_with(L".boreal-"), "clean up project staging");
	}
}


void checkBinaryProject(const fs::path& source, bool create)
{
	const fs::path project = "sample.borealproject";
	const fs::path scene = "data/scenes/empty.bscene";
	const fs::path config = "config/settings.json";
	const fs::path input = "config/input.json";
	const fs::path scratch = fs::current_path();
	require(fs::create_directory("fixture"), "create fixture folder");
	fs::current_path("fixture");
	fs::create_directories(scene.parent_path());
	fs::create_directory("config");
	if (create)
	{
		fs::copy_file(source / config.filename(), config);
		fs::copy_file(source / input.filename(), input);
		require(editor::writeNewProjectDescriptor(project), "write fixture project");
		require(editor::createLevelFile(scene, "empty"), "write fixture scene");
		const auto id = asset::inspectSceneAsset(scene);
		auto level = scene::SceneLoader::loadFromFile("empty", "data");
		require(id && level, "load new binary level");
		level->setExposureEv(-1.25f);
		level->setHasDirectionalLight(true);
		level->setShowSunDisk(false);
		auto layout = editor::loadOutlinerLayout(scene, *level);
		std::string error;
		require(editor::saveLevel(scene, *level, layout, error) && asset::inspectSceneAsset(scene) == id,
			"preserve fixture asset ID across editor save");
	}
	else
	{
		for (const auto& file : { project, config, input, scene }) fs::copy_file(source / file, file);
	}

	const std::string descriptor = read(project);
	const std::string binary = read(scene);
	fs::path settings;
	require(editor::readProjectSettings(project, settings).empty() && settings == config, "resolve portable project");
	const auto options = engine::loadSettingsFromFile(settings.generic_string());
	require(options && options->engine_settings.default_scene_name == "empty" && options->engine_settings.data_root_path == "data",
		"resolve fixture startup scene");
	const auto product = asset::readSceneAsset(scene);
	require(product && product->schema == 3, "read schema 3 binary scene");
	const auto document = nlohmann::json::from_cbor(product->document, true, false);
	require(document.is_object() && document.contains("settings") && document.at("settings").is_object(), "decode scene settings");
	const auto& fields = document.at("settings");
	require(fields.contains("format_version") && fields.at("format_version") == 1 &&
		fields.contains("engine_version") && fields.at("engine_version").is_string(), "check binary version fields");
	const auto writer = fields.at("engine_version").get<std::string>();
	const auto tag = "engine_version " + writer;
	require(!writer.empty() && (descriptor.ends_with(tag + "\r\n") || descriptor.ends_with(tag + "\n")), "match descriptor and scene writers");
	require(!create || writer == core::getEngineVersion().text, "write current engine version");
	const auto& app = options->engine_settings;
	const auto reopened = scene::SceneLoader::loadFromFile(app.default_scene_name, app.data_root_path);
	require(reopened && reopened->getExposureEv() == -1.25f && reopened->hasDirectionalLight() && !reopened->showsSunDisk(),
		"restore exposure and directional light");
	require(read(project) == descriptor && read(scene) == binary, "opening a fixture must preserve its contents");
	fs::current_path(scratch);
	std::printf("Binary project fixture from %s passed.\n", writer.c_str());
}

}  // namespace


int wmain(int argc, wchar_t** argv) try
{
	const bool create = argc == 4 && std::wstring_view(argv[2]) == L"--export";
	const bool verify = argc == 4 && std::wstring_view(argv[2]) == L"--verify";
	const bool generate = argc == 4 && std::wstring_view(argv[2]) == L"--new-project";
	require(argc == 2 || create || verify || generate,
		"usage: fileformatcheck new_directory [--export editor_config | --verify fixture | --new-project editor_directory]");
	const auto source = argc == 4 ? fs::absolute(argv[3]) : fs::path{};
	require(fs::create_directory(argv[1]), "pass a new, unused scratch directory");
	fs::current_path(argv[1]);
	fs::create_directory("data");
	fs::create_directory("config");
	checkProject();
	checkScene();
	if (create || verify) checkBinaryProject(source, create);
	if (generate) checkNewProjects(source);
	std::puts("Project and scene format checks passed.");
	return EXIT_SUCCESS;
}
catch (const std::exception& error)
{
	std::fprintf(stderr, "FAILED: %s\n", error.what());
	return EXIT_FAILURE;
}
