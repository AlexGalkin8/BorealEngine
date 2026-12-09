#include "gpumeshcullingpass.hpp"

#include "gpucullingpass.hpp"
#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"
#include "rendermeshcache.hpp"

#include <engine/core/utility/profiler.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>


namespace render {

namespace {

constexpr uint32_t kGroupSize = 64;
constexpr uint32_t kMaxWorkGroups = 65535;

struct InstanceTransform
{
	math::Matrix4x4 world;
	MotionTransformConstants motion;
};

struct BatchWork
{
	uint32_t first_instance;
	uint32_t instance_count;
	uint32_t batch_instance_offset;
	uint32_t batch_index;
	uint32_t index_count;
};

static_assert(sizeof(InstanceTransform) == 33 * sizeof(uint32_t));
static_assert(sizeof(BatchWork) == 5 * sizeof(uint32_t));


GpuCullingFrustum extractFrustum(const math::Matrix4x4& view_projection)
{
	std::array<math::Vector4, 4> rows;
	for (uint32_t i = 0; i < rows.size(); ++i)
	{
		rows[i] = { view_projection.at(i, 0), view_projection.at(i, 1), view_projection.at(i, 2), view_projection.at(i, 3) };
	}
	// D3D clip depth is [0, w]. The plane test is invariant to plane normalization.
	return { rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1], rows[3] - rows[1], rows[2], rows[3] - rows[2] };
}


GpuCullingAABB transformBounds(const StaticMeshDraw& draw)
{
	const math::Vector3& center = draw.mesh.bounds_center;
	const math::Vector4 world_center = draw.world * math::Vector4(center.x, center.y, center.z, 1.0f);
	GpuCullingAABB bounds = { { world_center.x, world_center.y, world_center.z }, {} };
	for (uint32_t i = 0; i < 3; ++i)
	{
		const math::Vector3& extent = draw.mesh.bounds_half_extents;
		bounds.half_extents[i] = std::abs(draw.world.at(i, 0)) * extent.x +
			std::abs(draw.world.at(i, 1)) * extent.y + std::abs(draw.world.at(i, 2)) * extent.z;
	}
	return bounds;
}


bool reserveBuffer(GpuResourceManager& resources, IBuffer*& buffer, size_t size, uint32_t stride, EBufferUsage usage)
{
	if (buffer && buffer->getDesc().size >= size)
	{
		return true;
	}

	const size_t grown_size = buffer ? std::max(size, buffer->getDesc().size * 2) : size;
	IBuffer* replacement = resources.createBuffer({ grown_size, 0, stride, usage });
	if (!replacement)
	{
		return false;
	}
	if (buffer)
	{
		resources.releaseBuffer(*buffer);
	}
	buffer = replacement;
	return true;
}

}  // namespace


std::unique_ptr<GpuMeshCullingPass> GpuMeshCullingPass::create(IRenderDevice& render_device, IPipelineStateManager& pipeline_state_manager)
{
	ComputePipelineDesc culling_desc = {};
	culling_desc.shader_state.shader_name = "gpu_mesh_instance_culling";
	culling_desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 2 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	culling_desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(GpuCullingFrustum) / sizeof(uint32_t));
	IPipelineState* culling_pipeline = pipeline_state_manager.createPipelineState(culling_desc);
	if (!culling_pipeline)
	{
		return nullptr;
	}

	return std::unique_ptr<GpuMeshCullingPass>(new GpuMeshCullingPass(render_device, *culling_pipeline));
}


std::optional<GpuMeshCullingOutput> GpuMeshCullingPass::execute(std::span<const StaticMeshDraw> draws, const math::Matrix4x4& view_projection)
{
	PROFILE_CPU("GPU mesh culling");
	active_frame_ = nullptr;
	batches_.clear();
#ifndef BOREAL_DEPLOY
	if (draws.empty())
	{
		resetStats();
		stats_ = GpuMeshCullingStats{};
		return std::nullopt;
	}
	collectStats();
#endif
	if (draws.empty() || draws.size() > kMaxWorkGroups * kGroupSize)
	{
		return std::nullopt;
	}
	const auto frame_it = std::find_if(frames_.begin(), frames_.end(), [this](const Frame& frame) {
		return frame.fence == 0 || render_device_.isDirectQueueComplete(frame.fence);
	});
	if (frame_it == frames_.end())
	{
		return std::nullopt;
	}

	// The cached render mesh identifies geometry and material; winding selects a separate rasterizer variant.
	std::array<std::unordered_map<const RenderMesh*, uint32_t>, 2> batch_lookup;
	std::vector<uint32_t> batch_sizes;
	std::vector<uint32_t> instance_batches;
	instance_batches.reserve(draws.size());
	for (const StaticMeshDraw& draw : draws)
	{
		const auto [batch, inserted] = batch_lookup[draw.mirrored].try_emplace(&draw.mesh, static_cast<uint32_t>(batches_.size()));
		if (inserted)
		{
			batches_.push_back({ &draw, 0 });
			batch_sizes.push_back(0);
		}
		++batch_sizes[batch->second];
		instance_batches.push_back(batch->second);
	}

	std::vector<BatchWork> work;
	std::vector<uint32_t> next_instance;
	next_instance.reserve(batches_.size());
	uint32_t first_instance = 0;
	for (uint32_t batch_index = 0; batch_index < batches_.size(); ++batch_index)
	{
		GpuMeshCullingBatch& batch = batches_[batch_index];
		batch.first_instance = first_instance;
		next_instance.push_back(first_instance);
		const uint32_t count = batch_sizes[batch_index];
		for (uint32_t offset = 0; offset < count; offset += kGroupSize)
		{
			work.push_back({ first_instance + offset, std::min(kGroupSize, count - offset), first_instance,
				batch_index, batch.representative->mesh.index_count });
		}
		first_instance += count;
	}
	if (work.size() > kMaxWorkGroups)
	{
		return std::nullopt;
	}

	Frame& frame = *frame_it;
	GpuResourceManager& resources = render_device_.getResourceManager();
	constexpr EBufferUsage kUpload = EBufferUsage::kStructured | EBufferUsage::kCpuWrite;
	constexpr EBufferUsage kIndices = EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess;
	constexpr EBufferUsage kArguments = EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess;
	if (!reserveBuffer(resources, frame.bounds, draws.size() * sizeof(GpuCullingAABB), sizeof(GpuCullingAABB), kUpload) ||
		!reserveBuffer(resources, frame.transforms, draws.size() * sizeof(InstanceTransform), sizeof(InstanceTransform), kUpload) ||
		!reserveBuffer(resources, frame.work, work.size() * sizeof(BatchWork), sizeof(BatchWork), kUpload) ||
		!reserveBuffer(resources, frame.indices, draws.size() * sizeof(uint32_t), sizeof(uint32_t), kIndices) ||
		!reserveBuffer(resources, frame.arguments, batches_.size() * GpuMeshCullingOutput::kArgumentBytes, 0, kArguments))
	{
		return std::nullopt;
	}

	std::vector<GpuCullingAABB> bounds(draws.size());
	std::vector<InstanceTransform> transforms(draws.size());
	for (size_t i = 0; i < draws.size(); ++i)
	{
		const uint32_t instance = next_instance[instance_batches[i]]++;
		bounds[instance] = transformBounds(draws[i]);
		transforms[instance] = { draws[i].world, draws[i].motion };
	}
	frame.bounds->upload(bounds.data(), bounds.size() * sizeof(GpuCullingAABB));
	frame.transforms->upload(transforms.data(), transforms.size() * sizeof(InstanceTransform));
	frame.work->upload(work.data(), work.size() * sizeof(BatchWork));

	ICommandList& commands = render_device_.acquireCommandList(ECommandListType::kDirect, "GPU mesh culling");
	active_frame_ = &frame;
	commands.setPipelineState(culling_pipeline_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(frame.bounds), DescriptorResource::bufferSRV(frame.work),
		DescriptorResource::bufferUAV(frame.indices), DescriptorResource::bufferUAV(frame.arguments) });
	if (commands.hasDescriptorBindingFailure())
	{
		render_device_.submitCommandList(commands);
		return std::nullopt;
	}

	// GPU-local buffers decay to COMMON when the previous direct queue submission completes.
	commands.transitionBuffer(*frame.arguments, EResourceState::kCommon, EResourceState::kUnorderedAccess);
	if (!commands.clearBufferUavUint(*frame.arguments, 0))
	{
		render_device_.submitCommandList(commands);
		return std::nullopt;
	}
	commands.bufferUavBarrier(*frame.arguments);
	commands.transitionBuffer(*frame.indices, EResourceState::kCommon, EResourceState::kUnorderedAccess);

	const GpuCullingFrustum frustum = extractFrustum(view_projection);
	commands.setComputeRoot32BitConstants(1, sizeof(GpuCullingFrustum) / sizeof(uint32_t), &frustum);
	commands.dispatch(static_cast<uint32_t>(work.size()), 1, 1);
	commands.transitionBuffer(*frame.indices, EResourceState::kUnorderedAccess, EResourceState::kShaderResource);
	EResourceState arguments_state = EResourceState::kUnorderedAccess;
#ifndef BOREAL_DEPLOY
	const size_t readback_size = batches_.size() * GpuMeshCullingOutput::kArgumentBytes;
	if (reserveBuffer(resources, frame.readback, readback_size, 0, EBufferUsage::kCpuRead))
	{
		commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kCopySrc);
		arguments_state = EResourceState::kCopySrc;
		commands.copyBufferToReadback(*frame.arguments, *frame.readback, readback_size);
		frame.readback_batch_count = static_cast<uint32_t>(batches_.size());
		frame.readback_instance_count = static_cast<uint32_t>(draws.size());
	}
#endif
	commands.transitionBuffer(*frame.arguments, arguments_state, EResourceState::kIndirectArgument);
	render_device_.submitCommandList(commands);
	return GpuMeshCullingOutput{ *frame.transforms, *frame.indices, *frame.arguments, batches_ };
}



void GpuMeshCullingPass::recordSubmission(FenceValue fence)
{
	if (active_frame_ && fence != 0)
	{
		active_frame_->fence = fence;
	}
	active_frame_ = nullptr;
}


#ifndef BOREAL_DEPLOY
void GpuMeshCullingPass::resetStats()
{
	stats_.reset();
	for (Frame& frame : frames_)
	{
		frame.readback_batch_count = 0;
	}
}
#endif


GpuMeshCullingPass::~GpuMeshCullingPass()
{
	GpuResourceManager& resources = render_device_.getResourceManager();
	for (const Frame& frame : frames_)
	{
		if (frame.fence != 0)
		{
			render_device_.waitForDirectQueue(frame.fence);
		}
#ifndef BOREAL_DEPLOY
		if (frame.readback)
		{
			resources.releaseBuffer(*frame.readback);
		}
#endif
		for (IBuffer* buffer : { frame.bounds, frame.transforms, frame.work, frame.indices, frame.arguments })
		{
			if (buffer)
			{
				resources.releaseBuffer(*buffer);
			}
		}
	}
}


GpuMeshCullingPass::GpuMeshCullingPass(IRenderDevice& render_device, IPipelineState& culling_pipeline)
	: render_device_(render_device)
	, culling_pipeline_(culling_pipeline)
{}


#ifndef BOREAL_DEPLOY
void GpuMeshCullingPass::collectStats()
{
	Frame* latest = nullptr;
	for (Frame& frame : frames_)
	{
		if (frame.readback_batch_count == 0 || frame.fence == 0 || !render_device_.isDirectQueueComplete(frame.fence))
		{
			continue;
		}
		if (!latest || frame.fence > latest->fence)
		{
			latest = &frame;
		}
	}
	if (!latest)
	{
		return;
	}

	readback_words_.resize(static_cast<size_t>(latest->readback_batch_count) * GpuMeshCullingOutput::kArgumentWords);
	if (latest->readback->read(readback_words_.data(), readback_words_.size() * sizeof(uint32_t)))
	{
		constexpr uint32_t kInstanceCountWord = 1;
		uint32_t visible_instances = 0;
		for (size_t i = kInstanceCountWord; i < readback_words_.size(); i += GpuMeshCullingOutput::kArgumentWords)
		{
			visible_instances += readback_words_[i];
		}
		stats_ = GpuMeshCullingStats{ latest->readback_instance_count, visible_instances };
	}

	for (Frame& frame : frames_)
	{
		if (frame.fence <= latest->fence)
		{
			frame.readback_batch_count = 0;
		}
	}
}
#endif

}  // namespace render
