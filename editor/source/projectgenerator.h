#pragma once

#include <filesystem>
#include <string_view>


namespace editor
{

bool canGenerateSolution(const std::filesystem::path& editor_directory);
std::wstring_view generateProject(const std::filesystem::path& project, const std::filesystem::path& editor_directory);

} // namespace editor
