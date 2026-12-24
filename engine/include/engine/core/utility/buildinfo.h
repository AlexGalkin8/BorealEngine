#pragma once

#include <cstdint>
#include <string_view>


namespace core {

struct EngineVersion
{
	uint32_t major;
	uint32_t minor;
	uint32_t patch;
	std::string_view prerelease;
	std::string_view text;
};


struct BuildInfo
{
	EngineVersion version;
	// Reachable commit count, or zero when the full history is unavailable.
	uint64_t build_number;
	std::string_view git_revision;
	std::string_view configuration;
	std::string_view platform;
	std::string_view description;
};


const EngineVersion& getEngineVersion() noexcept;
const BuildInfo& getBuildInfo() noexcept;
void logBuildInfo();

}  // namespace core
