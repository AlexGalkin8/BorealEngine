#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>


namespace asset {

struct Guid
{
	std::array<uint8_t, 16> bytes{};

	static std::optional<Guid> generate();
	static std::optional<Guid> parse(std::string_view text);
	std::string toString() const;
	bool isValid() const { return *this != Guid{}; }
	auto operator<=>(const Guid&) const = default;
};

// Zero identifies the source itself. Imported products share its GUID and use stable nonzero IDs.
struct AssetId
{
	Guid guid;
	uint32_t sub_id = 0;

	bool isValid() const { return guid.isValid(); }
	auto operator<=>(const AssetId&) const = default;
};

}  // namespace asset
