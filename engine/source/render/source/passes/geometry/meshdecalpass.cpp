#include "meshdecalpass.hpp"

#include "deferredrenderformats.hpp"
#include "framecontext.hpp"
#include "interface/commandlist.h"
#include "pipelinestatemanager.hpp"
#include "rendergraph/framegraph.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <unordered_map>
#include <utility>


namespace render {

namespace {

constexpr uint32_t kGridBuffers = 3;
constexpr uint32_t kGridConstants = sizeof(MeshDecalGridConstants) / sizeof(uint32_t);


IPipelineState* createPipeline(IPipelineStateManager& pipelines)
{
	GraphicsPipelineDesc desc{};
	desc.shader_state.shader_name = "geometry/mesh_decals";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, 3 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(MeshDecalConstants) / sizeof(uint32_t));
	MeshDecalBindings::addLayout(desc.resource_layout_state, 2);
	desc.output_merger_state.addRenderTarget(kGBufferBaseColorFormat, EBlendMode::kAlphaRgb);
	desc.output_merger_state.depth_stencil.depth_enable = false;
	desc.output_merger_state.depth_stencil.depth_write = false;
	return pipelines.createPipelineState(desc);
}


template<class T>
UniqueBuffer allocateGridBuffer(GpuResourceManager& resources, const std::vector<T>& values, const char* name)
{
	const IBuffer::Desc desc{ values.size() * sizeof(T), 0, sizeof(T), EBufferUsage::kStructured };
	auto buffer = resources.createUniqueBuffer(desc, EGpuMemoryGroup::kGeometry);
	if (buffer) SET_RENDER_OBJECT_DEBUG_NAME(*buffer, name);
	return buffer;
}

}  // namespace


void MeshDecalBindings::addLayout(ResourceLayoutState& layout, uint32_t slot)
{
	// Space 4 holds the three grid SRVs followed by the scene's unbounded texture array.
	layout[slot] = RootParameter::makeDescriptorTable({ DescriptorRange{ DescriptorType::kSRV, 0, UINT32_MAX, 4 } });
	layout[slot + 1] = RootParameter::makeConstants32Bits(0, kGridConstants, 4);
}


void MeshDecalBindings::read(RenderGraph& graph, RenderGraphBuilder& builder) const
{
	builder.read(graph.importBuffer("MeshDecalCells", *cells_), EResourceState::kShaderResource);
	builder.read(graph.importBuffer("MeshDecalReferences", *references_), EResourceState::kShaderResource);
	builder.read(graph.importBuffer("MeshDecalTriangles", *triangles_), EResourceState::kShaderResource);
	for (size_t i = kGridBuffers; i < descriptors_.size(); ++i)
		graph.read(builder, "MeshDecalBaseColor", *descriptors_[i].texture);
}


bool MeshDecalBindings::bindCompute(ICommandList& commands, uint32_t slot) const
{
	if (!ready_) return false;
	commands.setDescriptorSet(slot, descriptors_);
	commands.setComputeRoot32BitConstants(slot + 1, kGridConstants, &constants_);
	return !commands.hasDescriptorBindingFailure();
}


MeshDecalPass::MeshDecalPass(GpuResourceManager& resources, IPipelineStateManager& pipelines)
	: resources_(resources)
	, pipelines_(pipelines)
{}


MeshDecalPass::~MeshDecalPass()
{
	retire();
}


bool MeshDecalPass::prepare(const RenderSceneFrame& scene)
{
	if (bindings_.cells_ && version_ == scene.snapshot_version && transforms_ == scene.draws.decal_transform_revision) return true;

	PROFILE_CPU("Build mesh decal grid");
	const auto fail = [&](std::string_view reason)
	{
		const PrepareFailure failure{ scene.snapshot_version, scene.draws.decal_transform_revision, reason };
		if (prepare_failure_ != failure)
		{
			LOG_ERROR("Render", "Failed to prepare mesh decals for snapshot {} (transform revision {}). {}",
				failure.version, failure.transforms, reason);
			prepare_failure_ = failure;
		}
		return false;
	};
	if (!pipeline_) pipeline_ = createPipeline(pipelines_);
	if (!pipeline_) return fail("Pipeline creation failed.");

	MeshDecalBindings next;
	next.descriptors_.resize(kGridBuffers);
	std::unordered_map<const ITexture*, uint32_t> indices;
	std::vector<MeshDecalSource> sources;
	for (const auto& draw : scene.draws.decals)
	{
		const auto& mesh = draw.mesh;
		if (!mesh.source_geometry) return fail("Missing source geometry.");
		if (!mesh.base_color_texture) return fail("Missing base color texture.");
		if (next.descriptors_.size() >= UINT32_MAX) return fail("Too many texture descriptors.");
		const auto [it, added] = indices.try_emplace(mesh.base_color_texture, static_cast<uint32_t>(indices.size()));
		if (added) next.descriptors_.push_back(DescriptorResource::textureSRV(mesh.base_color_texture));
		sources.push_back({ *mesh.source_geometry, mesh.material, draw.world, it->second, draw.mirrored });
	}

	MeshDecalGrid grid;
	if (!buildMeshDecalGrid(sources, grid)) return fail("Grid construction failed.");
	if (!grid.triangles.empty())
	{
		next.constants_ = { static_cast<uint32_t>(grid.cells.size() - 1), grid.large_count };
		next.cells_ = allocateGridBuffer(resources_, grid.cells, "MeshDecalCells");
		next.references_ = allocateGridBuffer(resources_, grid.references, "MeshDecalReferences");
		next.triangles_ = allocateGridBuffer(resources_, grid.triangles, "MeshDecalTriangles");
		if (!next.cells_ || !next.references_ || !next.triangles_) return fail("Grid buffer allocation failed.");
		next.descriptors_[0] = DescriptorResource::bufferSRV(next.cells_.get());
		next.descriptors_[1] = DescriptorResource::bufferSRV(next.references_.get());
		next.descriptors_[2] = DescriptorResource::bufferSRV(next.triangles_.get());
		next.revision_ = ++revision_;
	}
	retire();
	bindings_ = std::move(next);
	pending_ = std::move(grid);
	version_ = scene.snapshot_version;
	transforms_ = scene.draws.decal_transform_revision;
	return true;
}


void MeshDecalPass::retire()
{
	auto& releases = resources_.deferredReleases();
	releases.retire(std::move(bindings_.cells_), last_use_);
	releases.retire(std::move(bindings_.references_), last_use_);
	releases.retire(std::move(bindings_.triangles_), last_use_);
	bindings_ = {};
	pending_ = {};
	failed_upload_ = {};
	last_use_ = 0;
}


bool MeshDecalPass::addPasses(FrameGraph& frame, const FrameContext& inputs, bool enabled)
{
	scheduled_ = false;
	if (!enabled || inputs.prepared.draws.decals.empty())
	{
		prepare_failure_ = {};
		if (bindings_.cells_) retire();
		return true;
	}
	if (!prepare(inputs.prepared)) return false;
	prepare_failure_ = {};
	if (!bindings_.cells_) return true;

	// The upload is a producer for both paths, even if the raster consumer is culled.
	if (!pending_.triangles.empty())
	{
		bindings_.ready_ = false;
		if (!frame.graph.addPass("Upload mesh decals", [&](RenderGraphBuilder& builder)
		{
			builder.write(frame.graph.importBuffer("MeshDecalCells", *bindings_.cells_));
			builder.write(frame.graph.importBuffer("MeshDecalReferences", *bindings_.references_));
			builder.write(frame.graph.importBuffer("MeshDecalTriangles", *bindings_.triangles_));
		}, [this](RenderGraphContext& context)
		{
			upload(context.commands);
		})) return false;
	}
	frame.mesh_decals = &bindings_;
	scheduled_ = true;
	return frame.graph.addPass("Deferred Decals", [&](RenderGraphBuilder& builder)
	{
		builder.read(frame.depth, EResourceState::kShaderResource);
		builder.read(frame.colors[4], EResourceState::kShaderResource);
		builder.read(frame.colors[5], EResourceState::kShaderResource);
		// Blend into the existing sRGB attachment. No SRV alias of the destination is bound.
		builder.read(frame.colors[0]);
		builder.write(frame.colors[0], EResourceState::kRenderTarget);
		bindings_.read(frame.graph, builder);
	}, [this, &inputs](RenderGraphContext& context)
	{
		if (bindings_.ready_) record(context.commands, inputs);
	});
}


void MeshDecalPass::upload(ICommandList& commands)
{
	PROFILE_CPU("Upload mesh decals");
	const auto upload_buffer = [&](IBuffer& buffer, const auto& data, std::string_view name)
	{
		const size_t size = buffer.getDesc().size;
		if (commands.uploadBuffer(buffer, data.data(), size)) return true;
		if (failed_upload_ != name)
		{
			LOG_ERROR("Render", "Mesh decal upload failed for {} ({} bytes). Retrying next frame.", name, size);
			failed_upload_ = name;
		}
		return false;
	};
	bindings_.ready_ = upload_buffer(*bindings_.cells_, pending_.cells, "MeshDecalCells") &&
		upload_buffer(*bindings_.references_, pending_.references, "MeshDecalReferences") &&
		upload_buffer(*bindings_.triangles_, pending_.triangles, "MeshDecalTriangles");
	if (bindings_.ready_) failed_upload_ = {};
}


void MeshDecalPass::record(ICommandList& commands, const FrameContext& inputs)
{
	PROFILE_CPU("Deferred Decals");
	const auto& camera = inputs.view.camera;
	const MeshDecalConstants constants{ camera.buildInverseViewProjection(camera.getPosition()), camera.getPosition() };
	const auto targets = inputs.resources.getGBuffer();
	commands.setRenderTarget(targets.base_color);
	commands.setFullscreenViewport(targets.base_color);
	commands.setPipelineState(*pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::textureSRV(&targets.depth), DescriptorResource::textureSRV(&targets.geometric_normal),
		DescriptorResource::textureSRV(&targets.emissive) });
	commands.setGraphicsRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	commands.setDescriptorSet(2, bindings_.descriptors_);
	commands.setGraphicsRoot32BitConstants(3, kGridConstants, &bindings_.constants_);
	commands.draw(3, 0);
}


void MeshDecalPass::recordSubmission(FenceValue fence)
{
	if (!scheduled_ || !fence || fence == kInvalidFenceValue) return;
	last_use_ = fence;
	// A culled or aborted upload must retain its CPU data for the first real submission.
	if (bindings_.ready_) pending_ = {};
}

}  // namespace render
