#pragma once

#include <memory>


namespace core {
class IProfiler;
}  // namespace core

namespace render {
class IRenderDevice;
class IRenderer;
class ITexture;
}  // namespace render


namespace engine {

class EngineProfiler final
{
public:
	static std::unique_ptr<EngineProfiler> create(render::IRenderDevice& render_device);

	void prepareRun();
	void applyRenderParameters(render::IRenderer& renderer) const;
	// The back buffer is in Present state and the frame marker has not been recorded yet.
	void captureFrame(render::ITexture& back_buffer);
	void collectMemoryStatistics() const;

	~EngineProfiler();

private:
	class FramePreview;

	EngineProfiler(core::IProfiler& profiler, render::IRenderDevice& render_device);

private:
	core::IProfiler& profiler_;
	render::IRenderDevice& render_device_;
	std::unique_ptr<FramePreview> frame_preview_;
	bool frame_preview_unavailable_ = false;
};

}  // namespace engine
