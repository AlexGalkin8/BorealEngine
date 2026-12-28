#include "../source/levelstorage.h"
#include "../source/projectdescriptor.h"

#include <engine/core/utility/buildinfo.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneformat.h>
#include <engine/scene/sceneloader.h>
#include <engine/scene/terrain.h>

#define JSON_NOEXCEPTION
#include <json.hpp>

#include <cstdio>
#include <cstdlib>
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

}  // namespace


int main(int argc, char** argv)
{
	require(argc == 2 && std::filesystem::create_directory(argv[1]), "pass a new, unused scratch directory");
	std::filesystem::current_path(argv[1]);
	std::filesystem::create_directory("data");
	std::filesystem::create_directory("config");
	checkProject();
	checkScene();
	std::puts("Project and scene format checks passed.");
}
