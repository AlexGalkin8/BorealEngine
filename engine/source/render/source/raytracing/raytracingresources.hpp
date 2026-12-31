#pragma once

#include "raytracinggeometry.hpp"
#include "interface/submissionretirement.hpp"
#include "interface/gpuresourcemanager.h"

#include <memory>
#include <unordered_map>
#include <vector>


namespace render {

class IRenderDevice;
struct RayTracingSceneGeometry;

class RayTracingResources final
{
public:
	struct Buffers
	{
		struct CachedBlas
		{
			uint64_t vertex_id = 0;
			uint64_t index_id = 0;
			std::vector<uint32_t> indices;

			bool matches(const RenderMesh& mesh, const std::vector<uint32_t>& current_indices) const;
		};

		Buffers(GpuResourceManager& manager, IRayTracing& tracer);
		~Buffers();
		Buffers(const Buffers&) = delete;
		Buffers& operator=(const Buffers&) = delete;

		IBuffer* allocate(size_t size, uint32_t stride, EBufferUsage usage, const char* name);
		void markRetired(FenceValue fence);
		void transferTo(Buffers& destination, IBuffer& buffer);

		IBuffer* registered_bvh = nullptr;
		IBuffer* native_blas = nullptr;
		// Indexed in TLAS order. Refit must bind the same immutable BLAS region for each instance.
		std::vector<size_t> native_blas_offsets;
		std::unordered_map<const RenderMesh*, CachedBlas> mesh_blas;
		std::vector<const RenderMesh*> wide_instances;
		std::vector<RayTracingGeometry::WideDraw> wide_draws;
		std::vector<RayTracingInstanceHitRemap> local_remap;
		std::vector<uint32_t> surface_offsets;
		std::vector<RayTracingStaticDraw> spatial_draws;
		size_t cluster_count = 0;
		IBuffer* primitive_remap = nullptr;

	private:
		GpuResourceManager& manager_;
		IRayTracing& tracer_;
		std::vector<UniqueBuffer> buffers_;
	};

	struct Build
	{
		std::unique_ptr<Buffers> temporary;
		std::unique_ptr<Buffers> hierarchy;
		std::unique_ptr<Buffers> surface;
		IBuffer* world_vertices = nullptr;

		bool prepareSurfaces(RayTracingGeometry& geometry, const RayTracingGeometry::Options& options, RayTracingSceneGeometry& next);
		bool uploadSurfaces(ICommandList& commands, const RayTracingGeometry& geometry, const RayTracingSceneGeometry& next,
			EResourceState vertex_state) const;
	};

	enum class Result { kFailed, kReplaceHierarchy, kKeepHierarchy };

	RayTracingResources(IRenderDevice& device, IRayTracing& tracer);
	~RayTracingResources();

	Build beginBuild();
	[[nodiscard]] bool submit(ICommandList& commands, Build build, Result result);
	void clear();
	void recordSubmission(FenceValue fence);

	Buffers* hierarchy() const { return hierarchy_.get(); }
	const Buffers& surface() const { return *surface_; }

	template<typename T>
	static bool upload(ICommandList& commands, IBuffer& buffer, const std::vector<T>& data, EResourceState state = EResourceState::kCommon)
	{
		if (!commands.uploadBuffer(buffer, data.data(), data.size() * sizeof(T)))
		{
			return false;
		}
		commands.transitionBuffer(buffer, EResourceState::kShaderResource, state);
		return true;
	}

private:
	IRenderDevice& device_;
	IRayTracing& tracer_;
	std::unique_ptr<Buffers> hierarchy_;
	std::unique_ptr<Buffers> surface_;
	SubmissionRetirement<std::unique_ptr<Buffers>> retired_;
};

}  // namespace render
