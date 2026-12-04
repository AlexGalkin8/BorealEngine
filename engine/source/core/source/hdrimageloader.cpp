#include <engine/core/asset/hdrimageloader.h>
#include <engine/core/utility/utility.h>

#include "../../../third_party/tinygltf/source/stb_image.h"

#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>


namespace asset {

LoadedHdrImage loadHdrImage(const std::string& path)
{
	const std::filesystem::path image_path(utility::translateStringToWString(path));
	std::ifstream file(image_path, std::ios::binary | std::ios::ate);
	const std::streamoff file_size = file.tellg();
	if (file_size <= 0 || file_size > std::numeric_limits<int>::max())
	{
		return {};
	}

	std::vector<stbi_uc> encoded(static_cast<size_t>(file_size));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char*>(encoded.data()), file_size) ||
		!stbi_is_hdr_from_memory(encoded.data(), static_cast<int>(file_size)))
	{
		return {};
	}

	int width = 0;
	int height = 0;
	const std::unique_ptr<float, decltype(&stbi_image_free)> pixels(
		stbi_loadf_from_memory(encoded.data(), static_cast<int>(file_size), &width, &height, nullptr, STBI_rgb_alpha), stbi_image_free);
	if (!pixels || width <= 0 || height <= 0)
	{
		return {};
	}

	const uint64_t pixel_count = static_cast<uint64_t>(width) * height * STBI_rgb_alpha;
	if (pixel_count > std::numeric_limits<uint32_t>::max() / sizeof(float))
	{
		return {};
	}

	return { static_cast<uint32_t>(width), static_cast<uint32_t>(height),
		std::vector<float>(pixels.get(), pixels.get() + static_cast<size_t>(pixel_count)) };
}

}  // namespace asset
