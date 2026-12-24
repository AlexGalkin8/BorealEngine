#include "levelsave.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>
#include <engine/scene/fpscamera.h>
#include <engine/scene/scene.h>
#include <engine/scene/terrain.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>


namespace borealterrain {
namespace {

constexpr uint32_t kSaveMagic = 0x53544242;  // BBTS
constexpr uint32_t kSaveVersion = 1;
static_assert(std::endian::native == std::endian::little && sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);

using SaveHeader = std::array<uint32_t, 7>;
using CameraPose = std::array<float, 9>;


std::filesystem::path getSavePath(std::string_view level_name)
{
	if (level_name.empty() || level_name.find_first_of("/\\:<>\"|?*") != std::string_view::npos ||
		std::ranges::any_of(level_name, [](unsigned char character) { return character < ' '; }))
	{
		return {};
	}

	const DWORD capacity = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
	if (capacity == 0)
	{
		return {};
	}
	std::wstring local_app_data(capacity, L'\0');
	const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data.data(), capacity);
	if (length == 0 || length >= capacity)
	{
		return {};
	}
	local_app_data.resize(length);

	const std::filesystem::path root(local_app_data);
	if (!root.is_absolute())
	{
		return {};
	}
	const std::wstring filename = L"level-" + utility::translateStringToWString(std::string(level_name)) + L".sav";
	return root / L"borealterrain" / L"saves" / filename;
}


SaveHeader makeSaveHeader(std::string_view level_name, const scene::Terrain& terrain, const scene::Camera& camera)
{
	return {
		kSaveMagic, kSaveVersion, static_cast<uint32_t>(level_name.size()), terrain.getChunksPerAxis(),
		scene::Terrain::kCellsPerChunk, std::bit_cast<uint32_t>(scene::Terrain::kCellSize), static_cast<uint32_t>(camera.getType())
	};
}


bool isValidCameraPose(const CameraPose& pose)
{
	if (!std::ranges::all_of(pose, [](float component) { return std::isfinite(component); }))
	{
		return false;
	}
	const math::Vector3 eye(pose[0], pose[1], pose[2]);
	const math::Vector3 target(pose[3], pose[4], pose[5]);
	const math::Vector3 up(pose[6], pose[7], pose[8]);
	const math::Vector3 forward = target - eye;
	const float forward_squared = forward.lengthSq();
	const float up_squared = up.lengthSq();
	if (!(forward_squared > 0.0f && up_squared > 0.0f) ||
		!std::isfinite(forward_squared) || !std::isfinite(up_squared))
	{
		return false;
	}
	const float perpendicular_squared = forward.normalize().cross(up).lengthSq();
	return perpendicular_squared > 0.0f && std::isfinite(perpendicular_squared);
}


template<typename T, size_t Extent>
bool readValues(std::istream& input, std::span<T, Extent> values)
{
	return static_cast<bool>(input.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(values.size_bytes())));
}


template<typename T, size_t Extent>
bool writeValues(std::ostream& output, std::span<T, Extent> values)
{
	return static_cast<bool>(output.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size_bytes())));
}


struct Checkpoint
{
	CameraPose pose{};
	std::vector<float> heights;
	std::vector<uint8_t> exposure;
};


std::shared_ptr<const scene::Terrain> restoreTerrain(const Checkpoint& checkpoint, const scene::Terrain& current)
{
	const auto& heights = checkpoint.heights;
	const auto& exposure = checkpoint.exposure;
	const auto sample_count = heights.size();

	std::vector<scene::Terrain::HeightSample> height_samples;
	std::vector<scene::Terrain::ExposureSample> exposure_samples;
	for (uint32_t index = 0; index < sample_count; ++index)
	{
		if (heights[index] != 0.0f)
		{
			height_samples.push_back({ index, heights[index] });
		}
		if (exposure[index] != 0)
		{
			exposure_samples.push_back({ index, exposure[index] });
		}
	}
	using ESize = scene::Terrain::ESize;
	const ESize size = current.getChunksPerAxis() == scene::Terrain::kLargeChunksPerAxis ? ESize::k128Meters : ESize::k64Meters;
	return scene::Terrain::createFromSamples(height_samples, exposure_samples, size);
}

// F5 and F9 must agree on compatibility, including the complete payload.
bool readCheckpoint(const std::filesystem::path& path, std::string_view level_name,
	const scene::Terrain& current, const scene::Camera& camera, Checkpoint& checkpoint)
{
	std::ifstream input(path, std::ios::binary);
	SaveHeader header{};
	std::string saved_name(level_name.size(), '\0');
	if (!readValues(input, std::span(header)) || header != makeSaveHeader(level_name, current, camera) ||
		!readValues(input, std::span(saved_name)) || saved_name != level_name ||
		!readValues(input, std::span(checkpoint.pose)) || !isValidCameraPose(checkpoint.pose))
	{
		return false;
	}

	// Derive allocation sizes only from the active level, never from untrusted file fields.
	const size_t side = current.getSamplesPerAxis();
	checkpoint.heights.resize(side * side);
	checkpoint.exposure.resize(side * side);
	return readValues(input, std::span(checkpoint.heights)) && readValues(input, std::span(checkpoint.exposure)) &&
		input.peek() == std::char_traits<char>::eof() && !input.bad() &&
		std::ranges::all_of(checkpoint.heights, [](float height) { return std::isfinite(height); });
}

}  // namespace


bool saveLevelState(std::string_view level_name, const scene::Scene& scene)
{
	const scene::Terrain* terrain = scene.getTerrain();
	const std::filesystem::path path = getSavePath(level_name);
	if (!terrain || path.empty())
	{
		LOG_WARNING("Level Save", "Cannot save level '{}': terrain or save path unavailable.", level_name);
		return false;
	}

	const scene::Camera& camera = scene.getCamera();
	const math::Vector3& eye = camera.getPosition();
	const math::Vector3& target = camera.getTarget();
	const math::Vector3& up = camera.getUp();
	const CameraPose pose = { eye.x, eye.y, eye.z, target.x, target.y, target.z, up.x, up.y, up.z };
	if (!isValidCameraPose(pose))
	{
		LOG_WARNING("Level Save", "Cannot save level '{}': invalid camera pose.", level_name);
		return false;
	}

	std::error_code error;
	std::filesystem::create_directories(path.parent_path(), error);
	if (error)
	{
		LOG_WARNING("Level Save", "Cannot create save folder for level '{}'.", level_name);
		return false;
	}

	// The temporary path is shared by all saves of this level within the process.
	static std::mutex save_mutex;
	const std::lock_guard lock(save_mutex);
	const auto status = std::filesystem::symlink_status(path, error);
	const bool first_save = status.type() == std::filesystem::file_type::not_found;
	Checkpoint previous;
	if (!first_save && (error || !std::filesystem::is_regular_file(status) || !readCheckpoint(path, level_name, *terrain, camera, previous)))
	{
		LOG_WARNING("Level Save", "Preserving unreadable or incompatible checkpoint '{}'. Move it aside before saving.",
			utility::translateWStringToString(path.wstring()));
		return false;
	}

	std::filesystem::path temporary = path;
	temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
	std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
	const SaveHeader header = makeSaveHeader(level_name, *terrain, camera);
	const bool written = writeValues(output, std::span(header)) && writeValues(output, std::span(level_name)) &&
		writeValues(output, std::span(pose)) && writeValues(output, terrain->getHeights()) && writeValues(output, terrain->getExposure());
	output.close();
	// A checkpoint created by another process during the first save was never validated.
	const DWORD flags = MOVEFILE_WRITE_THROUGH | (first_save ? 0 : MOVEFILE_REPLACE_EXISTING);
	if (written && output && MoveFileExW(temporary.c_str(), path.c_str(), flags))
	{
		LOG_INFO("Level Save", "Saved level '{}'.", level_name);
		return true;
	}

	std::filesystem::remove(temporary, error);
	LOG_WARNING("Level Save", "Could not write save for level '{}'.", level_name);
	return false;
}


bool loadLevelState(std::string_view level_name, scene::Scene& scene)
{
	const scene::Terrain* current = scene.getTerrain();
	const std::filesystem::path path = getSavePath(level_name);
	if (!current || path.empty())
	{
		LOG_WARNING("Level Save", "Cannot restore level '{}': terrain or save path unavailable.", level_name);
		return false;
	}

	scene::Camera& camera = scene.getCamera();
	Checkpoint checkpoint;
	auto restored = readCheckpoint(path, level_name, *current, camera, checkpoint) ? restoreTerrain(checkpoint, *current) : nullptr;
	if (!restored)
	{
		LOG_WARNING("Level Save", "Missing, invalid or incompatible save for level '{}'.", level_name);
		return false;
	}

	const auto& pose = checkpoint.pose;
	scene.setTerrain(std::move(restored));
	camera.setLookAt({ pose[0], pose[1], pose[2] }, { pose[3], pose[4], pose[5] }, { pose[6], pose[7], pose[8] });
	if (camera.getType() == scene::ECameraType::kFps)
	{
		static_cast<scene::FpsCamera&>(camera).placeOnTerrain(*scene.getTerrain(), true);
	}
	LOG_INFO("Level Save", "Restored level '{}'.", level_name);
	return true;
}

}  // namespace borealterrain
