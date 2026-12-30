#pragma once

#include <engine/platform/input.h>
#include <engine/render/interface/gpuresourcemanager.h>

#include <array>
#include <bitset>
#include <functional>
#include <memory>
#include <vector>


struct ImFont;
struct ImGuiContext;


namespace render {

class IRenderDevice;
class ICommandList;
class IPipelineState;


// Scale fonts in the current ImGui window for the lifetime of the scope.
class ImGuiFontScope final : public utility::NonCopyable
{
public:
	explicit ImGuiFontScope(float scale, ImFont* font = nullptr);
	~ImGuiFontScope();

private:
	float previous_scale_;
};


class ImGuiBackend final : public utility::NonCopyable
{
public:
	static std::unique_ptr<ImGuiBackend> create(IRenderDevice& render_device, const std::function<void()>& configure = {});

	void newFrame(const platform::IInput& input, uint32_t width, uint32_t height, float delta_time,
		float ui_scale = 0.f, platform::PointerScale pointer_scale = {});
	bool wantsMouse() const;
	bool wantsKeyboard() const;
	void draw(ITexture& target, bool clear_target = false);

	// Call during configuration to prebuild font densities up to the given scale.
	static void reserveFontScale(float scale);
	// Select a variant for the given scale relative to the global UI font scale.
	static ImFont* getFontForScale(ImFont* font, float scale = 1.0f);

	~ImGuiBackend();

private:
	static constexpr std::array kFontDensities = { 1.0f, 1.5f, 2.0f, 2.5f };

	struct FontFamily
	{
		std::array<ImFont*, kFontDensities.size()> variants{};
		std::bitset<kFontDensities.size()> pending;
	};

	struct FrameBuffers
	{
		UniqueBuffer vertices;
		UniqueBuffer indices;
		FenceValue fence = 0;
	};

	ImGuiBackend(IRenderDevice& render_device, IPipelineState& pipeline_state);

	bool init(const std::function<void()>& configure);
	static size_t getFontDensityIndex(float scale);
	ImFont* selectFont(ImFont* font, float scale);
	void buildFontVariants();
	bool uploadFontAtlas();
	bool ensureBuffer(UniqueBuffer& buffer, size_t required_size, bool index_buffer);

private:
	IRenderDevice& render_device_;
	IPipelineState& pipeline_state_;
	ImGuiContext* context_ = nullptr;
	UniqueTexture font_texture_;
	std::vector<FontFamily> font_families_;
	float reserved_font_scale_ = 1.0f;
	bool font_atlas_dirty_ = true;
	std::array<FrameBuffers, kBackBufferCount> frames_ = {};
	size_t frame_index_ = 0;
};

}  // namespace render
