#include <engine/render/ui/rmluibackend.h>

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "../../../../third_party/tinygltf/source/stb_image.h"

#include <engine/core/utility/assert.h>
#include <engine/core/utility/log.h>

#include <RmlUi/Core.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>


namespace render {

class RmlUiBackend::Implementation final : public Rml::RenderInterface, public Rml::EventListener
{
public:
	Implementation(IRenderDevice& device, IPipelineState& pipeline_state)
		: device(device)
		, pipeline_state(pipeline_state)
	{}

	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override;
	void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture) override;
	void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override;
	Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override;
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override;
	void ReleaseTexture(Rml::TextureHandle texture) override;
	void EnableScissorRegion(bool enable) override;
	void SetScissorRegion(Rml::Rectanglei region) override;

	void ProcessEvent(Rml::Event& event) override;
	void collectResources();

	struct Geometry
	{
		UniqueBuffer vertices;
		UniqueBuffer indices;
		uint32_t index_count;
	};

	static UniqueTexture createTexture(IRenderDevice& device, Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions);

	IRenderDevice& device;
	IPipelineState& pipeline_state;
	Rml::Context* context = nullptr;
	Rml::ElementDocument* document = nullptr;
	UniqueTexture white_texture;
	ICommandList* commands = nullptr;
	const ITexture* bound_texture = nullptr;
	Rml::Vector2i size = {};
	Rml::Rectanglei scissor = {};
	bool scissor_enabled = false;
	std::string clicked_element;
	bool pointer_down = false;
	bool visible = false;
	bool initialized = false;
	FenceValue last_fence = 0;
	std::vector<UniqueBuffer> released_buffers;
	std::vector<UniqueTexture> released_textures;
};


Rml::CompiledGeometryHandle RmlUiBackend::Implementation::CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices)
{
	static_assert(offsetof(Rml::Vertex, position) == 0 && offsetof(Rml::Vertex, colour) == 8 &&
		offsetof(Rml::Vertex, tex_coord) == 12 && sizeof(Rml::Vertex) == 20 && sizeof(int) == sizeof(uint32_t));
	if (vertices.empty() || indices.empty() || indices.size() > std::numeric_limits<uint32_t>::max())
	{
		return 0;
	}

	GpuResourceManager& resources = device.getResourceManager();
	IBuffer::Desc desc = {};
	desc.size = vertices.size() * sizeof(Rml::Vertex);
	desc.usage = EBufferUsage::kVertex | EBufferUsage::kCpuWrite;
	auto vertex_buffer = resources.createUniqueBuffer(desc, EGpuMemoryGroup::kUI);
	if (!vertex_buffer)
	{
		return 0;
	}

	desc.size = indices.size() * sizeof(int);
	desc.usage = EBufferUsage::kIndex | EBufferUsage::kCpuWrite;
	auto index_buffer = resources.createUniqueBuffer(desc, EGpuMemoryGroup::kUI);
	if (!index_buffer)
	{
		return 0;
	}

	SET_RENDER_OBJECT_DEBUG_NAME(*vertex_buffer, "RmlUi vertices");
	SET_RENDER_OBJECT_DEBUG_NAME(*index_buffer, "RmlUi indices");
	vertex_buffer->upload(vertices.data(), vertices.size() * sizeof(Rml::Vertex));
	index_buffer->upload(indices.data(), desc.size);
	auto* geometry = new Geometry{ std::move(vertex_buffer), std::move(index_buffer), static_cast<uint32_t>(indices.size()) };
	return reinterpret_cast<Rml::CompiledGeometryHandle>(geometry);
}


void RmlUiBackend::Implementation::RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f translation, Rml::TextureHandle texture)
{
	ASSERT_MSG_RETURN_VOID(commands && handle, "RmlUi geometry requires an active draw");
	const Geometry& geometry = *reinterpret_cast<const Geometry*>(handle);
	const int left = scissor_enabled ? std::clamp(scissor.Left(), 0, size.x) : 0;
	const int top = scissor_enabled ? std::clamp(scissor.Top(), 0, size.y) : 0;
	const int right = scissor_enabled ? std::clamp(scissor.Right(), 0, size.x) : size.x;
	const int bottom = scissor_enabled ? std::clamp(scissor.Bottom(), 0, size.y) : size.y;
	if (right <= left || bottom <= top)
	{
		return;
	}

	const float scale_x = 2.0f / static_cast<float>(size.x);
	const float scale_y = -2.0f / static_cast<float>(size.y);
	const float transform[] = { scale_x, scale_y, -1.0f + translation.x * scale_x, 1.0f + translation.y * scale_y };
	commands->setGraphicsRoot32BitConstants(0, 4, transform);
	const ITexture* source = texture ? reinterpret_cast<const UniqueTexture*>(texture)->get() : white_texture.get();
	if (source != bound_texture)
	{
		commands->setDescriptorSet(1, { DescriptorResource::textureSRV(source) });
		bound_texture = source;
	}
	commands->setScissorRect(left, top, right, bottom);
	commands->setVertexBuffer(*geometry.vertices, sizeof(Rml::Vertex));
	commands->setIndexBuffer(*geometry.indices);
	commands->drawIndexed(geometry.index_count, 0, 0);
}


void RmlUiBackend::Implementation::ReleaseGeometry(Rml::CompiledGeometryHandle handle)
{
	const std::unique_ptr<Geometry> geometry(reinterpret_cast<Geometry*>(handle));
	released_buffers.push_back(std::move(geometry->vertices));
	released_buffers.push_back(std::move(geometry->indices));
}


Rml::TextureHandle RmlUiBackend::Implementation::LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source)
{
	const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
		stbi_load(source.c_str(), &dimensions.x, &dimensions.y, nullptr, STBI_rgb_alpha), stbi_image_free);
	if (!pixels)
	{
		LOG_WARNING("UI", "Could not load UI texture '{}'.", source);
		return 0;
	}
	const size_t size = static_cast<size_t>(dimensions.x) * dimensions.y * 4;
	for (size_t offset = 0; offset < size; offset += 4)
	{
		const uint32_t alpha = pixels.get()[offset + 3];
		for (size_t channel = 0; channel < 3; ++channel)
		{
			pixels.get()[offset + channel] = static_cast<uint8_t>((pixels.get()[offset + channel] * alpha + 127) / 255);
		}
	}
	return GenerateTexture({ pixels.get(), size }, dimensions);
}


Rml::TextureHandle RmlUiBackend::Implementation::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions)
{
	auto texture = createTexture(device, source, dimensions);
	return texture ? reinterpret_cast<Rml::TextureHandle>(new UniqueTexture(std::move(texture))) : 0;
}


UniqueTexture RmlUiBackend::Implementation::createTexture(IRenderDevice& device, Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions)
{
	if (dimensions.x <= 0 || dimensions.y <= 0 || source.size() > std::numeric_limits<uint32_t>::max() ||
		source.size() != static_cast<size_t>(dimensions.x) * dimensions.y * 4)
	{
		return {};
	}

	ITexture::Desc desc = {};
	desc.width = static_cast<uint32_t>(dimensions.x);
	desc.height = static_cast<uint32_t>(dimensions.y);
	desc.format = ETextureFormat::kRGBA8_Unorm;
	auto texture = device.getResourceManager().createUniqueTexture(desc, EGpuMemoryGroup::kUI);
	if (texture)
	{
		SET_RENDER_OBJECT_DEBUG_NAME(*texture, "RmlUi texture");
		if (!texture->uploadPixels(source.data(), static_cast<uint32_t>(source.size()))) return {};
	}
	return texture;
}


void RmlUiBackend::Implementation::ReleaseTexture(Rml::TextureHandle texture)
{
	std::unique_ptr<UniqueTexture> owner(reinterpret_cast<UniqueTexture*>(texture));
	if (owner)
	{
		released_textures.push_back(std::move(*owner));
	}
}


void RmlUiBackend::Implementation::EnableScissorRegion(bool enable)
{
	scissor_enabled = enable;
}


void RmlUiBackend::Implementation::SetScissorRegion(Rml::Rectanglei region)
{
	scissor = region;
}


void RmlUiBackend::Implementation::ProcessEvent(Rml::Event& event)
{
	for (const Rml::Element* element = event.GetTargetElement(); element && element != document; element = element->GetParentNode())
	{
		if (!element->GetId().empty())
		{
			clicked_element = element->GetId();
			return;
		}
	}
}


void RmlUiBackend::Implementation::collectResources()
{
	// RmlUi can release handles during Render, before the draw has a submission fence.
	auto& releases = device.getResourceManager().deferredReleases();
	for (auto& buffer : released_buffers)
	{
		releases.retire(std::move(buffer), last_fence);
	}
	for (auto& texture : released_textures)
	{
		releases.retire(std::move(texture), last_fence);
	}
	released_buffers.clear();
	released_textures.clear();
}


std::unique_ptr<RmlUiBackend> RmlUiBackend::create(IRenderDevice& render_device, const std::string& font_path)
{
	ASSERT_MSG_RETURN_NULL(!Rml::GetRenderInterface(), "RmlUi already has a render interface");
	GraphicsPipelineDesc desc = {};
	desc.shader_state.shader_name = "ui/textured";
	desc.input_layout_state.addAttribute(ESemanticType::kPosition, ETextureFormat::kRG32_Float);
	desc.input_layout_state.addAttribute(ESemanticType::kColor, ETextureFormat::kRGBA8_Unorm);
	desc.input_layout_state.addAttribute(ESemanticType::kTexCoord, ETextureFormat::kRG32_Float);
	desc.resource_layout_state[0] = RootParameter::makeConstants32Bits(0, 4);
	desc.resource_layout_state[1] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 1 } });
	desc.output_merger_state.addRenderTarget(ETextureFormat::kRGBA8_Unorm, EBlendMode::kPremultiplied);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	IPipelineState* pipeline_state = render_device.getPipelineStateManager().createPipelineState(desc);
	ASSERT_MSG_RETURN_NULL(pipeline_state, "Failed to create RmlUi pipeline state");

	std::unique_ptr<RmlUiBackend> backend(new RmlUiBackend(render_device, *pipeline_state));
	Implementation& impl = *backend->implementation_;
	Rml::SetRenderInterface(&impl);
	impl.initialized = Rml::Initialise();
	if (!impl.initialized || !Rml::LoadFontFace(font_path))
	{
		LOG_ERROR("UI", "Could not initialize RmlUi with font '{}'.", font_path);
		return nullptr;
	}

	impl.context = Rml::CreateContext("game", { 1, 1 });
	ASSERT_MSG_RETURN_NULL(impl.context, "Failed to create game UI context");
	static constexpr Rml::byte kWhitePixel[] = { 255, 255, 255, 255 };
	impl.white_texture = Implementation::createTexture(impl.device, { kWhitePixel, sizeof(kWhitePixel) }, { 1, 1 });
	ASSERT_MSG_RETURN_NULL(impl.white_texture, "Failed to create default UI texture");
	return backend;
}


bool RmlUiBackend::loadDocument(const std::string& path)
{
	Implementation& impl = *implementation_;
	Rml::ElementDocument* document = impl.context->LoadDocument(path);
	if (!document)
	{
		LOG_ERROR("UI", "Could not load UI document '{}'.", path);
		return false;
	}
	if (impl.document)
	{
		impl.document->Close();
	}
	impl.document = document;
	impl.document->AddEventListener(Rml::EventId::Click, &impl);
	impl.visible = false;
	return true;
}


void RmlUiBackend::setVisible(bool visible)
{
	Implementation& impl = *implementation_;
	if (impl.document && impl.visible != visible)
	{
		impl.visible = visible;
		if (visible)
		{
			impl.document->Show();
		}
		else
		{
			impl.document->Hide();
		}
	}
}


void RmlUiBackend::setText(std::string_view element_id, std::string_view text)
{
	Implementation& impl = *implementation_;
	if (impl.document)
	{
		Rml::Element* element = impl.document->GetElementById(std::string(element_id));
		ASSERT_MSG_RETURN_VOID(element, "UI document is missing the requested element");
		element->SetInnerRML(Rml::StringUtilities::EncodeRml(std::string(text)));
	}
}


void RmlUiBackend::setElementVisible(std::string_view element_id, bool visible)
{
	Implementation& impl = *implementation_;
	Rml::Element* element = impl.document ? impl.document->GetElementById(std::string(element_id)) : nullptr;
	ASSERT_MSG_RETURN_VOID(element, "UI document is missing the requested element");
	element->SetProperty("display", visible ? "block" : "none");
}


void RmlUiBackend::setMenuButtons(std::string_view element_id, std::span<const std::string> labels, size_t selected, std::string_view active)
{
	Implementation& impl = *implementation_;
	Rml::Element* element = impl.document ? impl.document->GetElementById(std::string(element_id)) : nullptr;
	ASSERT_MSG_RETURN_VOID(element, "UI document is missing the menu container");
	std::string markup;
	for (size_t index = 0; index < labels.size(); ++index)
	{
		markup += "<button class=\"level-option";
		if (index == selected)
		{
			markup += " selected";
		}
		markup += "\" id=\"" + std::string(element_id) + "-" + std::to_string(index) + "\">";
		markup += Rml::StringUtilities::EncodeRml(labels[index]);
		if (labels[index] == active)
		{
			markup += " <span class=\"current-level\">Current</span>";
		}
		markup += "</button>";
	}
	element->SetInnerRML(markup);
}


std::string RmlUiBackend::processPointer(int x, int y, bool down, float wheel)
{
	Implementation& impl = *implementation_;
	impl.clicked_element.clear();
	impl.context->ProcessMouseMove(x, y, 0);
	if (impl.pointer_down != down)
	{
		impl.pointer_down = down;
		if (down)
		{
			impl.context->ProcessMouseButtonDown(0, 0);
		}
		else
		{
			impl.context->ProcessMouseButtonUp(0, 0);
		}
	}
	if (wheel != 0.0f)
	{
		impl.context->ProcessMouseWheel(-wheel, 0);
	}
	return std::move(impl.clicked_element);
}


void RmlUiBackend::draw(ITexture& target, EResourceState target_state)
{
	Implementation& impl = *implementation_;
	impl.collectResources();
	if (!impl.document)
	{
		return;
	}

	const Rml::Vector2i size(static_cast<int>(target.getWidth()), static_cast<int>(target.getHeight()));
	if (impl.size != size)
	{
		impl.size = size;
		impl.context->SetDimensions(size);
		impl.context->SetDensityIndependentPixelRatio(std::max(1.0f, static_cast<float>(size.y) / 1080.0f));
	}
	impl.context->Update();
	if (!impl.visible)
	{
		return;
	}

	ICommandList* commands = impl.device.acquireCommandList(ECommandListType::kDirect, "RmlUiPass");
	if (!commands) return;
	commands->requireTextureState(target, EResourceState::kRenderTarget);
	commands->setRenderTarget(target);
	commands->setViewport(0.0f, 0.0f, static_cast<float>(size.x), static_cast<float>(size.y));
	commands->setPipelineState(impl.pipeline_state);
	commands->setPrimitiveTopology(EPrimitiveTopology::kTriangle);
	impl.commands = commands;
	impl.bound_texture = nullptr;
	impl.scissor_enabled = false;
	impl.context->Render();
	impl.commands = nullptr;
	commands->requireTextureState(target, target_state);
	if (!impl.device.submitCommandList(*commands)) return;
	const QueueFence submitted = impl.device.executeCommandLists(ECommandListType::kDirect);
	impl.last_fence = submitted.valid() ? submitted.value : kInvalidFenceValue;
}


RmlUiBackend::~RmlUiBackend()
{
	Implementation& impl = *implementation_;
	if (impl.initialized)
	{
		Rml::Shutdown();
	}
	Rml::SetRenderInterface(nullptr);
	impl.collectResources();
	impl.device.getResourceManager().deferredReleases().retire(std::move(impl.white_texture), impl.last_fence);
}


RmlUiBackend::RmlUiBackend(IRenderDevice& render_device, IPipelineState& pipeline_state)
	: implementation_(std::make_unique<Implementation>(render_device, pipeline_state))
{}


}  // namespace render
