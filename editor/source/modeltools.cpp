#include "editorworkspace.h"
#include "assetpreview.hpp"

#include <engine/asset/scenegeometry.h>
#include <engine/scene/actor.h>
#include <engine/scene/resourcemanager.h>
#include <engine/scene/sceneloader.h>

#include <imgui.h>


namespace editor {

bool EditorWorkspace::isGroupSelected(asset::Guid id) const
{
	return scene_selection_ == ESceneSelection::kGroup && (id == selected_group_ ||
		std::find(additional_models_.begin(), additional_models_.end(), id) != additional_models_.end());
}


void EditorWorkspace::selectGroup(asset::Guid id, bool toggle)
{
	gesture_open_ = false;
	if (!toggle || scene_selection_ != ESceneSelection::kGroup ||
		!outliner_.model_roots.contains(selected_group_) || !outliner_.model_roots.contains(id))
	{
		selectSceneItem(ESceneSelection::kGroup);
		selected_group_ = id;
		return;
	}
	if (id == selected_group_)
	{
		if (additional_models_.empty()) selectSceneItem(ESceneSelection::kNone);
		else
		{
			selected_group_ = additional_models_.back();
			additional_models_.pop_back();
		}
	}
	else if (!std::erase(additional_models_, id))
	{
		additional_models_.push_back(selected_group_);
		selected_group_ = id;
	}
}


void EditorWorkspace::transformSelection(scene::Scene& scene, const math::Transform& before, const math::Transform& after, bool gizmo)
{
	using Poses = std::map<asset::Guid, math::Transform>;
	Poses old, next;
	const auto rotation = after.rotation * before.rotation.conjugate();
	const float scale = after.scale.x / before.scale.x;
	auto ids = additional_models_;
	ids.push_back(selected_group_);
	for (const auto id : ids)
	{
		const auto* group = scene.findGroup(id);
		if (!group) continue;
		// A selected ancestor already moves this branch.
		auto parent = group->parent_id;
		while (parent.isValid() && !isGroupSelected(parent)) parent = scene.findGroup(parent)->parent_id;
		if (parent.isValid()) continue;
		const auto pose = group->world;
		old[id] = pose;
		auto& result = next[id];
		result.position = after.position + rotation.rotateVector((pose.position - before.position) * scale);
		result.rotation = rotation * pose.rotation;
		result.scale = pose.scale * scale;
		if (id == selected_group_) result = after;
	}
	const auto apply = [](scene::Scene& target, const Poses& poses)
	{
		for (const auto& [id, pose] : poses)
			if (!target.setGroupTransform(id, pose)) return false;
		return true;
	};
	if (next.empty()) return;
	if (!apply(scene, next))
	{
		apply(scene, old);
		return;
	}
	recordEdit("Transform Selection", [apply, old](scene::Scene& target) { apply(target, old); },
		[apply, next](scene::Scene& target) { apply(target, next); }, canMergeTransform(gizmo));
}


void EditorWorkspace::updateModelSelection(const scene::Scene& scene)
{
	if (scene_selection_ != ESceneSelection::kGroup) additional_models_.clear();
	std::erase_if(additional_models_, [&](auto id) { return !scene.findGroup(id); });
	model_parents_.clear();
	outlined_actors_.clear();
	std::map<asset::Guid, asset::Guid> parents;
	for (const auto& group : scene.getGroups()) parents[group.id] = group.parent_id;
	for (const auto& [id, parent] : parents)
	{
		for (auto cursor = id; cursor.isValid(); cursor = parents.at(cursor))
		{
			if (!outliner_.model_roots.contains(cursor)) continue;
			model_parents_[id] = cursor;
			break;
		}
	}
	const auto actor = selection_.lock();
	const auto& actors = scene.getStaticMeshActors();
	for (size_t i = 0; i < actors.size(); ++i)
	{
		const auto it = model_parents_.find(actors[i]->getParentId());
		if (actors[i] == actor || (scene_selection_ == ESceneSelection::kGroup &&
			it != model_parents_.end() && isGroupSelected(it->second))) outlined_actors_.push_back(i);
	}
}


math::AABB EditorWorkspace::modelBounds(const scene::Scene& scene) const
{
	math::AABB bounds;
	for (const auto& actor : scene.getStaticMeshActors())
	{
		auto parent = actor->getParentId();
		while (parent.isValid() && !isGroupSelected(parent))
		{
			const auto* group = scene.findGroup(parent);
			if (!group) break;
			parent = group->parent_id;
		}
		if (!isGroupSelected(parent)) continue;
		for (const auto& slot : actor->getMeshRenderer().getMeshSlots())
		{
			const auto& box = slot.local_bounds;
			if (!box.isValid()) continue;
			const auto world = actor->getTransform().toMatrix4x4() * slot.local_transform;
			for (int i = 0; i < 8; ++i)
			{
				const auto p = world * math::Vector4(i & 1 ? box.max.x : box.min.x, i & 2 ? box.max.y : box.min.y,
					i & 4 ? box.max.z : box.min.z, 1.f);
				bounds.expand({ p.x, p.y, p.z });
			}
		}
	}
	return bounds;
}


void EditorWorkspace::drawModelActions(scene::Scene& scene)
{
	const auto id = selected_group_;
	const auto* root = scene.findGroup(id);
	if (!additional_models_.empty() || !root || scene_selection_ != ESceneSelection::kGroup || !outliner_.model_roots.contains(id)) return;
	const bool keys = !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
		!ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	bool duplicate = keys && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false);
	bool rename = keys && ImGui::IsKeyPressed(ImGuiKey_F2, false);
	bool remove = keys && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
	if (model_menu_)
	{
		ImGui::OpenPopup("Model actions");
		model_menu_ = false;
	}
	if (ImGui::BeginPopup("Model actions"))
	{
		ImGui::TextDisabled("%s", root->name.c_str());
		ImGui::Separator();
		duplicate |= ImGui::MenuItem("Duplicate", "Ctrl+D");
		rename |= ImGui::MenuItem("Rename", "F2");
		if (ImGui::MenuItem("Focus", "F")) focus_requested_ = true;
		remove |= ImGui::MenuItem("Delete", "Del");
		ImGui::EndPopup();
	}
	if (rename)
	{
		std::snprintf(model_name_.data(), model_name_.size(), "%s", root->name.c_str());
		ImGui::OpenPopup("Rename model");
	}
	if (ImGui::BeginPopupModal("Rename model", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
		if (ImGui::InputText("Name", model_name_.data(), model_name_.size(), ImGuiInputTextFlags_EnterReturnsTrue) ||
			ImGui::Button("Rename"))
		{
			const auto before = root->name;
			const std::string next(model_name_.data());
			if (scene.renameGroup(id, next))
			{
				recordEdit("Rename Model", [id, before](scene::Scene& target) { target.renameGroup(id, before); },
					[id, next](scene::Scene& target) { target.renameGroup(id, next); });
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}
	if (!duplicate && !remove) return;
	const auto branch = captureModel(scene, id, duplicate);
	if (!branch) return;
	gesture_open_ = false;
	const auto add = [branch](scene::Scene& target) { branch->apply(target); };
	const auto erase = [branch](scene::Scene& target) { branch->undo(target); };
	if (duplicate)
	{
		const auto offset = std::max(0.5f, modelBounds(scene).extent().x * 2.1f);
		for (auto& group : branch->groups) group.world.position.x += offset;
		for (auto& mesh : branch->meshes)
		{
			auto pose = mesh->getTransform();
			pose.position.x += offset;
			mesh->setTransform(pose);
		}
		for (auto& point : branch->points) point.position.x += offset;
		for (auto& area : branch->areas) area.position.x += offset;
		if (!branch->apply(scene))
		{
			model_error_ = "Cannot duplicate model. Check the scene light limit.";
			return;
		}
		outliner_.model_families.try_emplace(id, id);
		selected_group_ = branch->groups.front().id;
		outliner_.model_roots.insert(selected_group_);
		outliner_.model_families[selected_group_] = outliner_.model_families.at(id);
		recordEdit("Duplicate Model", erase, add);
		outliner_search_.fill(0);
		reveal_selection_ = true;
	}
	else
	{
		erase(scene);
		recordEdit("Delete Model", add, erase);
		selectSceneItem(ESceneSelection::kNone);
	}
}


bool EditorWorkspace::drawModelProperties(const ModelPlacement& branch, scene::Scene& scene)
{
	if (details_root_ != selected_group_)
	{
		details_root_ = selected_group_;
		details_component_ = {};
	}
	const auto& name = branch.groups.front().name;
	const auto family = outliner_.model_families.find(selected_group_);
	if (asset_index_ && family != outliner_.model_families.end())
	{
		if (const auto* record = asset_index_->registry.find(family->second))
			ImGui::TextDisabled("%s", asset::assetPathText(record->relative_path.filename()).c_str());
	}
	return drawComponentTree(scene, branch, name.c_str(), details_component_);
}


void EditorWorkspace::drawModelRendering(scene::Scene& scene, const ModelPlacement& branch)
{
	const auto& meshes = branch.meshes;
	if (!meshes.empty() && drawDetailsSection("Rendering", false))
	{
		const auto first = meshes.front()->getMobility();
		bool mixed = false;
		for (const auto& actor : meshes) mixed |= actor->getMobility() != first;
		int mobility = mixed ? -1 : (first == scene::EMobility::kMovable ? 1 : 0);
		if (ImGui::Combo("Mobility", &mobility, "Static\0Movable\0"))
		{
			std::vector<scene::EMobility> old;
			for (const auto& actor : meshes) old.push_back(actor->getMobility());
			const auto apply = [meshes, mobility](scene::Scene&)
			{
				for (const auto& actor : meshes) actor->setMobility(mobility ? scene::EMobility::kMovable : scene::EMobility::kStatic);
			};
			apply(scene);
			recordEdit("Model Mobility", [meshes, old](scene::Scene&)
			{
				for (size_t i = 0; i < meshes.size(); ++i) meshes[i]->setMobility(old[i]);
			}, apply);
		}
	}
}


bool EditorWorkspace::drawComponentTree(scene::Scene& scene, const ModelPlacement& branch, const char* name, asset::Guid& selected)
{
	size_t count = 1 + branch.meshes.size() + branch.areas.size() + branch.points.size();
	for (const auto& actor : branch.meshes)
	{
		if (actor->getComponent<scene::PointLightComponent>()) ++count;
		if (actor->getComponent<scene::AreaLightComponent>()) ++count;
	}
	const bool compact = ImGui::GetWindowHeight() < 410.f * dpi_scale_;
	const float row_height = compact ? ImGui::GetTextLineHeight() + 3.f : ImGui::GetFrameHeight();
	const float line = row_height + ImGui::GetStyle().ItemSpacing.y;
	const float height = line * std::min<size_t>(count, compact ? 3 : 5) + 2 * ImGui::GetStyle().WindowPadding.y;
	ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
	ImGui::BeginChild("Components", { 0, height }, ImGuiChildFlags_Borders);
	const auto row = [&](asset::Guid id, const char* label, const char* type, int depth)
	{
		ImGui::PushID(id.toString().c_str());
		const auto pos = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		if (ImGui::Selectable("##component", selected == id, 0, { width, row_height }))
		{
			selected = id;
			gesture_open_ = false;
			if (branch.groups.empty() && depth > 1) gizmo_operation_ = EGizmoOperation::kMove;
		}
		auto* list = ImGui::GetWindowDrawList();
		const float y = pos.y + (row_height - ImGui::GetTextLineHeight()) * .5f;
		const float left = pos.x + 4 + depth * ImGui::GetFontSize();
		const float right = pos.x + width - ImGui::CalcTextSize(type).x - 4;
		const bool show_type = right > left + 4 * ImGui::GetFontSize();
		const float end = show_type ? right - 8 : pos.x + width;
		if (depth) list->AddText({ left - ImGui::GetFontSize(), y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), "-");
		list->PushClipRect({ pos.x, pos.y }, { end, pos.y + line }, true);
		const std::string_view full(label);
		const size_t prefix = std::string_view(name).size();
		const bool repeated = depth && full.starts_with(name) && full.size() > prefix + 1 && full[prefix] == '_';
		list->AddText({ left, y }, ImGui::GetColorU32(ImGuiCol_Text), repeated ? label + prefix + 1 : label);
		list->PopClipRect();
		if (show_type) list->AddText({ right, y }, ImGui::GetColorU32(ImGuiCol_TextDisabled), type);
		ImGui::SetItemTooltip("%s  (%s)", label, type);
		ImGui::PopID();
	};
	row({}, name, branch.groups.empty() ? "Object" : "Model", 0);
	std::function<void()> inspector;
	const auto light_row = [&](const auto& light, const char* label, bool attached)
	{
		row(light.identity.component_id, label, "Light", attached ? 2 : 1);
		if (selected == light.identity.component_id)
			inspector = [&, light, attached] { drawLightProperties(scene, light, attached); };
	};
	for (const auto& actor : branch.meshes)
	{
		const auto id = actor->getMeshRenderer().getComponentId();
		if (branch.groups.empty()) row(id, "Mesh Renderer", "Mesh", 1);
		else row(id, actor->getName().c_str(), "Mesh Renderer", 1);
		if (selected == id)
		{
			inspector = [&, actor]
			{
				if (!compact && !branch.groups.empty()) ImGui::SeparatorText(actor->getName().c_str());
				drawMeshBindings(scene, actor);
				if (drawDetailsSection(actor->getParentId().isValid() ? "Local Transform" : "Transform"))
					drawComponentTransform(scene, actor);
			};
		}
		if (const auto* point = actor->getComponent<scene::PointLightComponent>())
			light_row(point->getLocalLight(), "Point Light", true);
		if (const auto* area = actor->getComponent<scene::AreaLightComponent>())
			light_row(area->getLocalLight(), "Area Light", true);
	}
	for (const auto& light : branch.points) light_row(light, "Point Light", false);
	for (const auto& light : branch.areas) light_row(light, "Area Light", false);
	ImGui::EndChild();
	ImGui::PopStyleColor();
	if (!inspector)
	{
		selected = {};
		return false;
	}
	ImGui::PushID(selected.toString().c_str());
	inspector();
	ImGui::PopID();
	return true;
}


void EditorWorkspace::drawMeshBindings(scene::Scene& scene, const std::shared_ptr<scene::StaticMeshActor>& actor)
{
	if (!actor) return;
	const auto& slots = actor->getMeshRenderer().getMeshSlots();
	if (slots.size() != 1)
	{
		ImGui::TextDisabled("%zu mesh slots", slots.size());
		for (const auto& slot : slots) ImGui::BulletText("%s", slot.material.name.c_str());
		return;
	}
	const auto old = actor->getMeshRenderer().getMeshSlots().front();
	const auto product = old.mesh.mesh_product;
	if (!product.sub_id || !asset_index_)
	{
		ImGui::TextDisabled("%s", !product.sub_id ? old.material.name.c_str() :
			(asset_scan_error_.empty() ? "Loading assets..." : asset_scan_error_.c_str()));
		return;
	}
	const auto& registry = asset_index_->registry;
	const auto replace = [&](asset::MeshReference ref, const char* action)
	{
		asset::LoadedModelData data;
		if (!asset::loadSceneMesh(registry, ref, data))
		{
			model_error_ = "Cannot resolve mesh or material.";
			return;
		}
		const auto key = asset::assetPathText(registry.root()) + "/cooked/" + ref.key();
		auto& resources = scene.getResourceManager();
		resources.registerCookedModel(key, ref.mesh, std::move(data));
		const auto replacement = scene::SceneLoader::createModelActor(resources, key, actor->getName());
		if (!replacement || replacement->getMeshRenderer().getMeshSlots().empty()) return;
		auto next = replacement->getMeshRenderer().getMeshSlots().front();
		next.mesh.mesh_product = ref.mesh;
		next.mesh.material_product = ref.material;
		next.role = old.role;
		next.local_transform = old.local_transform;
		next.model_node_index = old.model_node_index;
		actor->setMeshSlot(0, next);
		recordEdit(action, [actor, old](scene::Scene&) { actor->setMeshSlot(0, old); },
			[actor, next](scene::Scene&) { actor->setMeshSlot(0, next); });
	};
	const auto picker = [&](bool material, const auto& products, float side)
	{
		const auto current = material ? old.mesh.material_product : product.sub_id;
		const auto found = products.find(asset::AssetId{ product.guid, current });
		const auto label = found == products.end() ? std::string(current ? "Missing" : "Default") : asset::assetPathText(found->second.stem());
		const auto origin = ImGui::GetCursorScreenPos();
		const float width = std::max(1.f, ImGui::GetContentRegionAvail().x);
		const bool clicked = ImGui::InvisibleButton("##thumbnail", { width, side });
		auto* list = ImGui::GetWindowDrawList();
		list->AddRectFilled(origin, { origin.x + width, origin.y + side }, ImGui::GetColorU32(
			ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 4.f);
		if (found != products.end() && ImGui::IsItemVisible())
			requestPreview(found->first, found->second, material ? asset::EAssetType::kMaterial : asset::EAssetType::kModel);
		const auto image = thumbnails_.find(asset::AssetId{ product.guid, current });
		if (found != products.end() && image != thumbnails_.end() && !image->second.empty())
		{
			if (ImGui::IsItemVisible()) preview::paint(image->second, { origin.x + (width - side) * .5f, origin.y }, side);
			ImGui::SetItemTooltip("%s\nClick to enlarge", label.c_str());
			if (clicked) ImGui::OpenPopup("Preview");
			if (ImGui::BeginPopup("Preview"))
			{
				ImGui::TextUnformatted(label.c_str());
				preview::draw(image->second, 256.f * dpi_scale_);
				if (ImGui::IsItemClicked()) ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
		}
		else
		{
			const char* status = found == products.end() ? label.c_str() : image == thumbnails_.end() ? "Loading..." : "No preview";
			const auto size = ImGui::CalcTextSize(status);
			list->AddText({ origin.x + (width - size.x) * .5f, origin.y + (side - size.y) * .5f },
				ImGui::GetColorU32(ImGuiCol_TextDisabled), status);
		}
		ImGui::SetNextItemWidth(-1.f);
		const float popup_width = std::min(340.f * dpi_scale_, ImGui::GetIO().DisplaySize.x * .9f);
		ImGui::SetNextWindowSizeConstraints({ popup_width, 0 }, { popup_width, 360.f * dpi_scale_ });
		if (!ImGui::BeginCombo(material ? "##material" : "##mesh", label.c_str()))
		{
			ImGui::SetItemTooltip("%s", label.c_str());
			return;
		}
		if (material && ImGui::Selectable("Default", !current) && current) replace({ product, 0 }, "Change Material");
		using Product = std::pair<asset::AssetId, std::string>;
		std::vector<Product> choices;
		for (const auto& [id, path] : products)
		{
			if (id.guid == product.guid) choices.emplace_back(id, asset::assetPathText(path.stem()));
		}
		std::ranges::sort(choices, {}, &Product::second);
		const float thumb = 52.f * dpi_scale_;
		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(choices.size()), thumb + ImGui::GetStyle().ItemSpacing.y);
		while (clipper.Step())
		{
			for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
			{
				const auto& [id, name] = choices[i];
				ImGui::PushID(static_cast<int>(id.sub_id));
				const auto pos = ImGui::GetCursorScreenPos();
				const float span = ImGui::GetContentRegionAvail().x;
				const bool chosen = ImGui::Selectable("##choice", id.sub_id == current, 0, { span, thumb });
				if (ImGui::IsItemVisible())
				{
					requestPreview(id, products.at(id), material ? asset::EAssetType::kMaterial : asset::EAssetType::kModel);
					auto* draw = ImGui::GetWindowDrawList();
					draw->AddRectFilled(pos, { pos.x + thumb, pos.y + thumb }, ImGui::GetColorU32(ImGuiCol_WindowBg), 3.f);
					const auto it = thumbnails_.find(id);
					if (it != thumbnails_.end() && !it->second.empty()) preview::paint(it->second, pos, thumb);
					else draw->AddText({ pos.x + thumb * .4f, pos.y + thumb * .3f }, ImGui::GetColorU32(ImGuiCol_TextDisabled),
						it == thumbnails_.end() ? "..." : "-");
					draw->AddText({ pos.x + thumb + 8.f, pos.y + (thumb - ImGui::GetTextLineHeight()) * .5f },
						ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
					if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
					{
						ImGui::BeginTooltip();
						ImGui::TextUnformatted(name.c_str());
						if (it != thumbnails_.end() && !it->second.empty()) preview::draw(it->second, 192.f * dpi_scale_);
						ImGui::EndTooltip();
					}
				}
				if (chosen && id.sub_id != current)
				{
					if (material) replace({ product, id.sub_id }, "Change Material");
					else replace({ id, old.mesh.material_product }, "Change Mesh");
				}
				ImGui::PopID();
			}
		}
		ImGui::EndCombo();
	};
	if (ImGui::BeginTable("Bindings", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::TableNextColumn();
		ImGui::TextDisabled("Mesh");
		const float mesh_width = ImGui::GetContentRegionAvail().x;
		ImGui::TableNextColumn();
		ImGui::TextDisabled("Material");
		const float limit = (ImGui::GetWindowHeight() < 410.f * dpi_scale_ ? 76.f : 96.f) * dpi_scale_;
		const float side = std::max(1.f, std::min({ mesh_width, ImGui::GetContentRegionAvail().x, limit }));

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::PushID("Mesh");
		picker(false, registry.meshProducts(), side);
		ImGui::PopID();
		ImGui::TableNextColumn();
		ImGui::PushID("Material");
		picker(true, registry.materialProducts(), side);
		ImGui::PopID();
		ImGui::EndTable();
	}
}

}  // namespace editor
