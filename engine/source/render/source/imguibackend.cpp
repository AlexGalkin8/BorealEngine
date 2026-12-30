#include <engine/render/imguibackend.h>

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/core/utility/assert.h>
#include <engine/platform/input.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <utility>
#include <vector>


namespace render {

static void updateInput(const platform::IInput& input, ImGuiIO& io, platform::PointerScale pointer_scale)
{
	using platform::EKey;
	float x = 0.0f;
	float y = 0.0f;
	const bool focused = input.getMousePosition(x, y);
	io.AddFocusEvent(focused);
	if (focused)
	{
		// Keep the press and release positions when a short drag falls between frames.
		for (platform::LeftMouseButtonEvent event : input.getLeftMouseButtonEvents())
		{
			pointer_scale.apply(event.x, event.y);
			io.AddMousePosEvent(event.x, event.y);
			io.AddMouseButtonEvent(0, event.down);
		}
		pointer_scale.apply(x, y);
	}
	io.AddMousePosEvent(focused ? x : -FLT_MAX, focused ? y : -FLT_MAX);
	io.AddMouseButtonEvent(0, input.isKeyDown(EKey::kMouseLeft));
	io.AddMouseButtonEvent(1, input.isKeyDown(EKey::kMouseRight));
	io.AddMouseButtonEvent(2, input.isKeyDown(EKey::kMouseMiddle));
	io.AddMouseWheelEvent(0.0f, input.getMouseWheel());
	io.AddKeyEvent(ImGuiMod_Ctrl, input.isKeyDown(EKey::kLeftCtrl) || input.isKeyDown(EKey::kRightCtrl));
	io.AddKeyEvent(ImGuiMod_Shift, input.isKeyDown(EKey::kLeftShift) || input.isKeyDown(EKey::kRightShift));
	io.AddKeyEvent(ImGuiMod_Alt, input.isKeyDown(EKey::kLeftAlt) || input.isKeyDown(EKey::kRightAlt));

	struct KeyMapping
	{
		EKey engine_key;
		ImGuiKey imgui_key;
	};
	static constexpr KeyMapping kKeys[] = {
		{ EKey::kTab, ImGuiKey_Tab }, { EKey::kUp, ImGuiKey_UpArrow }, { EKey::kDown, ImGuiKey_DownArrow },
		{ EKey::kLeft, ImGuiKey_LeftArrow }, { EKey::kRight, ImGuiKey_RightArrow },
		{ EKey::kHome, ImGuiKey_Home }, { EKey::kEnd, ImGuiKey_End },
		{ EKey::kPageUp, ImGuiKey_PageUp }, { EKey::kPageDown, ImGuiKey_PageDown },
		{ EKey::kInsert, ImGuiKey_Insert }, { EKey::kDelete, ImGuiKey_Delete },
		{ EKey::kBackspace, ImGuiKey_Backspace }, { EKey::kSpace, ImGuiKey_Space },
		{ EKey::kReturn, ImGuiKey_Enter }, { EKey::kEscape, ImGuiKey_Escape },
	};
	for (const KeyMapping& key : kKeys)
	{
		io.AddKeyEvent(key.imgui_key, input.isKeyDown(key.engine_key));
	}
	const auto add_key_range = [&input, &io](EKey first, EKey last, ImGuiKey first_imgui_key)
	{
		const uint32_t first_key = static_cast<uint32_t>(first);
		const uint32_t last_key = static_cast<uint32_t>(last);
		for (uint32_t key = first_key; key <= last_key; ++key)
		{
			io.AddKeyEvent(static_cast<ImGuiKey>(first_imgui_key + key - first_key),
				input.isKeyDown(static_cast<EKey>(key)));
		}
	};
	add_key_range(EKey::kA, EKey::kZ, ImGuiKey_A);
	add_key_range(EKey::k0, EKey::k9, ImGuiKey_0);
	add_key_range(EKey::kF1, EKey::kF12, ImGuiKey_F1);
	for (char16_t character : input.getTextInput())
	{
		io.AddInputCharacterUTF16(character);
	}
}


ImGuiFontScope::ImGuiFontScope(float scale, ImFont* font)
	: previous_scale_(ImGui::GetCurrentWindowRead()->FontWindowScale)
{
	const float window_scale = previous_scale_ * scale;
	const float inherited_scale = ImGui::GetCurrentWindowRead()->FontWindowScaleParents;
	ImGui::PushFont(ImGuiBackend::getFontForScale(font ? font : ImGui::GetFont(), window_scale * inherited_scale));
	ImGui::SetWindowFontScale(window_scale);
}


ImGuiFontScope::~ImGuiFontScope()
{
	ImGui::SetWindowFontScale(previous_scale_);
	ImGui::PopFont();
}


std::unique_ptr<ImGuiBackend> ImGuiBackend::create(IRenderDevice& render_device, const std::function<void()>& configure)
{
	static_assert(offsetof(ImDrawVert, pos) == 0 && offsetof(ImDrawVert, uv) == 8 &&
		offsetof(ImDrawVert, col) == 16 && sizeof(ImDrawVert) == 20);
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "ui/textured";
	desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA8_Unorm);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.addRenderTarget(ETextureFormat::kRGBA8_Unorm, EBlendMode::kAlpha);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = render_device.getPipelineStateManager().createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create ImGui pipeline state");

	std::unique_ptr<ImGuiBackend> backend(new ImGuiBackend(render_device, *pipeline_state));
	if (!backend->init(configure))
	{
		return nullptr;
	}
	return backend;
}


void ImGuiBackend::newFrame(const platform::IInput& input, uint32_t width, uint32_t height, float delta_time,
	float ui_scale, platform::PointerScale pointer_scale)
{
	ImGui::SetCurrentContext(context_);
	ImGuiIO& io = ImGui::GetIO();
	// A host such as the editor can manage the scale independently.
	if (ui_scale > 0.f) io.FontGlobalScale = ui_scale;
	// ImGui locks the atlas from NewFrame through Render. Apply requests before that lock.
	ImFont* default_font = io.FontDefault ? io.FontDefault : io.Fonts->Fonts.front();
	selectFont(default_font, io.FontGlobalScale);
	buildFontVariants();
	if (!font_atlas_dirty_ || uploadFontAtlas())
	{
		io.FontDefault = selectFont(default_font, io.FontGlobalScale);
	}
	updateInput(input, io, pointer_scale);
	io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
	io.DeltaTime = std::max(delta_time, 0.000001f);
	ImGui::NewFrame();
}


bool ImGuiBackend::wantsMouse() const
{
	return ImGui::GetIO().WantCaptureMouse;
}


bool ImGuiBackend::wantsKeyboard() const
{
	return ImGui::GetIO().WantCaptureKeyboard;
}


void ImGuiBackend::draw(ITexture& target, bool clear_target)
{
	ImGui::Render();
	const ImDrawData& data = *ImGui::GetDrawData();
	if (font_atlas_dirty_ || data.TotalVtxCount == 0 || data.TotalIdxCount == 0 || data.DisplaySize.x <= 0.0f || data.DisplaySize.y <= 0.0f)
	{
		return;
	}

	FrameBuffers& frame = frames_[frame_index_];
	if (frame.fence && !render_device_.waitForDirectQueue(frame.fence))
	{
		return;
	}
	std::vector<ImDrawVert> vertices;
	std::vector<uint32_t> indices;
	vertices.reserve(data.TotalVtxCount);
	indices.reserve(data.TotalIdxCount);
	for (const ImDrawList* list : data.CmdLists)
	{
		vertices.insert(vertices.end(), list->VtxBuffer.begin(), list->VtxBuffer.end());
		indices.insert(indices.end(), list->IdxBuffer.begin(), list->IdxBuffer.end());
	}
	const size_t vertex_size = vertices.size() * sizeof(ImDrawVert);
	const size_t index_size = indices.size() * sizeof(uint32_t);
	if (!ensureBuffer(frame.vertices, vertex_size, false) || !ensureBuffer(frame.indices, index_size, true))
	{
		return;
	}
	frame.vertices->upload(vertices.data(), vertex_size);
	frame.indices->upload(indices.data(), index_size);

	const float width = static_cast<float>(target.getWidth());
	const float height = static_cast<float>(target.getHeight());
	const float scale_x = 2.0f / data.DisplaySize.x;
	const float scale_y = -2.0f / data.DisplaySize.y;
	const float transform[] = { scale_x, scale_y, -1.0f - data.DisplayPos.x * scale_x, 1.0f - data.DisplayPos.y * scale_y };
	ICommandList* command_list = render_device_.acquireCommandList(ECommandListType::kDirect, "ImGuiPass");
	if (!command_list) return;
	ICommandList& commands = *command_list;
	commands.requireTextureState(target, EResourceState::kRenderTarget);
	commands.setRenderTarget(target);
	if (clear_target)
	{
		commands.clearRenderTarget(target, 0.025f, 0.028f, 0.033f, 1.0f);
	}
	const auto set_draw_state = [&]()
	{
		commands.setViewport(0.0f, 0.0f, width, height);
		commands.setPipelineState(pipeline_state_);
		commands.setPrimitiveTopology(EPrimitiveTopology::kTriangle);
		commands.setGraphicsRoot32BitConstants(0, 4, transform);
		commands.setVertexBuffer(*frame.vertices, sizeof(ImDrawVert));
		commands.setIndexBuffer(*frame.indices);
	};
	set_draw_state();

	const ITexture* bound_texture = nullptr;
	uint32_t index_offset = 0;
	int32_t vertex_offset = 0;
	for (const ImDrawList* list : data.CmdLists)
	{
		for (const ImDrawCmd& draw : list->CmdBuffer)
		{
			if (draw.UserCallback)
			{
				if (draw.UserCallback == ImDrawCallback_ResetRenderState)
				{
					set_draw_state();
					bound_texture = nullptr;
				}
				else
				{
					draw.UserCallback(list, &draw);
				}
				continue;
			}

			const ImVec4& clip = draw.ClipRect;
			const float left = std::clamp((clip.x - data.DisplayPos.x) * data.FramebufferScale.x, 0.0f, width);
			const float top = std::clamp((clip.y - data.DisplayPos.y) * data.FramebufferScale.y, 0.0f, height);
			const float right = std::clamp((clip.z - data.DisplayPos.x) * data.FramebufferScale.x, 0.0f, width);
			const float bottom = std::clamp((clip.w - data.DisplayPos.y) * data.FramebufferScale.y, 0.0f, height);
			if (right <= left || bottom <= top)
			{
				continue;
			}

			const ITexture* texture = draw.GetTexID() ? reinterpret_cast<const ITexture*>(draw.GetTexID()) : font_texture_.get();
			if (texture != bound_texture)
			{
				commands.setDescriptorSet(1, { DescriptorResource::textureSRV(texture) });
				bound_texture = texture;
			}
			commands.setScissorRect(static_cast<int32_t>(left), static_cast<int32_t>(top),
				static_cast<int32_t>(right), static_cast<int32_t>(bottom));
			commands.drawIndexed(draw.ElemCount, index_offset + draw.IdxOffset, vertex_offset + static_cast<int32_t>(draw.VtxOffset));
		}
		index_offset += static_cast<uint32_t>(list->IdxBuffer.Size);
		vertex_offset += list->VtxBuffer.Size;
	}

	commands.requireTextureState(target, EResourceState::kPresent);
	if (!render_device_.submitCommandList(commands)) return;
	const QueueFence submitted = render_device_.executeCommandLists(ECommandListType::kDirect);
	if (!submitted.valid())
	{
		// A submitted list without a retirement fence must not leave the slot reusable.
		frame.fence = kInvalidFenceValue;
		return;
	}
	frame.fence = submitted.value;
	frame_index_ = (frame_index_ + 1) % frames_.size();
}


void ImGuiBackend::reserveFontScale(float scale)
{
	auto* backend = static_cast<ImGuiBackend*>(ImGui::GetIO().BackendRendererUserData);
	if (backend)
	{
		backend->reserved_font_scale_ = std::max(backend->reserved_font_scale_, scale);
	}
}


ImFont* ImGuiBackend::getFontForScale(ImFont* font, float scale)
{
	const ImGuiIO& io = ImGui::GetIO();
	auto* backend = static_cast<ImGuiBackend*>(io.BackendRendererUserData);
	return backend ? backend->selectFont(font, scale * io.FontGlobalScale) : font;
}


ImGuiBackend::~ImGuiBackend()
{
	auto& releases = render_device_.getResourceManager().deferredReleases();
	FenceValue last_font_use = 0;
	for (FrameBuffers& frame : frames_)
	{
		releases.retire(std::move(frame.vertices), frame.fence);
		releases.retire(std::move(frame.indices), frame.fence);
		last_font_use = std::max(last_font_use, frame.fence);
	}
	releases.retire(std::move(font_texture_), last_font_use);
	if (context_)
	{
		context_->IO.BackendRendererUserData = nullptr;
		ImGui::DestroyContext(context_);
	}
}


ImGuiBackend::ImGuiBackend(IRenderDevice& render_device, IPipelineState& pipeline_state)
	: render_device_(render_device)
	, pipeline_state_(pipeline_state)
{}


bool ImGuiBackend::init(const std::function<void()>& configure)
{
	IMGUI_CHECKVERSION();
	context_ = ImGui::CreateContext();
	ASSERT_MSG_RETURN(context_ != nullptr, false, "Failed to create ImGui context");
	ImGui::SetCurrentContext(context_);
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.BackendRendererName = "BorealEngine";
	io.BackendRendererUserData = this;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	ImGui::StyleColorsDark();
	if (configure)
	{
		configure();
	}

	ImFontAtlas& atlas = *io.Fonts;
	if (atlas.Fonts.empty())
	{
		atlas.AddFontDefault();
	}

	const size_t last_reserved_index = getFontDensityIndex(reserved_font_scale_ * io.FontGlobalScale);
	for (ImFont* font : atlas.Fonts)
	{
		FontFamily& family = font_families_.emplace_back();
		family.variants.front() = font;
		for (size_t index = 1; index <= last_reserved_index; ++index)
		{
			family.pending.set(index);
		}
	}
	buildFontVariants();
	return uploadFontAtlas();
}


size_t ImGuiBackend::getFontDensityIndex(float scale)
{
	const auto density = std::lower_bound(kFontDensities.begin(), kFontDensities.end(), scale);
	return std::min(static_cast<size_t>(density - kFontDensities.begin()), kFontDensities.size() - 1);
}


ImFont* ImGuiBackend::selectFont(ImFont* font, float scale)
{
	if (!font)
	{
		return nullptr;
	}
	for (FontFamily& family : font_families_)
	{
		if (std::ranges::find(family.variants, font) == family.variants.end())
		{
			continue;
		}
		const size_t density_index = getFontDensityIndex(scale * family.variants.front()->Scale);
		if (!family.variants[density_index])
		{
			family.pending.set(density_index);
		}
		for (size_t index = density_index; index < family.variants.size(); ++index)
		{
			if (ImFont* variant = family.variants[index])
			{
				variant->Scale = family.variants.front()->Scale;
				return variant;
			}
		}
		for (size_t index = density_index; index > 0; --index)
		{
			if (ImFont* variant = family.variants[index - 1])
			{
				variant->Scale = family.variants.front()->Scale;
				return variant;
			}
		}
	}
	return font;
}


void ImGuiBackend::buildFontVariants()
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	for (FontFamily& family : font_families_)
	{
		if (family.pending.none())
		{
			continue;
		}
		std::vector<ImFontConfig> sources;
		for (const ImFontConfig& source : atlas.Sources)
		{
			if (source.DstFont == family.variants.front())
			{
				sources.push_back(source);
			}
		}
		for (size_t index = 1; index < family.variants.size(); ++index)
		{
			if (!family.pending.test(index))
			{
				continue;
			}
			for (ImFontConfig source : sources)
			{
				source.RasterizerDensity *= kFontDensities[index];
				source.DstFont = family.variants[index];
				// Reuse the original source's font bytes. Suppress AddFont's copy, then restore non-owning semantics.
				source.FontDataOwnedByAtlas = true;
				family.variants[index] = atlas.AddFont(&source);
				atlas.Sources.back().FontDataOwnedByAtlas = false;
			}
		}
		family.pending.reset();
		font_atlas_dirty_ = true;
	}
}


bool ImGuiBackend::uploadFontAtlas()
{
	ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
	unsigned char* pixels = nullptr;
	int width = 0;
	int height = 0;
	atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
	if (!pixels)
	{
		return false;
	}
	if (font_texture_)
	{
		for (const FrameBuffers& frame : frames_)
		{
			if (frame.fence && !render_device_.waitForDirectQueue(frame.fence)) return false;
		}
	}
	ITexture::Desc texture_desc = {};
	texture_desc.width = static_cast<uint32_t>(width);
	texture_desc.height = static_cast<uint32_t>(height);
	texture_desc.format = ETextureFormat::kRGBA8_Unorm;
	GpuResourceManager& resources = render_device_.getResourceManager();
	auto replacement = resources.createUniqueTexture(texture_desc, EGpuMemoryGroup::kUI);
	if (!replacement)
	{
		return false;
	}
	if (!replacement->uploadPixels(pixels, texture_desc.width * texture_desc.height * 4))
	{
		return false;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*replacement, "ImGuiFontAtlas");
	font_texture_ = std::move(replacement);
	atlas.SetTexID(reinterpret_cast<ImTextureID>(font_texture_.get()));
	atlas.ClearTexData();
	font_atlas_dirty_ = false;
	return true;
}


bool ImGuiBackend::ensureBuffer(UniqueBuffer& buffer, size_t required_size, bool index_buffer)
{
	if (buffer && buffer->getDesc().size >= required_size)
	{
		return true;
	}
	IBuffer::Desc desc = {};
	desc.size = required_size + required_size / 2;
	desc.usage = (index_buffer ? EBufferUsage::kIndex : EBufferUsage::kVertex) | EBufferUsage::kCpuWrite;
	GpuResourceManager& resources = render_device_.getResourceManager();
	auto replacement = resources.createUniqueBuffer(desc, EGpuMemoryGroup::kUI);
	if (!replacement)
	{
		return false;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*replacement, index_buffer ? "ImGui indices" : "ImGui vertices");
	buffer = std::move(replacement);
	return true;
}

}  // namespace render
