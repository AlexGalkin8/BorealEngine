#include "raybatch.hpp"

#include "interface/commandlist.h"


namespace render {

bool traceRayBatch(IRayTracing& tracer, ICommandList& commands, IBuffer& geometry, IBuffer& rays, IBuffer& hits,
	uint32_t count, bool closest, ERayTraceStage stage, uint32_t second_count, ERayTraceStage second_stage, IBuffer* csm_results)
{
	const RayTraceBatch batch{ geometry, rays, hits, count, stage, 0, second_count, second_stage, csm_results };
	return closest ? tracer.traceClosestHit(commands, batch) : tracer.traceAnyHit(commands, batch);
}

}  // namespace render
