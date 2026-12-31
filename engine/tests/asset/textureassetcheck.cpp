#include <engine/asset/assetmanager.h>
#include <engine/asset/textureasset.h>
#include <engine/asset/meshasset.h>
#include <engine/asset/sceneasset.h>
#include <engine/core/asset/package.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include "resourcecache.hpp"
#include "interface/d3d12/d3d12buffer.hpp"
#include "interface/d3d12/d3d12commandlist.hpp"
#include "interface/d3d12/d3d12texture.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <span>


namespace {

namespace fs = std::filesystem;

bool checkCorruption(const fs::path& product, const asset::TextureAssetInfo& info)
{
	const auto unique = asset::Guid::generate();
	if (!unique) return false;
	const auto scratch = product.parent_path() / (unique->toString() + ".test");
	const auto corrupt = [&](std::streamoff offset)
	{
		fs::copy_file(product, scratch, fs::copy_options::overwrite_existing);
		std::fstream file(scratch, std::ios::binary | std::ios::in | std::ios::out);
		file.seekg(offset);
		const int byte = file.get();
		file.seekp(offset);
		file.put(static_cast<char>(byte ^ 1));
		file.close();
		return file.good();
	};

	const int stride = info.container_version == 1 ? 32 : 48;
	const int descriptor = 48 + stride * (int(info.mip_count) + 1 + info.has_editor_data);
	// Magic, container version, schema, directory and descriptor.
	for (const auto offset : { 0, 4, 12, 48, descriptor })
	{
		if (!corrupt(offset) || asset::inspectTextureAsset(scratch)) return false;
	}
	if (!corrupt(descriptor + 24)) return false;
	if (!asset::inspectTextureAsset(scratch) || asset::readTextureAsset(scratch, info.id) ||
		asset::readTextureMip(scratch, info.id, 0)) return false;
	if (info.mip_count > 1 && !asset::readTextureMip(scratch, info.id, info.mip_count - 1)) return false;
	fs::resize_file(scratch, fs::file_size(scratch) - 1);
	const bool rejected = !asset::inspectTextureAsset(scratch);
	fs::remove(scratch);
	return rejected;
}


bool checkGpu(render::IRenderDevice& device, const asset::LoadedTextureData& texture,
	const asset::MaterialTextureMips& expected, bool srgb)
{
	using namespace render;
	auto& resources = device.getResourceManager();
	ResourceCache cache;
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Texture Asset Check");
	if (!commands) return false;
	const auto& mips = srgb ? texture.srgb_mips : texture.linear_mips;
	auto gpu = cache.getOrCreateTexture(resources, texture, mips, srgb, *commands);
	if (!gpu) return false;

	// Use the native footprints for all levels, including the sub-block BC tail.
	auto* source = static_cast<D3D12Texture&>(*gpu).getResource();
	const auto desc = source->GetDesc();
	const auto levels = std::bit_width(static_cast<uint32_t>(std::max(texture.width, texture.height)));
	if (desc.Width != uint64_t(texture.width) || desc.Height != uint32_t(texture.height) || desc.MipLevels != levels)
	{
		return false;
	}
	const bool gpu_srgb = desc.Format == DXGI_FORMAT_BC1_UNORM_SRGB || desc.Format == DXGI_FORMAT_BC3_UNORM_SRGB ||
		desc.Format == DXGI_FORMAT_BC7_UNORM_SRGB || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	if (gpu_srgb != srgb) return false;
	Microsoft::WRL::ComPtr<ID3D12Device> native;
	if (FAILED(source->GetDevice(IID_PPV_ARGS(&native)))) return false;
	std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(desc.MipLevels);
	std::vector<UINT> rows(desc.MipLevels);
	std::vector<UINT64> sizes(desc.MipLevels);
	UINT64 bytes = 0;
	native->GetCopyableFootprints(&desc, 0, desc.MipLevels, 0, layouts.data(), rows.data(), sizes.data(), &bytes);
	auto readback = resources.createUniqueBuffer({ bytes, 0, 0, EBufferUsage::kCpuRead });
	if (!readback) return false;
	commands->requireTextureState(*gpu, EResourceState::kCopySrc);
	auto* list = static_cast<D3D12CommandList*>(commands)->getD3D12CommandList();
	for (UINT i = 0; i < desc.MipLevels; ++i)
	{
		D3D12_TEXTURE_COPY_LOCATION from{};
		from.pResource = source;
		from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		from.SubresourceIndex = i;
		D3D12_TEXTURE_COPY_LOCATION to{};
		to.pResource = static_cast<D3D12Buffer&>(*readback).getResource();
		to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		to.PlacedFootprint = layouts[i];
		list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
	}
	if (!device.submitCommandList(*commands)) return false;
	const auto fence = device.executeCommandLists(ECommandListType::kDirect);
	if (!fence.valid() || !device.waitForFence(fence)) return false;
	std::vector<uint8_t> copy(bytes);
	if (!readback->read(copy.data(), copy.size())) return false;
	size_t offset = 0;
	for (UINT i = 0; i < desc.MipLevels; ++i)
	{
		for (UINT row = 0; row < rows[i]; ++row)
		{
			const auto* data = copy.data() + layouts[i].Offset + size_t(row) * layouts[i].Footprint.RowPitch;
			if (sizes[i] > expected.pixels.size() - offset || std::memcmp(data, expected.pixels.data() + offset, sizes[i])) return false;
			offset += sizes[i];
		}
	}
	if (offset != expected.pixels.size()) return false;
	std::printf("D3D12 DXGI=%u, %dx%d, %u mips, %zu GPU bytes matched.\n", unsigned(desc.Format), texture.width, texture.height,
		unsigned(desc.MipLevels), offset);
	return true;
}


// Exercise the real .pak reader and compare GPU footprints with independent loose mip chains.
bool checkPackagedTextures(const fs::path& data, const fs::path& products)
{
	using namespace asset;
	const auto package = Package::open(data / kPackageName);
	if (!package || Package::required(products)) return false;
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>({});
	if (!device) return false;
	size_t textures = 0;
	size_t levels = 0;
	size_t environments = 0;
	for (const auto& [path, entry] : package->entries())
	{
		if (path.extension() != ".btex") continue;
		const auto source = products / path;
		const auto staged = data / kPackageName / path;
		const auto info = inspectTextureAsset(source);
		if (!info)
		{
			// Radiance maps use a separate CPU reader and have no cooked material mip chain.
			const auto id = inspectEnvironmentAsset(source);
			if (!id || id != inspectEnvironmentAsset(staged)) return false;
			const auto loose = loadEnvironmentImage(assetPathText(source));
			const auto packed = loadEnvironmentImage(assetPathText(staged));
			if (loose.pixels.empty() || loose.width != packed.width || loose.height != packed.height || loose.pixels != packed.pixels)
			{
				return false;
			}
			++environments;
			continue;
		}

		const auto loose = readTextureAsset(source, info->id);
		const auto packed = readTextureAsset(staged, info->id);
		const auto actual = inspectTextureAsset(staged);
		if (!loose || !packed || !actual || actual->srgb != info->srgb || actual->width != info->width || actual->height != info->height ||
			actual->compression != info->compression || actual->mip_count != info->mip_count) return false;
		const auto& expected = info->srgb ? loose->srgb_mips : loose->linear_mips;
		if (!checkGpu(*device, *packed, expected, info->srgb))
		{
			std::fprintf(stderr, "D3D12 mismatch for %s\n", assetPathText(path).c_str());
			return false;
		}
		++textures;
		levels += info->mip_count;
	}
	std::printf("Matched %zu packaged textures and %zu mips on D3D12, %zu environments on CPU.\n", textures, levels, environments);
	return textures != 0 && levels != 0;
}


bool checkBuffer(render::IRenderDevice& device, render::EBufferUsage usage, std::span<const std::byte> bytes,
	std::span<const std::byte> original)
{
	using namespace render;
	if (bytes.size() != original.size() || bytes.empty()) return false;
	auto& resources = device.getResourceManager();
	auto gpu = resources.createUniqueBuffer({ bytes.size(), 0, 0, usage });
	auto readback = resources.createUniqueBuffer({ bytes.size(), 0, 0, EBufferUsage::kCpuRead });
	if (!gpu || !readback) return false;
	ICommandList* commands = device.acquireCommandList(ECommandListType::kDirect, "Mesh Asset Check");
	if (!commands) return false;
	if (!commands->uploadBuffer(*gpu, bytes.data(), bytes.size())) return false;
	commands->requireBufferState(*gpu, EResourceState::kCopySrc);
	commands->copyBufferToReadback(*gpu, *readback, bytes.size());
	if (!device.submitCommandList(*commands)) return false;
	const auto fence = device.executeCommandLists(ECommandListType::kDirect);
	std::vector<std::byte> copy(bytes.size());
	return fence.valid() && device.waitForFence(fence) && readback->read(copy.data(), copy.size()) &&
		std::memcmp(copy.data(), original.data(), copy.size()) == 0;
}


bool checkMeshes(const fs::path& source, const fs::path& directory)
{
	using namespace asset;
	using namespace render;
	std::string error;
	const auto meta = readAssetMetadata(source, error);
	if (!meta) return false;
	const auto imported = AssetManager::prepareModel({ meta->guid }, assetPathText(source));
	const auto products = indexModelProducts(imported.model);
	AssetRegistry registry;
	if (!registry.scan(directory, EScanMode::kReadOnly) || products.meshes.empty() ||
		products.meshes.size() != imported.model->primitives.size() || products.meshes.size() != registry.meshProducts().size()) return false;
	AssetManager manager(registry);
	auto device = IRenderDevice::create<ERenderAPI::kD3D12>(IRenderDevice::CreationDesc{});
	if (!device) return false;
	size_t vertices = 0;
	size_t indices = 0;
	for (const auto& [id, original] : products.meshes)
	{
		const auto mesh = manager.loadMesh(id);
		if (!mesh || mesh.data != manager.loadMesh(id).data || mesh->mesh_index != original->mesh_index ||
			mesh->primitive_index != original->primitive_index || mesh->material_index != original->material_index) return false;
		const auto& data = mesh->mesh_data;
		const auto& expected = original->mesh_data;
		if (!checkBuffer(*device, EBufferUsage::kVertex, std::as_bytes(std::span(data.vertices)), std::as_bytes(std::span(expected.vertices))) ||
			!checkBuffer(*device, EBufferUsage::kIndex, std::as_bytes(std::span(data.indices)), std::as_bytes(std::span(expected.indices))))
		{
			return false;
		}
		vertices += data.vertices.size();
		indices += data.indices.size();
	}
	const auto& [id, relative] = *registry.meshProducts().begin();
	const auto path = directory / relative;
	if (readMeshAsset(path, { id.guid })) return false;
	const auto unique = Guid::generate();
	if (!unique) return false;
	const auto scratch = directory / (unique->toString() + ".test");
	fs::copy_file(path, scratch);
	std::fstream file(scratch, std::ios::binary | std::ios::in | std::ios::out);
	file.seekg(-1, std::ios::end);
	const int last = file.get();
	file.seekp(-1, std::ios::end);
	file.put(static_cast<char>(last ^ 1));
	file.close();
	const bool rejected = file.good() && !readMeshAsset(scratch, id);
	fs::remove(scratch);
	if (!rejected) return false;
	std::printf("D3D12 matched %zu meshes, %zu vertices and %zu indices.\n", products.meshes.size(), vertices, indices);
	return true;
}

}  // namespace


int wmain(int argc, wchar_t** argv)
{
	using namespace asset;
	if (argc == 4 && std::wstring_view(argv[1]) == L"--package") return checkPackagedTextures(argv[2], argv[3]) ? 0 : 13;
	if (argc == 4 && std::wstring_view(argv[1]) == L"--mesh") return checkMeshes(argv[2], argv[3]) ? 0 : 12;
	if (argc != 3) return 1;
	const fs::path source(argv[1]);
	const fs::path product(argv[2]);
	std::string error;
	const auto metadata = readAssetMetadata(source, error);
	if (!metadata) return 2;
	const AssetId id{ metadata->guid };
	const auto original = AssetManager::importTexture(source, *metadata);
	const auto info = inspectTextureAsset(product);
	if (!original || !info || info->id != id || info->width != original->width || info->height != original->height) return 3;
	if (readTextureMetadata(product, id).has_value() != info->has_editor_data) return 11;
	const auto& expected = info->srgb ? original->srgb_mips : original->linear_mips;
	if (expected.pixels.empty() || expected.compression != info->compression) return 4;

	AssetRegistry registry;
	if (!registry.scan(product.parent_path(), EScanMode::kReadOnly) || !registry.find(id.guid)) return 5;
	AssetManager manager(registry);
	const auto loaded = manager.loadTexture(id);
	if (!loaded || !loaded->encoded_data.empty() || !loaded->pixel_data.empty()) return 6;
	size_t offset = 0;
	for (uint32_t level = 0; level < info->mip_count; ++level)
	{
		const auto mip = readTextureMip(product, id, level);
		if (!mip || mip->size() > expected.pixels.size() - offset ||
			std::memcmp(mip->data(), expected.pixels.data() + offset, mip->size())) return 7;
		offset += mip->size();
	}
	if (offset != expected.pixels.size() || readTextureMip(product, id, info->mip_count) || readTextureAsset(product, { id.guid, 1 })) return 8;
	auto wrong = id;
	wrong.guid.bytes[0] ^= 1;
	if (readTextureAsset(product, wrong) || !checkCorruption(product, *info)) return 10;
	auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>({});
	if (!device || !checkGpu(*device, *loaded.data, expected, info->srgb)) return 9;
	return 0;
}
