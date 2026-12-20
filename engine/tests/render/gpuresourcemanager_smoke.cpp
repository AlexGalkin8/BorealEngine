#include "../../source/render/source/frameresources.hpp"
#include "../../source/render/source/frametargetresize.hpp"

#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {

using Payload = std::array<uint32_t, 4>;


bool checkFrameResources(render::GpuResourceManager& manager)
{
	using namespace render;

	FrameResources frame(manager);
	FrameTargetResize initial(manager);
	frame.stageResize(64, 48, initial);
	if (!frame.applyResize(initial))
	{
		return false;
	}

	ITexture* white = &frame.white();
	ITexture* black = &frame.black();
	ITexture* cube = &frame.blackCube();
	ITexture* depth = &frame.depth();
	ITexture* color = &frame.getGBuffer().base_color;
	ITexture* lighting = &frame.lighting();
#ifndef BOREAL_DEPLOY
	ITexture* picking = frame.getOrCreatePickingTarget();
	if (!picking || picking->getWidth() != 64 || picking->getHeight() != 48)
	{
		return false;
	}
#endif
	// Abandon a staged resize as if a later pass could not allocate its targets.
	{
		FrameTargetResize abandoned(manager);
		frame.stageResize(96, 64, abandoned);
	}
	if (&frame.depth() != depth || &frame.getGBuffer().base_color != color || &frame.lighting() != lighting)
	{
		return false;
	}

	FrameTargetResize replacement(manager);
	frame.stageResize(128, 72, replacement);
	if (!frame.applyResize(replacement))
	{
		return false;
	}
	const auto gbuffer = frame.getGBuffer();
	for (ITexture* texture : { &gbuffer.depth, &gbuffer.base_color, &gbuffer.normal, &gbuffer.material, &gbuffer.motion,
		&gbuffer.geometric_normal, &gbuffer.emissive, &gbuffer.specular, &frame.lighting() })
	{
		if (texture->getWidth() != 128 || texture->getHeight() != 72)
		{
			return false;
		}
	}
#ifndef BOREAL_DEPLOY
	picking = frame.getOrCreatePickingTarget();
	if (!picking || picking->getWidth() != 128 || picking->getHeight() != 72 || picking != frame.getOrCreatePickingTarget())
	{
		return false;
	}
#endif
	return &frame.white() == white && &frame.black() == black && &frame.blackCube() == cube && cube->getDesc().cube;
}


bool checkUploadAllocator(render::IRenderDevice& device, render::IBuffer& destination)
{
	using namespace render;

	GpuResourceManager& resources = device.getResourceManager();
	std::array<IBuffer*, 2> readbacks{};
	for (IBuffer*& buffer : readbacks)
	{
		buffer = resources.createBuffer({ sizeof(Payload), 0, 0, EBufferUsage::kCpuRead });
		if (!buffer)
		{
			return false;
		}
	}

	std::array<const IBuffer*, 2> upload_pages{};
	const auto record_upload = [&](size_t index)
	{
		ICommandList& commands = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator smoke");
		const UploadAllocation first = commands.allocateUpload(sizeof(Payload));
		const UploadAllocation second = commands.allocateUpload(sizeof(Payload), 256);
		const UploadAllocation large = commands.allocateUpload(512 * 1024);
		if (first.isValid() && second.isValid() && large.isValid() && first.offset == 0 && first.buffer == second.buffer &&
			second.offset == 256 && large.buffer != first.buffer && !commands.allocateUpload(0).isValid())
		{
			const Payload values{ static_cast<uint32_t>(index), 29, 31, 37 };
			std::memcpy(second.data, values.data(), sizeof(values));
			commands.copyBufferToReadback(*second.buffer, *readbacks[index], sizeof(values), second.offset);
			upload_pages[index] = first.buffer;
		}
		device.submitCommandList(commands);
	};

	std::thread other_thread(record_upload, size_t{ 1 });
	record_upload(0);
	other_thread.join();
	const FenceValue fence = device.executeCommandLists(ECommandListType::kDirect);
	if (fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(fence);
	for (size_t i = 0; i < upload_pages.size(); ++i)
	{
		Payload actual{};
		if (!upload_pages[i] || !readbacks[i]->read(actual.data(), sizeof(actual)) || actual != Payload{ static_cast<uint32_t>(i), 29, 31, 37 })
		{
			return false;
		}
	}
	if (upload_pages[0] == upload_pages[1])
	{
		return false;
	}

	ICommandList& reused = device.acquireCommandList(ECommandListType::kDirect, "Upload allocator reuse");
	const UploadAllocation recycled = reused.allocateUpload(sizeof(Payload));
	const Payload expected{ 41, 43, 47, 53 };
	const bool reused_page = recycled.isValid() && recycled.offset == 0 &&
		(recycled.buffer == upload_pages[0] || recycled.buffer == upload_pages[1]);
	const bool uploaded = reused_page && reused.uploadBuffer(destination, expected.data(), sizeof(expected));
	if (uploaded)
	{
		reused.transitionBuffer(destination, EResourceState::kShaderResource, EResourceState::kCopySrc);
		reused.copyBufferToReadback(destination, *readbacks[0], sizeof(expected));
	}
	device.submitCommandList(reused);
	const FenceValue reuse_fence = device.executeCommandLists(ECommandListType::kDirect);
	if (!uploaded || reuse_fence == 0)
	{
		return false;
	}
	device.waitForDirectQueue(reuse_fence);
	Payload actual{};
	return readbacks[0]->read(actual.data(), sizeof(actual)) && actual == expected;
}

}  // namespace


int main()
{
	for (int iteration = 0; iteration < 3; ++iteration)
	{
		render::IRenderDevice::CreationDesc settings{};
		auto device = render::IRenderDevice::create<render::ERenderAPI::kD3D12>(settings);
		if (!device) return 1;
		auto& manager = device->getResourceManager();

		const render::IBuffer::Desc buffer_desc{ sizeof(Payload), 0, sizeof(uint32_t), render::EBufferUsage::kStructured };
		auto* first_buffer = manager.createBuffer(buffer_desc);
		render::ITexture::Desc texture_desc{};
		texture_desc.width = 1;
		texture_desc.height = 1;
		texture_desc.format = render::ETextureFormat::kRGBA8_Unorm;
		auto* first_texture = manager.createTexture(texture_desc);
		if (!first_buffer || !first_texture) return 2;
		const unsigned char pixel[] = {32, 64, 128, 255};
		first_texture->uploadPixels(pixel, sizeof(pixel));

		for (int i = 0; i < 80; ++i)
		{
			if (!manager.createBuffer(buffer_desc)) return 3;
		}
		for (int i = 0; i < 20; ++i)
		{
			if (!manager.createTexture(texture_desc)) return 4;
		}

		// Borrowed pointers must still refer to the original heap objects.
		if (first_buffer->getDesc().size != sizeof(Payload) || first_texture->getDesc().width != 1) return 5;
		if (!checkUploadAllocator(*device, *first_buffer)) return 6;
		if (!checkFrameResources(manager)) return 7;
		device.reset();
		std::printf("PASS: resource lifetime and upload allocator checks; device teardown %d\n", iteration + 1);
	}
}
