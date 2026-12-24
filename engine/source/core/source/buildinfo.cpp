#include "utility/buildinfo.h"
#include "utility/log.h"

#include "buildinfo.generated.hpp"

#include <mutex>


namespace core {

const EngineVersion& getEngineVersion() noexcept
{
	return kBuildInfo.version;
}


const BuildInfo& getBuildInfo() noexcept
{
	return kBuildInfo;
}


void logBuildInfo()
{
	// The editor starts before the engine and can create multiple engine instances.
	static std::once_flag logged;
	std::call_once(logged, []()
	{
		logging::write(logging::ELogLevel::kInfo, "Startup", kBuildInfo.description);
	});
}

}  // namespace core
