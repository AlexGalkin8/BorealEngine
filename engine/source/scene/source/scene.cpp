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
#include <utility>


namespace scene {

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
	scene->use_directional_sky_sun_ = use_directional_sky_sun_;
	scene->directional_light_ = directional_light_;
	scene->setHasDirectionalLight(has_directional_light_);
	scene->point_lights_ = point_lights_;
	scene->area_lights_ = area_lights_;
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
		if (!path.is_absolute() || (extension != L".gltf" && extension != L".glb"))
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


void Scene::addActor(const std::shared_ptr<Actor>& actor)
{
	if (!actor)
	{
		return;
	}

	actors_.push_back(actor);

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
	actors_.insert(actor_position, actor);
	static_mesh_actors_.insert(static_mesh_actors_.begin() + static_cast<std::ptrdiff_t>(index), actor);
	actor->attachSceneMeshChanges(static_mesh_changes_, actor);
	static_mesh_changes_->invalidateLayout();
}


void Scene::removeActor(const std::shared_ptr<Actor>& actor)
{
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
