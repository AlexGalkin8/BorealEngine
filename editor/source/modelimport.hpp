#pragma once

#include <filesystem>
#include <string>

namespace editor {

struct ModelImportOptions
{
	bool materials = true;
	bool lights = true;
	float scale = 1.f;
	int pivot = 0;
};

bool importModel(const std::filesystem::path& source, const std::filesystem::path& destination,
	const ModelImportOptions& options, std::string& error);

}  // namespace editor
