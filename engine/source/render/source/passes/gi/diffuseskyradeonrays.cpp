#include "diffuseskyradeonrays.hpp"

#include "interface/commandlist.h"
#include "interface/d3d12/d3d12radeonrays.hpp"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "interface/texture.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"
#include "staticmeshdraw.hpp"

#include <engine/core/utility/log.h>
#include <engine/core/utility/profiler.h>
#include <engine/render/debug/gpuprofiler.h>

#include <algorithm>
#include <numeric>
#include <vector>


namespace render {

namespace {
constexpr uint32_t kRadeonRayStride = 32;
constexpr uint32_t kMaxBatchRays = 1920 * 1080;
constexpr uint32_t kSkyGroupSize = 8;
using State = EResourceState;

struct SkyBatch
{
	uint32_t first_row;
	uint32_t row_count;
	uint32_t rays_per_pixel;
	float trace_distance;
};

struct SkyRayConstants
{
	math::Matrix4x4 inverse_view_projection;
	SkyBatch batch;
};

static_assert(sizeof(SkyBatch) == 4 * sizeof(uint32_t));
static_assert(sizeof(SkyRayConstants) == 20 * sizeof(uint32_t));
}  // namespace


struct DiffuseSkyRadeonRays::Buffers
{
	explicit Buffers(GpuResourceManager& resources) : resources(resources) {}
	Buffers(const Buffers&) = delete;
	Buffers& operator=(const Buffers&) = delete;

	IBuffer* allocate(size_t size, uint32_t stride, [[maybe_unused]] const char* name)
	{
		const EBufferUsage usage = EBufferUsage::kUnorderedAccess | (stride ? EBufferUsage::kStructured : EBufferUsage{});
		constexpr uint32_t kNativeBufferStride = sizeof(uint32_t);
		IBuffer* buffer = resources.createBuffer({ size, 0, stride ? stride : kNativeBufferStride, usage });
		if (buffer)
		{
			SET_RENDER_OBJECT_DEBUG_NAME(*buffer, "{}", name);
			owned.push_back(buffer);
		}
		return buffer;
	}

	~Buffers()
	{
		for (IBuffer* buffer : owned)
		{
			resources.releaseBuffer(*buffer);
		}
	}

	GpuResourceManager& resources;
	std::vector<IBuffer*> owned;
};


std::unique_ptr<DiffuseSkyRadeonRays> DiffuseSkyRadeonRays::create(IRenderDevice& device)
{
	std::unique_ptr<D3D12RadeonRays> tracer = D3D12RadeonRays::create(device);
	if (!tracer)
	{
		return nullptr;
	}

	ComputePipelineDesc generate_desc{};
	generate_desc.shader_state.shader_name = "gi/diffuse_sky_visibility";
	generate_desc.shader_state.addDefine(L"SKY_GENERATE_RAYS", L"1");
	generate_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	generate_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyRayConstants) / sizeof(uint32_t));
	IPipelineStateManager& pipelines = device.getPipelineStateManager();
	IPipelineState* generate = pipelines.createPipelineState(generate_desc);

	ComputePipelineDesc resolve_desc{};
	resolve_desc.shader_state.shader_name = generate_desc.shader_state.shader_name;
	resolve_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 3 }, DescriptorRange{ DescriptorType::kUAV, 0, 1 }
	});
	resolve_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(SkyBatch) / sizeof(uint32_t));
	IPipelineState* resolve = pipelines.createPipelineState(resolve_desc);
	if (!generate || !resolve)
	{
		return nullptr;
	}
	return std::unique_ptr<DiffuseSkyRadeonRays>(new DiffuseSkyRadeonRays(device, std::move(tracer), *generate, *resolve));
}


bool DiffuseSkyRadeonRays::execute(std::span<const StaticMeshDraw> draws, uint64_t geometry_version,
	const math::Matrix4x4& inverse_view_projection, ITexture& depth, const ITexture& normal, const ITexture& geometric_normal,
	const ITexture& radiance, ITexture& output, uint32_t rays_per_pixel, float trace_distance)
{
	const uint32_t width = output.getWidth();
	const uint32_t height = output.getHeight();
	const uint32_t rays_per_row = width * rays_per_pixel;
	const uint32_t batch_rows = std::min(height, kMaxBatchRays / rays_per_row);
	if (batch_rows == 0 || !prepareGeometry(draws, geometry_version) || !prepareRayBuffers(batch_rows * rays_per_row))
	{
		return false;
	}

	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Diffuse IBL sky Radeon Rays");
	commands.transitionTexture(depth, State::kDepthWrite, State::kShaderResource);
	commands.transitionTexture(output, State::kShaderResource, State::kUnorderedAccess);
	used_this_frame_ = true;
	bool resolved = true;
	const uint32_t groups_x = (width + kSkyGroupSize - 1) / kSkyGroupSize;
	for (uint32_t row = 0; row < height && resolved; row += batch_rows)
	{
		const SkyBatch batch{ row, std::min(batch_rows, height - row), rays_per_pixel, trace_distance };
		const uint32_t groups_y = (batch.row_count + kSkyGroupSize - 1) / kSkyGroupSize;
		commands.setPipelineState(generate_);
		commands.setDescriptorSet(0, {
			DescriptorResource::textureSRV(&depth), DescriptorResource::textureSRV(&normal),
			DescriptorResource::textureSRV(&geometric_normal), DescriptorResource::bufferUAV(rays_)
		});
		if (commands.hasDescriptorBindingFailure())
		{
			resolved = false;
			break;
		}
		{
			PROFILE_GPU(commands, "Generate sky rays");
			commands.transitionBuffer(*rays_, State::kCommon, State::kUnorderedAccess);
			const SkyRayConstants constants{ inverse_view_projection, batch };
			commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
			commands.dispatch(groups_x, groups_y, 1);
			commands.bufferUavBarrier(*rays_);
		}
		{
			PROFILE_GPU(commands, "Trace any sky hits");
			for (IBuffer* buffer : { geometry_, hits_, trace_scratch_ })
			{
				commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
			}
			resolved = tracer_->trace(commands, *geometry_, *rays_, *hits_, *trace_scratch_, batch.row_count * rays_per_row, false);
			commands.transitionBuffer(*geometry_, State::kUnorderedAccess, State::kCommon);
			commands.transitionBuffer(*trace_scratch_, State::kUnorderedAccess, State::kCommon);
			commands.transitionBuffer(*rays_, State::kUnorderedAccess, State::kShaderResource);
			commands.transitionBuffer(*hits_, State::kUnorderedAccess, State::kShaderResource);
		}
		if (resolved)
		{
			commands.setPipelineState(resolve_);
			commands.setDescriptorSet(0, {
				DescriptorResource::textureSRV(&radiance), DescriptorResource::bufferSRV(rays_), DescriptorResource::bufferSRV(hits_),
				DescriptorResource::textureUAV(output)
			});
			resolved = !commands.hasDescriptorBindingFailure();
			if (resolved)
			{
				PROFILE_GPU(commands, "Resolve sky visibility");
				commands.setComputeRoot32BitConstants(1, sizeof(batch) / sizeof(uint32_t), &batch);
				commands.dispatch(groups_x, groups_y, 1);
			}
		}
		commands.transitionBuffer(*rays_, State::kShaderResource, State::kCommon);
		commands.transitionBuffer(*hits_, State::kShaderResource, State::kCommon);
	}
	commands.transitionTexture(output, State::kUnorderedAccess, State::kShaderResource);
	commands.transitionTexture(depth, State::kShaderResource, State::kDepthWrite);
	device_.submitCommandList(commands);
	return resolved;
}


void DiffuseSkyRadeonRays::recordSubmission(FenceValue fence)
{
	if (used_this_frame_ && fence != 0)
	{
		last_use_ = fence;
		used_this_frame_ = false;
		if (build_buffers_ && build_fence_ == 0)
		{
			build_fence_ = fence;
		}
	}
	tracer_->recordSubmission(fence);
	if (build_buffers_ && build_fence_ != 0 && device_.isDirectQueueComplete(build_fence_))
	{
		build_buffers_.reset();
		build_fence_ = 0;
	}
}


DiffuseSkyRadeonRays::~DiffuseSkyRadeonRays()
{
	waitForLastUse();
}


DiffuseSkyRadeonRays::DiffuseSkyRadeonRays(IRenderDevice& device, std::unique_ptr<D3D12RadeonRays> tracer,
	IPipelineState& generate, IPipelineState& resolve)
	: device_(device)
	, tracer_(std::move(tracer))
	, generate_(generate)
	, resolve_(resolve)
{}


bool DiffuseSkyRadeonRays::prepareGeometry(std::span<const StaticMeshDraw> draws, uint64_t geometry_version)
{
	if (geometry_revision_ == geometry_version)
	{
		return geometry_ != nullptr;
	}
	PROFILE_CPU("Prepare sky Radeon Rays geometry");
	waitForLastUse();
	geometry_ = nullptr;
	geometry_buffers_.reset();
	build_buffers_.reset();
	build_fence_ = 0;
	geometry_revision_ = geometry_version;
	std::vector<math::Vector3> vertices;
	for (const StaticMeshDraw& draw : draws)
	{
		if (!draw.mesh.source_geometry || draw.mesh.alpha_mode != asset::EAlphaMode::kOpaque)
		{
			continue;
		}
		const asset::LoadedMeshData& mesh = *draw.mesh.source_geometry;
		const size_t index_count = mesh.indices.size() - mesh.indices.size() % 3;
		if (index_count > UINT32_MAX - vertices.size())
		{
			return false;
		}
		for (size_t i = 0; i < index_count; ++i)
		{
			const uint32_t index = mesh.indices[i];
			if (index >= mesh.vertices.size())
			{
				return false;
			}
			const float* position = mesh.vertices[index].position;
			const math::Vector4 world = draw.world * math::Vector4{ position[0], position[1], position[2], 1.0f };
			vertices.emplace_back(world.x, world.y, world.z);
		}
	}
	if (vertices.empty())
	{
		return false;
	}
	const uint32_t vertex_count = static_cast<uint32_t>(vertices.size());
	std::vector<uint32_t> indices(vertex_count);
	std::iota(indices.begin(), indices.end(), 0u);
	GpuResourceManager& resources = device_.getResourceManager();
	auto build_buffers = std::make_unique<Buffers>(resources);
	auto geometry_buffers = std::make_unique<Buffers>(resources);
	IBuffer* gpu_vertices = build_buffers->allocate(vertices.size() * sizeof(vertices.front()), sizeof(math::Vector3), "SkyRadeonVertices");
	IBuffer* gpu_indices = build_buffers->allocate(indices.size() * sizeof(indices.front()), sizeof(uint32_t), "SkyRadeonIndices");
	size_t size = 0;
	size_t scratch_size = 0;
	if (!gpu_vertices || !gpu_indices || !tracer_->getBuildSizes(*gpu_vertices, *gpu_indices, vertex_count, size, scratch_size))
	{
		return false;
	}
	IBuffer* geometry = geometry_buffers->allocate(size, 0, "SkyRadeonGeometry");
	IBuffer* scratch = build_buffers->allocate(scratch_size, 0, "SkyRadeonBuildScratch");
	if (!geometry || !scratch)
	{
		return false;
	}

	ICommandList& commands = device_.acquireCommandList(ECommandListType::kDirect, "Build sky Radeon Rays BVH");
	bool built = commands.uploadBuffer(*gpu_vertices, vertices.data(), vertices.size() * sizeof(vertices.front())) &&
		commands.uploadBuffer(*gpu_indices, indices.data(), indices.size() * sizeof(indices.front()));
	if (built)
	{
		commands.transitionBuffer(*gpu_vertices, State::kShaderResource, State::kUnorderedAccess);
		commands.transitionBuffer(*gpu_indices, State::kShaderResource, State::kUnorderedAccess);
		commands.transitionBuffer(*geometry, State::kCommon, State::kUnorderedAccess);
		commands.transitionBuffer(*scratch, State::kCommon, State::kUnorderedAccess);
		built = tracer_->build(commands, *gpu_vertices, *gpu_indices, vertex_count, *geometry, *scratch);
		commands.transitionBuffer(*geometry, State::kUnorderedAccess, State::kCommon);
	}
	device_.submitCommandList(commands);
	build_buffers_ = std::move(build_buffers);
	geometry_buffers_ = std::move(geometry_buffers);
	used_this_frame_ = true;
	if (built)
	{
		geometry_ = geometry;
		LOG_INFO("Diffuse IBL", "Built Radeon Rays sky visibility geometry with {} triangles.", vertex_count / 3);
	}
	return built;
}


bool DiffuseSkyRadeonRays::prepareRayBuffers(uint32_t ray_count)
{
	if (ray_count <= ray_capacity_)
	{
		return true;
	}

	const size_t scratch_size = tracer_->getTraceScratchSize(ray_count);
	if (scratch_size == 0)
	{
		return false;
	}
	auto next = std::make_unique<Buffers>(device_.getResourceManager());
	IBuffer* rays = next->allocate(static_cast<size_t>(ray_count) * kRadeonRayStride, kRadeonRayStride, "SkyRadeonRays");
	IBuffer* hits = next->allocate(static_cast<size_t>(ray_count) * sizeof(uint32_t), sizeof(uint32_t), "SkyRadeonHits");
	IBuffer* scratch = next->allocate(scratch_size, 0, "SkyRadeonTraceScratch");
	if (!rays || !hits || !scratch)
	{
		return false;
	}
	waitForLastUse();
	trace_buffers_ = std::move(next);
	rays_ = rays;
	hits_ = hits;
	trace_scratch_ = scratch;
	ray_capacity_ = ray_count;
	return true;
}


void DiffuseSkyRadeonRays::waitForLastUse()
{
	if (last_use_ != 0 && !device_.isDirectQueueComplete(last_use_))
	{
		device_.waitForDirectQueue(last_use_);
	}
}

}  // namespace render
