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





int main(int argc,char**argv)
{
    if(argc<2)return 1;const char* mode=argv[1];
    HWND hwnd=CreateWindowExW(0,L"STATIC",L"Assimp import media capture",WS_OVERLAPPEDWINDOW,
        0,0,1920,1080,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);if(!hwnd)return 2;
    platform::IWindow::Desc desc={};desc.width=1920;desc.height=1080;
    platform::IWindow window(desc,hwnd);
    auto owner=render::IRenderDevice::create<render::ERenderAPI::kD3D12>({false});if(!owner)return 3;
    auto& device=static_cast<render::D3D12RenderDevice&>(*owner);
    auto swap=device.createSwapChain(window);if(!swap)return 4;
    auto scene=scene::SceneLoader::loadFromFile(mode,"C:/Projects/BorealEngine/engine/build/checks/media-import-data");if(!scene)return 5;
    const char* path=std::strcmp(mode,"obj")==0?"C:/Projects/BorealEngine/engine/build/checks/media-import-data/models/torus.obj":
        (std::strcmp(mode,"fbx")==0?"C:/Projects/BorealEngine/engine/third_party/assimp/source/test/models/FBX/phong_cube.fbx":
        "C:/Projects/BorealEngine/samples/BorealSample1/data/scenes/test_pbr_material/models/gltf-test-pbr-material/source/gltfTest_PBRMaterial.glb");
    auto model=asset::loadModel(path);if(model.primitives.empty())return 6;
    math::Vector3 lo(1e20f,1e20f,1e20f),hi(-1e20f,-1e20f,-1e20f);
    auto expand=[&](const asset::LoadedPrimitiveData& primitive,const math::Matrix4x4& matrix){
        for(const auto& v:primitive.mesh_data.vertices){
            auto p=matrix*math::Vector4(v.position[0],v.position[1],v.position[2],1.f);
            lo.x=std::min(lo.x,p.x);lo.y=std::min(lo.y,p.y);lo.z=std::min(lo.z,p.z);
            hi.x=std::max(hi.x,p.x);hi.y=std::max(hi.y,p.y);hi.z=std::max(hi.z,p.z);
        }
    };
    if(model.mesh_instances.empty())for(const auto& p:model.primitives)expand(p,math::Matrix4x4::identity());
    else for(const auto& instance:model.mesh_instances)for(const auto& p:model.primitives)if(instance.mesh_index==p.mesh_index)expand(p,instance.transform);
    auto center=(lo+hi)*.5f;float radius=(hi-lo).length()*.5f;if(!(radius>0&&radius<1e6f))return 7;
    auto direction=math::Vector3(.9f,.75f,-1.5f).normalize();
    if(std::strcmp(mode,"glb")==0)direction=math::Vector3(0,.8f,-1.5f).normalize();
    scene->getCamera().setLookAt(center+direction*(radius*3.0f),center,{0,1,0});
    scene->getCamera().setPerspective(40.f*3.1415926535f/180.f,1920.f/1080.f,std::max(radius*.001f,.0001f),radius*100.f);
    render::RenderSettings settings={1920,1080};settings.passes.taa=false;settings.passes.fxaa=true;
    settings.passes.auto_exposure=false;settings.passes.screen_space_reflections=false;settings.passes.directional_shadows=false;
    auto renderer=render::IRenderer::create<render::EShadingTechnique::kDeferred>(device,settings);if(!renderer)return 8;
    auto& target=swap->getCurrentBackBuffer();if(target.getWidth()!=1920||target.getHeight()!=1080)return 9;
    for(int i=0;i<16;++i)renderer->render(*scene,scene->getCamera(),target);
    std::vector<uint64_t> pixels;if(!readTarget(device,target,render::EResourceState::kPresent,4,pixels))return 10;
    char filename[256];std::snprintf(filename,sizeof(filename),"C:/Projects/BorealEngine/engine/build/checks/media-import-%s.rgba",mode);
    FILE* file=nullptr;if(fopen_s(&file,filename,"wb")!=0)return 11;
    for(auto v:pixels){uint32_t rgba=static_cast<uint32_t>(v);std::fwrite(&rgba,4,1,file);}std::fclose(file);
    size_t triangles=0,vertices=0;for(const auto& p:model.primitives){triangles+=p.mesh_data.indices.size()/3;vertices+=p.mesh_data.vertices.size();}
    std::printf("%s: primitives=%zu instances=%zu materials=%zu textures=%zu vertices=%zu triangles=%zu\n",mode,model.primitives.size(),model.mesh_instances.size(),model.materials.size(),model.textures.size(),vertices,triangles);
    std::snprintf(filename,sizeof(filename),"C:/Projects/BorealEngine/engine/build/checks/media-import-%s.json",mode);
    if(fopen_s(&file,filename,"wb")!=0)return 12;
    std::fprintf(file,"{\"format\":\"%s\",\"primitives\":%zu,\"instances\":%zu,\"materials\":%zu,\"textures\":%zu,\"vertices\":%zu,\"triangles\":%zu,\"bounds_min\":[%f,%f,%f],\"bounds_max\":[%f,%f,%f]}",mode,model.primitives.size(),model.mesh_instances.size(),model.materials.size(),model.textures.size(),vertices,triangles,lo.x,lo.y,lo.z,hi.x,hi.y,hi.z);std::fclose(file);
    device.waitGpuIdle();return 0;
}
