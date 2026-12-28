#pragma once

#include <engine/asset/assetregistry.h>

#include <imgui.h>
#include <algorithm>
#include <span>


namespace editor::preview {

constexpr int kSide = 256;
using Thumbnail = std::vector<uint32_t>;

Thumbnail modelPreview(const asset::AssetRegistry& registry, std::span<const uint8_t> document);
Thumbnail build(const asset::AssetRegistry& registry, const std::filesystem::path& relative, asset::EAssetType type);


inline void paint(const Thumbnail& image, ImVec2 origin, float size)
{
	if (image.empty()) return;
	auto* list = ImGui::GetWindowDrawList();
	// Average covered texels at display resolution instead of emitting a quad per source texel.
	const int side = std::clamp(static_cast<int>(size + .5f), 1, kSide);
	const float step = size / side;
	const auto sample = [&](int x, int y)
	{
		if (side == kSide) return image[y * kSide + x];
		const int x0 = x * kSide / side, x1 = (x + 1) * kSide / side;
		const int y0 = y * kSide / side, y1 = (y + 1) * kSide / side;
		uint32_t r = 0, g = 0, b = 0, alpha = 0;
		for (int v = y0; v < y1; ++v)
		{
			for (int u = x0; u < x1; ++u)
			{
				const auto p = image[v * kSide + u];
				const auto a = p >> 24;
				r += (p & 255) * a;
				g += ((p >> 8) & 255) * a;
				b += ((p >> 16) & 255) * a;
				alpha += a;
			}
		}
		if (!alpha) return uint32_t{};
		return uint32_t(IM_COL32(r / alpha, g / alpha, b / alpha, alpha / ((x1 - x0) * (y1 - y0))));
	};
	for (int y = 0; y < side; ++y)
	{
		int first = 0;
		auto color = sample(0, y);
		for (int x = 1; x <= side; ++x)
		{
			const auto next = x == side ? 0u : sample(x, y);
			if (next == color) continue;
			if (color) list->AddRectFilled({ origin.x + first * step, origin.y + y * step },
				{ origin.x + x * step, origin.y + (y + 1) * step }, color);
			first = x;
			color = next;
		}
	}
}


inline void draw(const Thumbnail& image, float size)
{
	const auto origin = ImGui::GetCursorScreenPos();
	ImGui::Dummy({ size, size });
	if (ImGui::IsItemVisible()) paint(image, origin, size);
}

}  // namespace editor::preview
