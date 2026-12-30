#include "hitlightingcache.hpp"

#include "../../../../../../shaders/shared/gi_lighting.hlsli"

#include "interface/commandlist.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>


namespace render {

static IPipelineState* createHitQuery(IRenderDevice& device)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "lighting/indirect/hit_lighting_cache";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 5 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, sizeof(HitLightingConstants) / sizeof(uint32_t));
	return device.getPipelineStateManager().createPipelineState(desc);
}


bool HitLightingCache::prepare(IRenderDevice& device, bool shared, bool local)
{
	publish_ = false;
	if (shared && !query_) query_ = createHitQuery(device);
	if (!local && !(shared && query_)) return false;

	auto& resources = device.getResourceManager();
	if (!owners_)
	{
		owners_ = resources.createUniqueBuffer({ size_t{kCapacity} * sizeof(uint32_t), 0, sizeof(uint32_t),
			EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess }, EGpuMemoryGroup::kGI);
		if (!owners_) return false;
		SET_RENDER_OBJECT_DEBUG_NAME(*owners_, "HitLightingCacheOwners");
	}
	owners_lifetime_.touch();
	// A single diffuse sample can reuse another path without publishing light to reflections.
	if (shared && query_)
	{
		if (!entries_)
		{
			constexpr uint32_t kEntryStride = 8 * sizeof(uint32_t);
			entries_ = resources.createUniqueBuffer({ size_t{kCapacity} * kEntryStride, 0, kEntryStride,
				EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess }, EGpuMemoryGroup::kGI);
			if (entries_) SET_RENDER_OBJECT_DEBUG_NAME(*entries_, "HitLightingCacheEntries");
		}
		if (entries_)
		{
			entries_lifetime_.touch();
			publish_ = true;
		}
	}
	return publish_ || local;
}


void HitLightingCache::recordSubmission(DeferredReleaseQueue& releases, FenceValue fence)
{
	publish_ = false;
	if (const auto last = entries_lifetime_.recordSubmission(fence)) releases.retire(std::move(entries_), last);
	if (const auto last = owners_lifetime_.recordSubmission(fence)) releases.retire(std::move(owners_), last);
}


bool HitLightingCache::begin(ICommandList& commands)
{
	PROFILE_GPU(commands, "Clear shared hit lighting cache");
	const bool cleared = commands.clearBufferUavUint(*owners_, 0);
	return cleared;
}


bool HitLightingCache::query(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& vertices, IBuffer& specular_weights, IBuffer& results,
	uint32_t first_ray, uint32_t ray_count) const
{
	PROFILE_GPU(commands, "Query shared hit lighting cache");
	commands.setPipelineState(*query_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&hits, first_ray, ray_count), DescriptorResource::bufferSRV(&vertices),
		DescriptorResource::bufferSRV(owners_.get()), DescriptorResource::bufferSRV(entries_.get()),
		DescriptorResource::bufferSRV(&specular_weights, 0, ray_count),
		DescriptorResource::bufferUAV(&rays, first_ray, ray_count),
		DescriptorResource::bufferUAV(&results, 0, ray_count) });
	const HitLightingConstants constants{ ray_count, mask() };
	commands.setComputeRoot32BitConstants(1, sizeof(constants) / sizeof(uint32_t), &constants);
	const bool success = !commands.hasDescriptorBindingFailure();
	if (success)
	{
		commands.dispatch((ray_count + 63) / 64, 1, 1);
	}
	return success;
}

}  // namespace render
