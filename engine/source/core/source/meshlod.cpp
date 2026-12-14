#include <engine/core/asset/meshlod.h>

#include <engine/core/asset/modelloader.h>
#include "../../../third_party/meshoptimizer/meshoptimizer.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <span>
#include <utility>


namespace asset {

namespace {

// Bump when the file layout or simplification settings change.
constexpr auto kCacheVersion = "v1";
constexpr size_t kMinTriangleCount = 512;
constexpr float kRelativeErrorLimit = 0.02f;
constexpr std::array<size_t, kMeshLodCount> kTriangleDivisors{ 2, 4 };

struct LodHeader
{
	uint32_t index_count;
	float error;
};

static_assert(sizeof(LodHeader) == 8);

bool canSimplifyMesh(const LoadedMeshData& mesh)
{
	return !mesh.vertices.empty() && mesh.indices.size() >= kMinTriangleCount * 3 &&
		mesh.indices.size() <= UINT32_MAX / sizeof(uint32_t) && mesh.indices.size() % 3 == 0;
}

const std::filesystem::path& getCacheRoot()
{
	static const std::filesystem::path root = []
	{
		const auto read_environment = [](const wchar_t* name)
		{
			wchar_t* value = nullptr;
			_wdupenv_s(&value, nullptr, name);
			return std::unique_ptr<wchar_t, decltype(&std::free)>(value, std::free);
		};
		const auto override_root = read_environment(L"BOREAL_MESH_LOD_CACHE_DIR");
		if (override_root && *override_root.get())
		{
			return std::filesystem::path(override_root.get());
		}
		const auto local_data = read_environment(L"LOCALAPPDATA");
		return local_data && *local_data.get()
			? std::filesystem::path(local_data.get()) / "BorealEngine" / "cache" / "mesh-lods" : std::filesystem::path{};
	}();
	return root;
}

std::filesystem::path getCacheFile(const LoadedMeshData& mesh, const std::filesystem::path& root)
{
	if (root.empty())
	{
		return {};
	}
	uint64_t hash = 14695981039346656037ull;
	const auto hash_bytes = [&hash](std::span<const std::byte> bytes)
	{
		for (const std::byte value : bytes)
		{
			hash = (hash ^ std::to_integer<uint8_t>(value)) * 1099511628211ull;
		}
	};
	for (const auto& vertex : mesh.vertices)
	{
		hash_bytes(std::as_bytes(std::span(vertex.position)));
	}
	hash_bytes(std::as_bytes(std::span(mesh.indices)));
	return root / kCacheVersion / std::format("{:016x}-{}-{}.lod", hash, mesh.vertices.size(), mesh.indices.size());
}

bool readCache(const std::filesystem::path& path, const LoadedMeshData& mesh, MeshLods& lods)
{
	std::ifstream file(path, std::ios::binary);
	std::array<LodHeader, kMeshLodCount> headers{};
	if (!file.read(reinterpret_cast<char*>(headers.data()), sizeof(headers)))
	{
		return false;
	}
	MeshLods loaded;
	size_t previous_count = mesh.indices.size();
	float previous_error = 0.0f;
	for (size_t level = 0; level < headers.size(); ++level)
	{
		const auto [count, error] = headers[level];
		if (count == 0)
		{
			continue;
		}
		if (count >= previous_count || count % 3 != 0 || !std::isfinite(error) || error < previous_error)
		{
			return false;
		}
		MeshLod& lod = loaded[level];
		lod.error = error;
		lod.indices.resize(count);
		if (!file.read(reinterpret_cast<char*>(lod.indices.data()), count * sizeof(uint32_t)) ||
			std::ranges::any_of(lod.indices, [&mesh](uint32_t index) { return index >= mesh.vertices.size(); }))
		{
			return false;
		}
		previous_count = count;
		previous_error = error;
	}
	if (file.peek() != std::char_traits<char>::eof() || file.bad())
	{
		return false;
	}
	lods = std::move(loaded);
	return true;
}

bool writeCache(const std::filesystem::path& path, const MeshLods& lods)
{
	std::error_code error;
	std::filesystem::create_directories(path.parent_path(), error);
	if (error)
	{
		return false;
	}
	static std::atomic<uint32_t> next_file{ 0 };
	auto temporary = path;
	temporary += std::format(".{}.{}.tmp", GetCurrentProcessId(), next_file.fetch_add(1, std::memory_order_relaxed));
	std::array<LodHeader, kMeshLodCount> headers{};
	for (size_t level = 0; level < lods.size(); ++level)
	{
		headers[level] = { static_cast<uint32_t>(lods[level].indices.size()), lods[level].error };
	}
	std::ofstream file(temporary, std::ios::binary);
	file.write(reinterpret_cast<const char*>(headers.data()), sizeof(headers));
	for (const MeshLod& lod : lods)
	{
		if (!lod.indices.empty())
		{
			file.write(reinterpret_cast<const char*>(lod.indices.data()), lod.indices.size() * sizeof(uint32_t));
		}
	}
	file.close();
	if (file && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		return true;
	}
	std::filesystem::remove(temporary, error);
	return false;
}

void generateLods(const LoadedMeshData& mesh, MeshLods& lods)
{
	if (std::ranges::any_of(mesh.indices, [&mesh](uint32_t index) { return index >= mesh.vertices.size(); }) ||
		std::ranges::any_of(mesh.vertices, [](const auto& vertex)
		{
			return !std::isfinite(vertex.position[0]) || !std::isfinite(vertex.position[1]) || !std::isfinite(vertex.position[2]);
		}))
	{
		return;
	}
	const auto* positions = mesh.vertices.front().position;
	constexpr size_t stride = sizeof(LoadedMeshData::Vertex);
	const float target_error = meshopt_simplifyScale(positions, mesh.vertices.size(), stride) * kRelativeErrorLimit;
	if (!std::isfinite(target_error) || target_error <= 0.0f)
	{
		return;
	}
	MeshLod scratch;
	scratch.indices.resize(mesh.indices.size());
	size_t previous_count = mesh.indices.size();
	float previous_error = 0.0f;
	for (size_t level = 0; level < lods.size(); ++level)
	{
		const size_t target_count = (mesh.indices.size() / 3 / kTriangleDivisors[level]) * 3;
		float error = 0.0f;
		const size_t count = meshopt_simplify(scratch.indices.data(), mesh.indices.data(), mesh.indices.size(), positions, mesh.vertices.size(),
			stride, target_count, target_error, meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute, &error);
		// A level should remove at least 10% of the previous range to pay for its extra indices.
		if (count == 0 || count > previous_count - previous_count / 10 || count >= previous_count || !std::isfinite(error) || error < 0.0f)
		{
			continue;
		}
		MeshLod& lod = lods[level];
		lod.error = std::max(previous_error, error);
		lod.indices.resize(count);
		meshopt_optimizeVertexCache(lod.indices.data(), scratch.indices.data(), count, mesh.vertices.size());
		previous_count = count;
		previous_error = lod.error;
	}
}

}  // namespace


bool canPrepareMeshLods(const LoadedModelData& model, const LoadedPrimitiveData& primitive)
{
	const int32_t material = primitive.material_index;
	const bool opaque = material < 0 || static_cast<size_t>(material) >= model.materials.size() ||
		model.materials[material].alpha_mode == EAlphaMode::kOpaque;
	return opaque && canSimplifyMesh(primitive.mesh_data);
}


bool prepareMeshLods(const LoadedMeshData& mesh, MeshLods& lods, const std::filesystem::path& package_root, EMeshLodPreparation preparation)
{
	lods = {};
	if (!canSimplifyMesh(mesh))
	{
		return false;
	}
	const bool cooking = preparation == EMeshLodPreparation::kCook;
	const bool packaged = !package_root.empty();
	if (cooking && !packaged)
	{
		return false;
	}
	const std::filesystem::path path = getCacheFile(mesh, packaged ? package_root : getCacheRoot());
	if (!path.empty() && readCache(path, mesh, lods))
	{
		return true;
	}
	if (packaged && !cooking)
	{
		return false;
	}
	generateLods(mesh, lods);
	if (!path.empty())
	{
		const bool saved = writeCache(path, lods);
		return !cooking || saved || readCache(path, mesh, lods);
	}
	return true;
}

}  // namespace asset
