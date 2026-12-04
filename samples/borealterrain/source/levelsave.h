#pragma once

#include <string_view>


namespace scene {
class Scene;
}  // namespace scene


namespace borealterrain {

bool saveLevelState(std::string_view level_name, const scene::Scene& scene);
bool loadLevelState(std::string_view level_name, scene::Scene& scene);

}  // namespace borealterrain
