#include <engine/core/asset/hdrimageloader.h>

#include "../../../third_party/tinygltf/source/stb_image.h"

#include <limits>
#include <memory>


namespace asset {

LoadedHdrImage loadHdrImage(const std::string& path)
{
	if (!stbi_is_hdr(path.c_str()))
	{
		return {};
	}

	int width = 0;
	int height = 0;
	const std::unique_ptr<float, decltype(&stbi_image_free)> pixels(
		stbi_loadf(path.c_str(), &width, &height, nullptr, STBI_rgb_alpha), stbi_image_free);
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
