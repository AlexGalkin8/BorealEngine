#include "engineprofiler.hpp"

#include "pipelinestatemanager.hpp"

#include <engine/core/utility/buildinfo.h>
#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/core/utility/profilerinterface.h>
#include <engine/render/interface/commandlist.h>
#include <engine/render/interface/gpuresourcemanager.h>
#include <engine/render/interface/renderdevice.h>
#include <engine/render/interface/texturereadback.h>
#include <engine/render/renderer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>


namespace engine {

namespace {

constexpr uint16_t kPreviewWidth = 320;
constexpr uint16_t kPreviewHeight = 180;
constexpr render::ETextureFormat kPreviewFormat = render::ETextureFormat::kRGBA8_Unorm;
constexpr size_t kPreviewRowPitch = kPreviewWidth * 4;
constexpr int32_t kDefaultFrameImageFps = 10;

constexpr uint32_t kDisableSsr = 0;
constexpr uint32_t kEnableSsr = 1;
constexpr uint32_t kDisableFrameImages = 2;
constexpr uint32_t kEnableFrameImages = 3;
constexpr uint32_t kAllocatorMemoryPlots = 4;
constexpr uint32_t kFrameImageFps = 5;
constexpr uint32_t kNoSsrRequest = UINT32_MAX;
std::atomic<uint32_t> profiler_ssr_request{kNoSsrRequest};
std::atomic<bool> frame_images_enabled{true};
std::atomic<bool> allocator_memory_plots_enabled{true};
std::atomic<int32_t> frame_image_fps{kDefaultFrameImageFps};

}  // namespace


class EngineProfiler::FramePreview final
{
public:
	static std::unique_ptr<FramePreview> create(render::IRenderDevice& render_device);

	void update(core::IProfiler& profiler, render::ITexture& back_buffer, bool enabled, std::chrono::milliseconds interval);

private:
	struct Readback
	{
		std::unique_ptr<render::ITextureReadback> buffer;
		render::FenceValue fence = 0;
		uint64_t capture_id = 0;
		uint64_t frame_number = 0;
	};

	FramePreview(render::IRenderDevice& render_device, render::IPipelineState& pipeline_state, render::UniqueTexture preview);

	void collectImages(core::IProfiler& profiler);
	bool submitImage(render::ITexture& back_buffer, Readback& readback, uint64_t capture_id);

private:
	render::IRenderDevice& render_device_;
	render::IPipelineState& pipeline_state_;
	render::UniqueTexture preview_;
	std::array<Readback, 2> readbacks_;
	std::vector<std::byte> packed_pixels_;
	size_t next_readback_ = 0;
	// Tracy image offsets count emitted FrameMarks only. Skipped engine iterations have no mark.
	uint64_t frame_mark_count_ = 0;
	uint64_t capture_id_ = 0;
	std::chrono::steady_clock::time_point next_image_time_;
};


std::unique_ptr<EngineProfiler::FramePreview> EngineProfiler::FramePreview::create(render::IRenderDevice& render_device)
{
	using namespace render;
	GraphicsPipelineDesc pipeline_desc = {};
	pipeline_desc.shader_state.shader_name = "debug/frame_preview";
	pipeline_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	pipeline_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 4);
	pipeline_desc.output_merger_state.addRenderTarget(kPreviewFormat);
	pipeline_desc.output_merger_state.depth_stencil.depth_enable = false;
	pipeline_desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineStateManager& pipeline_state_manager = render_device.getPipelineStateManager();
	IPipelineState* pipeline_state = pipeline_state_manager.createPipelineState(pipeline_desc);
	if (!pipeline_state)
	{
		return nullptr;
	}

	ITexture::Desc texture_desc = {};
	texture_desc.width = kPreviewWidth;
	texture_desc.height = kPreviewHeight;
	texture_desc.format = kPreviewFormat;
	texture_desc.render_target = true;
	auto preview = render_device.getResourceManager().createUniqueTexture(texture_desc, render::EGpuMemoryGroup::kUI);
	if (!preview)
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*preview, "FramePreview");
	std::unique_ptr<FramePreview> result(new FramePreview(render_device, *pipeline_state, std::move(preview)));
	for (Readback& readback : result->readbacks_)
	{
		readback.buffer = render_device.createTextureReadback(*result->preview_);
		if (!readback.buffer)
		{
			return nullptr;
		}
	}
	return result;
}


void EngineProfiler::FramePreview::update(core::IProfiler& profiler, render::ITexture& back_buffer, bool enabled,
	std::chrono::milliseconds interval)
{
	const uint64_t capture_id = enabled ? profiler.getCaptureId() : 0;
	const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
	if (capture_id != capture_id_)
	{
		capture_id_ = capture_id;
		next_image_time_ = now + interval;
		for (Readback& readback : readbacks_)
		{
			readback.capture_id = 0;
		}
	}
	collectImages(profiler);
	++frame_mark_count_;
	Readback& readback = readbacks_[next_readback_];
	if (capture_id == 0 || now < next_image_time_ || readback.fence != 0)
	{
		return;
	}

	if (!submitImage(back_buffer, readback, capture_id)) return;
	next_readback_ = (next_readback_ + 1) % readbacks_.size();
	next_image_time_ = now + interval;
}


EngineProfiler::FramePreview::FramePreview(render::IRenderDevice& render_device, render::IPipelineState& pipeline_state, render::UniqueTexture preview)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
	, preview_(std::move(preview))
{}


void EngineProfiler::FramePreview::collectImages(core::IProfiler& profiler)
{
	// Readbacks can complete together after the ring wraps. Publish them in submission order.
	for (size_t index = 0; index < readbacks_.size(); ++index)
	{
		Readback& readback = readbacks_[(next_readback_ + index) % readbacks_.size()];
		if (readback.fence == 0)
		{
			continue;
		}
		if (!render_device_.isDirectQueueComplete(readback.fence))
		{
			break;
		}
		readback.fence = 0;
		const uint64_t offset = frame_mark_count_ - readback.frame_number;
		if (readback.capture_id == 0 || offset > UINT8_MAX)
		{
			continue;
		}

		const render::ITextureReadback::Mapping mapping = readback.buffer->map();
		if (!mapping.data)
		{
			continue;
		}
		const std::byte* pixels = mapping.data;
		if (mapping.row_pitch != kPreviewRowPitch)
		{
			packed_pixels_.resize(kPreviewRowPitch * kPreviewHeight);
			for (size_t row = 0; row < kPreviewHeight; ++row)
			{
				std::memcpy(packed_pixels_.data() + row * kPreviewRowPitch, mapping.data + row * mapping.row_pitch, kPreviewRowPitch);
			}
			pixels = packed_pixels_.data();
		}
		profiler.recordFrameImage(readback.capture_id, pixels, kPreviewWidth, kPreviewHeight, static_cast<uint8_t>(offset));
		readback.buffer->unmap();
	}
}


bool EngineProfiler::FramePreview::submitImage(render::ITexture& back_buffer, Readback& readback, uint64_t capture_id)
{
	using namespace render;
	PROFILE_CPU("Frame preview");
	const uint32_t source_width = back_buffer.getWidth();
	const uint32_t source_height = back_buffer.getHeight();
	const uint32_t width = std::clamp(kPreviewHeight * source_width / source_height, 1u, static_cast<uint32_t>(kPreviewWidth));
	const uint32_t height = std::clamp(kPreviewWidth * source_height / source_width, 1u, static_cast<uint32_t>(kPreviewHeight));
	const uint32_t x = (kPreviewWidth - width) / 2;
	const uint32_t y = (kPreviewHeight - height) / 2;
	const float viewport[] = { static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height) };

	ICommandList* command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "Frame preview");
	if (!command_list) return false;
	ICommandList& commands = *command_list;
	commands.requireTextureState(back_buffer, EResourceState::kShaderResource);
	commands.requireTextureState(*preview_, EResourceState::kRenderTarget);
	commands.setRenderTarget(*preview_);
	commands.setPipelineState(pipeline_state_);
	commands.clearRenderTarget(*preview_, 0.0f, 0.0f, 0.0f, 0.0f);
	commands.setViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
	commands.setScissorRect(static_cast<int32_t>(x), static_cast<int32_t>(y), static_cast<int32_t>(x + width), static_cast<int32_t>(y + height));
	commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&back_buffer) });
	commands.setGraphicsRoot32BitConstants(1, 4, viewport);
	commands.draw(3, 0);
	commands.requireTextureState(back_buffer, EResourceState::kPresent);
	commands.requireTextureState(*preview_, EResourceState::kCopySrc);
	render_device_.copyTextureToReadback(commands, *preview_, *readback.buffer);
	commands.requireTextureState(*preview_, EResourceState::kShaderResource);
	if (!render_device_.submitCommandList(commands)) return false;
	const QueueFence submitted = render_device_.executeCommandLists(ECommandListType::kDirect);
	if (!submitted.valid())
	{
		readback.fence = kInvalidFenceValue;
		return false;
	}
	readback.fence = submitted.value;
	readback.capture_id = capture_id;
	readback.frame_number = frame_mark_count_;
	return true;
}

std::unique_ptr<EngineProfiler> EngineProfiler::create(render::IRenderDevice& render_device)
{
	core::IProfiler* profiler = core::IProfiler::get();
	return profiler ? std::unique_ptr<EngineProfiler>(new EngineProfiler(*profiler, render_device)) : nullptr;
}


void EngineProfiler::prepareRun()
{
	profiler_ssr_request.store(kNoSsrRequest, std::memory_order_relaxed);
	frame_images_enabled.store(true, std::memory_order_relaxed);
	static std::once_flag registered;
	std::call_once(registered, [this]()
	{
		profiler_.recordApplicationInfo(core::getBuildInfo().description);
		profiler_.registerParameters({
			{ kDisableSsr, "Disable SSR" }, { kEnableSsr, "Enable SSR" },
			{ kDisableFrameImages, "Disable Frame Images" }, { kEnableFrameImages, "Enable Frame Images" },
			{ kAllocatorMemoryPlots, "D3D12MA Memory Plots", core::EProfileParameterType::kBool, 1 },
			{ kFrameImageFps, "Frame Image FPS (1-10)", core::EProfileParameterType::kInt, kDefaultFrameImageFps, 1, 10 }
		}, [](uint32_t id, int32_t value)
		{
			switch (id)
			{
			case kDisableSsr:
			case kEnableSsr:
				profiler_ssr_request.store(id, std::memory_order_relaxed);
				break;
			case kDisableFrameImages:
			case kEnableFrameImages:
				frame_images_enabled.store(id == kEnableFrameImages, std::memory_order_relaxed);
				break;
			case kAllocatorMemoryPlots:
				allocator_memory_plots_enabled.store(value != 0, std::memory_order_relaxed);
				break;
			case kFrameImageFps:
				frame_image_fps.store(value, std::memory_order_relaxed);
				break;
			}
		});
	});
}


void EngineProfiler::applyRenderParameters(render::IRenderer& renderer) const
{
	const uint32_t request = profiler_ssr_request.exchange(kNoSsrRequest, std::memory_order_relaxed);
	if (request == kNoSsrRequest)
	{
		return;
	}

	render::RenderPassSettings passes = renderer.getRenderSettings().passes;
	passes.indirect_specular.ssr = request == kEnableSsr;
	renderer.setPassSettings(passes);
	profiler_.recordMessage(passes.indirect_specular.ssr ? "SSR enabled" : "SSR disabled");
}


void EngineProfiler::captureFrame(render::ITexture& back_buffer)
{
	if (frame_preview_unavailable_)
	{
		return;
	}
	const bool enabled = frame_images_enabled.load(std::memory_order_relaxed);
	if (!frame_preview_ && enabled && profiler_.getCaptureId() != 0)
	{
		frame_preview_ = FramePreview::create(render_device_);
		if (!frame_preview_)
		{
			frame_preview_unavailable_ = true;
			LOG_WARNING("Profiler", "Frame preview failed to initialize.");
		}
	}
	if (frame_preview_)
	{
		const int32_t fps = frame_image_fps.load(std::memory_order_relaxed);
		const std::chrono::milliseconds interval{ (1000 + fps - 1) / fps };
		frame_preview_->update(profiler_, back_buffer, enabled, interval);
	}
}

void EngineProfiler::collectMemoryStatistics() const
{
	if (allocator_memory_plots_enabled.load(std::memory_order_relaxed))
	{
		render_device_.collectMemoryStatistics();
	}
}


EngineProfiler::~EngineProfiler() = default;


EngineProfiler::EngineProfiler(core::IProfiler& profiler, render::IRenderDevice& render_device)
	: profiler_(profiler)
	, render_device_(render_device)
{}

}  // namespace engine
