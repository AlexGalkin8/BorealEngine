#include "editorworkspace.h"
#include "assetpreview.hpp"
#include <engine/asset/materialasset.h>
#include <engine/asset/textureasset.h>
#include <engine/asset/meshasset.h>
#include <engine/core/utility/log.h>
#include <cmath>

#include <imgui.h>

#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>


namespace editor {

static bool matchesFilter(std::string_view text, std::string_view query)
{
	return std::search(text.begin(), text.end(), query.begin(), query.end(), [](unsigned char a, unsigned char b)
	{
		return std::tolower(a) == std::tolower(b);
	}) != text.end();
}


namespace fs = std::filesystem;

namespace {

constexpr ImU32 kFolder = IM_COL32(236, 184, 92, 255);

void folderIcon(ImVec2 p, float w)
{
	auto* draw = ImGui::GetWindowDrawList();
	const auto point = [&](float x, float y) { return ImVec2{ p.x + x * w, p.y + y * w }; };
	draw->AddRectFilled(point(0.f, .14f), point(.43f, .44f), IM_COL32(188, 126, 54, 255), w * .05f);
	draw->AddRectFilled(point(0.f, .24f), point(1.f, .86f), IM_COL32(188, 126, 54, 255), w * .05f);
	draw->AddRectFilled(point(.06f, .30f), point(.94f, .59f), IM_COL32(251, 227, 179, 255), w * .03f);
	draw->AddRectFilled(point(0.f, .36f), point(1.f, .88f), kFolder, w * .05f);
}


struct Tile
{
	fs::path path;
	asset::AssetId id;
	asset::EAssetType type;
	const char* label;
	ImU32 color;

	bool folder() const { return !id.isValid(); }
};


void paintTile(const Tile& item, ImVec2 p, ImVec2 size, bool selected, const preview::Thumbnail* image)
{
	auto* draw = ImGui::GetWindowDrawList();
	const bool hover = ImGui::IsItemHovered();
	const float x = p.x + size.x;
	const float y = p.y + size.y;
	const float edge = ImGui::GetTextLineHeight();
	const float split = y - 3.f * edge;
	const float side = std::floor(std::min(size.x, split - p.y) - 8.f);
	const ImVec2 center{ (x + p.x) * .5f, (p.y + split) * .5f };
	draw->AddRectFilled(p, { x, y }, selected ? IM_COL32(42, 90, 128, 255) :
		hover ? IM_COL32(56, 68, 83, 255) : IM_COL32(36, 44, 55, 255), 5.f);
	draw->AddRectFilled({ p.x + 1, p.y + 1 }, { x - 1, split }, IM_COL32(20, 26, 34, 255), 4.f);
	if (item.folder()) folderIcon({ center.x - side * .4f, center.y - side * .4f }, side * .8f);
	else if (image && !image->empty()) preview::paint(*image, { center.x - side * .5f, center.y - side * .5f }, side);
	else
	{
		const auto label = image ? asset::assetPathText(item.path.extension()) : "...";
		const auto width = ImGui::CalcTextSize(label.c_str()).x;
		draw->AddText({ center.x - width * .5f, center.y - edge * .5f }, item.color, label.c_str());
	}
	draw->AddRectFilled({ p.x + 1, split - 2 }, { x - 1, split }, item.color);
	auto name = asset::assetPathText(item.folder() ? item.path.filename() : item.path.stem());
	if (ImGui::CalcTextSize(name.c_str()).x > size.x - 12.f)
	{
		const auto limit = size.x - 12.f - ImGui::CalcTextSize("...").x;
		size_t end = 0;
		while (end < name.size())
		{
			size_t next = end + 1;
			while (next < name.size() && (name[next] & 0xc0) == 0x80) ++next;
			if (ImGui::CalcTextSize(name.data(), name.data() + next).x > limit) break;
			end = next;
		}
		name.resize(end);
		name += "...";
	}
	draw->AddText({ p.x + 7, split + edge * .35f }, IM_COL32_WHITE, name.c_str());
	draw->AddText({ p.x + 7, split + edge * 1.57f }, item.color, item.label);
	if (selected || hover) draw->AddRect(p, { x, y }, selected ? IM_COL32(88, 186, 252, 255) :
		IM_COL32(122, 145, 175, 255), 5.f, 0, 1.5f);
}

}  // namespace


void EditorWorkspace::navigateAssets(const fs::path& folder)
{
	asset_folder_ = folder;
	asset_filter_.front() = 0;
	asset_scroll_reset_ = true;
	selected_folder_.clear();
	asset_selection_ = {};
	product_selection_ = {};
}


void EditorWorkspace::drawAssetControls(bool open_menu)
{
	const auto& registry = asset_index_->registry;
	const auto clear_selection = [&]
	{
		selected_folder_.clear();
		asset_selection_ = {};
		product_selection_ = {};
	};
	std::filesystem::path selection = selected_folder_;
	if (const auto* record = registry.find(asset_selection_)) selection = record->relative_path;
	if (product_selection_.isValid())
	{
		for (const auto* products : { &registry.meshProducts(), &registry.materialProducts(), &registry.textureProducts() })
			if (const auto it = products->find(product_selection_); it != products->end()) selection = it->second;
	}
	const bool editable = !asset_index_->folders.empty() && active_level_path_.extension() == ".bscene";
	const bool can_change = editable && (!selected_folder_.empty() || asset_index_->files.contains(selection));
	std::optional<EAssetOperation> action;
	const auto start = [&](EAssetOperation operation)
	{
		asset_operation_ = operation;
		operation_source_ = selection;
		operation_folder_ = operation == EAssetOperation::kNewFolder ?
			(selected_folder_.empty() ? asset_folder_ : selected_folder_) : selection.parent_path();
		const auto name = operation == EAssetOperation::kNewFolder ? std::string("New Folder") :
			asset::assetPathText(selected_folder_.empty() ? selection.stem() : selection.filename());
		std::snprintf(asset_name_.data(), asset_name_.size(), "%s", name.c_str());
		asset_operation_message_.clear();
		ImGui::OpenPopup("Manage assets");
	};
	if (open_menu && editable) ImGui::OpenPopup("Asset actions");
	if (ImGui::BeginPopup("Asset actions"))
	{
		if (selection.extension() == ".bmodel" && ImGui::MenuItem("Open in Model Editor")) open_model_ = selection;
		if (ImGui::MenuItem("New Folder")) action = EAssetOperation::kNewFolder;
		if (!selection.empty())
		{
			ImGui::Separator();
			if (ImGui::MenuItem("Rename", nullptr, false, can_change)) action = EAssetOperation::kRename;
			if (ImGui::MenuItem("Move...", nullptr, false, can_change)) action = EAssetOperation::kMove;
			const bool unsaved = hasUnsavedChanges();
			if (ImGui::MenuItem("Delete...", nullptr, false, can_change && !unsaved)) action = EAssetOperation::kTrash;
			if (unsaved && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("Save the level before deleting assets.");
			if (ImGui::MenuItem("Show details")) asset_details_visible_ = true;
		}
		ImGui::EndPopup();
	}
	if (action) start(*action);
	ImGui::SetNextWindowSize({ 420.f * dpi_scale_, 0 }, ImGuiCond_Always);
	if (ImGui::BeginPopupModal("Manage assets", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		const bool create = asset_operation_ == EAssetOperation::kNewFolder;
		const bool move = asset_operation_ == EAssetOperation::kMove;
		const bool trash = asset_operation_ == EAssetOperation::kTrash;
		if (!create) ImGui::TextWrapped("%s", asset::assetPathText(operation_source_).c_str());
		bool submit = false;
		if (trash)
		{
			ImGui::TextWrapped("Move this item and its contents to .asset-trash? Referenced assets are protected.");
		}
		else if (move)
		{
			const auto label = [](const auto& path) { return "data/" + asset::assetPathText(path); };
			ImGui::SetNextItemWidth(-1.f);
			if (ImGui::BeginCombo("##Destination", label(operation_folder_).c_str()))
			{
				for (const auto& folder : asset_index_->folders)
					if (ImGui::Selectable(label(folder).c_str(), folder == operation_folder_)) operation_folder_ = folder;
				ImGui::EndCombo();
			}
		}
		else
		{
			if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
			ImGui::SetNextItemWidth(-1.f);
			submit = ImGui::InputText("##Name", asset_name_.data(), asset_name_.size(),
				ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
		}
		if (!asset_operation_message_.empty()) ImGui::TextWrapped("%s", asset_operation_message_.c_str());
		if (ImGui::Button(create ? "Create folder" : move ? "Move here" : trash ? "Move to trash" : "Rename") || submit)
		{
			auto name = move ? operation_source_.filename() : asset::assetPath(asset_name_.data());
			if (!create && !move && asset_index_->files.contains(operation_source_)) name += operation_source_.extension();
			const auto destination = operation_folder_ / name;
			std::filesystem::path recovery;
			const std::string_view entered_name(asset_name_.data());
			if (!editable || (trash && hasUnsavedChanges())) asset_operation_message_ = "Save the level first.";
			else if (!trash && (name.has_parent_path() || (!move && (entered_name.empty() || entered_name == "." || entered_name == ".."))))
			{
				asset_operation_message_ = "Enter one name.";
			}
			else asset_operation_message_ = changeAssetFile(*asset_index_, asset_operation_, operation_source_, destination, recovery);
			if (asset_operation_message_.empty())
			{
				if (trash)
				{
					clear_selection();
					asset_operation_message_ = "Recover from " + asset::assetPathText(recovery);
				}
				else
				{
					asset_folder_ = operation_folder_;
					asset_scroll_reset_ = true;
					asset_filter_.front() = 0;
					if (create || asset_index_->folders.contains(operation_source_))
					{
						clear_selection();
						selected_folder_ = destination;
					}
				}
				asset_refresh_pending_ = true;
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			asset_operation_message_.clear();
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}


static preview::Thumbnail buildPreview(const std::shared_ptr<const AssetFileIndex>& index, const fs::path& relative, asset::EAssetType type)
{
	try
	{
		return preview::build(index->registry, relative, type);
	}
	catch (const std::exception&)
	{
		return {};
	}
}


void EditorWorkspace::requestPreview(asset::AssetId id, const std::filesystem::path& relative, asset::EAssetType type)
{
	if (!asset_index_ || asset_scan_.valid() || asset_refresh_pending_ || preview_paused_ || preview_job_.valid() || thumbnails_.contains(id)) return;
	try
	{
		preview_job_ = std::async(std::launch::async, buildPreview, asset_index_, relative, type);
		preview_id_ = id;
		preview_generation_ = asset_generation_;
	}
	catch (const std::exception& error)
	{
		// Avoid retrying a failed launch for every visible tile on every frame.
		preview_paused_ = true;
		LOG_WARNING("Editor", "Could not start asset preview. Refresh the Asset Browser to retry. {}", error.what());
	}
}


void EditorWorkspace::drawAssetBrowser(scene::Scene& scene)
{
	const bool inspect_assets = active_level_path_.extension() == ".bscene" &&
		(!selection_.expired() || outliner_.model_roots.contains(selected_group_) || scene_selection_ == ESceneSelection::kEnvironment ||
			scene_selection_ == ESceneSelection::kTerrain || terrain_editor_active_);
	if (!asset_browser_visible_ && !inspect_assets && !asset_scan_.valid() && !preview_job_.valid()) return;
	try
	{
		if (asset_scan_.valid() && asset_scan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			asset_index_ = std::make_shared<AssetFileIndex>(asset_scan_.get());
			if (!asset_index_->folders.contains(asset_folder_)) asset_folder_.clear();
			if (!asset_index_->folders.contains(selected_folder_)) selected_folder_.clear();
			++asset_generation_;
			preview_paused_ = false;
			thumbnails_.clear();
		}
		if (!asset_scan_.valid() && asset_refresh_pending_ && (asset_browser_visible_ || inspect_assets))
		{
			asset_refresh_pending_ = false;
			asset_scan_error_.clear();
			asset_scan_ = std::async(std::launch::async, [root = data_root_, binary = active_level_path_.extension() == ".bscene"]
			{
				AssetFileIndex registry;
				registry.scan(root, binary ? asset::EScanMode::kReadOnly : asset::EScanMode::kImport);
				return registry;
			});
		}
	}
	catch (const std::exception& error)
	{
		asset_scan_error_ = error.what();
		asset_index_.reset();
	}
	if (preview_job_.valid() && preview_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
	{
		auto image = preview_job_.get();
		if (preview_generation_ == asset_generation_)
		{
			// Bound decoded previews to 32 MiB even for large product libraries.
			constexpr size_t capacity = (32u << 20) / (preview::kSide * preview::kSide * sizeof(uint32_t));
			if (thumbnails_.size() >= capacity) thumbnails_.clear();
			thumbnails_[preview_id_] = std::move(image);
		}
	}
	if (!asset_browser_visible_)
	{
		return;
	}
	const auto display = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowSize({ std::min(1040.f * dpi_scale_, display.x * .95f),
		std::min(680.f * dpi_scale_, display.y * .88f) }, ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowSizeConstraints({ 440.f * dpi_scale_, 310.f * dpi_scale_ }, { FLT_MAX, FLT_MAX });
	if (!ImGui::Begin("Asset Browser", &asset_browser_visible_))
	{
		ImGui::End();
		return;
	}
	ImGui::BeginDisabled(asset_scan_.valid());
	if (ImGui::Button("Refresh")) asset_refresh_pending_ = true;
	ImGui::EndDisabled();
	ImGui::SetItemTooltip("Refresh the project asset index.");
	ImGui::SameLine();
	if (asset_scan_.valid())
	{
		ImGui::TextDisabled("Indexing project assets...");
	}
	else if (!asset_scan_error_.empty())
	{
		ImGui::TextWrapped("Indexing failed. %s", asset_scan_error_.c_str());
	}
	else if (preview_paused_)
	{
		ImGui::TextWrapped("Previews paused. Click Refresh to retry.");
	}
	else if (asset_index_)
	{
		const auto& index = asset_index_->registry;
		const size_t total = index.records().size() + index.meshProducts().size() + index.materialProducts().size() + index.textureProducts().size();
		ImGui::Text("%zu assets    %zu issues", total, index.diagnostics().size());
	}
	if (!asset_index_ || asset_scan_.valid())
	{
		ImGui::End();
		return;
	}
	const auto& registry = asset_index_->registry;
	if (!registry.diagnostics().empty() && ImGui::CollapsingHeader("Import issues"))
	{
		ImGui::BeginChild("Issues", { 0, ImGui::GetTextLineHeightWithSpacing() * 5.f });
		for (const auto& issue : registry.diagnostics())
		{
			ImGui::TextWrapped("%s", issue.c_str());
		}
		ImGui::EndChild();
	}
	const bool browsing = !asset_index_->folders.empty();
	const float line = ImGui::GetFrameHeight();
	const float gap = ImGui::GetStyle().ItemSpacing.x;
	const float width = ImGui::GetContentRegionAvail().x;
	if (browsing)
	{
		ImGui::BeginDisabled(asset_folder_.empty());
		if (ImGui::Button("Up")) navigateAssets(asset_folder_.parent_path());
		ImGui::EndDisabled();
		if (active_level_path_.extension() == ".bscene")
		{
			ImGui::SameLine();
			if (ImGui::Button("Import...")) chooseModelImport();
		}
		ImGui::SameLine();
		ImGui::BeginChild("Path", { std::max(70.f, ImGui::GetContentRegionAvail().x - width * .31f - 6.f * line), line },
			0, ImGuiWindowFlags_NoScrollbar);
		if (ImGui::Button("data")) navigateAssets({});
		fs::path path;
		for (const auto& part : fs::path(asset_folder_))
		{
			path /= part;
			ImGui::SameLine();
			ImGui::TextDisabled("/");
			ImGui::SameLine();
			ImGui::PushID(asset::assetPathText(path).c_str());
			if (ImGui::Button(asset::assetPathText(part).c_str())) navigateAssets(path);
			ImGui::PopID();
		}
		if (asset_scroll_reset_) ImGui::SetScrollHereX(1.f);
		ImGui::EndChild();
		ImGui::SameLine();
	}
	ImGui::SetNextItemWidth(std::max(66.f, ImGui::GetContentRegionAvail().x - 5.7f * line));
	if (ImGui::InputTextWithHint("##Filter", "Search all assets", asset_filter_.data(), asset_filter_.size()))
	{
		selected_folder_.clear();
		asset_selection_ = {};
		product_selection_ = {};
		asset_scroll_reset_ = true;
	}
	ImGui::SameLine();
	ImGui::Checkbox("Details", &asset_details_visible_);
	bool open_menu = false;
	const auto selectFolder = [&](const fs::path& folder)
	{
		selected_folder_ = folder;
		asset_selection_ = {};
		product_selection_ = {};
	};
	const auto height = std::max(64.f, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing());
	if (browsing)
	{
		ImGui::BeginChild("Folders", { std::clamp(width * .22f, 125.f * dpi_scale_, 240.f * dpi_scale_), height },
			ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
		ImGui::TextDisabled("FOLDERS");
		const auto& folders = asset_index_->folders;
		const auto branch = [&](const auto& self, const fs::path& folder) -> void
		{
			auto child = folders.upper_bound(folder);
			const bool leaf = child == folders.end() || child->parent_path() != folder;
			const bool selected = folder == asset_folder_;
			const auto label = folder.empty() ? std::string("data") : asset::assetPathText(folder.filename());
			auto flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow;
			if (leaf) flags |= ImGuiTreeNodeFlags_Leaf;
			if (selected) flags |= ImGuiTreeNodeFlags_Selected;
			if (folder.empty()) flags |= ImGuiTreeNodeFlags_DefaultOpen;
			if (asset_scroll_reset_ && !selected && std::mismatch(folder.begin(), folder.end(),
				asset_folder_.begin(), asset_folder_.end()).first == folder.end()) ImGui::SetNextItemOpen(true);
			const auto pos = ImGui::GetCursorScreenPos();
			const bool expanded = ImGui::TreeNodeEx(label.c_str(), flags, "        %s", label.c_str());
			folderIcon({ pos.x + ImGui::GetTextLineHeight() + ImGui::GetStyle().FramePadding.x, pos.y }, ImGui::GetTextLineHeight());
			if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) navigateAssets(folder);
			if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
			{
				if (folder.empty()) navigateAssets({});
				else selectFolder(folder);
				open_menu = true;
			}
			if (expanded)
			{
				for (; child != folders.end(); ++child)
				{
					if (!folder.empty() && std::mismatch(folder.begin(), folder.end(),
						child->begin(), child->end()).first != folder.end()) break;
					if (child->parent_path() == folder) self(self, *child);
				}
				ImGui::TreePop();
			}
		};
		branch(branch, {});
		ImGui::EndChild();
		ImGui::SameLine();
	}

	const char* query = asset_filter_.data();
	const bool global = !browsing || *query;
	std::vector<Tile> items;
	const auto add = [&](const fs::path& path, asset::AssetId id, asset::EAssetType type, const char* label, ImU32 color)
	{
		if (!global && path.parent_path() != asset_folder_) return;
		if (*query && !matchesFilter(asset::assetPathText(path), query) && !matchesFilter(label, query) &&
			(!id.isValid() || !matchesFilter(id.guid.toString(), query))) return;
		items.push_back({ path, id, type, label, color });
	};
	using Type = asset::EAssetType;
	for (const auto& folder : asset_index_->folders)
		if (!folder.empty()) add(folder, {}, Type::kUnknown, "Folder", kFolder);
	for (const auto& [guid, record] : registry.records())
	{
		const auto type = record.metadata.type;
		const auto& path = record.relative_path;
		if (type == Type::kScene) add(path, { guid }, type, "Level", IM_COL32(184, 152, 255, 255));
		else if (type == Type::kTexture) add(path, { guid }, type, "Texture", IM_COL32(99, 212, 190, 255));
		else if (type == Type::kModel) add(path, { guid }, type, "Model", IM_COL32(102, 187, 251, 255));
		else add(path, { guid }, type, "Material", IM_COL32(239, 139, 163, 255));
	}
	for (const auto& [id, path] : registry.meshProducts()) add(path, id, Type::kModel, "Mesh", IM_COL32(123, 162, 240, 255));
	for (const auto& [id, path] : registry.textureProducts()) add(path, id, Type::kTexture, "Texture", IM_COL32(99, 212, 190, 255));
	for (const auto& [id, path] : registry.materialProducts()) add(path, id, Type::kMaterial, "Material", IM_COL32(239, 139, 163, 255));
	std::ranges::sort(items, [](const Tile& a, const Tile& b)
	{
		if (a.folder() != b.folder()) return a.folder();
		return a.path < b.path;
	});
	const bool details = asset_details_visible_ && width > 610.f * dpi_scale_;
	const float inspector = details ? std::min(width * .29f, 300.f * dpi_scale_) : 0.f;
	ImGui::BeginChild("Files", { details ? -inspector - gap : 0.f, height }, ImGuiChildFlags_Borders);
	if (asset_scroll_reset_) ImGui::SetScrollY(0.f);
	asset_scroll_reset_ = false;
	const float available = std::max(80.f, ImGui::GetContentRegionAvail().x);
	const int columns = std::max(1, static_cast<int>((available + gap) / (122.f * dpi_scale_ + gap)));
	const float tile_width = std::floor((available + gap) / columns) - gap;
	const ImVec2 size{ tile_width, std::min(tile_width, 131.f * dpi_scale_) + 3.f * ImGui::GetTextLineHeight() };
	if (items.empty()) ImGui::TextDisabled(*query ? "No results" : "Empty folder");
	ImGuiListClipper rows;
	rows.Begin(static_cast<int>((items.size() + columns - 1) / columns), size.y + ImGui::GetStyle().ItemSpacing.y);
	while (rows.Step())
	{
		for (int row = rows.DisplayStart; row < rows.DisplayEnd; ++row)
		{
			for (int col = 0; col < columns; ++col)
			{
				const size_t i = row * columns + col;
				if (i >= items.size()) break;
				const auto& item = items[i];
				if (col) ImGui::SameLine();
				const auto pos = ImGui::GetCursorScreenPos();
				ImGui::PushID(static_cast<int>(i));
				ImGui::InvisibleButton("##tile", size);
				const bool right = ImGui::IsItemClicked(ImGuiMouseButton_Right);
				if (ImGui::IsItemClicked() || right)
				{
					selectFolder(item.folder() ? item.path : fs::path{});
					if (item.id.sub_id) product_selection_ = item.id;
					else asset_selection_ = item.id.guid;
					if (right) open_menu = true;
					else if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					{
						if (item.folder()) navigateAssets(item.path);
						else asset_details_visible_ = true;
					}
				}
				const bool selected = item.folder() ? selected_folder_ == item.path :
					(item.id.sub_id ? product_selection_ == item.id : asset_selection_ == item.id.guid);
				if (!item.folder() && ImGui::IsItemVisible()) requestPreview(item.id, item.path, item.type);
				const auto thumbnail = thumbnails_.find(item.id);
				paintTile(item, pos, size, selected, thumbnail == thumbnails_.end() ? nullptr : &thumbnail->second);
				ImGui::SetItemTooltip("%s", asset::assetPathText(item.path).c_str());
				ImGui::PopID();
			}
		}
	}
	if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() &&
		(ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Left)))
	{
		selectFolder({});
		open_menu = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
	}
	ImGui::EndChild();
	if (details)
	{
		ImGui::SameLine();
		ImGui::BeginChild("Asset details", { 0, height }, ImGuiChildFlags_Borders);
		if (!selected_folder_.empty())
		{
			ImGui::TextWrapped("%s", asset::assetPathText(selected_folder_).c_str());
			if (ImGui::Button("Open folder"))
			{
				navigateAssets(selected_folder_);
			}
		}
		else if (product_selection_.isValid())
		{
			const auto id = product_selection_;
			ImGui::TextWrapped("%s / %08x", id.guid.toString().c_str(), id.sub_id);
			const auto mesh = registry.meshProducts().find(id);
			const auto texture = registry.textureProducts().find(id);
			const auto material = registry.materialProducts().find(id);
			if (mesh != registry.meshProducts().end() || texture != registry.textureProducts().end())
			{
				const bool is_mesh = mesh != registry.meshProducts().end();
				const auto& relative = is_mesh ? mesh->second : texture->second;
				const auto path = registry.root() / relative;
				ImGui::TextWrapped("%s", asset::assetPathText(relative).c_str());
				if (is_mesh)
				{
					if (const auto info = asset::inspectMeshAsset(path))
						ImGui::Text("%u vertices / %u triangles", info->vertex_count, info->index_count / 3);
					if (ImGui::Button("Place mesh") && loadPlacementModel(scene, path))
					{
						terrain_editor_active_ = foliage_editor_active_ = false;
						place_objects_active_ = true;
						debug_view_ = render::EDebugRenderView::kFinal;
						isolate_selected_mesh_ = gesture_open_ = asset_browser_visible_ = false;
					}
					if (!placement_error_.empty()) ImGui::TextWrapped("%s", placement_error_.c_str());
				}
				else if (const auto info = asset::inspectTextureAsset(path))
					ImGui::Text("%u x %u / %u mips", info->width, info->height, info->mip_count);
				requestPreview(id, relative, is_mesh ? asset::EAssetType::kModel : asset::EAssetType::kTexture);
				if (const auto it = thumbnails_.find(id); it != thumbnails_.end())
				{
					preview::draw(it->second, std::min(ImGui::GetContentRegionAvail().x, 160.f * dpi_scale_));
				}
			}
			else if (material != registry.materialProducts().end())
			{
				if (const auto data = asset::readMaterialAsset(registry.root() / material->second))
				{
					ImGui::TextWrapped("%s", data->parameters.name.c_str());
					if (const auto it = thumbnails_.find(id); it != thumbnails_.end())
						preview::draw(it->second, std::min(ImGui::GetContentRegionAvail().x, 160.f * dpi_scale_));
					ImGui::SeparatorText("Textures");
					for (const auto& ref : data->textures)
					{
						if (!ref.isValid()) continue;
						const auto found = registry.textureProducts().find(ref);
						const auto* record = registry.find(ref.guid);
						if (ref.sub_id ? found == registry.textureProducts().end() :
							!record || !asset::isCookedTexture(record->relative_path))
						{
							ImGui::TextWrapped("Missing texture %s / %08x", ref.guid.toString().c_str(), ref.sub_id);
							continue;
						}
						const auto& relative = ref.sub_id ? found->second : record->relative_path;
						if (ImGui::Selectable(asset::assetPathText(relative).c_str()))
						{
							product_selection_ = ref.sub_id ? ref : asset::AssetId{};
							asset_selection_ = ref.sub_id ? asset::Guid{} : ref.guid;
						}
					}
				}
			}
		}
		else if (const auto* selected = registry.find(asset_selection_))
		{
			ImGui::TextWrapped("%s", asset::assetPathText(selected->relative_path).c_str());
			if (selected->metadata.type == asset::EAssetType::kScene) ImGui::TextDisabled("Managed by the level editor");
			ImGui::TextDisabled("Asset GUID");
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
			if (const auto it = thumbnails_.find({ asset_selection_ }); it != thumbnails_.end())
			{
				if (it->second.empty()) ImGui::TextDisabled("Preview unavailable");
				else preview::draw(it->second, std::min(ImGui::GetContentRegionAvail().x, 160.f * dpi_scale_));
			}
			else requestPreview({ asset_selection_ }, selected->relative_path, selected->metadata.type);
			ImGui::SeparatorText("Import settings");
			ImGui::TextWrapped("%s", selected->metadata.import_settings_json.c_str());
			ImGui::SeparatorText("Dependencies");
			for (const auto& path : selected->dependencies)
			{
				const auto* dependency = registry.find(path);
				if (!ImGui::Selectable(asset::assetPathText(path).c_str())) continue;
				if (dependency) asset_selection_ = dependency->metadata.guid;
				else if (path.extension() == ".bmesh")
				{
					if (const auto mesh = asset::inspectMeshAsset(registry.root() / path)) product_selection_ = mesh->id;
				}
				else if (path.extension() == ".bmat")
				{
					if (const auto material = asset::readMaterialAsset(registry.root() / path)) product_selection_ = material->id;
				}
				if (product_selection_.isValid()) asset_selection_ = {};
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
			ImGui::TextWrapped("Double-click a folder to open it. Select an asset to inspect its references.");
		}
		ImGui::EndChild();
	}
	drawAssetControls(open_menu);
	if (!asset_operation_message_.empty() && !ImGui::IsPopupOpen("Manage assets"))
	{
		ImGui::TextUnformatted(asset_operation_message_.c_str());
		ImGui::SetItemTooltip("%s", asset_operation_message_.c_str());
	}
	else ImGui::TextDisabled("%zu items    |    Double-click to open    |    Right-click for actions", items.size());
	ImGui::End();
}

}  // namespace editor
