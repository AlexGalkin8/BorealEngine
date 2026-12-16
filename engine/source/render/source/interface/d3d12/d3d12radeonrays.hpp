#pragma once

#include <engine/render/raytracestats.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>


namespace render {

class IBuffer;
class ICommandList;
class IRenderDevice;


class D3D12RadeonRays final
{
public:
	static std::unique_ptr<D3D12RadeonRays> create(IRenderDevice& render_device);

	size_t getTraceScratchSize(uint32_t ray_count) const;
	bool getBuildSizes(IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, size_t& result, size_t& scratch) const;

	bool build(ICommandList& commands, IBuffer& vertices, IBuffer& indices, uint32_t vertex_count, IBuffer& result, IBuffer& scratch);
	bool trace(ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits, IBuffer& scratch, uint32_t ray_count,
		bool closest_hit, ERayTraceStage stage);
#ifndef BOREAL_DEPLOY
	void beginStats(bool enabled, uint64_t frame);
	void finishStats();
	const std::optional<RayTraceStats>& getStats() const;
#endif
	void recordSubmission(uint64_t fence);

	~D3D12RadeonRays();

private:
	struct Impl;
	explicit D3D12RadeonRays(std::unique_ptr<Impl> impl);

private:
	std::unique_ptr<Impl> impl_;
};

}  // namespace render
