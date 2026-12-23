#include "gpumemorybreakdown.hpp"
#include "widgets.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <numeric>
#include <utility>


namespace engine {

namespace {

constexpr std::array kGroupNames{
	"Other", "Geometry", "Material textures", "Environment", "Frame targets", "Culling", "Direct lighting",
	"Shadows", "Ambient occlusion", "Indirect diffuse", "Reflections", "BVH / scene", "Ray tracing (shared)",
	"Denoisers", "Post-processing", "UI / viewport"
};
static_assert(kGroupNames.size() == static_cast<size_t>(render::EGpuMemoryGroup::kCount));


void drawResource(const render::GpuMemoryEntry& entry, bool marked, bool released)
{
	ImGui::TableNextRow();
	ImGui::TableNextColumn();
	if (released)
	{
		ImGui::TextColored(kNormalMetricColor, "  #%llu", entry.id);
	}
	else
	{
		ImGui::TextDisabled("  #%llu", entry.id);
	}
	ImGui::SameLine();
	ImGui::TextUnformatted(entry.name.c_str());
	if (ImGui::BeginItemTooltip())
	{
		ImGui::TextUnformatted(entry.name.c_str());
		ImGui::Text("ID %llu    %llu bytes", entry.id, entry.bytes);
		if (entry.width) ImGui::Text("%ux%u, %u mip levels", entry.width, entry.height, entry.mip_count);
		if (entry.retirement_fence)
		{
			ImGui::Text("Retirement fence: %llu", entry.retirement_fence);
		}
		ImGui::EndTooltip();
	}
	ImGui::TableNextColumn();
	ImGui::TextDisabled("%s", entry.width ? "Tex" : "Buf");
	ImGui::TableNextColumn();
	ImGui::Text("%.2f", entry.bytes / kBytesPerMiB);
	ImGui::TableNextColumn();
	if (entry.retirement_fence)
	{
		ImGui::TextDisabled("F%llu", entry.retirement_fence);
		ImGui::SetItemTooltip("Known retirement fence, possibly assigned after the peak.");
	}
	if (marked)
	{
		ImGui::TableNextColumn();
	}
	ImGui::TableNextColumn();
	if (released)
	{
		ImGui::TextColored(kNormalMetricColor, "Released");
	}
	else if (entry.width)
	{
		ImGui::TextDisabled("%ux%u", entry.width, entry.height);
		ImGui::SetItemTooltip("%u mip levels", entry.mip_count);
	}
}

}  // namespace


void GpuMemoryBreakdown::sample(const render::GpuResourceManager& resources)
{
	auto live = resources.getGpuMemoryBreakdown();
	live_ids_.clear();
	for (const auto& entry : live)
	{
		live_ids_.insert(entry.id);
	}
	live_.update(std::move(live));
	auto peak = resources.getGpuMemoryPeak();
	group_peaks_ = peak.group_peaks;
	last_submission_ = peak.last_submission;
	peak_.update(std::move(peak.entries));
}


void GpuMemoryBreakdown::Snapshot::update(std::vector<render::GpuMemoryEntry> entries)
{
	bytes = 0;
	totals.fill(0);
	for (auto& group : groups)
	{
		group.clear();
	}
	for (auto& entry : entries)
	{
		const size_t index = static_cast<size_t>(entry.group);
		bytes += entry.bytes;
		totals[index] += entry.bytes;
		groups[index].push_back(std::move(entry));
	}
	for (auto& group : groups)
	{
		std::sort(group.begin(), group.end(), [](const auto& a, const auto& b)
		{
			return a.bytes != b.bytes ? a.bytes > b.bytes : a.id < b.id;
		});
	}
}


void GpuMemoryBreakdown::draw(render::GpuResourceManager& resources, uint64_t default_heap_bytes, bool& show_peak, char (&search)[96])
{
	ImGui::SeparatorText("GPU Memory Breakdown");
	ImGui::SetItemTooltip("Live DEFAULT heap allocations, including resources waiting for GPU completion. Shared allocations count once.");
	if (drawProfileButton("Live", !show_peak)) { show_peak = false; ImGui::MarkIniSettingsDirty(); }
	ImGui::SameLine();
	if (drawProfileButton("At peak", show_peak)) { show_peak = true; ImGui::MarkIniSettingsDirty(); }
	ImGui::SetItemTooltip("Allocations present at the highest combined DEFAULT usage. Names and retirement fences can be recorded later.");
	ImGui::SameLine();
	if (drawProfileButton("Reset Peaks##GPU"))
	{
		resources.resetGpuMemoryPeaks();
		sample(resources);
	}
	ImGui::SetItemTooltip("Restart global and subsystem peaks at current usage. Keep the baseline.");
	ImGui::SameLine();
	ImGui::Text("Live %.2f MiB    Peak %.2f MiB", live_.bytes / kBytesPerMiB, peak_.bytes / kBytesPerMiB);
	ImGui::SetItemTooltip("Last direct submission before the peak: %llu", last_submission_);
	const auto& snapshot = show_peak ? peak_ : live_;
	const auto& groups = snapshot.groups;
	const auto& totals = snapshot.totals;
	const auto bytes = snapshot.bytes;
	if (!show_peak && bytes != default_heap_bytes)
	{
		ImGui::TextColored(kElevatedMetricColor, "Allocator gap %+.2f MiB", (double(default_heap_bytes) - double(bytes)) / kBytesPerMiB);
		ImGui::SetItemTooltip("DEFAULT heap minus tracked resources. Direct allocations or concurrent updates may cause a difference.");
		ImGui::SameLine();
	}
	ImGui::SetNextItemWidth(-1.0f);
	if (ImGui::InputTextWithHint("##ResourceSearch", "Find subsystem or resource", search, sizeof(search))) ImGui::MarkIniSettingsDirty();
	ImGui::SetItemTooltip("Search expands matching groups. Totals and baseline changes always include the entire group.");

	const bool marked = !show_peak && baseline_.has_value();
	const auto flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
	if (!ImGui::BeginTable(marked ? "GPU resources delta" : "GPU resources", marked ? 6 : 5, flags, ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 15)))
	{
		return;
	}
	ImGui::TableSetupScrollFreeze(0, 1);
	ImGui::TableSetupColumn("Subsystem / resource", ImGuiTableColumnFlags_WidthStretch);
	ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Count  ").x);
	ImGui::TableSetupColumn(show_peak ? "At peak" : "Live MiB", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("00000.00 ").x);
	ImGui::TableSetupColumn("Peak MiB", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("00000.00 ").x);
	if (marked)
	{
		ImGui::TableSetupColumn("Delta MiB", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("+00000.00 ").x);
	}
	ImGui::TableSetupColumn(show_peak ? "Share / state" : "Share / size", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Share / state    ").x);
	ImGui::TableHeadersRow();

	std::array<size_t, kGroupCount> order;
	std::iota(order.begin(), order.end(), size_t{ 0 });
	std::stable_sort(order.begin(), order.end(), [&totals](size_t a, size_t b) { return totals[a] > totals[b]; });
	bool found = false;
	for (size_t index : order)
	{
		const auto& group = groups[index];
		const uint64_t previous = marked ? (*baseline_)[index] : 0;
		const char* name = kGroupNames[index];
		const bool all = !search[0] || ImStristr(name, nullptr, search, nullptr);
		const auto matches = [&search](const auto& entry) { return ImStristr(entry.name.c_str(), nullptr, search, nullptr) != nullptr; };
		if ((group.empty() && !previous && !group_peaks_[index]) || (!all && std::none_of(group.begin(), group.end(), matches)))
		{
			continue;
		}
		found = true;
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		const bool expanded = search[0] || ImGui::TreeNodeEx(name, ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
		if (search[0])
		{
			ImGui::TextUnformatted(name);
		}
		ImGui::TableNextColumn();
		ImGui::Text("%zu", group.size());
		ImGui::TableNextColumn();
		ImGui::Text("%.2f", totals[index] / kBytesPerMiB);
		ImGui::TableNextColumn();
		ImGui::Text("%.2f", group_peaks_[index] / kBytesPerMiB);
		ImGui::SetItemTooltip("Independent subsystem maximum. Different groups can peak at different times.");
		if (marked)
		{
			ImGui::TableNextColumn();
			const double delta = (double(totals[index]) - double(previous)) / kBytesPerMiB;
			if (delta == 0.0)
			{
				ImGui::TextDisabled("0.00");
			}
			else
			{
				ImGui::TextColored(delta > 0 ? kElevatedMetricColor : kNormalMetricColor, "%+.2f", delta);
			}
			ImGui::SetItemTooltip("Baseline %.2f MiB", previous / kBytesPerMiB);
		}
		ImGui::TableNextColumn();
		const float share = bytes ? float(totals[index]) / float(bytes) : 0.0f;
		const char* overlay = share > 0.0f && share < 0.01f ? "<1%" : nullptr;
		ImGui::ProgressBar(share, ImVec2(-1.0f, ImGui::GetTextLineHeight()), overlay);
		if (expanded && all)
		{
			ImGuiListClipper clipper;
			clipper.Begin(static_cast<int>(group.size()));
			while (clipper.Step())
			{
				for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
				{
					drawResource(group[i], marked, show_peak && !live_ids_.contains(group[i].id));
				}
			}
		}
		else if (expanded)
		{
			for (const auto& entry : group)
			{
				if (matches(entry))
				{
					drawResource(entry, marked, show_peak && !live_ids_.contains(entry.id));
				}
			}
		}
	}
	if (!found)
	{
		ImGui::TableNextColumn();
		ImGui::TextDisabled("No matching resources");
	}
	ImGui::EndTable();
}

}  // namespace engine
