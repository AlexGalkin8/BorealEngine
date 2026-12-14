#include "gpuframecapturebackends.hpp"

#include <engine/core/utility/assert.h>


namespace render {

std::unique_ptr<IGpuFrameCapturer> IGpuFrameCapturer::create(const FrameCaptureSettings& settings)
{
	switch (settings.tool)
	{
	case ECaptureTool::kRenderDoc: return createRenderDocCapturer(settings);
	case ECaptureTool::kPix:       return createPixCapturer(settings);
	case ECaptureTool::kNone:      return nullptr;
	}
	return nullptr;
}


void IGpuFrameCapturer::requestFrameCapture()
{
	ASSERT_MSG_RETURN_VOID(frame_capture_state_ != EFrameCaptureState::kCapturing, "A GPU frame capture is already active");
	frame_capture_state_ = EFrameCaptureState::kRequested;
}


bool IGpuFrameCapturer::beginFrameCapture()
{
	if (frame_capture_state_ != EFrameCaptureState::kRequested)
	{
		return false;
	}
	const bool started = startCapture();
	frame_capture_state_ = started ? EFrameCaptureState::kCapturing : EFrameCaptureState::kIdle;
	return started;
}


void IGpuFrameCapturer::endFrameCapture()
{
	if (frame_capture_state_ == EFrameCaptureState::kCapturing)
	{
		finishCapture();
		frame_capture_state_ = EFrameCaptureState::kIdle;
	}
}

}  // namespace render
