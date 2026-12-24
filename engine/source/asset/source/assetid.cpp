#include <engine/asset/assetid.h>

#include <charconv>

#include <objbase.h>

#pragma comment(lib, "ole32.lib")


namespace asset {

std::optional<Guid> Guid::generate()
{
	GUID native{};
	if (FAILED(CoCreateGuid(&native)))
	{
		return std::nullopt;
	}

	// Store in text order, independently of the native GUID field layout.
	Guid result;
	for (unsigned i = 0; i < 4; ++i)
	{
		result.bytes[i] = static_cast<uint8_t>(native.Data1 >> (24 - i * 8));
	}
	result.bytes[4] = static_cast<uint8_t>(native.Data2 >> 8);
	result.bytes[5] = static_cast<uint8_t>(native.Data2);
	result.bytes[6] = static_cast<uint8_t>(native.Data3 >> 8);
	result.bytes[7] = static_cast<uint8_t>(native.Data3);
	for (unsigned i = 0; i < 8; ++i)
	{
		result.bytes[8 + i] = native.Data4[i];
	}
	return result;
}


std::optional<Guid> Guid::parse(std::string_view text)
{
	if (text.size() != 36)
	{
		return std::nullopt;
	}

	Guid result;
	const char* cursor = text.data();
	for (size_t i = 0; i < result.bytes.size(); ++i)
	{
		if ((i == 4 || i == 6 || i == 8 || i == 10) && *cursor++ != '-')
		{
			return std::nullopt;
		}
		const auto parsed = std::from_chars(cursor, cursor + 2, result.bytes[i], 16);
		if (parsed.ec != std::errc{} || parsed.ptr != cursor + 2)
		{
			return std::nullopt;
		}
		cursor += 2;
	}
	return result.isValid() ? std::optional(result) : std::nullopt;
}


std::string Guid::toString() const
{
	constexpr std::string_view kHex = "0123456789abcdef";
	std::string text;
	text.reserve(36);
	for (size_t i = 0; i < bytes.size(); ++i)
	{
		if (i == 4 || i == 6 || i == 8 || i == 10)
		{
			text += '-';
		}
		text += kHex[bytes[i] >> 4];
		text += kHex[bytes[i] & 15];
	}
	return text;
}

}  // namespace asset
