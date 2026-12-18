#include "hitlightingcache.hpp"

#include "interface/commandlist.h"
#include "interface/gpuresourcemanager.h"
#include "interface/renderdevice.h"
#include "pipelinestatemanager.hpp"

#include <engine/render/debug/gpuprofiler.h>


namespace render {

std::unique_ptr<HitLightingCache> HitLightingCache::create(IRenderDevice& device)
{
	ComputePipelineDesc desc{};
	desc.shader_state.shader_name = "gi/hit_lighting_cache";
	desc.resource_layout_state[0] = RootParameter::makeDescriptorTable({
		DescriptorRange{ DescriptorType::kSRV, 0, 5 }, DescriptorRange{ DescriptorType::kUAV, 0, 2 } });
	desc.resource_layout_state[1] = RootParameter::makeConstants32Bits(0, 2);
	IPipelineState* query = device.getPipelineStateManager().createPipelineState(desc);
	if (!query)
	{
		return nullptr;
	}
	auto cache = std::unique_ptr<HitLightingCache>(new HitLightingCache(device, *query));
	auto& resources = device.getResourceManager();
	cache->owners_ = resources.createBuffer({ size_t{kCapacity} * sizeof(uint32_t), 0, sizeof(uint32_t),
		EBufferUsage::kTypedUint32 | EBufferUsage::kUnorderedAccess });
	constexpr uint32_t kEntryStride = 8 * sizeof(uint32_t);
	cache->entries_ = resources.createBuffer({ size_t{kCapacity} * kEntryStride, 0, kEntryStride,
		EBufferUsage::kStructured | EBufferUsage::kUnorderedAccess });
	if (!cache->owners_ || !cache->entries_)
	{
		return nullptr;
	}
	SET_RENDER_OBJECT_DEBUG_NAME(*cache->owners_, "HitLightingCacheOwners");
	SET_RENDER_OBJECT_DEBUG_NAME(*cache->entries_, "HitLightingCacheEntries");
	return cache;
}


HitLightingCache::HitLightingCache(IRenderDevice& device, IPipelineState& query)
	: device_(device)
	, query_(query)
{}


HitLightingCache::~HitLightingCache()
{
	for (IBuffer* buffer : { owners_, entries_ })
	{
		if (buffer) device_.getResourceManager().releaseBuffer(*buffer);
	}
}


bool HitLightingCache::begin(ICommandList& commands)
{
	PROFILE_GPU(commands, "Clear shared hit lighting cache");
	using State = EResourceState;
	commands.transitionBuffer(*owners_, State::kCommon, State::kUnorderedAccess);
	const bool cleared = commands.clearBufferUavUint(*owners_, 0);
	commands.transitionBuffer(*owners_, State::kUnorderedAccess, State::kCommon);
	return cleared;
}


bool HitLightingCache::query(ICommandList& commands, IBuffer& rays, IBuffer& hits, IBuffer& vertices, IBuffer& specular_weights, IBuffer& results,
	uint32_t first_ray, uint32_t ray_count) const
{
	PROFILE_GPU(commands, "Query shared hit lighting cache");
	using State = EResourceState;
	for (IBuffer* buffer : { &hits, &vertices, owners_, entries_, &specular_weights })
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kShaderResource);
	}
	for (IBuffer* buffer : { &rays, &results })
	{
		commands.transitionBuffer(*buffer, State::kCommon, State::kUnorderedAccess);
	}
	commands.setPipelineState(query_);
	commands.setDescriptorSet(0, { DescriptorResource::bufferSRV(&hits, first_ray, ray_count), DescriptorResource::bufferSRV(&vertices),
		DescriptorResource::bufferSRV(owners_), DescriptorResource::bufferSRV(entries_), DescriptorResource::bufferSRV(&specular_weights, 0, ray_count),
		DescriptorResource::bufferUAV(&rays, first_ray, ray_count),
		DescriptorResource::bufferUAV(&results, 0, ray_count) });
	const uint32_t constants[] = { ray_count, mask() };
	commands.setComputeRoot32BitConstants(1, 2, constants);
	const bool success = !commands.hasDescriptorBindingFailure();
	if (success)
	{
		commands.dispatch((ray_count + 63) / 64, 1, 1);
	}
	for (IBuffer* buffer : { &rays, &results })
	{
		commands.transitionBuffer(*buffer, State::kUnorderedAccess, State::kCommon);
	}
	for (IBuffer* buffer : { &hits, &vertices, owners_, entries_, &specular_weights })
	{
		commands.transitionBuffer(*buffer, State::kShaderResource, State::kCommon);
	}
	return success;
}

}  // namespace render
