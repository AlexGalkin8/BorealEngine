#pragma once

#ifdef BOREAL_PROFILING

#include <cstdint>
#include <string_view>


namespace render {
class ICommandList;


class GpuProfileScope final
{
public:
	GpuProfileScope(ICommandList& commands, std::string_view name);
	~GpuProfileScope();

	GpuProfileScope(const GpuProfileScope&) = delete;
	GpuProfileScope& operator=(const GpuProfileScope&) = delete;

private:
	ICommandList& commands_;
	uint64_t zone_id_;
};

}  // namespace render

#define BOREAL_GPU_SCOPE_NAME_IMPL(counter) gpu_profile_scope_##counter
#define BOREAL_GPU_SCOPE_NAME(counter) BOREAL_GPU_SCOPE_NAME_IMPL(counter)
#define PROFILE_GPU(commands, name) const render::GpuProfileScope BOREAL_GPU_SCOPE_NAME(__COUNTER__)((commands), (name))

#else
#define PROFILE_GPU(commands, name) ((void)0)
#endif
