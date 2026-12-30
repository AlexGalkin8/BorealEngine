#include "rendermeshcache.hpp"
#include "debug/modeluploadtimings.hpp"

#include "interface/commandlist.h"
#include "interface/fence.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"

#include <engine/core/asset/modelloader.h>
#include <engine/core/asset/texturemips.h>

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/scene/actor.h>
#include <engine/scene/foliage.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/scene.h>
#include <engine/scene/terrain.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>


namespace render {

static uint64_t makeMeshCacheKey(uint32_t mesh_index, uint32_t primitive_index)
{
	return (static_cast<uint64_t>(mesh_index) << 32) | primitive_index;
}


RenderMeshCache::RenderMeshCache(IRenderDevice& render_device, ITexture& default_white_texture)
	: render_device_(render_device)
	, resources_(render_device.getResourceManager())
	, default_white_texture_(default_white_texture)
{}


RenderMeshCache::~RenderMeshCache()
{
	auto& releases = resources_.deferredReleases();
	const FenceValue last_use = releases.lastSubmission();
	retireTerrain(last_use);
	releases.retire(std::move(foliage_instances_buffer_), last_use);
}


void RenderMeshCache::retireTerrain(FenceValue last_use)
{
	terrain_meshes_.clear();
	terrain_chunk_revisions_.clear();
	auto& releases = resources_.deferredReleases();
	for (auto& vertices : terrain_vertex_buffers_)
	{
		releases.retire(std::move(vertices), last_use);
	}
	terrain_vertex_buffers_.clear();
	releases.retire(std::move(terrain_index_buffer_), last_use);
}


FenceValue RenderMeshCache::prepareModels(const scene::Scene& scene)
{
	PROFILE_CPU("Upload model resources");
	const auto owner = scene.getResourceManagerLifetime();
	const auto& scene_resources = scene.getResourceManager();
	auto uploads = scene_resources.takePendingModelUploads([this, &owner](const std::string& path)
	{
		return cache_.pinModel(owner, path);
	});
	ICommandList* commands = nullptr;
	ICommandList* geometry = nullptr;
	for (auto& [path, upload] : uploads)
	{
		if (upload.model->primitives.empty() && upload.model->materials.empty())
		{
			continue;
		}
		if (!commands)
		{
			PROFILE_CPU("Acquire model upload command list");
			commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Model upload batch");
			if (!commands) return kInvalidFenceValue;
		}
		// Record the whole model before publishing it. The lists retain already recorded copies on a failed attempt.
		FileEntry file = prepareFile(upload.model, upload.textures, scene_resources.getPackagedTextureRoot(), *commands);
		file.mesh_lods = std::move(upload.mesh_lods);
		bool ready = file.model != nullptr;
		for (const asset::LoadedPrimitiveData& primitive : upload.model->primitives)
		{
			if (!ready) break;
			if (!primitive.mesh_data.vertices.empty() && !primitive.mesh_data.indices.empty())
			{
				if (!geometry)
				{
					geometry = render_device_.acquireCommandList(ECommandListType::kCopy, "Static geometry upload");
					if (!geometry) return kInvalidFenceValue;
				}
				ready = uploadMesh(makeMeshCacheKey(primitive.mesh_index, primitive.primitive_index), file, primitive, *geometry) != nullptr;
			}
		}
		if (!ready)
		{
			LOG_WARNING("Render", "Model upload incomplete for '{}'. Keeping the CPU payload for retry.", path);
			upload.mesh_lods = std::move(file.mesh_lods);
			scene_resources.retryModelUpload(path, std::move(upload));
			continue;
		}
		cache_.addModel(owner, path, std::move(file));
		upload.textures.clear();
	}
	if (!commands)
	{
		return 0;
	}
	{
		PROFILE_CPU("Submit model upload batch");
		const ModelUploadTimer submit_timer(&ModelUploadTimings::texture_submit_ms);
		// Close both lists before starting either queue so a recording failure cannot submit half the batch.
		if (geometry && !render_device_.submitCommandList(*geometry)) return kInvalidFenceValue;
		if (!render_device_.submitCommandList(*commands)) return kInvalidFenceValue;
		QueueFence copy_fence{ ECommandListType::kCopy, 0 };
		if (geometry)
		{
			copy_fence = render_device_.executeCommandLists(ECommandListType::kCopy);
			if (!copy_fence.valid()) return kInvalidFenceValue;
		}
		const QueueFence direct_fence = render_device_.executeCommandLists(ECommandListType::kDirect);
		if (!direct_fence.valid()) return kInvalidFenceValue;
		// Independent texture and mesh copies meet before the first draw. Never compare fence values across queues.
		if (!geometry) return direct_fence.value;
		return render_device_.waitQueue(ECommandListType::kDirect, copy_fence).value;
	}
}


void RenderMeshCache::endFrame(FenceValue fence)
{
	if (!fence)
	{
		return;
	}
	// Terrain can retain the previous material when a replacement allocation fails.
	if (terrain_material_file_)
	{
		terrain_material_file_->last_use = fence;
	}
	if (terrain_cover_file_)
	{
		terrain_cover_file_->last_use = fence;
	}
	cache_.retireScenes(fence);
	const auto now = std::chrono::steady_clock::now();
	if (now >= next_budget_check_)
	{
		next_budget_check_ = now + std::chrono::milliseconds(250);
		cache_.trim(render_device_.getVideoMemoryStatistics().local, render_device_);
	}
}


RenderMeshCache::MeshResult RenderMeshCache::getOrCreate(const scene::MeshHandle& mesh)
{
	if (!mesh.hasResourcePath())
	{
		return {};
	}

	const auto model = cache_.findModel(mesh.resource_path);
	if (!model)
	{
		return {};
	}
	FileEntry& file = *model;
	const uint64_t mesh_cache_key = makeMeshCacheKey(mesh.mesh_index, mesh.primitive_index);
	const auto it = file.primitives.find(mesh_cache_key);
	if (it != file.primitives.end())
	{
		return { MeshHandle(model, &it->second.mesh) };
	}

	const std::vector<asset::LoadedPrimitiveData>& cached_primitives = file.model->primitives;
	auto primitive_it = std::find_if(cached_primitives.begin(), cached_primitives.end(), [&mesh](const asset::LoadedPrimitiveData& entry)
	{
		return entry.mesh_index == mesh.mesh_index && entry.primitive_index == mesh.primitive_index;
	});
	ASSERT_MSG_RETURN_EMPTY(primitive_it != cached_primitives.end(), "Requested primitive was not found in the model cache");

	const asset::LoadedMeshData& loaded_mesh = primitive_it->mesh_data;
	ASSERT_MSG_RETURN_EMPTY(!loaded_mesh.vertices.empty() && !loaded_mesh.indices.empty(), "Model primitive contains no mesh data");

	ICommandList* commands = render_device_.acquireCommandList(ECommandListType::kDirect, "Retry model geometry upload");
	if (!commands) return {};
	const RenderMesh* uploaded = uploadMesh(mesh_cache_key, file, *primitive_it, *commands);
	if (!render_device_.submitCommandList(*commands))
	{
		if (uploaded) file.primitives.erase(mesh_cache_key);
		return {};
	}
	return { uploaded ? MeshHandle(model, uploaded) : MeshHandle{}, !uploaded };
}


TerrainMeshes RenderMeshCache::prepareTerrain(const scene::Terrain* terrain, const scene::TerrainMaterial& material, const scene::TerrainMaterial& cover,
	FenceValue last_use)
{
	if (!terrain)
	{
		retireTerrain(last_use);
		terrain_material_file_.reset();
		terrain_cover_file_.reset();
		terrain_cover_mesh_ = {};
		return {};
	}

	const auto find_material = [this](const scene::TerrainMaterial& layer) -> std::shared_ptr<FileEntry>
	{
		if (layer.asset_path.empty())
		{
			return nullptr;
		}
		const auto file = cache_.findModel(scene::ResourceManager::terrainMaterialResourceKey(layer.asset_path));
		return file && !file->model->materials.empty() ? file : nullptr;
	};
	const auto material_file = find_material(material);
	const auto cover_file = find_material(cover);
	const float cover_tile_size = cover_file ? cover.tile_size_meters : 0.0f;
	const bool cover_changed = cover_file != terrain_cover_file_ || cover_tile_size != terrain_cover_tile_size_;
	if (cover_file != terrain_cover_file_)
	{
		applyMaterial(terrain_cover_mesh_, cover_file.get(), 0);
		terrain_cover_file_ = cover_file;
	}
	terrain_cover_tile_size_ = cover_tile_size;
	const auto result = [this, cover_file, cover_tile_size](bool changed)
	{
		return TerrainMeshes{ terrain_meshes_, changed, cover_file ? &terrain_cover_mesh_ : nullptr,
			cover_file ? terrain_tile_size_meters_ / cover_tile_size : 0.0f };
	};
	const bool material_changed = material_file != terrain_material_file_;
	const float tile_size_meters = material_file ? material.tile_size_meters : 1.0f;
	const bool tile_size_changed = tile_size_meters != terrain_tile_size_meters_;
	const float tiles_per_meter = 1.0f / tile_size_meters;

	constexpr uint32_t kCells = scene::Terrain::kCellsPerChunk;
	constexpr uint32_t kSamples = kCells + 1;
	constexpr uint32_t kMaxChunkCount = scene::Terrain::kLargeChunksPerAxis * scene::Terrain::kLargeChunksPerAxis;
	const uint32_t chunks = terrain->getChunksPerAxis();
	const uint32_t chunk_count = chunks * chunks;
	const uint32_t stride = terrain->getSamplesPerAxis();
	std::array<uint64_t, kMaxChunkCount> revisions;
	std::array<uint32_t, kMaxChunkCount> dirty_chunks;
	size_t dirty_count = 0;
	const bool initialize = terrain_meshes_.size() != chunk_count;
	for (uint32_t chunk = 0; chunk < chunk_count; ++chunk)
	{
		revisions[chunk] = terrain->getChunkRevision(chunk % chunks, chunk / chunks);
		if (initialize || tile_size_changed || revisions[chunk] != terrain_chunk_revisions_[chunk])
		{
			dirty_chunks[dirty_count++] = chunk;
		}
	}
	if (dirty_count == 0)
	{
		if (material_changed)
		{
			applyTerrainMaterial(material_file);
		}
		return result(material_changed || cover_changed);
	}
	UniqueBuffer new_indices;
	if (!terrain_index_buffer_)
	{
		new_indices = createTerrainIndexBuffer();
		if (!new_indices)
		{
			return result(cover_changed);
		}
	}

	PROFILE_CPU("Update terrain chunks");
	const std::span<const uint32_t> dirty(dirty_chunks.data(), dirty_count);
	std::vector<asset::LoadedMeshData::Vertex> vertices(kSamples * kSamples);
	if (initialize)
	{
		terrain_meshes_.reserve(chunk_count);
		terrain_vertex_buffers_.reserve(chunk_count);
		terrain_chunk_revisions_.reserve(chunk_count);
	}
	std::array<UniqueBuffer, kMaxChunkCount> replacements{};
	IBuffer::Desc vertex_desc{};
	vertex_desc.size = vertices.size() * sizeof(asset::LoadedMeshData::Vertex);
	vertex_desc.usage = EBufferUsage::kVertex | EBufferUsage::kCpuWrite;
	for (const uint32_t chunk : dirty)
	{
		const uint32_t chunk_x = chunk % chunks;
		const uint32_t chunk_z = chunk / chunks;
		for (uint32_t z = 0; z < kSamples; ++z)
		{
			for (uint32_t x = 0; x < kSamples; ++x)
			{
				const uint32_t sample_x = chunk_x * kCells + x;
				const uint32_t sample_z = chunk_z * kCells + z;
				const math::Vector3 position = terrain->getSamplePosition(sample_x, sample_z);
				const math::Vector3 normal = terrain->getSampleNormal(sample_x, sample_z);
				const math::Vector3 tangent = math::Vector3{ normal.y, -normal.x, 0.0f }.normalize();
				asset::LoadedMeshData::Vertex& vertex = vertices[z * kSamples + x];
				std::copy_n(position.data, 3, vertex.position);
				std::copy_n(normal.data, 3, vertex.normal);
				std::copy_n(tangent.data, 3, vertex.tangent);
				vertex.tangent[3] = -1.0f;
				vertex.texcoord[0] = position.x * tiles_per_meter;
				vertex.texcoord[1] = position.z * tiles_per_meter;
				// The terrain G-buffer uses TEXCOORD1.x for the vertical projection coordinate.
				vertex.normal_texcoord[0] = position.y * tiles_per_meter;
				vertex.normal_texcoord[1] = 0.0f;
				std::copy_n(vertex.texcoord, 2, vertex.metallic_roughness_texcoord);
				std::copy_n(vertex.texcoord, 2, vertex.emissive_texcoord);
				std::copy_n(vertex.texcoord, 2, vertex.occlusion_texcoord);
				std::fill_n(vertex.color, 4, 1.0f);
				vertex.color[3] = static_cast<float>(terrain->getExposure()[sample_z * stride + sample_x]) / 255.0f;
			}
		}
		auto& vertex_buffer = replacements[chunk];
		vertex_buffer = resources_.createUniqueBuffer(vertex_desc, EGpuMemoryGroup::kGeometry);
		if (!vertex_buffer)
		{
			LOG_ERROR("Render", "Could not allocate terrain chunk ({}, {}) vertices.", chunk_x, chunk_z);
			return result(cover_changed);
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*vertex_buffer, "Terrain chunk ({}, {}) vertices", chunk_x, chunk_z);
		vertex_buffer->upload(vertices.data(), vertex_desc.size);
	}

	// Publish all changed chunks together so shared edges use the same snapshot.
	auto& releases = resources_.deferredReleases();
	if (initialize)
	{
		if (new_indices)
		{
			terrain_index_buffer_ = std::move(new_indices);
		}
		// Shrinking drops the tail. All remaining slots are replaced by the dirty loop below.
		for (size_t chunk = chunk_count; chunk < terrain_vertex_buffers_.size(); ++chunk)
		{
			releases.retire(std::move(terrain_vertex_buffers_[chunk]), last_use);
		}
		terrain_vertex_buffers_.resize(chunk_count);
		RenderMesh mesh;
		mesh.index_buffer = terrain_index_buffer_.get();
		mesh.vertex_stride = sizeof(asset::LoadedMeshData::Vertex);
		mesh.index_count = kCells * kCells * 6;
		terrain_meshes_.assign(chunk_count, mesh);
		terrain_chunk_revisions_.resize(chunk_count);
	}
	for (const uint32_t chunk : dirty)
	{
		auto& vertices_owner = terrain_vertex_buffers_[chunk];
		releases.retire(std::move(vertices_owner), last_use);
		vertices_owner = std::move(replacements[chunk]);
		terrain_meshes_[chunk].vertex_buffer = vertices_owner.get();
		terrain_chunk_revisions_[chunk] = revisions[chunk];
	}
	if (initialize || material_changed)
	{
		applyTerrainMaterial(material_file);
	}
	terrain_tile_size_meters_ = tile_size_meters;
	return result(true);
}


FoliageInstances RenderMeshCache::prepareFoliage(const std::shared_ptr<const scene::Terrain>& terrain,
	const std::shared_ptr<const scene::FoliageLayer>& layer, FenceValue last_use)
{
	if (terrain == foliage_terrain_ && layer == foliage_layer_)
	{
		return { foliage_instances_buffer_.get(), foliage_instance_count_, false };
	}

	struct InstanceData
	{
		math::Vector3 position;
		float scale;
		math::Vector2 yaw_sin_cos;
	};
	static_assert(sizeof(InstanceData) == 6 * sizeof(float));

	std::vector<InstanceData> instances;
	if (terrain && layer && layer->model)
	{
		instances.reserve(layer->instances.size());
		for (const scene::FoliageInstance& instance : layer->instances)
		{
			const float x = instance.position.x;
			const float z = instance.position.y;
			if (terrain->sampleCover(x, z) <= 0.0f)
			{
				continue;
			}
			const std::optional<float> height = terrain->getSurfaceHeight(x, z);
			if (height)
			{
				instances.push_back({ { x, *height, z }, instance.scale, { std::sin(instance.yaw_radians), std::cos(instance.yaw_radians) } });
			}
		}
	}

	UniqueBuffer replacement;
	if (!instances.empty())
	{
		IBuffer::Desc desc = {};
		desc.size = instances.size() * sizeof(InstanceData);
		desc.stride = sizeof(InstanceData);
		desc.usage = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
		replacement = resources_.createUniqueBuffer(desc, EGpuMemoryGroup::kGeometry);
		if (!replacement)
		{
			return { nullptr, 0, foliage_instance_count_ != 0 };
		}
		SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "FoliageInstances");
		replacement->upload(instances.data(), desc.size);
	}

	resources_.deferredReleases().retire(std::move(foliage_instances_buffer_), last_use);
	const bool changed = foliage_instance_count_ != 0 || !instances.empty();
	foliage_instances_buffer_ = std::move(replacement);
	foliage_instance_count_ = static_cast<uint32_t>(instances.size());
	foliage_terrain_ = terrain;
	foliage_layer_ = layer;
	return { foliage_instances_buffer_.get(), foliage_instance_count_, changed };
}


UniqueBuffer RenderMeshCache::createTerrainIndexBuffer()
{
	constexpr uint32_t kCells = scene::Terrain::kCellsPerChunk;
	constexpr uint32_t kSamples = kCells + 1;
	std::vector<uint32_t> indices;
	indices.reserve(kCells * kCells * 6);
	for (uint32_t z = 0; z < kCells; ++z)
	{
		for (uint32_t x = 0; x < kCells; ++x)
		{
			const uint32_t corner = z * kSamples + x;
			// Winding faces up, with the diagonal joining the +X and +Z neighbors.
			indices.insert(indices.end(), { corner, corner + kSamples, corner + 1,
				corner + 1, corner + kSamples, corner + kSamples + 1 });
		}
	}
	IBuffer::Desc index_desc{};
	index_desc.size = indices.size() * sizeof(uint32_t);
	index_desc.usage = EBufferUsage::kIndex | EBufferUsage::kCpuWrite;
	auto buffer = resources_.createUniqueBuffer(index_desc, EGpuMemoryGroup::kGeometry);
	if (!buffer)
	{
		LOG_ERROR("Render", "Could not allocate the terrain index buffer.");
		return {};
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "Terrain shared indices");
	buffer->upload(indices.data(), index_desc.size);
	return buffer;
}


void RenderMeshCache::applyTerrainMaterial(const std::shared_ptr<FileEntry>& file)
{
	for (RenderMesh& mesh : terrain_meshes_)
	{
		applyMaterial(mesh, file.get(), 0);
		mesh.material.flags &= ~kMaterialFlagClampBaseColorU;
		if (!file)
		{
			mesh.material.base_color_factor[0] = 0.26f;
			mesh.material.base_color_factor[1] = 0.21f;
			mesh.material.base_color_factor[2] = 0.13f;
			mesh.material.metallic_factor = 0.0f;
		}
	}
	terrain_material_file_ = file;
}


void RenderMeshCache::applyMaterial(RenderMesh& mesh, const FileEntry* file, int32_t material_index) const
{
	mesh.base_color_texture = &default_white_texture_;
	mesh.normal_texture = &default_white_texture_;
	mesh.material_texture = &default_white_texture_;
	mesh.emissive_texture = &default_white_texture_;
	mesh.occlusion_texture = &default_white_texture_;

	mesh.material = {};
	mesh.alpha_mode = asset::EAlphaMode::kOpaque;
	mesh.double_sided = false;

	if (!file || material_index < 0 || static_cast<size_t>(material_index) >= file->model->materials.size())
	{
		return;
	}
	const asset::LoadedMaterialData& material = file->model->materials[material_index];
	const std::vector<MaterialTextures>& textures = file->textures;
	std::copy_n(material.base_color_factor, 4, mesh.material.base_color_factor);
	std::copy_n(material.emissive_factor, 3, mesh.material.emissive_factor);
	mesh.material.roughness_factor = material.roughness_factor;
	mesh.material.metallic_factor = material.metallic_factor;
	mesh.material.alpha_cutoff = material.alpha_cutoff;
	mesh.alpha_mode = material.alpha_mode;
	mesh.double_sided = material.double_sided;
	mesh.material.flags = (material.clamp_base_color_u ? kMaterialFlagClampBaseColorU : 0u)
		| (material.unlit ? kMaterialFlagUnlit : 0u);
	if (material.uses_specular_glossiness)
	{
		// The G-buffer root signature is full. Store the RGB factor in the upper three bytes of the flags.
		mesh.material.flags |= kMaterialFlagSpecularGlossiness;
		for (uint32_t channel = 0; channel < 3; ++channel)
		{
			const uint32_t factor = static_cast<uint32_t>(std::clamp(material.specular_factor[channel], 0.0f, 1.0f) * 255.0f + 0.5f);
			mesh.material.flags |= factor << (kMaterialSpecularFactorShift + channel * 8);
		}
	}
	if (material.base_color_texture_index >= 0 && static_cast<uint32_t>(material.base_color_texture_index) < textures.size())
	{
		ITexture* texture = textures[material.base_color_texture_index].srgb.get();
		if (texture != nullptr)
		{
			mesh.base_color_texture = texture;
		}
	}
	if (material.emissive_texture_index >= 0 && static_cast<size_t>(material.emissive_texture_index) < textures.size())
	{
		ITexture* texture = textures[material.emissive_texture_index].srgb.get();
		if (texture)
		{
			mesh.emissive_texture = texture;
		}
	}
	if (material.occlusion_texture_index >= 0 && static_cast<size_t>(material.occlusion_texture_index) < textures.size())
	{
		if (ITexture* texture = textures[material.occlusion_texture_index].linear.get())
		{
			mesh.occlusion_texture = texture;
			mesh.material.occlusion_strength = material.occlusion_strength;
		}
	}
	if (material.normal_texture_index >= 0 && static_cast<size_t>(material.normal_texture_index) < textures.size())
	{
		ITexture* texture = textures[material.normal_texture_index].linear.get();
		if (texture)
		{
			mesh.normal_texture = texture;
			mesh.material.normal_scale = material.normal_scale;
			if (texture->getDesc().format == ETextureFormat::kBC5_Unorm)
			{
				mesh.material.flags |= kMaterialFlagNormalXY;
			}
		}
	}
	const bool uses_specular_glossiness = material.uses_specular_glossiness;
	const int32_t surface_texture_index = uses_specular_glossiness
		? material.specular_glossiness_texture_index : material.metallic_roughness_texture_index;
	if (surface_texture_index >= 0 && static_cast<size_t>(surface_texture_index) < textures.size())
	{
		const MaterialTextures& views = textures[surface_texture_index];
		ITexture* texture = (uses_specular_glossiness ? views.srgb : views.linear).get();
		if (texture)
		{
			mesh.material_texture = texture;
			mesh.material.material_texture_type = uses_specular_glossiness
				? EMaterialTextureType::kSpecularGlossiness : EMaterialTextureType::kMetallicRoughness;
		}
	}
}


RenderMeshCache::FileEntry RenderMeshCache::prepareFile(std::shared_ptr<const asset::LoadedModelData> model,
	std::span<asset::LoadedTextureData> textures, const std::filesystem::path& package_root, ICommandList& commands)
{
	PROFILE_CPU("Prepare model material textures");
	const std::vector<asset::MaterialTextureUsage> usage = asset::getMaterialTextureUsage(model->materials, textures.size());
	std::vector<MaterialTextures> loaded_textures(textures.size());
	for (size_t index = 0; index < usage.size(); ++index)
	{
		asset::LoadedTextureData& texture = textures[index];
		if ((usage[index].srgb || usage[index].usesLinear()) && (!texture.pixel_data.empty() || !texture.encoded_data.empty()))
		{
			PROFILE_CPU("Prepare material texture synchronously");
			const ModelUploadTimer preparation_timer(&ModelUploadTimings::texture_preparation_ms);
			if (!asset::prepareMaterialTexture(texture, usage[index], package_root)) return {};
		}
		if (usage[index].srgb)
		{
			loaded_textures[index].srgb = cache_.getOrCreateTexture(resources_, texture, texture.srgb_mips, true, commands);
			if (!loaded_textures[index].srgb && !texture.srgb_mips.pixels.empty()) return {};
		}
		if (usage[index].usesLinear())
		{
			loaded_textures[index].linear = cache_.getOrCreateTexture(resources_, texture, texture.linear_mips, false, commands);
			if (!loaded_textures[index].linear && !texture.linear_mips.pixels.empty()) return {};
		}
	}

	return { std::move(model), std::move(loaded_textures), {}, {} };
}


const RenderMesh* RenderMeshCache::uploadMesh(uint64_t key, FileEntry& file, const asset::LoadedPrimitiveData& primitive,
	ICommandList& commands)
{
	const asset::LoadedMeshData& mesh = primitive.mesh_data;
	const size_t primitive_index = static_cast<size_t>(&primitive - file.model->primitives.data());
	const asset::MeshLods empty_lods;
	const asset::MeshLods& lods = file.mesh_lods.empty() ? empty_lods : file.mesh_lods[primitive_index];

	RenderMesh gpu_data{};
	gpu_data.source_geometry = &mesh;
	// Retain the simplified index streams for rebuilding the shared ray tracing hierarchy.
	gpu_data.source_lods = file.mesh_lods.empty() ? nullptr : &lods;
	gpu_data.vertex_stride = sizeof(asset::LoadedMeshData::Vertex);
	gpu_data.index_count = static_cast<uint32_t>(mesh.indices.size());
	std::span<const uint32_t> indices = mesh.indices;
	asset::AssetVector<uint32_t, asset::EAssetMemoryPool::kMesh> combined;
	size_t total_indices = indices.size();
	for (const asset::MeshLod& lod : lods)
	{
		total_indices += lod.indices.size();
	}
	if (total_indices > indices.size() && total_indices <= UINT32_MAX / sizeof(uint32_t))
	{
		combined.reserve(total_indices);
		combined.assign(indices.begin(), indices.end());
		for (size_t level = 0; level < lods.size(); ++level)
		{
			const asset::MeshLod& lod = lods[level];
			gpu_data.lods[level] = { static_cast<uint32_t>(combined.size()), static_cast<uint32_t>(lod.indices.size()), lod.error };
			combined.insert(combined.end(), lod.indices.begin(), lod.indices.end());
		}
		indices = combined;
	}

	const size_t vertex_bytes = mesh.vertices.size() * sizeof(asset::LoadedMeshData::Vertex);
	ModelUploadTimer creation_timer(&ModelUploadTimings::buffer_creation_ms);
	const IBuffer::Desc vertex_desc{ vertex_bytes, 0, 0, EBufferUsage::kVertex };
	UniqueBuffer vertex_buffer = resources_.createUniqueBuffer(vertex_desc, EGpuMemoryGroup::kGeometry);
	if (!vertex_buffer)
	{
		return nullptr;
	}
	UniqueBuffer index_buffer = resources_.createUniqueBuffer({ indices.size_bytes(), 0, 0, EBufferUsage::kIndex }, EGpuMemoryGroup::kGeometry);
	if (!index_buffer && !combined.empty())
	{
		indices = mesh.indices;
		gpu_data.lods = {};
		index_buffer = resources_.createUniqueBuffer({ indices.size_bytes(), 0, 0, EBufferUsage::kIndex }, EGpuMemoryGroup::kGeometry);
	}
	creation_timer.finish();
	if (!index_buffer)
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*vertex_buffer, "Static mesh vertices");
	SET_RENDER_OBJECT_DEBUG_NAME(*index_buffer, "Static mesh indices");
	ModelUploadTimer upload_timer(&ModelUploadTimings::buffer_upload_ms);
	if (!commands.uploadBuffer(*vertex_buffer, mesh.vertices.data(), vertex_bytes) ||
		!commands.uploadBuffer(*index_buffer, indices.data(), indices.size_bytes()))
	{
		return nullptr;
	}
	upload_timer.finish();

	applyMaterial(gpu_data, &file, primitive.material_index);
	const float* first_position = mesh.vertices.front().position;
	math::Vector3 min_position = { first_position[0], first_position[1], first_position[2] };
	math::Vector3 max_position = min_position;
	for (const asset::LoadedMeshData::Vertex& vertex : mesh.vertices)
	{
		const math::Vector3 position = { vertex.position[0], vertex.position[1], vertex.position[2] };
		min_position = math::Vector3::min(min_position, position);
		max_position = math::Vector3::max(max_position, position);
	}
	gpu_data.bounds_center = (min_position + max_position) * 0.5f;
	gpu_data.bounds_half_extents = (max_position - min_position) * 0.5f;
	gpu_data.vertex_buffer = vertex_buffer.get();
	gpu_data.index_buffer = index_buffer.get();
	const auto entry = file.primitives.try_emplace(key, std::move(gpu_data), std::move(vertex_buffer), std::move(index_buffer));
	return &entry.first->second.mesh;

}

}  // namespace render
