#include <engine/asset/meshasset.h>

#include "assetfile.hpp"

#include <algorithm>
#include <cmath>
#include <type_traits>


namespace asset {

namespace {

constexpr uint32_t kMesh = 2;
constexpr uint32_t kSchema = 2;
constexpr uint32_t kDescription = 1;
constexpr uint32_t kVertices = 2;
constexpr uint32_t kIndices = 3;
constexpr size_t kMaxMeshBytes = 512ull * 1024 * 1024;

struct BaseDescription
{
	uint32_t mesh;
	uint32_t primitive;
	int32_t material;
	uint32_t vertices;
	uint32_t indices;
};

using Vertex = LoadedMeshData::Vertex;
static_assert(sizeof(BaseDescription) == 20 && std::has_unique_object_representations_v<BaseDescription>);
struct LodInfo
{
	uint32_t count;
	float error;
};

struct Description
{
	BaseDescription base;
	std::array<LodInfo, kMeshLodCount> lods;
};
static_assert(sizeof(Description) == 36);
static_assert(sizeof(Vertex) == 96 && std::is_trivially_copyable_v<Vertex>);
static_assert(offsetof(Vertex, texcoord) == 12 && offsetof(Vertex, color) == 20 && offsetof(Vertex, normal) == 36);
static_assert(offsetof(Vertex, tangent) == 48 && offsetof(Vertex, normal_texcoord) == 64 && offsetof(Vertex, metallic_roughness_texcoord) == 72);
static_assert(offsetof(Vertex, emissive_texcoord) == 80 && offsetof(Vertex, occlusion_texcoord) == 88);


bool validCounts(uint64_t vertices, uint64_t indices)
{
	return vertices && indices && indices % 3 == 0 && vertices <= kMaxMeshBytes / sizeof(Vertex) &&
		indices <= (kMaxMeshBytes - vertices * sizeof(Vertex)) / sizeof(uint32_t);
}


bool validGeometry(const LoadedMeshData& mesh)
{
	const auto finite = [](const auto& values)
	{
		return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
	};
	return std::ranges::all_of(mesh.indices, [&](uint32_t index) { return index < mesh.vertices.size(); }) &&
		std::ranges::all_of(mesh.vertices, [&](const Vertex& v)
		{
			return finite(v.position) && finite(v.texcoord) && finite(v.color) && finite(v.normal) && finite(v.tangent) &&
				finite(v.normal_texcoord) && finite(v.metallic_roughness_texcoord) && finite(v.emissive_texcoord) && finite(v.occlusion_texcoord);
		});
}


bool validLods(const Description& desc)
{
	size_t bytes = desc.base.vertices * sizeof(Vertex) + desc.base.indices * sizeof(uint32_t);
	auto previous = desc.base.indices;
	float error = 0;
	for (const auto& level : desc.lods)
	{
		if (!level.count)
		{
			if (level.error != 0) return false;
			continue;
		}
		bytes += level.count * sizeof(uint32_t);
		if (level.count >= previous || level.count % 3 || bytes > kMaxMeshBytes ||
			!std::isfinite(level.error) || level.error < error) return false;
		previous = level.count;
		error = level.error;
	}
	return true;
}


bool openMesh(file::Reader& reader, const std::filesystem::path& path, Description& desc)
{
	if (!reader.open(path, kMesh, kSchema, 1) || reader.version() != 2 || !reader.id().sub_id || reader.chunks().size() < 3)
	{
		return false;
	}
	const auto matches = [&](size_t slot, uint32_t type, size_t size, uint32_t level = 0)
	{
		if (slot >= reader.chunks().size()) return false;
		const auto& chunk = reader.chunks()[slot];
		return chunk.type == type && chunk.index == level && chunk.size == size && chunk.flags == file::EChunkFlags::kNone;
	};
	const auto bytes = reader.schema() == 1 ? std::as_writable_bytes(std::span(&desc.base, 1)) : std::as_writable_bytes(std::span(&desc, 1));
	const auto& base = desc.base;
	if (!matches(0, kDescription, bytes.size()) || !reader.read(0, bytes) || base.material < -1 ||
		!validCounts(base.vertices, base.indices) || !validLods(desc) ||
		!matches(1, kVertices, base.vertices * sizeof(Vertex)) || !matches(2, kIndices, base.indices * sizeof(uint32_t))) return false;
	size_t slot = 3;
	for (uint32_t i = 0; i < desc.lods.size(); ++i)
	{
		const auto count = desc.lods[i].count;
		if (count && !matches(slot++, kIndices, count * sizeof(uint32_t), i + 1)) return false;
	}
	return slot == reader.chunks().size();
}

}  // namespace


std::optional<MeshAssetInfo> inspectMeshAsset(const std::filesystem::path& path)
{
	file::Reader reader;
	Description desc{};
	if (!openMesh(reader, path, desc))
	{
		return {};
	}
	return MeshAssetInfo{ reader.id(), desc.base.vertices, desc.base.indices, desc.base.material };
}


std::optional<LoadedPrimitiveData> readMeshAsset(const std::filesystem::path& path, AssetId expected)
{
	file::Reader reader;
	Description desc{};
	if (!openMesh(reader, path, desc) || reader.id() != expected)
	{
		return {};
	}
	const auto& base = desc.base;
	LoadedPrimitiveData primitive{ base.mesh, base.primitive, base.material, {} };
	auto& mesh = primitive.mesh_data;
	mesh.vertices.resize(base.vertices);
	mesh.indices.resize(base.indices);
	if (!reader.read(1, std::as_writable_bytes(std::span(mesh.vertices))) ||
		!reader.read(2, std::as_writable_bytes(std::span(mesh.indices))) || !validGeometry(mesh))
	{
		return {};
	}
	size_t slot = 3;
	for (size_t i = 0; i < desc.lods.size(); ++i)
	{
		const auto [count, error] = desc.lods[i];
		if (!count) continue;
		auto& lod = primitive.mesh_lods[i];
		lod.error = error;
		lod.indices.resize(count);
		if (!reader.read(slot++, std::as_writable_bytes(std::span(lod.indices))) ||
			std::ranges::any_of(lod.indices, [&](uint32_t index) { return index >= base.vertices; })) return {};
	}
	return primitive;
}


bool writeMeshAsset(const std::filesystem::path& path, AssetId id, const LoadedPrimitiveData& primitive,
	ECompressionPolicy policy, const MeshLods* prepared)
{
	const auto& mesh = primitive.mesh_data;
	if (_wcsicmp(path.extension().c_str(), L".bmesh") != 0 || !id.sub_id || primitive.material_index < -1 ||
		!validCounts(mesh.vertices.size(), mesh.indices.size()) || !validGeometry(mesh))
	{
		return false;
	}
	Description desc{ { primitive.mesh_index, primitive.primitive_index, primitive.material_index,
		static_cast<uint32_t>(mesh.vertices.size()), static_cast<uint32_t>(mesh.indices.size()) }, {} };
	file::Block blocks[3 + kMeshLodCount] = {
		{ kDescription, 0, std::as_bytes(std::span(&desc, 1)) },
		{ kVertices, 0, std::as_bytes(std::span(mesh.vertices)), policy },
		{ kIndices, 0, std::as_bytes(std::span(mesh.indices)), policy },
	};
	const auto& lods = prepared ? *prepared : primitive.mesh_lods;
	size_t slot = 3;
	for (uint32_t i = 0; i < lods.size(); ++i)
	{
		const auto& lod = lods[i];
		if (lod.indices.size() > UINT32_MAX ||
			std::ranges::any_of(lod.indices, [&](uint32_t index) { return index >= mesh.vertices.size(); })) return false;
		desc.lods[i] = { static_cast<uint32_t>(lod.indices.size()), lod.error };
		if (!lod.indices.empty()) blocks[slot++] = { kIndices, i + 1, std::as_bytes(std::span(lod.indices)), policy };
	}
	return validLods(desc) && file::write(path, id, kMesh, kSchema, std::span(blocks).first(slot));
}

}  // namespace asset
