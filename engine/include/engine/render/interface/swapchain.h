#pragma once

#include "common.h"

#include <array>
#include <memory>


namespace platform {
class IWindow;
struct DisplayRefresh;
}  // namespace platform


namespace render {

class IRenderDevice;
class ITexture;


class ISwapChain : public internal::RenderObject
{
public:
	uint32_t getWidth() const;
	uint32_t getHeight() const;

	// Requires available back buffers.
	ITexture& getCurrentBackBuffer() { return *back_buffers_.at(current_back_buffer_index_); }

	// Requires nonzero dimensions and an idle GPU.
	virtual void resize(uint32_t width, uint32_t height) = 0;
	virtual platform::DisplayRefresh getDisplayRefresh() const = 0;
	// Failure leaves no safe back-buffer index for a subsequent frame.
	[[nodiscard]] virtual bool present() = 0;

	virtual ~ISwapChain();

protected:
	ISwapChain(IRenderDevice& render_device, std::array<std::unique_ptr<ITexture>, kBackBufferCount>&& back_buffers);

protected:
	IRenderDevice& render_device_;
	std::array<std::unique_ptr<ITexture>, kBackBufferCount> back_buffers_;
	uint32_t current_back_buffer_index_ = 0;
};

}  // namespace render
