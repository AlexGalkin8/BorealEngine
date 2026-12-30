#pragma once

#include <filesystem>
#include <string>


namespace editor {

// Returns a user-facing error on failure. Opening a project never rewrites it.
std::wstring readProjectSettings(const std::filesystem::path& project, std::filesystem::path& settings);
bool writeNewProjectDescriptor(const std::filesystem::path& project);
bool setStartupLevel(const std::filesystem::path& path, const std::string& name);

}  // namespace editor
