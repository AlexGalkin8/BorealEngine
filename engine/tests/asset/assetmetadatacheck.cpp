#include <engine/asset/assetregistry.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>


namespace {

namespace fs = std::filesystem;
using namespace asset;

void require(bool condition, const char* message)
{
	if (!condition)
	{
		throw std::runtime_error(message);
	}
}


void checkGuid()
{
	const auto id = Guid::parse("00112233-4455-6677-8899-AABBCCDDEEFF");
	require(id && id->toString() == "00112233-4455-6677-8899-aabbccddeeff", "GUID text order");
	require(!Guid::parse("00000000-0000-0000-0000-000000000000"), "nil GUID");
	require(!Guid::parse("00112233-4455-6677-8899-aabbccddeezz"), "invalid hex");
	require(!Guid::parse("00112233_4455-6677-8899-aabbccddeeff"), "separator");
	require(!AssetId{}.isValid() && AssetId{ *id } != AssetId{ *id, 1 }, "source and product IDs");
}


void checkMetadata(const fs::path& root)
{
	const auto original = root / L"test model.glb";
	std::ofstream(original) << "fixture";
	std::string error;
	constexpr auto kModel = EAssetType::kModel;
	require(!readAssetMetadata(original, error) && !fs::exists(root / "test model.glb.meta"), "read should not create files");

	std::array<std::optional<AssetMetadata>, 8> results;
	{
		std::array<std::jthread, 8> workers;
		for (size_t i = 0; i < workers.size(); ++i)
		{
			workers[i] = std::jthread([&, i]
			{
				std::string message;
				results[i] = getOrCreateAssetMetadata(original, kModel, message);
			});
		}
	}
	for (const auto& result : results)
	{
		require(result && result->guid.isValid() && result->guid == results.front()->guid, "concurrent GUID creation");
	}
	require(std::distance(fs::directory_iterator(root), fs::directory_iterator{}) == 2, "temporary file leaked");

	const auto moved = root / L"\u0434\u043e\u043c.glb";
	auto sidecar = moved;
	sidecar += ".meta";
	fs::rename(original, moved);
	fs::rename(root / "test model.glb.meta", sidecar);
	require(!getOrCreateAssetMetadata(original, kModel, error), "absent source");
	require(!getOrCreateAssetMetadata(moved, EAssetType::kScene, error), "type mismatch");
	const auto reopened = getOrCreateAssetMetadata(moved, kModel, error);
	require(reopened && reopened->guid == results.front()->guid && error.empty(), "rename lost identity");

	for (const char* invalid : {
		R"({)",
		R"({"format_version":2,"guid":"00112233-4455-6677-8899-aabbccddeeff","type":"model"})",
		R"({"format_version":1,"guid":"broken","type":"model"})",
		R"({"format_version":1,"guid":"00112233-4455-6677-8899-aabbccddeeff","type":"model","import_settings":false})" })
	{
		std::ofstream(sidecar, std::ios::binary) << invalid;
		require(!getOrCreateAssetMetadata(moved, kModel, error) && !error.empty(), "invalid sidecar accepted");
		std::ifstream file(sidecar, std::ios::binary);
		require(std::string(std::istreambuf_iterator<char>(file), {}) == invalid, "invalid sidecar overwritten");
	}
}


void checkRegistry(const fs::path& root)
{
	fs::create_directories(root / "scenes/test");
	const auto scene = root / "scenes/test/test.json";
	const auto model = root / "test.gltf";
	std::ofstream(root / "Image A.png") << "fixture";
	std::ofstream(root / "other.FBX") << "fixture";
	std::ofstream(model) << R"({"images":[{"uri":"image%20a.PNG"},{"uri":"Image%20A.png"}]})";
	std::ofstream(scene) << "{}";
	AssetRegistry registry;
	require(registry.scan(root, EScanMode::kImport), "Initial scan");
	require(registry.scan(registry.root(), EScanMode::kReadOnly), "Rescan with current root");
	const auto* image = registry.find("image a.png");
	const auto* source = registry.find("TEST.GLTF");
	require(image && source && registry.find("scenes/test/test.json"), "Normalized path lookup");
	const auto* fbx = registry.find("other.fbx");
	require(fbx && fbx->metadata.type == EAssetType::kModel, "FBX source should be indexed without JSON parsing");
	require(image->referenced_by == std::vector{ source->metadata.guid }, "Case-insensitive reverse dependency");
	require(source->dependencies == std::vector{ image->relative_path }, "Canonical dependency spelling");

	std::ofstream(scene) << R"({"models":[{"asset_id":")" << image->metadata.guid.toString() << R"(","path":"data/test.gltf"}]})";
	std::ofstream(model) << R"({"images":[{"uri":"Image%20A.png%00bad"},{"uri":"%FF"}]})";
	require(!registry.scan(root, EScanMode::kReadOnly) && registry.diagnostics().size() == 3, "Invalid dependencies");
	require(registry.records().size() == 4, "Keep independent records after import errors");
	for (const auto& [guid, record] : registry.records())
	{
		require(record.dependencies.empty() && record.referenced_by.empty(), "Invalid reference added to dependency graph");
	}
}

}  // namespace


int main(int argc, char** argv)
{
	try
	{
		require(argc == 2 && fs::create_directory(argv[1]), "Pass a new scratch directory");
		checkGuid();
		checkMetadata(argv[1]);
		checkRegistry(fs::path(argv[1]) / "registry");
		std::puts("Asset metadata checks passed.");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
