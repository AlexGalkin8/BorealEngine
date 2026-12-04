#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>


namespace render {

class IRenderDevice;
class IPipelineState;
class ITexture;
enum class EResourceState;

class RmlUiBackend
{
public:
	static std::unique_ptr<RmlUiBackend> create(IRenderDevice& render_device, const std::string& font_path);

	bool loadDocument(const std::string& path);
	void setVisible(bool visible);
	void setText(std::string_view element_id, std::string_view text);
	void setElementVisible(std::string_view element_id, bool visible);
	void setMenuButtons(std::string_view element_id, std::span<const std::string> labels, size_t selected, std::string_view active);
	std::string processPointer(int x, int y, bool down, float wheel);
	void draw(ITexture& target, EResourceState target_state);

	~RmlUiBackend();

private:
	class Implementation;
	RmlUiBackend(IRenderDevice& render_device, IPipelineState& pipeline_state);

private:
	std::unique_ptr<Implementation> implementation_;
};

}  // namespace render
