#pragma once

#include <engine/render/debug/gpuframecapturer.h>


namespace render {

std::unique_ptr<IGpuFrameCapturer> createRenderDocCapturer(const FrameCaptureSettings& settings);
std::unique_ptr<IGpuFrameCapturer> createPixCapturer(const FrameCaptureSettings& settings);

}  // namespace render
