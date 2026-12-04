#pragma once

#include <engine/scene/camera.h>
#include <engine/scene/terrainwalk.h>
#include <engine/platform/input.h>


namespace scene {

class FpsCamera final : public Camera
{
public:
	explicit FpsCamera(const platform::IInput& input);
	~FpsCamera() = default;

	void setMoveSpeed(float move_speed);
	float getMoveSpeed() const { return move_speed_; }

	void placeOnTerrain(const Terrain& terrain, bool keep_height = false);
	void updateGrounded(double dt, const Terrain& terrain);

	ECameraType getType() const override { return ECameraType::kFps; }
	void update(double dt) override;

private:
	void updateLook();
	float getMovementDistance(double dt) const;
	math::Vector2 getHorizontalInput() const;
	void updateGroundedPose();

private:
	const platform::IInput& input_;
	float move_speed_;
	TerrainWalkState walker_{};
	bool terrain_walk_initialized_ = false;
};

}  // namespace scene
