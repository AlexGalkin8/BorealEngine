#include "resourcecache.hpp"
#include "debug/modeluploadtimings.hpp"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/scene/resourcemanager.h>

#include <algorithm>
#include <bit>
#include <limits>
#include <string_view>


namespace render {

#ifndef BOREAL_DEPLOY
ResourceCacheStats ResourceCache::getStats() const
{
	ResourceCacheStats stats = counters_;
	stats.models = models_.size();
	for (const auto& [path, model] : models_)
	{
		for (const auto& [key, geometry] : model->primitives)
		{
			stats.geometry_bytes += geometry.vertices->getDesc().size + geometry.indices->getDesc().size;
		}
	}
	// The lookup has one entry per GPU format and mip payload, including shared material bindings.
	for (const auto& [key, texture] : textures_)
	{
		if (!texture.expired())
		{
			++stats.textures;
			stats.texture_bytes += key.bytes;
		}
	}
	return stats;
}
#endif


std::shared_ptr<const scene::CpuAssetCache> ResourceCache::snapshotCpuAssets() const
{
	auto cache = std::make_shared<scene::CpuAssetCache>();
	cache->models.reserve(models_.size());
	for (const auto& [path, entry] : models_)
	{
		if (entry->model && !entry->model->primitives.empty())
		{
			cache->models.emplace(path, entry->model);
		}
	}
	return cache;
}


bool ResourceCache::pinModel(const SceneOwner& owner, const std::string& path)
{
	const auto model = findModel(path);
	if (!model)
	{
		return false;
	}
	scene_models_[owner].push_back(model);
#ifndef BOREAL_DEPLOY
	++counters_.model_hits;
#endif
	return true;
}


ResourceCache::Model& ResourceCache::addModel(const SceneOwner& owner, const std::string& path, Model model)
{
	auto& entry = models_.emplace(path, std::make_shared<Model>(std::move(model))).first->second;
	scene_models_[owner].push_back(entry);
#ifndef BOREAL_DEPLOY
	++counters_.model_loads;
#endif
	return *entry;
}


void ResourceCache::retireScenes(FenceValue fence)
{
	// A scene clone shares its resource manager. The first direct submission after
	// the last owner expires covers both pending level uploads and earlier draws.
	std::erase_if(scene_models_, [fence](const auto& entry)
	{
		if (!entry.first.expired())
		{
			return false;
		}
		for (const auto& model : entry.second)
		{
			model->last_use = fence;
		}
		return true;
	});
}


bool ResourceCache::trim(const VideoMemorySegment& memory, const IRenderDevice& device)
{
	// Evict at most one model per sample. DXGI does not immediately reflect releases.
	if (!memory.available || !memory.budget || memory.usage < memory.budget - memory.budget / 10)
	{
		return false;
	}

	auto oldest = models_.end();
	for (auto it = models_.begin(); it != models_.end(); ++it)
	{
		const auto& model = it->second;
		// Level import holds CPU references until the new scene pins its GPU models.
		if (model.use_count() != 1 || model->model.use_count() > 1 || !model->last_use)
		{
			continue;
		}
		if (oldest == models_.end() || model->last_use < oldest->second->last_use)
		{
			oldest = it;
		}
	}
	if (oldest == models_.end() || !device.isDirectQueueComplete(oldest->second->last_use))
	{
		return false;
	}

	LOG_INFO("Render", "Evicting unused model '{}' at {} / {} MiB local usage.", oldest->first, memory.usage >> 20, memory.budget >> 20);
	models_.erase(oldest);
#ifndef BOREAL_DEPLOY
	++counters_.evictions;
#endif
	std::erase_if(textures_, [](const auto& entry) { return entry.second.expired(); });
	return true;
}


TextureHandle ResourceCache::getOrCreateTexture(
	GpuResourceManager& resources,
	const asset::LoadedTextureData& texture, const asset::MaterialTextureMips& mips, bool srgb, ICommandList& commands)
{
	if (mips.pixels.empty())
	{
		return nullptr;
	}
	ASSERT_MSG_RETURN_NULL(mips.pixels.size() <= std::numeric_limits<uint32_t>::max(), "Material mip chain exceeds the upload size limit");

	ITexture::Desc texture_desc = {};
	texture_desc.width = static_cast<uint32_t>(texture.width);
	texture_desc.height = static_cast<uint32_t>(texture.height);
	texture_desc.depth = 1;
	texture_desc.mipCount = std::bit_width(std::max(texture_desc.width, texture_desc.height));
	switch (mips.compression)
	{
		case asset::EMaterialTextureCompression::kBC1:
			texture_desc.format = srgb ? ETextureFormat::kBC1_Unorm_Srgb : ETextureFormat::kBC1_Unorm;
			break;
		case asset::EMaterialTextureCompression::kBC3:
			texture_desc.format = srgb ? ETextureFormat::kBC3_Unorm_Srgb : ETextureFormat::kBC3_Unorm;
			break;
		case asset::EMaterialTextureCompression::kBC4:
			texture_desc.format = ETextureFormat::kBC4_Unorm;
			break;
		case asset::EMaterialTextureCompression::kBC5:
			texture_desc.format = ETextureFormat::kBC5_Unorm;
			break;
		case asset::EMaterialTextureCompression::kBC7:
			texture_desc.format = srgb ? ETextureFormat::kBC7_Unorm_Srgb : ETextureFormat::kBC7_Unorm;
			break;
		case asset::EMaterialTextureCompression::kNone:
			texture_desc.format = srgb ? ETextureFormat::kRGBA8_Unorm_Srgb : ETextureFormat::kRGBA8_Unorm;
			break;
	}

	// Hash the actual GPU payload, including every mip, independently of the source file.
	const std::string_view bytes(reinterpret_cast<const char*>(mips.pixels.data()), mips.pixels.size());
	const size_t split = bytes.size() / 2;
	const std::hash<std::string_view> hash;
	const TextureKey key{ texture_desc.width, texture_desc.height, texture_desc.format, bytes.size(),
		hash(bytes.substr(0, split)), hash(bytes.substr(split)) };
	auto& entry = textures_[key];
	if (TextureHandle existing = entry.lock())
	{
#ifndef BOREAL_DEPLOY
		++counters_.texture_hits;
#endif
		return existing;
	}

	TextureHandle resource;
	{
		PROFILE_CPU("Create GPU material texture");
		const ModelUploadTimer creation_timer(&ModelUploadTimings::texture_creation_ms);
		resource = resources.createUniqueTexture(texture_desc, EGpuMemoryGroup::kMaterials);
	}
	if (!resource)
	{
		textures_.erase(key);
		return {};
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*resource, "Material {} [{}]", texture.name.empty() ? "texture" : texture.name, texture.texture_index);
	if (!resource->uploadPixels(mips.pixels.data(), static_cast<uint32_t>(mips.pixels.size()), &commands))
	{
		textures_.erase(key);
		return {};
	}
	entry = resource;
#ifndef BOREAL_DEPLOY
	++counters_.texture_uploads;
#endif
	return resource;
}


}  // namespace render
