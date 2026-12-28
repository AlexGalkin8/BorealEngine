#include "scene.h"
#include "camera.h"
#include "fpscamera.h"
#include "foliage.h"
#include "resourcemanager.h"

#include <engine/core/utility/log.h>
#include <engine/core/utility/utility.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <set>
#include <utility>


namespace scene {

static math::Vector3 eulerDegrees(const math::Quaternion& rotation)
{
	const auto m = rotation.toMatrix4x4();
	const float c = std::hypot(m.at(0, 0), m.at(1, 0));
	const float y = math::degrees(std::atan2(-m.at(2, 0), c));
	if (c < 0.000001f) return { 0, y, math::degrees(std::atan2(-m.at(0, 1), m.at(1, 1))) };
	return { math::degrees(std::atan2(m.at(2, 1), m.at(2, 2))), y, math::degrees(std::atan2(m.at(1, 0), m.at(0, 0))) };
}


static math::Quaternion lightRotation(math::Vector3 degrees)
{
	return math::Quaternion::fromEuler(math::radians(degrees.x), math::radians(degrees.y), math::radians(degrees.z));
}


template<class Light>
Light LightComponent<Light>::getWorldLight() const
{
	const auto& pose = getOwner()->getTransform();
	auto light = local_;
	light.position = pose.transformPoint(local_.position);
	light.parent_id = getOwner()->getParentId();
	if constexpr (std::is_same_v<Light, AreaLight>)
	{
		light.rotation_degrees = eulerDegrees(pose.rotation * lightRotation(local_.rotation_degrees));
	}
	return light;
}


template<class Light>
bool LightComponent<Light>::setWorldLight(const Light& world)
{
	auto& actor = *getOwner();
	const auto& pose = actor.getTransform();
	auto local = world;
	if (dynamic_cast<LightActor*>(&actor))
	{
		actor.setPosition(world.position);
		local.position = {};
	}
	else
	{
		const auto& scale = pose.scale;
		if (scale.x == 0 || scale.y == 0 || scale.z == 0) return false;
		const auto offset = pose.rotation.conjugate().rotateVector(world.position - pose.position);
		local.position = { offset.x / scale.x, offset.y / scale.y, offset.z / scale.z };
	}
	if constexpr (std::is_same_v<Light, AreaLight>)
	{
		local.rotation_degrees = eulerDegrees(pose.rotation.conjugate() * lightRotation(world.rotation_degrees));
	}
	setLocalLight(local);
	return true;
}


template class LightComponent<PointLight>;
template class LightComponent<AreaLight>;


void Actor::refreshLightIdentities()
{
	if (auto* point = getComponent<PointLightComponent>()) point->local_.identity = { getObjectId(), point->getComponentId() };
	if (auto* area = getComponent<AreaLightComponent>()) area->local_.identity = { getObjectId(), area->getComponentId() };
}


bool Actor::copyLightsTo(Actor& target) const
{
	for (const auto& component : components_)
	{
		if (const auto* point = dynamic_cast<const PointLightComponent*>(component.get()))
		{
			if (!target.addLight(point->getLocalLight())) return false;
		}
		else if (const auto* area = dynamic_cast<const AreaLightComponent*>(component.get()))
		{
			if (!target.addLight(area->getLocalLight())) return false;
		}
		else if (!dynamic_cast<const MeshRendererComponent*>(component.get())) return false;
	}
	return true;
}


bool Actor::removeLight(asset::Guid id)
{
	invalidateLightLists();
	return std::erase_if(components_, [id](const auto& component)
	{
		return component->getComponentId() == id &&
			(dynamic_cast<PointLightComponent*>(component.get()) || dynamic_cast<AreaLightComponent*>(component.get()));
	}) != 0;
}


std::shared_ptr<Actor> LightActor::clone() const
{
	auto copy = std::make_shared<LightActor>(getObjectId());
	copy->parent_id_ = getParentId();
	copy->setTransform(getTransform());
	return copyLightsTo(*copy) ? copy : nullptr;
}


const Actor* Scene::findActor(asset::Guid id) const
{
	for (const auto& actor : actors_) if (actor->getObjectId() == id) return actor.get();
	return nullptr;
}


Actor* Scene::findActor(asset::Guid id)
{
	return const_cast<Actor*>(std::as_const(*this).findActor(id));
}


template<class Light>
bool Scene::insertStandaloneLight(const Light& light, size_t index)
{
	const auto id = light.identity.object_id;
	if (!id.isValid() || findActor(id) || findGroup(id) || (light.parent_id.isValid() && !findGroup(light.parent_id))) return false;
	auto actor = std::make_shared<LightActor>(id);
	auto* component = actor->addLight(light);
	if (!component || !component->setWorldLight(light)) return false;
	actor->parent_id_ = light.parent_id;
	auto it = actors_.begin();
	for (; it != actors_.end() && dynamic_cast<LightActor*>(it->get()); ++it)
	{
		if ((*it)->getComponent<LightComponent<Light>>() && index-- == 0) break;
	}
	trackLights(*actor);
	actors_.insert(it, std::move(actor));
	return true;
}


bool Scene::insertLight(const PointLight& light, size_t index)
{
	prepareLights();
	return points_.size() < kMaxPointLights && insertStandaloneLight(light, index);
}


bool Scene::insertLight(const AreaLight& light, size_t index)
{
	return insertStandaloneLight(light, index);
}


template<class Light>
static bool updateWorldLight(Scene& scene, const Light& light)
{
	auto* actor = scene.findActor(light.identity.object_id);
	auto* component = actor ? actor->getComponent<LightComponent<Light>>() : nullptr;
	return component && component->getComponentId() == light.identity.component_id && component->setWorldLight(light);
}


bool Scene::updateLight(const PointLight& light) { return updateWorldLight(*this, light); }
bool Scene::updateLight(const AreaLight& light) { return updateWorldLight(*this, light); }


bool Scene::removeLight(ObjectIdentity identity)
{
	auto* actor = findActor(identity.object_id);
	if (!actor || !actor->removeLight(identity.component_id)) return false;
	if (dynamic_cast<LightActor*>(actor) && actor->getComponents().empty())
		std::erase_if(actors_, [actor](const auto& item) { return item.get() == actor; });
	return true;
}


void Actor::invalidateLightLists()
{
	std::erase_if(light_list_observers_, [](const auto& observer)
	{
		const auto dirty = observer.lock();
		if (dirty) *dirty = true;
		return !dirty;
	});
}


void Scene::trackLights(Actor& actor)
{
	actor.light_list_observers_.push_back(lights_dirty_);
	*lights_dirty_ = true;
}


void Scene::untrackLights(Actor& actor)
{
	std::erase_if(actor.light_list_observers_, [this](const auto& observer)
	{
		return observer.expired() || observer.lock() == lights_dirty_;
	});
	*lights_dirty_ = true;
}


// Only structural edits change the list. Transform and property changes are
// resolved when publishing the snapshot, without visiting unrelated meshes.
void Scene::prepareLights() const
{
	if (!*lights_dirty_) return;
	points_.clear();
	areas_.clear();
	standalone_points_ = 0;
	standalone_areas_ = 0;
	for (const auto& actor : actors_)
	{
		if (const auto* point = actor->getComponent<PointLightComponent>())
		{
			points_.push_back(point);
			if (dynamic_cast<const LightActor*>(actor.get())) ++standalone_points_;
		}
		if (const auto* area = actor->getComponent<AreaLightComponent>())
		{
			areas_.push_back(area);
			if (dynamic_cast<const LightActor*>(actor.get())) ++standalone_areas_;
		}
	}
	*lights_dirty_ = false;
}


void Scene::collectPointLights(std::vector<PointLight>& output) const
{
	prepareLights();
	output.clear();
	output.reserve(points_.size());
	for (const auto* component : points_) output.push_back(component->getWorldLight());
}


std::vector<PointLight> Scene::getPointLights() const
{
	std::vector<PointLight> result;
	collectPointLights(result);
	return result;
}


std::vector<AreaLight> Scene::getAreaLights() const
{
	prepareLights();
	std::vector<AreaLight> result;
	result.reserve(areas_.size());
	for (const auto* component : areas_) result.push_back(component->getWorldLight());
	return result;
}


std::vector<PointLight> Scene::getStandalonePointLights() const
{
	prepareLights();
	std::vector<PointLight> result;
	result.reserve(standalone_points_);
	for (size_t i = 0; i < standalone_points_; ++i) result.push_back(points_[i]->getWorldLight());
	return result;
}


std::vector<AreaLight> Scene::getStandaloneAreaLights() const
{
	prepareLights();
	std::vector<AreaLight> result;
	result.reserve(standalone_areas_);
	for (size_t i = 0; i < standalone_areas_; ++i) result.push_back(areas_[i]->getWorldLight());
	return result;
}


Scene::Scene(const std::string& name)
	: name_(name)
	, camera_(std::make_unique<Camera>())
	, resource_manager_(ResourceManager::create())
	, actors_{}
	, static_mesh_actors_{}
{
}


Scene::~Scene()
{
	for (auto& actor : actors_) untrackLights(*actor);
}


std::unique_ptr<Scene> Scene::clone(const platform::IInput& input) const
{
	std::unique_ptr<Scene> scene = std::make_unique<Scene>(name_);
	scene->environment_path_ = environment_path_;
	scene->resource_manager_ = resource_manager_;
	scene->terrain_ = terrain_;
	scene->terrain_material_ = terrain_material_;
	scene->terrain_cover_ = terrain_cover_;
	scene->foliage_ = foliage_;
	scene->exposure_ev_ = exposure_ev_;
	scene->diffuse_ibl_intensity_ = diffuse_ibl_intensity_;
	scene->point_shadow_map_budget_ = point_shadow_map_budget_;
	scene->show_sun_disk_ = show_sun_disk_;
	scene->directional_light_ = directional_light_;
	scene->setHasDirectionalLight(has_directional_light_);
	scene->groups_ = groups_;
	scene->fog_ = fog_;
	scene->has_fog_ = has_fog_;

	const bool fps_camera = camera_->getType() == ECameraType::kFps;
	if (fps_camera || !has_camera_)
	{
		std::unique_ptr<FpsCamera> camera = std::make_unique<FpsCamera>(input);
		if (fps_camera)
		{
			camera->setMoveSpeed(static_cast<const FpsCamera&>(*camera_).getMoveSpeed());
		}
		scene->setCamera(std::move(camera));
	}
	Camera& camera = scene->getCamera();
	camera.setLookAt(camera_->getPosition(), camera_->getTarget(), camera_->getUp());
	camera.setPerspective(camera_->getFovY(), camera_->getAspect(), camera_->getNearPlane(), camera_->getFarPlane());
	if (scene->terrain_ && camera.getType() == ECameraType::kFps)
	{
		static_cast<FpsCamera&>(camera).placeOnTerrain(*scene->terrain_);
	}
	scene->has_camera_ = has_camera_;

	for (const std::shared_ptr<Actor>& actor : actors_)
	{
		const std::shared_ptr<Actor> copy = actor->clone();
		if (!copy)
		{
			LOG_ERROR("Scene", "Could not clone actor '{}' for simulation.", actor->getName());
			return nullptr;
		}
		scene->addActor(copy);
	}

	return scene;
}


void Scene::draw()
{
}


void Scene::update(double dt, bool update_camera)
{
	if (camera_ && update_camera)
	{
		if (terrain_ && camera_->getType() == ECameraType::kFps)
		{
			static_cast<FpsCamera&>(*camera_).updateGrounded(dt, *terrain_);
		}
		else
		{
			camera_->update(dt);
		}
	}

	for (auto& actor : actors_)
	{
		actor->update(dt);
	}
}


Camera& Scene::getCamera()
{
	return *camera_;
}


const Camera& Scene::getCamera() const
{
	return *camera_;
}


void Scene::setCamera(std::unique_ptr<Camera> camera)
{
	if (camera)
	{
		camera_ = std::move(camera);
	}
}


void Scene::setTerrain(std::shared_ptr<const Terrain> terrain)
{
	terrain_ = std::move(terrain);
}


bool Scene::setTerrainMaterial(TerrainMaterial material, bool allow_unavailable_asset)
{
	return setTerrainLayer(terrain_material_, std::move(material), allow_unavailable_asset);
}


bool Scene::setTerrainCover(TerrainMaterial material, bool allow_unavailable_asset)
{
	return setTerrainLayer(terrain_cover_, std::move(material), allow_unavailable_asset);
}


void Scene::setFoliage(std::shared_ptr<const FoliageLayer> foliage)
{
	if (foliage && foliage->model)
	{
		resource_manager_->prepareActorModels(*foliage->model);
	}
	foliage_ = std::move(foliage);
}


bool Scene::setTerrainLayer(TerrainMaterial& layer, TerrainMaterial material, bool allow_unavailable_asset)
{
	if (!std::isfinite(material.tile_size_meters) || material.tile_size_meters < TerrainMaterial::kMinTileSize ||
		material.tile_size_meters > TerrainMaterial::kMaxTileSize)
	{
		return false;
	}
	if (!material.asset_path.empty() && material.asset_path != layer.asset_path)
	{
		const std::filesystem::path path(utility::translateStringToWString(material.asset_path));
		std::wstring extension = path.extension().wstring();
		std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t character) { return std::towlower(character); });
		if (!path.is_absolute() || (extension != L".gltf" && extension != L".glb" && extension != L".bmat"))
		{
			return false;
		}
		if (!resource_manager_->loadTerrainMaterial(material.asset_path))
		{
			LOG_WARNING("Scene", "Could not load terrain material '{}' as an opaque metallic-roughness material.", material.asset_path);
			if (!allow_unavailable_asset)
			{
				return false;
			}
		}
	}
	layer = std::move(material);
	return true;
}


void Scene::setPointShadowMapBudget(uint32_t budget)
{
	point_shadow_map_budget_ = std::min(budget, kMaxPointShadowMaps);
}


void Scene::setHasDirectionalLight(bool has_directional_light)
{
	has_directional_light_ = has_directional_light;
	if (!has_directional_light_)
	{
		directional_light_.enabled = false;
	}
}


// Parent pivots use uniform scale so rotated children always remain representable as TRS.
static bool validPivot(const math::Transform& value)
{
	const auto& p = value.position;
	const auto& s = value.scale;
	return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
		std::isfinite(s.x) && s.x > 0.00001f && s.x == s.y && s.y == s.z &&
		std::abs(value.rotation.lengthSq() - 1.0f) < 0.0001f;
}


const TransformGroup* Scene::findGroup(asset::Guid id) const
{
	for (const auto& group : groups_)
	{
		if (group.id == id) return &group;
	}
	return nullptr;
}


bool Scene::addGroup(const TransformGroup& group)
{
	if (!group.id.isValid() || group.name.empty() || !validPivot(group.world) || findGroup(group.id) ||
		(group.parent_id.isValid() && !findGroup(group.parent_id))) return false;
	for (const auto& actor : actors_) if (actor->getObjectId() == group.id) return false;
	groups_.push_back(group);
	return true;
}


bool Scene::renameGroup(asset::Guid id, const std::string& name)
{
	if (name.find_first_not_of(" \t") == std::string::npos) return false;
	for (auto& group : groups_)
	{
		if (group.id != id) continue;
		group.name = name;
		return true;
	}
	return false;
}


bool Scene::removeEmptyGroup(asset::Guid id)
{
	if (!id.isValid()) return false;
	for (const auto& group : groups_) if (group.parent_id == id) return false;
	for (const auto& actor : actors_) if (actor->getParentId() == id) return false;
	return std::erase_if(groups_, [id](const auto& group) { return group.id == id; }) != 0;
}


// Reparent in world space, including detach (zero parent).
bool Scene::setParent(asset::Guid child, asset::Guid parent)
{
	if (!child.isValid() || (parent.isValid() && !findGroup(parent))) return false;
	for (auto node = findGroup(parent); node; node = findGroup(node->parent_id))
	{
		if (node->id == child) return false;
	}
	for (auto& group : groups_)
	{
		if (group.id == child)
		{
			group.parent_id = parent;
			return true;
		}
	}
	for (auto& actor : actors_)
	{
		if (actor->getObjectId() == child)
		{
			actor->parent_id_ = parent;
			return true;
		}
	}
	return false;
}


math::Transform Scene::getLocalTransform(asset::Guid parent, const math::Transform& world) const
{
	const auto* group = findGroup(parent);
	if (!group) return world;
	const auto& pivot = group->world;
	const auto inverse = pivot.rotation.conjugate();
	return { inverse.rotateVector(world.position - pivot.position) / pivot.scale.x,
		(inverse * world.rotation).normalized(), world.scale / pivot.scale.x };
}


math::Transform Scene::getWorldTransform(asset::Guid parent, const math::Transform& local) const
{
	const auto* group = findGroup(parent);
	return group ? group->world * local : local;
}


bool Scene::setGroupTransform(asset::Guid id, const math::Transform& world)
{
	const auto* root = findGroup(id);
	if (!root || !validPivot(world)) return false;
	const auto target = world;
	// Resolve membership once per edit. Read current world poses so gizmo, simulation
	// and undo edits made directly to a leaf are preserved on the next parent move.
	std::set<asset::Guid> subtree{ id };
	std::vector<asset::Guid> pending{ id };
	while (!pending.empty())
	{
		const auto current = pending.back();
		pending.pop_back();
		for (const auto& group : groups_)
		{
			if (group.parent_id == current && subtree.insert(group.id).second) pending.push_back(group.id);
		}
	}
	std::vector<std::pair<TransformGroup*, math::Transform>> changes;
	for (auto& group : groups_)
	{
		if (!subtree.contains(group.id)) continue;
		const auto next = group.id == id ? target : target * getLocalTransform(id, group.world);
		if (!validPivot(next)) return false;
		changes.emplace_back(&group, next);
	}
	for (const auto& actor : actors_)
	{
		if (subtree.contains(actor->getParentId()))
			actor->setTransform(target * getLocalTransform(id, actor->getTransform()));
	}
	for (const auto& [group, next] : changes) group->world = next;
	return true;
}


void Scene::addActor(const std::shared_ptr<Actor>& actor)
{
	if (!actor)
	{
		return;
	}

	trackLights(*actor);
	if (dynamic_cast<LightActor*>(actor.get()))
	{
		const auto first_mesh = std::find_if(actors_.begin(), actors_.end(), [](const auto& item) { return !dynamic_cast<LightActor*>(item.get()); });
		actors_.insert(first_mesh, actor);
	}
	else actors_.push_back(actor);

	if (auto static_mesh_actor = std::dynamic_pointer_cast<StaticMeshActor>(actor))
	{
		static_mesh_actors_.push_back(static_mesh_actor);
		static_mesh_actor->attachSceneMeshChanges(static_mesh_changes_, static_mesh_actor);
		static_mesh_changes_->invalidateLayout();
	}
}


void Scene::insertStaticMeshActor(const std::shared_ptr<StaticMeshActor>& actor, size_t index)
{
	if (!actor)
	{
		return;
	}
	if (index >= static_mesh_actors_.size())
	{
		addActor(actor);
		return;
	}
	const auto actor_position = std::find(actors_.begin(), actors_.end(), static_mesh_actors_[index]);
	trackLights(*actor);
	actors_.insert(actor_position, actor);
	static_mesh_actors_.insert(static_mesh_actors_.begin() + static_cast<std::ptrdiff_t>(index), actor);
	actor->attachSceneMeshChanges(static_mesh_changes_, actor);
	static_mesh_changes_->invalidateLayout();
}


void Scene::removeActor(const std::shared_ptr<Actor>& actor)
{
	if (actor) untrackLights(*actor);
	auto actor_it = std::remove(actors_.begin(), actors_.end(), actor);
	actors_.erase(actor_it, actors_.end());

	if (auto static_mesh_actor = std::dynamic_pointer_cast<StaticMeshActor>(actor))
	{
		auto mesh_it = std::remove(static_mesh_actors_.begin(), static_mesh_actors_.end(), static_mesh_actor);
		if (mesh_it != static_mesh_actors_.end())
		{
			static_mesh_actors_.erase(mesh_it, static_mesh_actors_.end());
			static_mesh_actor->detachSceneMeshChanges(static_mesh_changes_);
			static_mesh_changes_->invalidateLayout();
		}
	}
}


void Scene::prepareStaticMeshResources() const
{
	const uint64_t layout_revision = static_mesh_changes_->layout_revision;
	if (prepared_mesh_layout_revision_ == layout_revision)
	{
		return;
	}

	for (const std::shared_ptr<StaticMeshActor>& actor : static_mesh_actors_)
	{
		if (actor->isVisible())
		{
			resource_manager_->prepareActorModels(*actor);
		}
	}
	prepared_mesh_layout_revision_ = layout_revision;
}


const std::vector<std::shared_ptr<StaticMeshActor>>& Scene::getStaticMeshActors() const
{
	return static_mesh_actors_;
}

}  // namespace scene
