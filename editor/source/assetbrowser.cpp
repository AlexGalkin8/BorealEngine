#include "editorworkspace.h"

#include <imgui.h>

#include <chrono>
#include <algorithm>
#include <cctype>
#include <exception>


namespace editor {

static bool matchesFilter(std::string_view text, std::string_view query)
{
	return std::search(text.begin(), text.end(), query.begin(), query.end(), [](unsigned char a, unsigned char b)
	{
		return std::tolower(a) == std::tolower(b);
	}) != text.end();
}


void EditorWorkspace::drawAssetBrowser(scene::Scene& scene)
{
	if (!asset_browser_visible_)
	{
		return;
	}
	ImGui::SetNextWindowSize({ 760.f * dpi_scale_, 490.f * dpi_scale_ }, ImGuiCond_FirstUseEver);
	if (!ImGui::Begin("Asset Browser", &asset_browser_visible_))
	{
		ImGui::End();
		return;
	}
	ImGui::BeginDisabled(asset_scan_.valid());
	const bool refresh = ImGui::Button("Refresh");
	ImGui::EndDisabled();
	ImGui::SetItemTooltip("Index project assets and create missing .meta files alongside their sources.");
	try
	{
		if (asset_scan_.valid() && asset_scan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			asset_registry_ = asset_scan_.get();
		}
		if (!asset_scan_.valid() && (refresh || asset_refresh_pending_))
		{
			asset_refresh_pending_ = false;
			asset_scan_error_.clear();
			asset_scan_ = std::async(std::launch::async, [root = data_root_]
			{
				asset::AssetRegistry registry;
				registry.scan(root, asset::EScanMode::kImport);
				return registry;
			});
		}
	}
	catch (const std::exception& error)
	{
		asset_scan_error_ = error.what();
		asset_registry_.reset();
	}
	ImGui::SameLine();
	if (asset_scan_.valid())
	{
		ImGui::TextDisabled("Indexing project assets...");
	}
	else if (!asset_scan_error_.empty())
	{
		ImGui::TextWrapped("Indexing failed. %s", asset_scan_error_.c_str());
	}
	else if (asset_registry_)
	{
		ImGui::Text("%zu assets    %zu issues", asset_registry_->records().size(), asset_registry_->diagnostics().size());
	}
	if (!asset_registry_ || asset_scan_.valid())
	{
		ImGui::End();
		return;
	}
	const auto& registry = *asset_registry_;
	if (!registry.diagnostics().empty() && ImGui::CollapsingHeader("Import issues"))
	{
		ImGui::BeginChild("Issues", { 0, ImGui::GetTextLineHeightWithSpacing() * 5.f });
		for (const auto& issue : registry.diagnostics())
		{
			ImGui::TextWrapped("%s", issue.c_str());
		}
		ImGui::EndChild();
	}
	ImGui::SetNextItemWidth(-1.f);
	ImGui::InputTextWithHint("##Filter", "Filter by name, type or GUID", asset_filter_.data(), asset_filter_.size());
	ImGui::BeginChild("Sources", { ImGui::GetContentRegionAvail().x * 0.58f, 0 });
	if (ImGui::BeginTable("Assets", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
	{
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 74.f * dpi_scale_);
		ImGui::TableSetupColumn("Source");
		ImGui::TableHeadersRow();
		for (const auto& [guid, record] : registry.records())
		{
			const auto path = asset::assetPathText(record.relative_path);
			const auto type = asset::translateAssetTypeToString(record.metadata.type);
			const std::string id = guid.toString();
			const char* query = asset_filter_.data();
			if (*query && !matchesFilter(path, query) && !matchesFilter(type, query) && !matchesFilter(id, query))
			{
				continue;
			}
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(type.data());
			ImGui::TableNextColumn();
			ImGui::PushID(id.c_str());
			if (ImGui::Selectable(path.c_str(), asset_selection_ == guid, ImGuiSelectableFlags_SpanAllColumns))
			{
				asset_selection_ = guid;
			}
			ImGui::SetItemTooltip("%s", path.c_str());
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	ImGui::EndChild();
	ImGui::SameLine();
	ImGui::BeginChild("Asset details");
	if (const auto* selected = registry.find(asset_selection_))
	{
		ImGui::TextWrapped("%s", asset::assetPathText(selected->relative_path).c_str());
		ImGui::TextDisabled("Source GUID");
		ImGui::TextWrapped("%s", asset_selection_.toString().c_str());
		if (ImGui::Button("Copy GUID"))
		{
			ImGui::SetClipboardText(asset_selection_.toString().c_str());
		}
		if (selected->metadata.type == asset::EAssetType::kModel)
		{
			ImGui::SameLine();
			if (ImGui::Button("Place model") && loadPlacementModel(scene, registry.root() / selected->relative_path))
			{
				terrain_editor_active_ = false;
				foliage_editor_active_ = false;
				place_objects_active_ = true;
				debug_view_ = render::EDebugRenderView::kFinal;
				isolate_selected_mesh_ = false;
				gesture_open_ = false;
				asset_browser_visible_ = false;
			}
			if (!placement_error_.empty())
			{
				ImGui::TextWrapped("%s", placement_error_.c_str());
			}
		}
		ImGui::SeparatorText("Import settings");
		ImGui::TextWrapped("%s", selected->metadata.import_settings_json.c_str());
		ImGui::SeparatorText("Dependencies");
		for (const auto& path : selected->dependencies)
		{
			const auto* dependency = registry.find(path);
			if (ImGui::Selectable(asset::assetPathText(path).c_str(), false, dependency ? 0 : ImGuiSelectableFlags_Disabled))
			{
				asset_selection_ = dependency->metadata.guid;
			}
		}
		ImGui::SeparatorText("Referenced by");
		ImGui::PushID("Reverse");
		for (const auto& id : selected->referenced_by)
		{
			if (ImGui::Selectable(asset::assetPathText(registry.find(id)->relative_path).c_str()))
			{
				asset_selection_ = id;
			}
		}
		ImGui::PopID();
	}
	else
	{
		ImGui::TextDisabled("Select an asset to inspect its references.");
	}
	ImGui::EndChild();
	ImGui::End();
}

}  // namespace editor
