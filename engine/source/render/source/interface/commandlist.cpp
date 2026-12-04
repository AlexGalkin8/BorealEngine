#include "interface/commandlist.h"
#include "interface/texture.h"

#ifdef BOREAL_PROFILING
#include "debug/gpucommandlistprofiler.hpp"
#endif


namespace render {

void ICommandList::setFullscreenViewport(const ITexture& target)
{
	const uint32_t width = target.getWidth();
	const uint32_t height = target.getHeight();
	setViewport(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
	setScissorRect(0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height));
	setPrimitiveTopology(EPrimitiveTopology::kTriangle);
}


ICommandList::~ICommandList()
{

}


ICommandList::ICommandList(IRenderDevice& render_device, ECommandListType type)
	: render_device_(render_device)
	, is_recording_(false)
	, type_(type)
{
}

}  // namespace render
