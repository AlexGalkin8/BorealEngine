#pragma once

#include <engine/asset/assetid.h>
#include <engine/core/asset/modelnode.h>
#include <engine/math/transform.h>
#ifndef BOREAL_DEPLOY
#include <engine/math/aabb.h>
#endif
#include <engine/math/math_utils.h>

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <typeinfo>
#include <utility>
#include <map>
#include <set>
#include <vector>

namespace scene {

class Actor;
class Scene;
class StaticMeshActor;


struct StaticMeshChanges
{
	struct TransformChange
	{
		uint64_t revision;
		std::weak_ptr<StaticMeshActor> actor;
	};

	void invalidateLayout()
	{
		layout_revision = ++revision;
		transforms.clear();
	}

	void recordTransform(const std::weak_ptr<StaticMeshActor>& actor)
	{
		// A reader that falls behind the journal rebuilds from the scene.
		constexpr size_t kMaxChanges = 4096;
		if (transforms.size() == kMaxChanges)
		{
			transforms.pop_front();
		}
		transforms.push_back({ ++revision, actor });
	}

	uint64_t revision = 0;
	uint64_t layout_revision = 0;
	std::deque<TransformChange> transforms;
};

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
	// Product identity survives runtime batching and independent model copies.
	asset::AssetId mesh_product{};
	uint32_t material_product = 0;

	bool hasResourcePath() const { return !resource_path.empty(); }
};


enum class EMeshRole
{
	kSurface,
	kMeshDecal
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
	EMeshRole role = EMeshRole::kSurface;
};


struct ModelNodeTransformOverride
{
	math::Vector3 position;
	math::Vector3 rotation_offset_degrees;
	math::Vector3 scale_multiplier = { 1.0f, 1.0f, 1.0f };
};


// Scene-local identity for records that currently contain one primary component.
// Asset IDs identify shared content. These IDs identify a placement and its component.
struct ObjectIdentity
{
	asset::Guid object_id = asset::Guid::generate().value();
	asset::Guid component_id = asset::Guid::generate().value();

	bool operator==(const ObjectIdentity&) const = default;
};


struct PointLight
{
	math::Vector3 position{};
	math::Vector3 color = { 1.0f, 1.0f, 1.0f };
	float intensity = 2.0f;
	float radius = 3.0f;
	bool enabled = true;
	bool casts_shadows = true;
	float source_radius = 0.0f;
	ObjectIdentity identity;
	asset::Guid parent_id;
};

struct AreaLight
{
	math::Vector3 position{};
	math::Vector3 rotation_degrees{};
	math::Vector3 color = { 1.0f, 1.0f, 1.0f };
	float width = 1.0f;
	float height = 1.0f;
	float intensity = 1.0f;
	bool enabled = true;
	ObjectIdentity identity;
	asset::Guid parent_id;
};


class ActorComponent
{
public:
	virtual ~ActorComponent() = default;
	asset::Guid getComponentId() const { return component_id_; }

	Actor* getOwner() { return owner_; }
	const Actor* getOwner() const { return owner_; }

protected:
	friend class Actor;
	friend class StaticMeshActor;
	asset::Guid component_id_ = asset::Guid::generate().value();
	void setOwner(Actor* owner) { owner_ = owner; }

private:
	Actor* owner_ = nullptr;
};


// Component data is local to its actor. World-space light records are snapshots.
template<class Light>
class LightComponent final : public ActorComponent
{
public:
	const Light& getLocalLight() const { return local_; }
	Light getWorldLight() const;
	bool setWorldLight(const Light& world);

	void setLocalLight(const Light& value)
	{
		const auto identity = local_.identity;
		local_ = value;
		local_.identity = identity;
		local_.parent_id = {};
	}

private:
	friend class Actor;
	Light local_;
};

using PointLightComponent = LightComponent<PointLight>;
using AreaLightComponent = LightComponent<AreaLight>;


class MeshRendererComponent final : public ActorComponent
{
public:
	const std::vector<MeshSlot>& getMeshSlots() const { return mesh_slots_; }

private:
	friend class StaticMeshActor;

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
	asset::Guid getObjectId() const { return object_id_; }
	asset::Guid getParentId() const { return parent_id_; }

	virtual void update(double dt) = 0;
	// Actors with custom state must provide their own clone for scene simulation.
	virtual std::shared_ptr<Actor> clone() const { return {}; }

	const math::Transform& getTransform() const { return transform_; }
	void setTransform(const math::Transform& transform)
	{
		if (transform.position != transform_.position || transform.rotation != transform_.rotation || transform.scale != transform_.scale)
		{
			transform_ = transform;
			onTransformChanged();
		}
	}
	void setPosition(const math::Vector3& position)
	{
		math::Transform transform = transform_;
		transform.position = position;
		setTransform(transform);
	}

	const std::string& getName() const { return name_; }

	template<class Component>
	Component* getComponent()
	{
		for (const auto& value : components_)
		{
			if (auto* component = dynamic_cast<Component*>(value.get())) return component;
		}
		return nullptr;
	}

	template<class Component>
	const Component* getComponent() const
	{
		return const_cast<Actor*>(this)->getComponent<Component>();
	}

	template<class Light>
	LightComponent<Light>* addLight(const Light& local)
	{
		if (getComponent<LightComponent<Light>>() || !local.identity.component_id.isValid()) return nullptr;
		for (const auto& component : components_)
		{
			if (component->getComponentId() == local.identity.component_id) return nullptr;
		}
		auto component = std::make_unique<LightComponent<Light>>();
		component->component_id_ = local.identity.component_id;
		component->local_.identity = { object_id_, component->component_id_ };
		component->setLocalLight(local);
		auto* result = component.get();
		addComponent(std::move(component));
		invalidateLightLists();
		return result;
	}

	bool removeLight(asset::Guid id);

protected:
	void refreshLightIdentities();
	bool copyLightsTo(Actor& target) const;
	void addComponent(std::unique_ptr<ActorComponent> component)
	{
		if (!component)
		{
			return;
		}

		component->setOwner(this);
		components_.push_back(std::move(component));
	}

public:
	const std::vector<std::unique_ptr<ActorComponent>>& getComponents() const { return components_; }

protected:
	virtual void onTransformChanged() {}

protected:
	std::string name_;

private:
	friend class StaticMeshActor;
	friend class Scene;
	friend class LightActor;
	void invalidateLightLists();
	std::vector<std::weak_ptr<bool>> light_list_observers_;
	asset::Guid parent_id_;
	asset::Guid object_id_ = asset::Guid::generate().value();
	math::Transform transform_;

protected:
	std::vector<std::unique_ptr<ActorComponent>> components_;
};


class LightActor final : public Actor
{
public:
	explicit LightActor(asset::Guid id) : Actor("Light") { object_id_ = id; }
	void update(double) override {}
	std::shared_ptr<Actor> clone() const override;
};


enum class EMobility
{
	kStatic,
	kMovable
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

	ObjectIdentity getIdentity() const { return { getObjectId(), mesh_renderer_component_->getComponentId() }; }

	void restoreIdentity(ObjectIdentity identity)
	{
		object_id_ = identity.object_id;
		mesh_renderer_component_->component_id_ = identity.component_id;
		refreshLightIdentities();
	}

	// Placement creates another object. Play and undo retain the original IDs.
	std::shared_ptr<StaticMeshActor> duplicate() const
	{
		auto copy = std::static_pointer_cast<StaticMeshActor>(clone());
		if (copy)
		{
			copy->restoreIdentity({});
			for (auto& component : copy->components_)
			{
				if (component.get() == copy->mesh_renderer_component_) continue;
				component->component_id_ = asset::Guid::generate().value();
			}
			copy->refreshLightIdentities();
			copy->parent_id_ = {};
			copy->setSourceModelIndex(kNoSourceModelIndex);
		}
		return copy;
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
		for (MeshSlot& slot : mesh_renderer_component_->mesh_slots_)
		{
			if (slot.model_node_index != asset::ModelNode::kNoParent)
			{
				slot.local_transform = transforms[slot.model_node_index];
			}
		}
		markMeshChanged(true);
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
		movable_nodes_.clear();
		uses_model_node_transforms_ = use_transforms;
		markMeshChanged();
	}
	EMobility getMobility(uint32_t node = asset::ModelNode::kNoParent) const
	{
		if (node == asset::ModelNode::kNoParent)
		{
			return mobility_;
		}
		return movable_nodes_.contains(node) ? EMobility::kMovable : EMobility::kStatic;
	}

	EMobility getEffectiveMobility(uint32_t node) const
	{
		// Moving a parent changes every descendant's world transform.
		if (mobility_ == EMobility::kMovable || movable_nodes_.empty())
		{
			return mobility_;
		}
		for (; node < model_nodes_.size(); node = model_nodes_[node].parent_index)
		{
			if (movable_nodes_.contains(node))
			{
				return EMobility::kMovable;
			}
		}
		return EMobility::kStatic;
	}

	const std::set<uint32_t>& getMovableNodes() const { return movable_nodes_; }

	void setMobility(EMobility mobility, uint32_t node = asset::ModelNode::kNoParent)
	{
		if (getMobility(node) == mobility)
		{
			return;
		}
		if (node == asset::ModelNode::kNoParent)
		{
			mobility_ = mobility;
		}
		else if (node >= model_nodes_.size())
		{
			return;
		}
		else if (mobility == EMobility::kMovable)
		{
			movable_nodes_.insert(node);
		}
		else
		{
			movable_nodes_.erase(node);
		}
		markMeshChanged();
	}

	bool isVisible() const { return visible_; }
	void setVisible(bool visible)
	{
		if (visible_ != visible)
		{
			visible_ = visible;
			markMeshChanged();
		}
	}

	uint64_t getMeshRevision() const { return mesh_revision_; }
	const MeshRendererComponent& getMeshRenderer() const { return *mesh_renderer_component_; }

	void setMeshSlots(std::vector<MeshSlot> slots)
	{
		mesh_renderer_component_->mesh_slots_ = std::move(slots);
		markMeshChanged();
	}

	void setMeshSlot(size_t index, MeshSlot slot)
	{
		ASSERT_MSG_RETURN_VOID(index < mesh_renderer_component_->mesh_slots_.size(), "Invalid mesh slot");
		mesh_renderer_component_->mesh_slots_[index] = std::move(slot);
		markMeshChanged();
	}

	void setMesh(MeshHandle mesh)
	{
		auto& slots = mesh_renderer_component_->mesh_slots_;
		if (slots.empty())
		{
			slots.emplace_back();
		}
		slots.front().mesh = std::move(mesh);
		markMeshChanged();
	}

	const MeshHandle& getMesh() const
	{
		static const MeshHandle empty_mesh{};
		const auto& slots = mesh_renderer_component_->getMeshSlots();
		return slots.empty() ? empty_mesh : slots.front().mesh;
	}

	const MaterialHandle& getMaterial() const
	{
		static const MaterialHandle empty_material{};
		const auto& slots = mesh_renderer_component_->getMeshSlots();
		return slots.empty() ? empty_material : slots.front().material;
	}

protected:
	void onTransformChanged() final { markMeshChanged(true); }
	bool copyMeshStateTo(StaticMeshActor& actor) const
	{
		actor.restoreIdentity(getIdentity());
		if (!copyLightsTo(actor)) return false;
		actor.parent_id_ = getParentId();
		actor.setTransform(getTransform());
		actor.visible_ = visible_;
		actor.mobility_ = mobility_;
		actor.movable_nodes_ = movable_nodes_;
		actor.model_nodes_ = model_nodes_;
		actor.imported_node_transforms_ = imported_node_transforms_;
		actor.model_node_transform_overrides_ = model_node_transform_overrides_;
		actor.uses_model_node_transforms_ = uses_model_node_transforms_;
		actor.source_model_index_ = source_model_index_;
		actor.setMeshSlots(getMeshRenderer().getMeshSlots());
		return true;
	}

private:
	friend class Scene;

	struct MeshObserver
	{
		std::weak_ptr<StaticMeshChanges> changes;
		std::weak_ptr<StaticMeshActor> actor;
	};

	void markMeshChanged(bool transform_only = false)
	{
		++mesh_revision_;
		std::erase_if(mesh_observers_, [transform_only](const MeshObserver& observer)
		{
			const std::shared_ptr<StaticMeshChanges> changes = observer.changes.lock();
			if (!changes)
			{
				return true;
			}
			if (transform_only)
			{
				changes->recordTransform(observer.actor);
			}
			else
			{
				changes->invalidateLayout();
			}
			return false;
		});
	}

	void attachSceneMeshChanges(const std::shared_ptr<StaticMeshChanges>& changes, const std::shared_ptr<StaticMeshActor>& actor)
	{
		for (const MeshObserver& observer : mesh_observers_)
		{
			if (observer.changes.lock() == changes)
			{
				return;
			}
		}
		mesh_observers_.push_back({ changes, actor });
	}

	void detachSceneMeshChanges(const std::shared_ptr<StaticMeshChanges>& changes)
	{
		std::erase_if(mesh_observers_, [&changes](const MeshObserver& observer)
		{
			const std::shared_ptr<StaticMeshChanges> value = observer.changes.lock();
			return !value || value == changes;
		});
	}

private:
	uint64_t mesh_revision_ = 0;
	std::vector<MeshObserver> mesh_observers_;
	std::vector<asset::ModelNode> model_nodes_;
	std::vector<math::Matrix4x4> imported_node_transforms_;
	std::map<uint32_t, ModelNodeTransformOverride> model_node_transform_overrides_;
	EMobility mobility_ = EMobility::kStatic;
	std::set<uint32_t> movable_nodes_;
	bool uses_model_node_transforms_ = false;
	MeshRendererComponent* mesh_renderer_component_ = nullptr;
	size_t source_model_index_ = kNoSourceModelIndex;
	bool visible_ = true;
};

} // namespace scene