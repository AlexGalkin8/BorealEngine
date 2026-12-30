#include "editorworkspace.h"
#include "assetpreview.hpp"
#include "modelimport.hpp"

#include <engine/asset/sceneasset.h>
#include <engine/scene/sceneproducts.h>
#include <imgui.h>
#include <json.hpp>
#include <windows.h>


namespace editor {

namespace fs = std::filesystem;
using Json = nlohmann::json;

struct EditorWorkspace::ModelDocument
{
	fs::path relative;
	asset::ObjectDocument original;
	Json data;
	preview::Thumbnail image;
	std::string message;
	bool dirty = false;
	bool valid = false;
	bool refresh = true;

	bool save(const asset::AssetRegistry& registry)
	{
		const auto file = registry.root() / relative;
		const auto current = asset::readModelAsset(file);
		message = "File moved or changed. Reopen it before saving.";
		if (!current || current->id != original.id || current->document != original.document) return false;
		auto bytes = Json::to_cbor(data);
		message = "Invalid model or missing mesh, material or texture.";
		if (!scene::resolveSceneProducts(registry, { original.id, bytes })) return false;
		message = "Cannot save this model.";
		const auto id = asset::Guid::generate();
		if (!id) return false;
		const fs::path temp = file.parent_path() / (id->toString() + ".bmodel");
		if (!asset::writeModelAsset(temp, original.id, bytes)) return false;
		if (!MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			std::error_code ignored;
			fs::remove(temp, ignored);
			return false;
		}
		original.document = std::move(bytes);
		dirty = false;
		message = "Saved. Existing placements are unchanged.";
		return true;
	}

	void properties(const asset::AssetRegistry& registry)
	{
		auto& settings = data.at("settings");
		const auto vector = [&](Json& record, const char* key, const char* label, bool color = false)
		{
			if (!record.contains(key)) return;
			auto value = record.at(key).get<std::array<float, 3>>();
			if (color ? ImGui::ColorEdit3(label, value.data()) : ImGui::DragFloat3(label, value.data(), 0.01f))
			{
				record[key] = value;
				dirty = refresh = true;
			}
		};
		ImGui::SeparatorText("Mesh renderers");
		for (auto& actor : settings.at("models"))
		{
			ImGui::PushID(&actor);
			if (ImGui::CollapsingHeader(actor.value("actor_name", "Mesh").c_str(), ImGuiTreeNodeFlags_DefaultOpen))
			{
				const auto guid = asset::Guid::parse(actor.at("asset_id").get<std::string>()).value();
				const auto binding = [&](const char* label, const char* key, const auto& products, bool optional)
				{
					const auto slot = actor.at(key).get<uint32_t>();
					const auto it = products.find({ guid, slot });
					const auto name = it == products.end() ? std::string("Default") : asset::assetPathText(it->second.stem());
					if (!ImGui::BeginCombo(label, name.c_str())) return;
					if (optional && ImGui::Selectable("Default", slot == 0))
					{
						actor[key] = 0u;
						dirty = true;
					}
					for (const auto& [id, path] : products)
					{
						if (id.guid != guid) continue;
						ImGui::PushID(static_cast<int>(id.sub_id));
						if (ImGui::Selectable(asset::assetPathText(path.stem()).c_str(), slot == id.sub_id))
						{
							actor[key] = id.sub_id;
							refresh = dirty = true;
						}
						ImGui::PopID();
					}
					ImGui::EndCombo();
				};
				binding("Mesh", "mesh_id", registry.meshProducts(), false);
				binding("Material", "material_id", registry.materialProducts(), true);
				int mobility = actor.value("mobility", "static") == "movable";
				if (ImGui::Combo("Mobility", &mobility, "Static\0Movable\0"))
				{
					actor["mobility"] = mobility ? "movable" : "static";
					dirty = true;
				}
				vector(actor, "position", "Model position");
				vector(actor, "rotation_euler_degrees", "Rotation");
				vector(actor, "scale", "Scale");
			}
			ImGui::PopID();
		}
		ImGui::SeparatorText("Lights");
		for (const auto* key : { "point_lights", "area_lights" })
		{
			auto& lights = settings.at(key);
			for (size_t i = 0; i < lights.size(); ++i)
			{
				auto& light = lights.at(i);
				ImGui::PushID(&light);
				ImGui::Text("%s %zu", key[0] == 'p' ? "Point Light" : "Area Light", i + 1);
				bool enabled = light.value("enabled", true);
				if (ImGui::Checkbox("Enabled", &enabled)) { light["enabled"] = enabled; dirty = true; }
				vector(light, "position", light.contains("owner_id") ? "Local offset" : "Model position");
				vector(light, "color", "Color", true);
				for (const auto* field : { "intensity", "radius", "width", "height" })
				{
					if (!light.contains(field)) continue;
					float value = light.at(field).get<float>();
					if (ImGui::DragFloat(field, &value, .05f, 0.f, 10000.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
					{
						light[field] = value;
						dirty = true;
					}
				}
				const bool remove = ImGui::SmallButton("Remove light");
				ImGui::PopID();
				if (remove) { lights.erase(i); dirty = true; break; }
			}
		}
		if (ImGui::Button("Add Point Light"))
		{
			const auto root = std::ranges::find_if(settings.at("transform_groups"), [](const Json& item) { return !item.contains("parent_id"); });
			if (root != settings.at("transform_groups").end())
			{
				settings.at("point_lights").push_back({ { "object_id", asset::Guid::generate().value().toString() },
					{ "component_id", asset::Guid::generate().value().toString() }, { "parent_id", root->at("object_id") },
					{ "enabled", true }, { "position", { 0.f, 1.f, 0.f } }, { "color", { 1.f, 1.f, 1.f } },
					{ "intensity", 2.f }, { "radius", 3.f } });
				dirty = true;
			}
		}
	}
};


bool EditorWorkspace::saveActiveModel()
{
	if (!model_document_ || !model_document_->dirty) return true;
	if (!asset_index_ || !model_document_->valid || !model_document_->save(asset_index_->registry)) return false;
	asset_refresh_pending_ = true;
	if (placement_asset_ == model_document_->original.id.guid)
	{
		placement_model_.reset();
		placement_asset_ = {};
	}
	return true;
}


// The renderer cannot resume after a terminal failure. Use native dialogs while the editor scene is still alive.
void EditorWorkspace::closeAfterRenderFailure(const scene::Scene& scene, std::string_view level_name)
{
	const HWND window = GetActiveWindow();
	MessageBoxW(window, L"Rendering stopped unexpectedly. The editor must close. You can still save pending changes.",
		L"Boreal Editor", MB_OK | MB_ICONERROR);

	if (model_document_ && model_document_->dirty)
	{
		const std::wstring prompt = L"Save changes to " + model_document_->relative.wstring() + L" before closing?";
		while (MessageBoxW(window, prompt.c_str(), L"Boreal Editor", MB_YESNO | MB_ICONQUESTION) == IDYES)
		{
			if (saveActiveModel()) break;
			MessageBoxW(window, L"The model could not be saved. Check the file and its dependencies, then retry or discard changes.",
				L"Boreal Editor", MB_OK | MB_ICONERROR);
		}
	}
	if (hasUnsavedChanges() && active_scene_name_ == level_name)
	{
		while (MessageBoxW(window, L"Save changes to the current level before closing?", L"Boreal Editor", MB_YESNO | MB_ICONQUESTION) == IDYES)
		{
			if (saveActiveLevel(scene)) break;
		}
	}
}


bool EditorWorkspace::confirmCloseModel()
{
	if (!model_document_ || !model_document_->dirty) return true;
	const std::wstring prompt = L"Save changes to " + model_document_->relative.wstring() + L" before closing?";
	const int choice = MessageBoxW(GetActiveWindow(), prompt.c_str(), L"Boreal Editor", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
	return choice == IDNO || (choice == IDYES && saveActiveModel());
}


void EditorWorkspace::drawModelTools()
{
	if (!import_source_.empty() && !ImGui::IsPopupOpen("Import Model"))
	{
		std::snprintf(model_name_.data(), model_name_.size(), "%s", asset::assetPathText(import_source_.stem()).c_str());
		ImGui::OpenPopup("Import Model");
	}
	if (ImGui::BeginPopupModal("Import Model", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("Source   %s", asset::assetPathText(import_source_.filename()).c_str());
		ImGui::Text("Folder   %s", asset::assetPathText(asset_folder_).c_str());
		ImGui::InputText("Name", model_name_.data(), model_name_.size());
		ImGui::SeparatorText("Import content");
		ImGui::TextDisabled("Meshes and LODs");
		ImGui::Checkbox("Materials and textures", &import_materials_);
		ImGui::Checkbox("Point lights", &import_lights_);
		ImGui::SeparatorText("Import settings");
		ImGui::DragFloat("Scale", &import_scale_, .01f, .0001f, 10000.f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::Combo("Pivot", &import_pivot_, "Base\0Center\0Source origin\0");
		if (ImGui::Button("Import"))
		{
			const auto name = asset::assetPath(model_name_.data());
			if (name.empty() || name.has_parent_path() || !validNewAssetPath(data_root_, asset_folder_ / name))
				import_error_ = "Enter a new model folder name.";
			else if (importModel(import_source_, data_root_ / asset_folder_ / name,
				{ import_materials_, import_lights_, import_scale_, import_pivot_ }, import_error_))
			{
				import_source_.clear();
				asset_refresh_pending_ = true;
				navigateAssets(asset_folder_ / name);
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) { import_source_.clear(); ImGui::CloseCurrentPopup(); }
		if (!import_error_.empty()) ImGui::TextWrapped("%s", import_error_.c_str());
		ImGui::EndPopup();
	}
	if (!asset_index_) return;
	const auto& registry = asset_index_->registry;
	if (!open_model_.empty())
	{
		auto product = asset::readModelAsset(registry.root() / open_model_);
		if (product)
		{
			model_document_ = std::make_shared<ModelDocument>();
			model_document_->relative = open_model_;
			model_document_->original = std::move(*product);
			model_document_->data = Json::from_cbor(model_document_->original.document, true, false);
			ImGui::OpenPopup("Model Editor");
		}
		else model_error_ = "Cannot read model.";
		open_model_.clear();
	}
	if (!model_document_) return;
	ImGui::SetNextWindowSize({ 750.f * dpi_scale_, 520.f * dpi_scale_ }, ImGuiCond_Appearing);
	if (!ImGui::BeginPopupModal("Model Editor")) return;
	auto& model = *model_document_;
	ImGui::Text("%s%s", asset::assetPathText(model.relative).c_str(), model.dirty ? " *" : "");
	model.valid = true;
	ImGui::BeginChild("Preview", { ImGui::GetContentRegionAvail().x * .39f, -ImGui::GetFrameHeightWithSpacing() * 2 }, ImGuiChildFlags_Borders);
	try
	{
		if (model.refresh && !ImGui::IsAnyItemActive())
		{
			model.image = preview::modelPreview(registry, Json::to_cbor(model.data));
			model.refresh = false;
		}
		const auto space = ImGui::GetContentRegionAvail();
		preview::draw(model.image, std::min(space.x, space.y));
	}
	catch (const std::exception&) { model.valid = false; }
	ImGui::EndChild();
	ImGui::SameLine();
	ImGui::BeginChild("Properties", { 0.f, -ImGui::GetFrameHeightWithSpacing() * 2 }, ImGuiChildFlags_Borders);
	try { model.properties(registry); }
	catch (const std::exception&) { model.valid = false; }
	ImGui::EndChild();
	if (!model.valid) model.message = "Invalid model or unresolved dependencies.";
	ImGui::TextWrapped("%s", model.message.empty() ? "Changes apply to future placements only." : model.message.c_str());
	ImGui::BeginDisabled(!model.valid || !model.dirty);
	if (ImGui::Button("Save model")) saveActiveModel();
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button(model.dirty ? "Discard and close" : "Close"))
	{
		model_document_.reset();
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}

}  // namespace editor
