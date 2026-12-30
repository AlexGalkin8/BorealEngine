#pragma once

#define JSON_NOEXCEPTION
#include <json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <windows.h>


namespace editor::jsonfile {

inline nlohmann::ordered_json read(const std::filesystem::path& path)
{
	std::ifstream input(path, std::ios::binary);
	if (!input) return nullptr;
	return nlohmann::ordered_json::parse(input, nullptr, false);
}


inline bool replace(const std::filesystem::path& path, const nlohmann::ordered_json& document)
{
	std::filesystem::path temporary = path;
	temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
	std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
	if (!output) return false;
	output << document.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace) << '\n';
	output.close();
	if (output && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		return true;
	}

	std::error_code error;
	std::filesystem::remove(temporary, error);
	return false;
}

}  // namespace editor::jsonfile
