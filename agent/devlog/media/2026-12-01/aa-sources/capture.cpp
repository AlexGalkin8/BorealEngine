#include <engine/core/utility/profiler.h>
#include <bit>
#include <thread>
#include <engine/platform/window.h>
#include <engine/render/interface/swapchain.h>
#include <engine/render/renderer.h>
#include <engine/scene/camera.h>
#include <engine/scene/scene.h>
#include <engine/scene/sceneloader.h>

#include "d3d12commandlist.hpp"
#include "d3d12common.hpp"
#include "d3d12renderdevice.hpp"
#include "d3d12texture.hpp"

#include <bit>
#include <thread>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>
#include <unordered_map>
#include <engine/core/asset/gltfloader.h>
#include <engine/math/matrix.h>
#include <engine/render/interface/buffer.h>

#define private public
#include "deferredrenderer.hpp"
#include "passes/postprocesspass.hpp"
#include "passes/taapass.hpp"
#undef private
#include "passes/ambientocclusionpass.hpp"

static bool containsGeometry(render::D3D12RenderDevice& device, render::ITexture& target)
{
	ID3D12Resource2* native_texture = static_cast<render::D3D12Texture&>(target).getResource();
	ID3D12Device9* native_device = device.getD3D12Device();
	const D3D12_RESOURCE_DESC source_desc = native_texture->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
	UINT64 readback_size = 0;
	native_device->GetCopyableFootprints(&source_desc, 0, 1, 0, &footprint, nullptr, nullptr, &readback_size);

	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	heap.CreationNodeMask = 1;
	heap.VisibleNodeMask = 1;
	D3D12_RESOURCE_DESC buffer_desc = {};
	buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer_desc.Width = readback_size;
	buffer_desc.Height = 1;
	buffer_desc.DepthOrArraySize = 1;
	buffer_desc.MipLevels = 1;
	buffer_desc.SampleDesc.Count = 1;
	buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Microsoft::WRL::ComPtr<ID3D12Resource> readback;
	if (FAILED(native_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;

	D3D12_TEXTURE_COPY_LOCATION source = {};
	source.pResource = native_texture;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = readback.Get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint = footprint;
	render::ICommandList& commands = device.acquireCommandList(render::ECommandListType::kDirect, "GBufferPreviewReadback");
	commands.transitionTexture(target, render::EResourceState::kPresent, render::EResourceState::kCopySrc);
	static_cast<render::D3D12CommandList&>(commands).getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
	commands.transitionTexture(target, render::EResourceState::kCopySrc, render::EResourceState::kPresent);
	device.submitCommandList(commands);
	device.executeCommandLists(render::ECommandListType::kDirect);
	device.waitGpuIdle();

	void* data = nullptr;
	const D3D12_RANGE read_range = { 0, static_cast<SIZE_T>(readback_size) };
	if (FAILED(readback->Map(0, &read_range, &data))) return false;
	const uint8_t* pixels = static_cast<const uint8_t*>(data) + footprint.Offset;
	uint32_t color_pixels = 0;
	for (uint32_t y = 0; y < target.getHeight(); ++y)
	{
		const uint8_t* row = pixels + y * footprint.Footprint.RowPitch;
		for (uint32_t x = 0; x < target.getWidth(); ++x)
		{
			const uint8_t* pixel = row + 4 * x;
			if (pixel[0] > 32 || pixel[1] > 32 || pixel[2] > 32) ++color_pixels;
		}
	}
	const D3D12_RANGE no_writes = { 0, 0 };
	readback->Unmap(0, &no_writes);
	std::printf("%ux%u: %u visible color pixels\n", target.getWidth(), target.getHeight(), color_pixels);
	return color_pixels > target.getWidth() * target.getHeight() / 100;
}

static bool readTarget(render::D3D12RenderDevice& device, render::ITexture& target, render::EResourceState state, size_t pixel_size, std::vector<uint64_t>& output)
{
	ID3D12Resource2* native_texture = static_cast<render::D3D12Texture&>(target).getResource();
	ID3D12Device9* native_device = device.getD3D12Device();
	const D3D12_RESOURCE_DESC source_desc = native_texture->GetDesc();
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
	UINT64 readback_size = 0;
	native_device->GetCopyableFootprints(&source_desc, 0, 1, 0, &footprint, nullptr, nullptr, &readback_size);

	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	heap.CreationNodeMask = 1;
	heap.VisibleNodeMask = 1;
	D3D12_RESOURCE_DESC buffer_desc = {};
	buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer_desc.Width = readback_size;
	buffer_desc.Height = 1;
	buffer_desc.DepthOrArraySize = 1;
	buffer_desc.MipLevels = 1;
	buffer_desc.SampleDesc.Count = 1;
	buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Microsoft::WRL::ComPtr<ID3D12Resource> readback;
	if (FAILED(native_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
		D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;

	D3D12_TEXTURE_COPY_LOCATION source = {};
	source.pResource = native_texture;
	source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	D3D12_TEXTURE_COPY_LOCATION destination = {};
	destination.pResource = readback.Get();
	destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	destination.PlacedFootprint = footprint;
	render::ICommandList& commands = device.acquireCommandList(render::ECommandListType::kDirect, "GBufferPreviewReadback");
	commands.transitionTexture(target, state, render::EResourceState::kCopySrc);
	static_cast<render::D3D12CommandList&>(commands).getD3D12CommandList()->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
	commands.transitionTexture(target, render::EResourceState::kCopySrc, state);
	device.submitCommandList(commands);
	device.executeCommandLists(render::ECommandListType::kDirect);
	device.waitGpuIdle();

	void* data = nullptr;
	const D3D12_RANGE read_range = { 0, static_cast<SIZE_T>(readback_size) };
	if (FAILED(readback->Map(0, &read_range, &data))) return false;
	const uint8_t* pixels = static_cast<const uint8_t*>(data) + footprint.Offset;
	output.resize(static_cast<size_t>(target.getWidth()) * target.getHeight());
	for (uint32_t y = 0; y < target.getHeight(); ++y)
	{
		const uint8_t* row = pixels + y * footprint.Footprint.RowPitch;
		for (uint32_t x = 0; x < target.getWidth(); ++x)
        {
            std::memcpy(&output[y * target.getWidth() + x], row + x * pixel_size, pixel_size);
        }
	}
	const D3D12_RANGE no_writes = { 0, 0 };
	readback->Unmap(0, &no_writes);
	return true;
}

static bool hasValidationErrors(ID3D12InfoQueue& queue)
{
	bool has_errors = false;
	for (UINT64 i = 0; i < queue.GetNumStoredMessagesAllowedByRetrievalFilter(); ++i)
	{
		SIZE_T size = 0;
		if (FAILED(queue.GetMessage(i, nullptr, &size))) return true;
		std::vector<uint8_t> storage(size);
		D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
		if (FAILED(queue.GetMessage(i, message, &size))) return true;
		if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR || message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION)
		{
			std::fprintf(stderr, "%s\n", message->pDescription);
			has_errors = true;
		}
	}
	return has_errors;
}



int main()
{
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"AA media capture", WS_OVERLAPPEDWINDOW,
        0, 0, 1280, 720, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return 1;
    platform::IWindow::Desc desc = {};
    desc.width = 1280; desc.height = 720;
    platform::IWindow window(desc, hwnd);
    auto device_owner = render::IRenderDevice::create<render::ERenderAPI::kD3D12>({ false });
    if (!device_owner) return 2;
    auto& device = static_cast<render::D3D12RenderDevice&>(*device_owner);
    auto swap_chain = device.createSwapChain(window);
    if (!swap_chain) return 3;
    auto scene = scene::SceneLoader::loadFromFile("motion_vectors", "data");
    if (!scene) return 4;
    auto& camera = scene->getCamera();
    camera.setLookAt({2.4f, 1.7f, -4.0f}, {0.0f, 0.6f, -0.8f}, {0.0f, 1.0f, 0.0f});
    auto& target = swap_chain->getCurrentBackBuffer();
    std::printf("Native output: %u x %u\n", target.getWidth(), target.getHeight());
    for (int mode=0; mode<2; ++mode)
    {
        render::RenderSettings settings = {target.getWidth(), target.getHeight()};
        settings.passes.taa = mode != 0;
        settings.passes.fxaa = false;
        settings.passes.auto_exposure = false;
        settings.passes.ambient_occlusion = false;
        settings.passes.directional_shadows = false;
        settings.passes.screen_space_reflections = false;
        auto renderer = render::IRenderer::create<render::EShadingTechnique::kDeferred>(device, settings);
        if (!renderer) return 5;
        for (int frame=0; frame<40; ++frame) renderer->render(*scene, camera, target);
        std::vector<uint64_t> pixels;
        if (!readTarget(device, target, render::EResourceState::kPresent, 4, pixels)) return 6;
        const char* name = mode ? "C:/Projects/BorealEngine/engine/build/checks/media-aa-on.rgba" : "C:/Projects/BorealEngine/engine/build/checks/media-aa-off.rgba";
        FILE* file=nullptr;
        if (fopen_s(&file,name,"wb") != 0) return 7;
        for (uint64_t pixel:pixels) { uint32_t rgba=static_cast<uint32_t>(pixel); std::fwrite(&rgba,4,1,file); }
        std::fclose(file);
        device.waitGpuIdle();
        renderer.reset();
        std::printf("Saved %s after 40 fixed-camera frames\n",mode ? "TAA" : "AA off");
    }
    return 0;
}
