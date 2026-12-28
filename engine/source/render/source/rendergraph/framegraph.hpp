#pragma once

#include "rendergraph.hpp"
#include "frameresources.hpp"

#include <array>


namespace render {

class MeshDecalBindings;

// The frame owns its logical attachments. Only the presentation target is external.
struct FrameGraph
{
	FrameGraph(FrameResources& resources, ITexture& target, uint32_t width, uint32_t height);

	GraphTextureHandle colorAttachment(const char* name, ETextureFormat format, ITexture*& texture, EGpuMemoryGroup group)
	{
		const auto& desc = graph.getTexture(hdr)->desc;
		return graph.createAttachment(name, { desc.width, desc.height, 1, 1, format, true }, texture, group);
	}

	// Lighting selects the destination at record time if reflection compositing fails.
	void modifySceneColor(RenderGraphBuilder& builder) const
	{
		builder.read(scene_color);
		builder.write(scene_color);
		builder.read(hdr);
		builder.write(hdr);
		if (reflection_color)
		{
			builder.read(*reflection_color);
			builder.write(*reflection_color);
		}
	}

	void readLightingOutputs(RenderGraphBuilder& builder) const
	{
		if (ambient_occlusion) builder.read(*ambient_occlusion);
		if (shadow_atlas) builder.read(*shadow_atlas);
		if (shadow_visibility) builder.read(*shadow_visibility);
		for (const auto& input : indirect_outputs)
			if (input) builder.read(*input);
	}

	void readReflections(RenderGraphBuilder& builder) const
	{
		if (reflection_hits) builder.read(*reflection_hits);
		if (reflection_color) builder.read(*reflection_color);
	}

	void readDraws(RenderGraphBuilder& builder) const
	{
		builder.read(draws);
		// Keep the frustum set live too. A failed Hi-Z dispatch falls back to it.
		for (auto buffer : draw_buffers) builder.read(buffer);
	}

	void readGeometry(RenderGraphBuilder& builder) const
	{
		builder.read(depth);
		for (auto color : colors) builder.read(color);
	}

	RenderGraph graph;
	const MeshDecalBindings* mesh_decals = nullptr;
	GraphTextureHandle depth;
	std::array<GraphTextureHandle, 7> colors;
	GraphTextureHandle hdr;
	GraphTextureHandle output;
	std::optional<GraphTextureHandle> ambient_occlusion;
	std::array<std::optional<GraphTextureHandle>, 4> indirect_outputs;
	std::optional<GraphTextureHandle> reflection_ibl;
	std::optional<GraphTextureHandle> reflection_response;
	std::optional<GraphTextureHandle> ssgi_source;
	std::optional<GraphTextureHandle> fxaa_input;
	std::optional<GraphTextureHandle> reflection_hits;
	std::optional<GraphTextureHandle> reflection_color;
	std::optional<GraphTextureHandle> occlusion_pyramid;
	std::optional<GraphTextureHandle> screen_pyramid;
	const ITexture* occlusion_depth = nullptr;
	const ITexture* screen_depth = nullptr;
	std::optional<GraphTextureHandle> shadow_atlas;
	std::optional<GraphTextureHandle> shadow_visibility;
	std::optional<GraphBufferHandle> shadow_coverage;
	std::vector<GraphTextureHandle> point_shadows;
	// Selected by the lighting pass after any reflection fallback.
	const ITexture* postprocess_color = nullptr;
	std::optional<GraphBufferHandle> point_order;
	std::optional<GraphBufferHandle> point_masks;
	std::vector<GraphBufferHandle> draw_buffers;
	GraphValueHandle lights = graph.createValue("Light list");
	GraphValueHandle draws = graph.createValue("Visible draws");
	GraphValueHandle scene_color = graph.createValue("Resolved lighting");
};

}  // namespace render
