#pragma once

#include <engine/asset/compression.h>

#include <cstddef>
#include <span>
#include <vector>


namespace asset::file {

enum class ECodec : uint32_t
{
	kStore = 0,
	kLz4 = 1,
	kZstd = 2,
};

struct EncodedBlock
{
	ECodec codec = ECodec::kStore;
	std::vector<std::byte> bytes;
};

EncodedBlock compress(std::span<const std::byte> input, ECompressionPolicy policy);
bool decompress(ECodec codec, std::span<const std::byte> input, std::span<std::byte> output);

}  // namespace asset::file
