#pragma once

#include <cstdint>
#include <string>
#include <vector>


namespace asset {

struct LoadedHdrImage
{
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<float> pixels;
};

LoadedHdrImage loadHdrImage(const std::string& path);

}  // namespace asset
