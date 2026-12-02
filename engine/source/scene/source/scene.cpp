#include "scene.h"
#include "camera.h"
#include "fpscamera.h"
#include "resourcemanager.h"

#include <engine/core/utility/log.h>

#include <algorithm>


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
	scene->exposure_ev_ = exposure_ev_;
	scene->diffuse_ibl_intensity_ = diffuse_ibl_intensity_;
	scene->use_directional_sky_sun_ = use_directional_sky_sun_;
	scene->directional_light_ = directional_light_;
	scene->point_lights_ = point_lights_;

	if (camera_->getType() == ECameraType::kFps)
	{
		scene->setCamera(std::make_unique<FpsCamera>(input));
	}
	Camera& camera = scene->getCamera();
	camera.setLookAt(camera_->getPosition(), camera_->getTarget(), camera_->getUp());
	camera.setPerspective(camera_->getFovY(), camera_->getAspect(), camera_->getNearPlane(), camera_->getFarPlane());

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
		camera_->update(dt);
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
	}
}


void Scene::insertStaticMeshActor(const std::shared_ptr<StaticMeshActor>& actor, size_t index)
{
	if (index >= static_mesh_actors_.size())
	{
		addActor(actor);
		return;
	}
	const auto actor_position = std::find(actors_.begin(), actors_.end(), static_mesh_actors_[index]);
	actors_.insert(actor_position, actor);
	static_mesh_actors_.insert(static_mesh_actors_.begin() + static_cast<std::ptrdiff_t>(index), actor);
}


void Scene::removeActor(const std::shared_ptr<Actor>& actor)
{
	auto actor_it = std::remove(actors_.begin(), actors_.end(), actor);
	actors_.erase(actor_it, actors_.end());

	if (auto static_mesh_actor = std::dynamic_pointer_cast<StaticMeshActor>(actor))
	{
		auto mesh_it = std::remove(static_mesh_actors_.begin(), static_mesh_actors_.end(), static_mesh_actor);
		static_mesh_actors_.erase(mesh_it, static_mesh_actors_.end());
	}
}


const std::vector<std::shared_ptr<StaticMeshActor>>& Scene::getStaticMeshActors() const
{
	return static_mesh_actors_;
}

}  // namespace scene
