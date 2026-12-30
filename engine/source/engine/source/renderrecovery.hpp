#pragma once

#include <engine/platform/input.h>
#include <engine/render/interface/common.h>

#include <chrono>
#include <cstdint>
#include <utility>


namespace engine {

enum class ESceneUpload { kReady, kPending, kFailed };


inline ESceneUpload pollSceneUpload(auto& device, render::FenceValue fence)
{
	if (fence == render::kInvalidFenceValue || device.hasSubmissionFailure()) return ESceneUpload::kFailed;
	if (!fence || device.isDirectQueueComplete(fence)) return ESceneUpload::kReady;
	return ESceneUpload::kPending;
}


enum class EOutputState { kReady, kResized, kUnavailable };


inline platform::PointerScale windowPointerScale(const auto& window, const auto& output)
{
	return platform::PointerScale::between(window.getWidth(), window.getHeight(), output.getWidth(), output.getHeight());
}


// The editor positions the displayed image in back buffer pixels. Its texture can have a separate fallback size.
inline void outputToViewportPosition(const auto& host, const auto* texture, float& x, float& y)
{
	float origin_x = 0.0f;
	float origin_y = 0.0f;
	host.getGameViewportOrigin(origin_x, origin_y);
	x -= origin_x;
	y -= origin_y;
	if (texture)
	{
		const auto size = host.getGameViewportSize();
		platform::PointerScale::between(size.width, size.height, texture->getWidth(), texture->getHeight()).apply(x, y);
	}
}


// WM_SIZE is consumed once. Keep the latest request across allocation failures.
class WindowResize
{
public:
	using Clock = std::chrono::steady_clock;

	void request(uint32_t width, uint32_t height)
	{
		if (!width || !height) return;
		width_ = width;
		height_ = height;
		retry_at_ = {};
	}

	EOutputState update(Clock::time_point now, bool editor, auto& device, auto& output, auto& renderer)
	{
		const auto& settings = renderer.getRenderSettings();
		const auto usable = [&]
		{
			return output.getWidth() && output.getHeight() && (editor ||
				(output.getWidth() == settings.render_width && output.getHeight() == settings.render_height));
		};
		const auto matches = [&] { return output.getWidth() == width_ && output.getHeight() == height_; };
		if (width_ && now >= retry_at_)
		{
			if (matches() && usable())
			{
				width_ = 0;
				return EOutputState::kReady;
			}
			const bool retry = retry_at_ != Clock::time_point{};
			if (device.waitGpuIdle())
			{
				if (!matches()) output.resize(width_, height_);
				if (matches() && !usable() && !editor)
				{
					renderer.resize(width_, height_);
					if (usable())
					{
						width_ = 0;
						return EOutputState::kResized;
					}
					// The renderer retained its previous targets. Restore a matching back buffer.
					output.resize(settings.render_width, settings.render_height);
				}
			}

			// Give a working fallback one retry. Without a usable output keep pumping
			// window events and retry at a limited rate until a buffer can be acquired.
			if (usable() && (matches() || retry))
			{
				width_ = 0;
			}
			else
			{
				retry_at_ = now + std::chrono::milliseconds(500);
			}
		}
		return usable() ? EOutputState::kReady : EOutputState::kUnavailable;
	}

private:
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	Clock::time_point retry_at_{};
};


// The editor requests its visible size every frame, even when the previous texture is still usable.
class ViewportResize
{
public:
	using Clock = std::chrono::steady_clock;

	bool begin(Clock::time_point now, uint32_t width, uint32_t height, const auto* current)
	{
		if (!width || !height || (current && current->getWidth() == width && current->getHeight() == height))
		{
			reset();
			return false;
		}
		if (width_ == width && height_ == height && now < retry_at_) return false;
		width_ = width;
		height_ = height;
		return true;
	}

	void retryLater(Clock::time_point now) { retry_at_ = now + std::chrono::milliseconds(500); }
	bool firstTextureFailure() { return !std::exchange(reported_, true); }
	void reset() { *this = {}; }

private:
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	Clock::time_point retry_at_{};
	bool reported_ = false;
};

}  // namespace engine
