#pragma once

#include <filesystem>
#include <string_view>


namespace editor
{

std::filesystem::path getEditorDataPath(const wchar_t* filename);
int runProjectBrowser(std::wstring_view command_line);

} // namespace editor
