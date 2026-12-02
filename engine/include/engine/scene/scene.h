#pragma once

#include <engine/scene/actor.h>

#include <string>
#include <memory>
#include <vector>


namespace platform {
class IInput;
}

namespace scene {
class Camera;
class ResourceManager;
}  // namespace scene


namespace scene
{

enum class EShadowFilter
{
	kPcf,
	kPcss,
};


inline constexpr float kMaxShadowLightAngularRadiusDegrees = 5.0f;


struct DirectionalLight
{
	math::Vector3 direction_to_light = { 0.36f, 0.48f, -0.8f };
	math::Vector3 color = { 1.0f, 1.0f, 1.0f };
	float intensity = 2.0f;
	bool enabled = true;
	bool use_lux = false;
	math::Vector3 shadow_center = { 0.0f, 0.0f, 0.0f };
	float shadow_width = 16.0f;
	float shadow_depth_bias = 0.0256f;
	float shadow_normal_bias = 0.018f;
	float cascade_shadow_distance = 0.0f;
	EShadowFilter shadow_filter = EShadowFilter::kPcf;
	float shadow_light_angular_radius_degrees = 1.0f;
};


inline constexpr uint32_t kMaxPointLights = 4;

struct PointLight
{
	math::Vector3 position = { 0.0f, 0.0f, -1.0f };
	math::Vector3 color = { 1.0f, 1.0f, 1.0f };
	float intensity = 2.0f;
	float radius = 3.0f;
	bool enabled = true;
};


inline constexpr float kMinExposureEv = -8.0f;
inline constexpr float kMaxExposureEv = 8.0f;
inline constexpr float kMaxDiffuseIblIntensity = 4.0f;


class Scene
{
public:
	Scene(const std::string& name);
	~Scene();

	std::unique_ptr<Scene> clone(const platform::IInput& input) const;

	void draw();
	void update(double dt, bool update_camera = true);

	const std::string& getName() const { return name_; }
	ResourceManager& getResourceManager() { return *resource_manager_; }
	const ResourceManager& getResourceManager() const { return *resource_manager_; }

	Camera& getCamera();
	const Camera& getCamera() const;

	void setCamera(std::unique_ptr<Camera> camera);

	const std::string& getEnvironmentPath() const { return environment_path_; }
	float getExposureEv() const { return exposure_ev_; }
	float getDiffuseIblIntensity() const { return diffuse_ibl_intensity_; }
	bool usesDirectionalSkySun() const { return use_directional_sky_sun_; }

	void setEnvironmentPath(const std::string& path) { environment_path_ = path; }
	void setExposureEv(float exposure_ev) { exposure_ev_ = exposure_ev; }
	void setDiffuseIblIntensity(float intensity) { diffuse_ibl_intensity_ = intensity; }
	void setDirectionalSkySun(bool enabled) { use_directional_sky_sun_ = enabled; }

	DirectionalLight& getDirectionalLight() { return directional_light_; }
	const DirectionalLight& getDirectionalLight() const { return directional_light_; }

	std::vector<PointLight>& getPointLights() { return point_lights_; }
	const std::vector<PointLight>& getPointLights() const { return point_lights_; }

	void addActor(const std::shared_ptr<Actor>& actor);
	void insertStaticMeshActor(const std::shared_ptr<StaticMeshActor>& actor, size_t index);
	void removeActor(const std::shared_ptr<Actor>& actor);

	const std::vector<std::shared_ptr<StaticMeshActor>>& getStaticMeshActors() const;

private:
	const std::string name_;
	std::unique_ptr<Camera> camera_;
	std::shared_ptr<ResourceManager> resource_manager_;
	std::string environment_path_;
	float exposure_ev_ = 0.0f;
	float diffuse_ibl_intensity_ = 1.0f;
	bool use_directional_sky_sun_ = false;
	DirectionalLight directional_light_;
	std::vector<PointLight> point_lights_;
	std::vector<std::shared_ptr<Actor>> actors_;
	std::vector<std::shared_ptr<StaticMeshActor>> static_mesh_actors_;
};

}  // namespace scene
