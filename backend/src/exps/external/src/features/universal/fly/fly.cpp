#include "dm.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

// Fly ported from Ardvark (https://github.com/gooneralert/Ardvark) Fly.cpp,
// which comes from charm-main's movement module:
//   * fly
//   * get_camera_fly_basis
//   * fly_direction_from_keys
//   * write_velocity_stable
//
// Velocity-based flight: while fly is enabled, workspace gravity is zeroed and
// the local HumanoidRootPart primitive is pushed along the camera basis scaled
// by (max(0.1, fly_speed) * kMoveSpeedMultiplier). Gravity is restored once fly
// is disabled. The velocity is written as a dense burst so the physics step
// can not override the direction in between.

namespace fly {

static thread_local Saved saved;

namespace {

constexpr float kMoveSpeedMultiplier = 2.5f; // Ardvark kMoveSpeedMultiplier
constexpr float kFallbackGravity = 196.2f;

visual::Vec3 normalizeOr(const visual::Vec3& v, const visual::Vec3& fallback) {
    float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
    if (lenSq > 1e-6f && std::isfinite(lenSq)) {
        float len = std::sqrt(lenSq);
        return {v.x / len, v.y / len, v.z / len};
    }
    return fallback;
}

// columns of the camera's rotation matrix (Ardvark camera_fly_basis)
void cameraBasis(uptr cam, visual::Vec3& forward, visual::Vec3& right, visual::Vec3& up) {
    float rot[9]{};
    if (!memory::valid(cam) || !memory::read(cam + Offsets::Camera::CFrame, rot, sizeof(rot))) {
        forward = {0.0f, 0.0f, 1.0f};
        right = {1.0f, 0.0f, 0.0f};
        up = {0.0f, 1.0f, 0.0f};
        return;
    }

    right = normalizeOr({rot[0], rot[3], rot[6]}, {1.0f, 0.0f, 0.0f});
    up = normalizeOr({rot[1], rot[4], rot[7]}, {0.0f, 1.0f, 0.0f});
    forward = normalizeOr({rot[2], rot[5], rot[8]}, {0.0f, 0.0f, 1.0f});
}

// a single zero gravity write was seen to not stick, so write it back three
// times, ~0.1 s apart (Ardvark restore_gravity_robust)
void restoreGravity() {
    auto* client = api::current();
    if (saved.world && saved.epoch == client->epoch && gov::game(memory::base()) == client->game) {
        for (int i = 0; i < 3; ++i) {
            memory::write(saved.world + Offsets::World::Gravity, saved.gravity);
            if (i < 2)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    saved = {};
    client->flying = false;
}

float originalGravity(uptr workspace, uptr world) {
    float value = 0;
    if (memory::read(world + Offsets::World::Gravity, &value, sizeof(value)) && std::isfinite(value) && value > 0)
        return value;

    float fallback = 0;
    if (memory::valid(workspace) &&
        memory::read(workspace + Offsets::Workspace::ReadOnlyGravity, &fallback, sizeof(fallback)) &&
        std::isfinite(fallback) && fallback > 0 && fallback < 5000)
        return fallback;

    return kFallbackGravity;
}

bool save(const localplayer::Data& player) {
    Saved data;
    data.humanoid = player.humanoid;
    data.primitive = player.primitive;
    data.epoch = api::current()->epoch;

    auto workspace = services::WorkspaceService();
    data.world = memory::valid(workspace) ? memory::read<uptr>(workspace + Offsets::Workspace::World) : 0;
    if (!memory::valid(data.world))
        return false;

    data.gravity = originalGravity(workspace, data.world);

    if (data.epoch != api::current()->epoch || gov::game(memory::base()) != api::current()->game)
        return false;

    saved = data;
    api::current()->flying = true;
    return true;
}

// Ardvark write_velocity_stable: dense burst, no sleep, so the direction can
// not be overridden between physics ticks. Re-check each write so a destroyed
// character never gets hammered on freed memory.
void writeVelocity(uptr primitive, const visual::Vec3& velocity) {
    if (!memory::valid(primitive))
        return;

    uptr addr = primitive + Offsets::Primitive::AssemblyLinearVelocity;
    for (int i = 0; i < 256; ++i) {
        if (!memory::valid(primitive))
            break;
        memory::write(addr, velocity);
    }
}

} // namespace

void reset() {
    restoreGravity();
}

bool update() {
    const auto& settings = config::current().fly;
    auto* client = api::current();

    auto player = localplayer::get();
    if (!memory::valid(player.humanoid) || !memory::valid(player.primitive) || !memory::valid(player.cam))
        return false;

    auto epoch = client->epoch.load();
    if (!saved.primitive || saved.primitive != player.primitive || saved.humanoid != player.humanoid || saved.epoch != epoch) {
        reset();
        if (!save(player))
            return false;
    }

    if (!memory::valid(saved.world))
        return false;

    visual::Vec3 forward, right, up;
    cameraBasis(player.cam, forward, right, up);

    // Ardvark fly_direction_from_keys: W/S/A/D + Space/Control
    visual::Vec3 direction{};
    if (input::robloxFocused()) {
        if (input::key(settings.forward)) {
            direction.x -= forward.x;
            direction.y -= forward.y;
            direction.z -= forward.z;
        }
        if (input::key(settings.back)) {
            direction.x += forward.x;
            direction.y += forward.y;
            direction.z += forward.z;
        }
        if (input::key(settings.left)) {
            direction.x -= right.x;
            direction.y -= right.y;
            direction.z -= right.z;
        }
        if (input::key(settings.right)) {
            direction.x += right.x;
            direction.y += right.y;
            direction.z += right.z;
        }
        if (input::key(settings.up)) {
            direction.x += up.x;
            direction.y += up.y;
            direction.z += up.z;
        }
        if (input::key(settings.down)) {
            direction.x -= up.x;
            direction.y -= up.y;
            direction.z -= up.z;
        }
    }

    visual::Vec3 velocity{};
    float lengthSq = direction.x * direction.x + direction.y * direction.y + direction.z * direction.z;
    if (lengthSq > 1e-6f && std::isfinite(lengthSq)) {
        float length = std::sqrt(lengthSq);
        float speed = (settings.speed > 0.1f ? settings.speed : 0.1f) * kMoveSpeedMultiplier;
        velocity = {
            direction.x / length * speed,
            direction.y / length * speed,
            direction.z / length * speed
        };
    }

    bool ok = memory::write(saved.world + Offsets::World::Gravity, 0.0f);
    writeVelocity(saved.primitive, velocity);
    return ok;
}

}
