#include <engine/core/asset/meshlod.h>

#include <engine/core/asset/modelloader.h>
#include "../../../third_party/meshoptimizer/meshoptimizer.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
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
constexpr auto kCacheVersion = "v2";
constexpr size_t kMinTriangleCount = 512;
constexpr float kRelativeErrorLimit = 0.02f;
constexpr std::array<size_t, kMeshLodCount> kTriangleDivisors{ 2, 4 };
// Keep material UVs, vertex color, and the tangent frame in the simplification metric.
constexpr std::array kAttributeWeights{
	1.0f, 1.0f,             // Base color UV
	1.0f, 1.0f, 1.0f, 1.0f, // Vertex color
	0.5f, 0.5f, 0.5f,       // Normal
	0.5f, 0.5f, 0.5f, 1.0f, // Tangent and handedness
	1.0f, 1.0f,             // Normal UV
	1.0f, 1.0f,             // Metallic-roughness UV
	1.0f, 1.0f,             // Emissive UV
	1.0f, 1.0f,             // Occlusion UV
};
using LodVertex = std::array<float, 3 + kAttributeWeights.size()>;
static_assert(sizeof(LoadedMeshData::Vertex) == sizeof(LodVertex));
static_assert(offsetof(LoadedMeshData::Vertex, texcoord) == 3 * sizeof(float));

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
	hash_bytes(std::as_bytes(std::span(mesh.vertices)));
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
		std::ranges::any_of(mesh.vertices, [](const LoadedMeshData::Vertex& vertex)
		{
			return std::ranges::any_of(std::bit_cast<LodVertex>(vertex), [](float value) { return !std::isfinite(value); });
		}))
	{
		return;
	}
	const float* positions = mesh.vertices.front().position;
	const float* attributes = mesh.vertices.front().texcoord;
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
		const size_t count = meshopt_simplifyWithAttributes(scratch.indices.data(), mesh.indices.data(), mesh.indices.size(),
			positions, mesh.vertices.size(), stride, attributes, stride, kAttributeWeights.data(), kAttributeWeights.size(), nullptr,
			target_count, target_error, meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPreserveFolds, &error);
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
