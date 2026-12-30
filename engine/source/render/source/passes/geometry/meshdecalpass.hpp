#pragma once

#include "meshdecalgrid.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"

#include <memory>
#include <string_view>
#include <vector>


namespace render {

class RenderGraph;
class RenderGraphBuilder;
class ResourceLayoutState;
class IPipelineState;
class IPipelineStateManager;
struct FrameContext;
struct FrameGraph;
struct RenderSceneFrame;


// Read-only frame input shared by Deferred Decals and every ray material evaluator.
class MeshDecalBindings final
{
	friend class MeshDecalPass;

public:
	static void addLayout(ResourceLayoutState& layout, uint32_t slot);
	void read(RenderGraph& graph, RenderGraphBuilder& builder) const;
	bool bindCompute(ICommandList& commands, uint32_t slot) const;
	uint64_t revision() const { return revision_; }

private:
	UniqueBuffer cells_;
	UniqueBuffer references_;
	UniqueBuffer triangles_;
	std::vector<DescriptorResource> descriptors_;
	MeshDecalGridConstants constants_{};
	uint64_t revision_ = 0;
	bool ready_ = false;
};


class MeshDecalPass final
{
public:
	MeshDecalPass(GpuResourceManager& resources, IPipelineStateManager& pipelines);
	~MeshDecalPass();

	bool addPasses(FrameGraph& frame, const FrameContext& inputs, bool enabled);
	void recordSubmission(FenceValue fence);

private:
	bool prepare(const RenderSceneFrame& scene);
	void retire();
	void upload(ICommandList& commands);
	void record(ICommandList& commands, const FrameContext& inputs);

private:
	struct PrepareFailure
	{
		uint64_t version = 0;
		uint64_t transforms = 0;
		std::string_view reason;

		bool operator==(const PrepareFailure&) const = default;
	};

	GpuResourceManager& resources_;
	IPipelineStateManager& pipelines_;
	IPipelineState* pipeline_ = nullptr;
	MeshDecalBindings bindings_;
	MeshDecalGrid pending_;
	uint64_t revision_ = 0;
	uint64_t version_ = 0;
	uint64_t transforms_ = 0;
	PrepareFailure prepare_failure_;
	std::string_view failed_upload_;
	FenceValue last_use_ = 0;
	bool scheduled_ = false;
};

}  // namespace render
