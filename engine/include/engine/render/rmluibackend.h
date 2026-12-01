#pragma once

#include <memory>
#include <string>
#include <string_view>


namespace render {

class IRenderDevice;
class ITexture;

class RmlUiBackend
{
public:
	static std::unique_ptr<RmlUiBackend> create(IRenderDevice& render_device, const std::string& font_path);

	bool loadDocument(const std::string& path);
	void setVisible(bool visible);
	void setText(std::string_view element_id, std::string_view text);
	void draw(ITexture& target);

	~RmlUiBackend();

private:
	class Implementation;
	explicit RmlUiBackend(IRenderDevice& render_device);

private:
	std::unique_ptr<Implementation> implementation_;
};

}  // namespace render
