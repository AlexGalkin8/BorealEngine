#include "../source/levelsave.h"

#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/terrain.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

#include <windows.h>


namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<char>;


void require(bool ok, const char* reason)
{
	if (!ok)
	{
		throw std::runtime_error(reason);
	}
}


Bytes readFile(const fs::path& path)
{
	std::ifstream input(path, std::ios::binary);
	require(input.good(), "Open checkpoint");
	return { std::istreambuf_iterator<char>(input), {} };
}


void writeFile(const fs::path& path, const Bytes& bytes)
{
	std::ofstream output(path, std::ios::binary);
	output.write(bytes.data(), bytes.size());
	output.close();
	require(output.good(), "Write fixture");
}


// Frozen BBTS v1 layout, independent of the engine writer and terrain constants.
Bytes makeFixture(uint32_t chunks)
{
	Bytes bytes;
	const auto append = [&](auto value)
	{
		static_assert(sizeof(value) == 4);
		const auto* data = reinterpret_cast<const char*>(&value);
		bytes.insert(bytes.end(), data, data + 4);
	};
	for (uint32_t field : { 0x53544242u, 1u, 5u, chunks, 64u, 0x3e800000u, 0u })
	{
		append(field);
	}
	bytes.insert(bytes.end(), { 'c', 'h', 'e', 'c', 'k' });
	for (float value : { 1.f, 2.f, 3.f, 1.f, 2.f, 4.f, 0.f, 1.f, 0.f })
	{
		append(value);
	}
	append(1.5f);
	const size_t side = chunks * 64 + 1;
	bytes.resize(69 + 5 * side * side);
	bytes.back() = 123;
	return bytes;
}


void checkCheckpoint(const fs::path& root, uint32_t chunks)
{
	using namespace borealterrain;
	require(fs::create_directory(root) && SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str()), "Isolate saves");
	const auto path = root / "borealterrain/saves/level-check.sav";
	scene::Scene level("check");
	level.setCamera(std::make_unique<scene::Camera>());
	level.getCamera().setLookAt({ 9, 0, 1 }, { 0, 0, 0 }, { 0, 1, 0 });
	using ESize = scene::Terrain::ESize;
	level.setTerrain(std::make_shared<scene::Terrain>(chunks == 4 ? ESize::k64Meters : ESize::k128Meters));
	require(saveLevelState("check", level) && fs::is_regular_file(path), "First save");

	const Bytes data = makeFixture(chunks);
	writeFile(path, data);
	require(loadLevelState("check", level), "Load v1");
	require(level.getTerrain()->getHeights().front() == 1.5f && level.getTerrain()->getExposure().back() == 123 &&
		level.getCamera().getPosition().x == 1.f, "Restore terrain and camera");
	require(saveLevelState("check", level) && readFile(path) == data, "Round trip v1");
	const auto* terrain = level.getTerrain();
	level.getCamera().setLookAt({ 9, 0, 1 }, { 0, 0, 0 }, { 0, 1, 0 });
	require(saveLevelState("check", level) && readFile(path) != data, "Update compatible checkpoint");
	const auto reject = [&](const Bytes& invalid)
	{
		writeFile(path, invalid);
		require(!loadLevelState("check", level) && level.getTerrain() == terrain && level.getCamera().getPosition().x == 9.f,
			"Reject without changing live state");
		require(!saveLevelState("check", level) && readFile(path) == invalid, "Preserve incompatible checkpoint");
	};
	for (size_t offset : { 0, 4, 8, 12, 16, 20, 24, 28, 33, 69 })
	{
		auto invalid = data;
		if (offset == 33 || offset == 69)
		{
			std::memset(invalid.data() + offset, 0xff, 4);
		}
		else
		{
			invalid[offset] ^= 3;
		}
		reject(invalid);
	}
	reject({});
	reject(Bytes(data.begin(), data.end() - 1));
	auto extra = data;
	extra.push_back(0);
	reject(extra);
	reject(makeFixture(chunks == 4 ? 8 : 4));
	std::printf("BBTS v1 %u x %u chunks passed.\n", chunks, chunks);
}

}  // namespace


int main(int argc, char** argv)
{
	require(argc == 2, "Pass an unused scratch directory");
	const auto root = fs::absolute(argv[1]);
	require(fs::create_directory(root), "Use a new directory");
	checkCheckpoint(root / "small", 4);
	checkCheckpoint(root / "large", 8);
}
