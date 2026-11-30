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






#include <engine/platform/input.h>
#include <engine/render/imguibackend.h>
#include <imgui.h>
#include <imgui_internal.h>
#define private public
#include "debugmenu.h"
#undef private
int main(){
 HWND hwnd=CreateWindowExW(0,L"STATIC",L"Tool media",WS_OVERLAPPEDWINDOW,0,0,1920,1080,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
 platform::IWindow::Desc desc={};desc.width=1920;desc.height=1080;platform::IWindow window(desc,hwnd);
 auto owner=render::IRenderDevice::create<render::ERenderAPI::kD3D12>({false});if(!owner)return 1;
 auto& device=static_cast<render::D3D12RenderDevice&>(*owner);auto swap=device.createSwapChain(window);
 auto scene=scene::SceneLoader::loadFromFile("glb","C:/Projects/BorealEngine/engine/build/checks/media-import-data");if(!scene)return 2;
 scene->getCamera().setLookAt({0,.5f,-.9f},{0,0,-.12f},{0,1,0});scene->getCamera().setPerspective(.7f,1920.f/1080.f,.001f,100.f);
 render::RenderSettings settings={1920,1080};settings.passes.taa=false;settings.passes.auto_exposure=false;settings.passes.screen_space_reflections=false;settings.passes.directional_shadows=false;
 auto renderer=render::IRenderer::create<render::EShadingTechnique::kDeferred>(device,settings);
 auto ui=render::ImGuiBackend::create(device);if(!ui)return 3;
 auto input=platform::IInput::create("data","input",hwnd);if(!input)return 4;
 const std::string active="test_pbr_material";engine::DebugMenu menu(device,{active},active);menu.visible_=true;menu.show_rendering_stats_=true;menu.selected_pass_=3;
 auto& target=swap->getCurrentBackBuffer();
 ImGui::GetIO().IniFilename=nullptr;ImGui::GetIO().FontGlobalScale=1.5f;
 for(int i=0;i<40;++i){
 auto begin=std::chrono::steady_clock::now();
 {core::CpuProfileScope profile("Render frame");renderer->render(*scene,scene->getCamera(),target);}
 ui->newFrame(*input,1920,1080,1.f/60);
 ImGui::SetWindowPos("Rendering statistics",{20,70});ImGui::SetWindowSize("Rendering statistics",{720,950});
 ImGui::SetWindowPos("SSAO",{1320,70});ImGui::SetWindowSize("SSAO",{570,620});
 for(auto* w:ImGui::GetCurrentContext()->Windows)for(auto& kv:w->StateStorage.Data)kv.val_i=1;
 menu.draw(*scene,*renderer);ui->draw(target);device.waitGpuIdle();
 menu.recordFrameTime(std::chrono::duration<float>(std::chrono::steady_clock::now()-begin).count());
 }
 std::vector<uint64_t> pixels;if(!readTarget(device,target,render::EResourceState::kPresent,4,pixels))return 5;
 FILE* f=nullptr;fopen_s(&f,"C:/Projects/BorealEngine/engine/build/checks/media-tooling.rgba","wb");for(auto v:pixels){uint32_t c=uint32_t(v);fwrite(&c,4,1,f);}fclose(f);return 0;
}

