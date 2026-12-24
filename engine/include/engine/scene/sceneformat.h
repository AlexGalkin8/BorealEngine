#pragma once

#include <engine/core/utility/buildinfo.h>

#include <cstdint>
#include <format>
#include <string>


namespace scene {

inline constexpr uint32_t kSceneFormatVersion = 1;


// Both the runtime JSON reader and the editor's order-preserving writer use this check.
template<typename Json>
std::string getSceneFormatError(const Json& document)
{
	if (!document.is_object())
	{
		return "Expected a scene JSON object.";
	}

	const auto version = document.find("format_version");
	const auto writer = document.find("engine_version");
	if (version == document.end())
	{
		// Legacy scenes have neither field and already use the format 1 payload.
		return writer == document.end() ? "" : "Missing scene format_version.";
	}
	if (!version->is_number_unsigned() || *version == 0)
	{
		return "Scene format_version must be a positive integer.";
	}
	if (*version != kSceneFormatVersion)
	{
		return std::format("Unsupported scene format {}. This engine supports format {}.", version->dump(), kSceneFormatVersion);
	}
	if (writer != document.end() && (!writer->is_string() || writer->template get_ref<const std::string&>().empty()))
	{
		return "Scene engine_version must be a non-empty string.";
	}
	return {};
}


template<typename Json>
void stampSceneVersion(Json& document)
{
	document["format_version"] = kSceneFormatVersion;
	document["engine_version"] = core::getEngineVersion().text;
}

}  // namespace scene
