#pragma once

#include <engine/scene/actor.h>
#include <engine/math/quaternion.h>
#include <engine/math/math_utils.h>

namespace scene {

class RotatingActor final : public StaticMeshActor
{
public:
    RotatingActor(
        const std::string& name = "rotating_actor",
        const math::Vector3& axis = math::Vector3(0.0f, 1.0f, 0.0f),
        float angular_speed_radians = math::constants::kTwoPi * 0.15f)
        : StaticMeshActor(name)
        , axis_(axis)
        , angular_speed_radians_(angular_speed_radians)
        , angle_(0.0f)
    {
        MeshSlot slot;
        slot.mesh.resource_path = "data/rabbit.glb";
        slot.material.name = "default";
        setMeshSlots({ std::move(slot) });
    }

    void update(double dt) override
    {
        angle_ += angular_speed_radians_ * static_cast<float>(dt);
        math::Transform transform = getTransform();
        transform.rotation = math::Quaternion::fromAxisAngle(axis_, angle_);
        setTransform(transform);
    }

    std::shared_ptr<Actor> clone() const override
    {
        std::shared_ptr<RotatingActor> actor = std::make_shared<RotatingActor>(name_, axis_, angular_speed_radians_);
        actor->angle_ = angle_;
        return copyMeshStateTo(*actor) ? actor : nullptr;
    }

    void setAxis(const math::Vector3& axis) { axis_ = axis; }
    void setAngularSpeed(float radians_per_second) { angular_speed_radians_ = radians_per_second; }

private:
    math::Vector3 axis_;
    float angular_speed_radians_;
    float angle_;
};

} // namespace scene
