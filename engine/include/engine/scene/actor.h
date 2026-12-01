#pragma once

#include <engine/core/asset/modelnode.h>
#include <engine/math/transform.h>
#ifndef BOREAL_DEPLOY
#include <engine/math/aabb.h>
#endif
#include <engine/math/math_utils.h>

#include <cstdint>
#include <memory>
#include <string>
#include <typeinfo>
#include <map>
#include <vector>

namespace scene {

class Actor;

struct MaterialHandle
{
	std::string name;
};


enum class EMeshPrimitive
{
	kTriangle = 0,
};


struct MeshHandle
{
	std::string resource_path;
	EMeshPrimitive primitive = EMeshPrimitive::kTriangle;
	uint32_t mesh_index = 0;
	uint32_t primitive_index = 0;

	bool hasResourcePath() const { return !resource_path.empty(); }
};


struct MeshSlot
{
	MeshHandle mesh;
	MaterialHandle material;
	math::Matrix4x4 local_transform = math::Matrix4x4::identity();
	uint32_t model_node_index = asset::ModelNode::kNoParent;
#ifndef BOREAL_DEPLOY
	math::AABB local_bounds;
#endif
};


struct ModelNodeTransformOverride
{
	math::Vector3 position;
	math::Vector3 rotation_offset_degrees;
	math::Vector3 scale_multiplier = { 1.0f, 1.0f, 1.0f };
};


class ActorComponent
{
public:
	virtual ~ActorComponent() = default;

	Actor* getOwner() { return owner_; }
	const Actor* getOwner() const { return owner_; }

protected:
	friend class Actor;
	void setOwner(Actor* owner) { owner_ = owner; }

private:
	Actor* owner_ = nullptr;
};


class MeshRendererComponent final : public ActorComponent
{
public:
	std::vector<MeshSlot>& getMeshSlots() { return mesh_slots_; }
	const std::vector<MeshSlot>& getMeshSlots() const { return mesh_slots_; }

	MeshSlot& addMeshSlot()
	{
		mesh_slots_.emplace_back();
		return mesh_slots_.back();
	}

	void clearMeshSlots() { mesh_slots_.clear(); }
	bool hasMeshSlots() const { return !mesh_slots_.empty(); }

private:
	std::vector<MeshSlot> mesh_slots_;
};


class Actor
{
public:
	explicit Actor(const std::string& name = "actor")
		: name_(name)
		, transform_(math::Transform::identity())
	{
	}

	virtual ~Actor() = default;

	virtual void update(double dt) = 0;
	// Actors with custom state must provide their own clone for scene simulation.
	virtual std::shared_ptr<Actor> clone() const { return {}; }

	math::Transform& getTransform() { return transform_; }
	const math::Transform& getTransform() const { return transform_; }

	const std::string& getName() const { return name_; }

	void addComponent(std::unique_ptr<ActorComponent> component)
	{
		if (!component)
		{
			return;
		}

		component->setOwner(this);
		components_.push_back(std::move(component));
	}

	const std::vector<std::unique_ptr<ActorComponent>>& getComponents() const { return components_; }

protected:
	std::string name_;
	math::Transform transform_;
	std::vector<std::unique_ptr<ActorComponent>> components_;
};


class StaticMeshActor : public Actor
{
public:
	static constexpr size_t kNoSourceModelIndex = static_cast<size_t>(-1);

	explicit StaticMeshActor(const std::string& name = "static_mesh_actor")
		: Actor(name)
	{
		auto mesh_renderer_component = std::make_unique<MeshRendererComponent>();
		mesh_renderer_component_ = mesh_renderer_component.get();
		addComponent(std::move(mesh_renderer_component));
	}

	void update(double dt) override
	{
		(void)dt;
	}

	std::shared_ptr<Actor> clone() const override
	{
		if (typeid(*this) != typeid(StaticMeshActor))
		{
			return {};
		}
		std::shared_ptr<StaticMeshActor> actor = std::make_shared<StaticMeshActor>(name_);
		return copyMeshStateTo(*actor) ? actor : nullptr;
	}

	size_t getSourceModelIndex() const { return source_model_index_; }
	void setSourceModelIndex(size_t index) { source_model_index_ = index; }
	const std::vector<asset::ModelNode>& getModelNodes() const { return model_nodes_; }
	const std::map<uint32_t, ModelNodeTransformOverride>& getModelNodeTransformOverrides() const { return model_node_transform_overrides_; }

	ModelNodeTransformOverride getModelNodeTransform(uint32_t node_index) const
	{
		const auto found = model_node_transform_overrides_.find(node_index);
		if (found != model_node_transform_overrides_.end())
		{
			return found->second;
		}
		const math::Matrix4x4& local = model_nodes_[node_index].local_transform;
		ModelNodeTransformOverride transform;
		transform.position = { local.at(0, 3), local.at(1, 3), local.at(2, 3) };
		return transform;
	}
	bool usesModelNodeTransforms() const { return uses_model_node_transforms_; }
#ifndef BOREAL_DEPLOY
	bool isSlotInModelSubtree(const MeshSlot& slot, uint32_t root) const
	{
		if (root == asset::ModelNode::kNoParent)
		{
			return true;
		}
		for (uint32_t node = slot.model_node_index; node < model_nodes_.size(); node = model_nodes_[node].parent_index)
		{
			if (node == root)
			{
				return true;
			}
		}
		return false;
	}
#endif
	void setModelNodePosition(uint32_t node_index, const math::Vector3& position)
	{
		ASSERT_MSG_RETURN_VOID(uses_model_node_transforms_ && node_index < model_nodes_.size(), "Invalid editable model node");
		ModelNodeTransformOverride transform = getModelNodeTransform(node_index);
		transform.position = position;
		setModelNodeTransform(node_index, transform);
	}

	void setModelNodeTransform(uint32_t node_index, const ModelNodeTransformOverride& transform)
	{
		ASSERT_MSG_RETURN_VOID(uses_model_node_transforms_ && node_index < model_nodes_.size(), "Invalid editable model node");
		const math::Matrix4x4& imported = imported_node_transforms_[node_index];
		const math::Vector3 imported_position = { imported.at(0, 3), imported.at(1, 3), imported.at(2, 3) };
		const bool use_imported = transform.position == imported_position && transform.rotation_offset_degrees == math::Vector3{} &&
			transform.scale_multiplier == math::Vector3(1.0f, 1.0f, 1.0f);
		if (use_imported)
		{
			model_node_transform_overrides_.erase(node_index);
		}
		else
		{
			model_node_transform_overrides_[node_index] = transform;
		}
		const math::Vector3& rotation = transform.rotation_offset_degrees;
		const math::Transform offset({}, math::Quaternion::fromEuler(math::radians(rotation.x), math::radians(rotation.y), math::radians(rotation.z)),
			transform.scale_multiplier);

		// Apply the offset to the original basis so repeated edits preserve imported shear and mirrored axes.
		math::Matrix4x4 local = use_imported ? imported : imported * offset.toMatrix4x4();
		local.at(0, 3) = transform.position.x;
		local.at(1, 3) = transform.position.y;
		local.at(2, 3) = transform.position.z;
		model_nodes_[node_index].local_transform = local;

		std::vector<math::Matrix4x4> transforms;
		transforms.reserve(model_nodes_.size());
		for (const asset::ModelNode& node : model_nodes_)
		{
			transforms.push_back(node.parent_index == asset::ModelNode::kNoParent
				? node.local_transform : transforms[node.parent_index] * node.local_transform);
		}
		for (MeshSlot& slot : getMeshRenderer().getMeshSlots())
		{
			if (slot.model_node_index != asset::ModelNode::kNoParent)
			{
				slot.local_transform = transforms[slot.model_node_index];
			}
		}
	}
	void setModelNodes(const std::vector<asset::ModelNode>& nodes, bool use_transforms)
	{
		model_nodes_ = nodes;
		imported_node_transforms_.clear();
		imported_node_transforms_.reserve(nodes.size());
		for (const asset::ModelNode& node : nodes)
		{
			imported_node_transforms_.push_back(node.local_transform);
		}
		model_node_transform_overrides_.clear();
		uses_model_node_transforms_ = use_transforms;
	}
	bool isVisible() const { return visible_; }
	void setVisible(bool visible) { visible_ = visible; }

	MeshRendererComponent& getMeshRenderer() { return *mesh_renderer_component_; }
	const MeshRendererComponent& getMeshRenderer() const { return *mesh_renderer_component_; }

	MeshHandle& getMesh()
	{
		auto& slots = mesh_renderer_component_->getMeshSlots();
		if (slots.empty())
		{
			slots.emplace_back();
		}
		return slots.front().mesh;
	}

	const MeshHandle& getMesh() const
	{
		const auto& slots = mesh_renderer_component_->getMeshSlots();
		if (slots.empty())
		{
			static MeshHandle empty_mesh{};
			return empty_mesh;
		}
		return slots.front().mesh;
	}

	MaterialHandle& getMaterial()
	{
		auto& slots = mesh_renderer_component_->getMeshSlots();
		if (slots.empty())
		{
			slots.emplace_back();
		}
		return slots.front().material;
	}

	const MaterialHandle& getMaterial() const
	{
		const auto& slots = mesh_renderer_component_->getMeshSlots();
		if (slots.empty())
		{
			static MaterialHandle empty_material{};
			return empty_material;
		}
		return slots.front().material;
	}

protected:
	bool copyMeshStateTo(StaticMeshActor& actor) const
	{
		if (components_.size() != 1)
		{
			return false;
		}
		actor.transform_ = transform_;
		actor.visible_ = visible_;
		actor.model_nodes_ = model_nodes_;
		actor.imported_node_transforms_ = imported_node_transforms_;
		actor.model_node_transform_overrides_ = model_node_transform_overrides_;
		actor.uses_model_node_transforms_ = uses_model_node_transforms_;
		actor.source_model_index_ = source_model_index_;
		actor.getMeshRenderer().getMeshSlots() = getMeshRenderer().getMeshSlots();
		return true;
	}

private:
	std::vector<asset::ModelNode> model_nodes_;
	std::vector<math::Matrix4x4> imported_node_transforms_;
	std::map<uint32_t, ModelNodeTransformOverride> model_node_transform_overrides_;
	bool uses_model_node_transforms_ = false;
	MeshRendererComponent* mesh_renderer_component_ = nullptr;
	size_t source_model_index_ = kNoSourceModelIndex;
	bool visible_ = true;
};

} // namespace scene