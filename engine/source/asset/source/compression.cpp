#include "compression.hpp"

#include <climits>
#include <lz4.h>
#include <zstd.h>


namespace asset::file {

namespace {

EncodedBlock encode(std::span<const std::byte> input, ECodec codec, int level = 0)
{
	const bool fast = codec == ECodec::kLz4;
	const auto capacity = fast ? size_t(LZ4_compressBound(static_cast<int>(input.size()))) : ZSTD_compressBound(input.size());
	EncodedBlock result;
	result.bytes.resize(capacity);
	size_t size = 0;
	if (fast)
	{
		const auto* source = reinterpret_cast<const char*>(input.data());
		size = LZ4_compress_default(source, reinterpret_cast<char*>(result.bytes.data()), int(input.size()), int(capacity));
	}
	else
	{
		size = ZSTD_compress(result.bytes.data(), capacity, input.data(), input.size(), level);
		if (ZSTD_isError(size)) return {};
	}
	if (!size || size > input.size() - 64 || size * 100 > input.size() * 95)
	{
		return {};
	}
	result.bytes.resize(size);
	result.codec = codec;
	return result;
}

}  // namespace


EncodedBlock compress(std::span<const std::byte> input, ECompressionPolicy policy)
{
	if (input.size() < 1024 || input.size() > LZ4_MAX_INPUT_SIZE || policy == ECompressionPolicy::kStore)
	{
		return {};
	}
	if (policy == ECompressionPolicy::kFast)
	{
		return encode(input, ECodec::kLz4);
	}
	auto zstd = encode(input, ECodec::kZstd, policy == ECompressionPolicy::kMaximum ? 9 : 3);
	if (policy == ECompressionPolicy::kAuto)
	{
		auto lz4 = encode(input, ECodec::kLz4);
		if (!lz4.bytes.empty() && (zstd.bytes.empty() || lz4.bytes.size() * 100 <= zstd.bytes.size() * 105))
		{
			return lz4;
		}
	}
	return zstd;
}


bool decompress(ECodec codec, std::span<const std::byte> input, std::span<std::byte> output)
{
	if (codec == ECodec::kLz4 && input.size() <= INT_MAX && output.size() <= LZ4_MAX_INPUT_SIZE)
	{
		const auto* source = reinterpret_cast<const char*>(input.data());
		return LZ4_decompress_safe(source, reinterpret_cast<char*>(output.data()), int(input.size()), int(output.size())) == int(output.size());
	}
	if (codec == ECodec::kZstd && ZSTD_getFrameContentSize(input.data(), input.size()) == output.size() &&
		ZSTD_findFrameCompressedSize(input.data(), input.size()) == input.size())
	{
		return ZSTD_decompress(output.data(), output.size(), input.data(), input.size()) == output.size();
	}
	return false;
}

}  // namespace asset::file
