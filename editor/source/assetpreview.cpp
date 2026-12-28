#include "assetpreview.hpp"
#include <engine/core/asset/modelloader.h>
#include <engine/asset/materialasset.h>
#include <engine/math/transform.h>
#include <engine/math/math_utils.h>
#include <json.hpp>
#include <engine/asset/assetmetadata.h>
#include <engine/asset/textureasset.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/scenegeometry.h>
#include <engine/asset/sceneasset.h>
#include <windows.h>
#include "../../engine/third_party/directxtex/DirectXTex.h"
#include <imgui.h>
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>


namespace editor::preview {

static Thumbnail binaryTexture(const std::filesystem::path& path, bool fill = false)
{
	Thumbnail image(kSide * kSide);
	const auto info = asset::inspectTextureAsset(path);
	if (!info)
	{
		const auto sky = asset::loadEnvironmentImage(asset::assetPathText(path));
		if (sky.pixels.empty()) return {};
		const auto channel = [](float c)
		{
			return std::isfinite(c) && c > 0.f ? int(255.f * std::sqrt(c / (1.f + c))) : 0;
		};
		for (int y = 0; y < kSide / 2; ++y)
		{
			for (int x = 0; x < kSide; ++x)
			{
				const auto* p = sky.pixels.data() + 4 * ((2 * y * sky.height / kSide) * sky.width + x * sky.width / kSide);
				image[(y + kSide / 4) * kSide + x] = IM_COL32(channel(p[0]), channel(p[1]), channel(p[2]), 255);
			}
		}
		return image;
	}
	uint32_t level = 0;
	while (level + 1 < info->mip_count && (std::max(info->width, info->height) >> (level + 1)) >= kSide) ++level;
	auto bytes = asset::readTextureMip(path, info->id, level);
	if (!bytes) return {};
	const auto w = std::max(1u, info->width >> level);
	const auto h = std::max(1u, info->height >> level);
	constexpr DXGI_FORMAT formats[] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM,
		DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC7_UNORM };
	const auto index = static_cast<size_t>(info->compression);
	if (index >= std::size(formats)) return {};
	DirectX::Image src{ w, h, formats[index], 0, 0, bytes->data() };
	if (FAILED(DirectX::ComputePitch(src.format, w, h, src.rowPitch, src.slicePitch)) || src.slicePitch != bytes->size()) return {};
	DirectX::ScratchImage decoded;
	if (index && FAILED(DirectX::Decompress(src, DXGI_FORMAT_R8G8B8A8_UNORM, decoded))) return {};
	const auto& rgba = index ? *decoded.GetImage(0, 0, 0) : src;
	const int width = fill ? kSide : std::max(1, int(kSide * w / std::max(w, h)));
	const int height = fill ? kSide : std::max(1, int(kSide * h / std::max(w, h)));
	for (int y = 0; y < height; ++y)
	{
		for (int x = 0; x < width; ++x)
		{
			const auto* p = rgba.pixels + (y * h / height) * rgba.rowPitch + 4 * (x * w / width);
			image[(y + (kSide - height) / 2) * kSide + x + (kSide - width) / 2] = IM_COL32(p[0], p[1], p[2], 255);
		}
	}
	return image;
}


static Thumbnail texture(const std::filesystem::path& path)
{
	if (asset::isCookedTexture(path)) return binaryTexture(path);
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size <= 0 || size > 128 * 1024 * 1024) return {};
	std::vector<stbi_uc> source(static_cast<size_t>(size));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(source.data()), size)) return {};
	int width = 0;
	int height = 0;
	const int length = static_cast<int>(size);
	if (!stbi_info_from_memory(source.data(), length, &width, &height, nullptr) ||
		width <= 0 || height <= 0 || int64_t(width) * height > 32 * 1024 * 1024) return {};
	std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
		stbi_load_from_memory(source.data(), length, &width, &height, nullptr, 4), stbi_image_free);
	if (!pixels) return {};
	Thumbnail image(kSide * kSide);
	const int w = std::max(1, kSide * width / std::max(width, height));
	const int h = std::max(1, kSide * height / std::max(width, height));
	for (int y = 0; y < h; ++y)
	{
		for (int x = 0; x < w; ++x)
		{
			const auto* p = pixels.get() + 4 * ((y * height / h) * width + x * width / w);
			image[(y + (kSide - h) / 2) * kSide + x + (kSide - w) / 2] = IM_COL32(p[0], p[1], p[2], p[3]);
		}
	}
	return image;
}


namespace {

using Json = nlohmann::json;

uint32_t rgb(float r, float g, float b)
{
	const auto channel = [](float c) { return static_cast<int>(255.f * std::sqrt(std::clamp(c, 0.f, 1.f))); };
	return IM_COL32(channel(r), channel(g), channel(b), 255);
}


Thumbnail material(const asset::AssetRegistry& registry, const std::filesystem::path& path)
{
	const auto data = asset::readMaterialAsset(path);
	if (!data) return {};
	const auto& m = data->parameters;
	const auto map = [&](asset::AssetId id) -> Thumbnail
	{
		if (!id.isValid()) return {};
		if (id.sub_id)
		{
			const auto it = registry.textureProducts().find(id);
			if (it != registry.textureProducts().end()) return binaryTexture(registry.root() / it->second, true);
		}
		else if (const auto* record = registry.find(id.guid)) return binaryTexture(registry.root() / record->relative_path, true);
		return {};
	};
	const auto albedo = map(data->textures[0]);
	const auto normals = map(data->textures[3]);
	const auto surface = map(data->textures[4]);
	Thumbnail image(kSide * kSide);
	for (int y = 0; y < kSide; ++y)
	{
		for (int x = 0; x < kSide; ++x)
		{
			const float nx = (x + 0.5f - kSide * 0.5f) / (kSide * 0.45f);
			const float ny = (kSide * 0.5f - y - 0.5f) / (kSide * 0.45f);
			const float d = 1.f - nx * nx - ny * ny;
			if (d <= 0.f) continue;
			const float nz = std::sqrt(d);
			// Wrap the full texture across the visible hemisphere.
			const int u = std::clamp(int((.5f + std::atan2(nx, nz) / 3.14159265f) * kSide), 0, kSide - 1);
			const int v = std::clamp(int((.5f - std::asin(ny) / 3.14159265f) * kSide), 0, kSide - 1);
			const int index = v * kSide + u;
			float sx = nx, sy = ny, sz = nz;
			if (!normals.empty())
			{
				const float tx = ((normals[index] & 255) / 127.5f - 1.f) * m.normal_scale;
				const float ty = (((normals[index] >> 8) & 255) / 127.5f - 1.f) * m.normal_scale;
				const float tz = std::sqrt(std::max(0.f, 1.f - tx * tx - ty * ty));
				const float radius = std::sqrt(nx * nx + nz * nz);
				const float inv = 1.f / (radius * std::max(1.f, std::sqrt(tx * tx + ty * ty)));
				sx = (nx * radius * tz + nz * tx - nx * ny * ty) * inv;
				sy = (ny * tz + radius * ty) * radius * inv;
				sz = (nz * radius * tz - nx * tx - nz * ny * ty) * inv;
			}
			const auto packed = surface.empty() ? 0xffffffffu : surface[index];
			const float roughness = m.roughness_factor * ((packed >> 8) & 255) / 255.f;
			const float metallic = m.metallic_factor * ((packed >> 16) & 255) / 255.f;
			const float light = std::max(0.f, -0.48f * sx + 0.64f * sy + 0.6f * sz);
			const float gloss = std::pow(std::max(0.f, -0.27f * sx + 0.36f * sy + 0.893f * sz),
				6.f + 180.f * std::pow(1.f - std::clamp(roughness, 0.f, 1.f), 3.f));
			const auto pixel = albedo.empty() ? 0xffffffffu : albedo[index];
			float color[3];
			for (int c = 0; c < 3; ++c)
			{
				const float texel = static_cast<float>((pixel >> (8 * c)) & 255) / 255.f;
				const float tint = m.base_color_factor[c] * texel * texel;
				color[c] = m.emissive_factor[c] + (m.unlit ? tint :
					tint * (0.17f + light * (0.8f - 0.45f * metallic)) +
					gloss * (0.14f * (1.f - roughness) + 0.8f * metallic * tint) + 0.08f * (1.f - nz));
			}
			image[y * kSide + x] = rgb(color[0], color[1], color[2]);
		}
	}
	return image;
}


struct Vertex
{
	float x, y, depth, shade;
};


float edge(const Vertex& a, const Vertex& b, float x, float y)
{
	return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}


// Rasterize a small orthographic view on the preview worker, without touching the live renderer.
struct Projection
{
	std::vector<Vertex> vertices;
	std::vector<uint32_t> indices;
	float left = FLT_MAX, top = FLT_MAX, right = -FLT_MAX, bottom = -FLT_MAX;

	bool append(const asset::LoadedModelData& data, const math::Matrix4x4& world)
	{
		for (const auto& primitive : data.primitives)
		{
			const auto& mesh = primitive.mesh_data;
			const auto project = [&](const math::Matrix4x4& transform)
			{
				if (vertices.size() + mesh.vertices.size() > 8000000 || indices.size() + mesh.indices.size() > 24000000) return false;
				const auto offset = static_cast<uint32_t>(vertices.size());
				for (const auto& vertex : mesh.vertices)
				{
					const auto* p = vertex.position;
					const auto* n = vertex.normal;
					const auto v = transform * math::Vector4(p[0], p[1], p[2], 1.f);
					const auto normal = transform * math::Vector4(n[0], n[1], n[2], 0.f);
					const float length = std::sqrt(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z);
					const float diffuse = length > 0.f ? (normal.y * 0.82f + normal.z * 0.56f) / length : 0.5f;
					const float x = 0.8f * v.x - 0.6f * v.z;
					const float y = 0.27f * v.x + 0.36f * v.z - 0.893f * v.y;
					if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(diffuse)) return false;
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = std::max(bottom, y);
					vertices.push_back({ x, y, 0.54f * v.x + 0.45f * v.y + 0.72f * v.z, 0.12f + 0.88f * std::max(0.f, diffuse) });
				}
				for (auto i : mesh.indices)
				{
					if (i >= mesh.vertices.size()) return false;
					indices.push_back(offset + i);
				}
				return true;
			};
			if (data.mesh_instances.empty() && !project(world)) return false;
			for (const auto& instance : data.mesh_instances)
				if (instance.mesh_index == primitive.mesh_index && !project(world * instance.transform)) return false;
		}
		return true;
	}

	Thumbnail render()
	{
		const float extent = std::max(right - left, bottom - top);
		if (!std::isfinite(extent) || extent < 1e-10f) return {};
		for (auto& v : vertices)
		{
			v.x = 2.f + ((v.x - left) + (extent - (right - left)) * 0.5f) / extent * (kSide - 4);
			v.y = 2.f + ((v.y - top) + (extent - (bottom - top)) * 0.5f) / extent * (kSide - 4);
		}
		Thumbnail image(kSide * kSide);
		std::vector<float> depth(image.size(), -FLT_MAX);
		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			const auto& a = vertices[indices[i]];
			const auto& b = vertices[indices[i + 1]];
			const auto& c = vertices[indices[i + 2]];
			const float area = edge(a, b, c.x, c.y);
			if (std::abs(area) < 1e-7f) continue;
			const int x0 = static_cast<int>(std::min({ a.x, b.x, c.x }));
			const int y0 = static_cast<int>(std::min({ a.y, b.y, c.y }));
			const int x1 = static_cast<int>(std::max({ a.x, b.x, c.x }));
			const int y1 = static_cast<int>(std::max({ a.y, b.y, c.y }));
			for (int y = y0; y <= y1; ++y)
			{
				for (int x = x0; x <= x1; ++x)
				{
					const float u = edge(b, c, x + .5f, y + .5f) / area;
					const float v = edge(c, a, x + .5f, y + .5f) / area;
					const float w = 1.f - u - v;
					if (std::min({ u, v, w }) < -1e-5f) continue;
					const float z = u * a.depth + v * b.depth + w * c.depth;
					const int index = y * kSide + x;
					if (z <= depth[index]) continue;
					depth[index] = z;
					const float shade = u * a.shade + v * b.shade + w * c.shade;
					image[index] = rgb(shade * 0.63f, shade * 0.81f, shade);
				}
			}
		}
		if (std::ranges::none_of(image, [](auto color) { return color != 0; })) return {};
		return image;
	}
};


math::Vector3 vectorField(const Json& entry, const char* key, math::Vector3 fallback)
{
	if (!entry.contains(key)) return fallback;
	const auto& v = entry.at(key);
	return { v.at(0).get<float>(), v.at(1).get<float>(), v.at(2).get<float>() };
}

}  // namespace


Thumbnail modelPreview(const asset::AssetRegistry& registry, std::span<const uint8_t> bytes)
{
	Projection projection;
	asset::LoadedModelData data;
	const auto document = Json::from_cbor(bytes);
	asset::AssetId loaded{};
	for (const auto& actor : document.at("settings").at("models"))
	{
		const auto id = asset::Guid::parse(actor.at("asset_id").get<std::string>());
		if (!id) return {};
		const asset::AssetId key{ *id, actor.value("mesh_id", 0u) };
		if (loaded != key)
		{
			data = {};
			if (key.sub_id)
			{
				auto mesh = asset::readMeshAsset(registry.root() / registry.meshProducts().at(key), key);
				if (!mesh) return {};
				data.primitives.push_back(std::move(*mesh));
			}
			else if (!asset::decodeHierarchyGeometry(registry,
				{ *id, Json::to_cbor(document.at("library").at(id->toString())) }, data)) return {};
			loaded = key;
		}
		math::Transform world;
		world.position = vectorField(actor, "position", world.position);
		world.scale = vectorField(actor, "scale", world.scale);
		const auto degrees = vectorField(actor, "rotation_euler_degrees", { 0.f, 0.f, 0.f });
		world.rotation = math::Quaternion::fromEuler(math::radians(degrees.x), math::radians(degrees.y), math::radians(degrees.z));
		if (!projection.append(data, world.toMatrix4x4())) return {};
	}
	return projection.render();
}


Thumbnail build(const asset::AssetRegistry& registry, const std::filesystem::path& relative, asset::EAssetType type)
{
	const auto path = registry.root() / relative;
	if (type == asset::EAssetType::kTexture) return texture(path);
	if (type == asset::EAssetType::kMaterial) return material(registry, path);
	Projection projection;
	asset::LoadedModelData data;
	if (type == asset::EAssetType::kScene || !_wcsicmp(path.extension().c_str(), L".bmodel"))
	{
		const auto scene = type == asset::EAssetType::kModel ? asset::readModelAsset(path) : asset::readSceneAsset(path);
		if (!scene) return {};
		return modelPreview(registry, scene->document);
	}
	if (path.extension() == ".bmesh")
	{
		const auto info = asset::inspectMeshAsset(path);
		if (!info) return {};
		auto primitive = asset::readMeshAsset(path, info->id);
		if (!primitive) return {};
		data.primitives.push_back(std::move(*primitive));
	}
	else if (type == asset::EAssetType::kModel) data = asset::loadModel(asset::assetPathText(path), true);
	else return {};
	if (!projection.append(data, math::Matrix4x4::identity())) return {};
	return projection.render();
}

}  // namespace editor::preview
