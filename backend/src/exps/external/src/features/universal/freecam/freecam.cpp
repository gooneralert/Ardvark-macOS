#include "dm.hpp"
#include <cmath>
#include <cstring>

// Freecam ported from Ardvark (src/features/misc/Misc.cpp, freecam_tick).
// It moves the camera by shifting Humanoid::CameraOffset, so the character
// stays where it is and stays visible. While freecam is active PlatformStand
// is held on, AutoRotate off, and the root part velocity is zeroed each tick.
// CameraOffset/PlatformStand/AutoRotate are restored when freecam turns off.

namespace freecam {

using uptr = uintptr_t;

namespace {

struct State {
    uptr humanoid = 0;
    uptr primitive = 0;
    uint64_t epoch = 0;
    visual::Vec3 savedOffset{};
    visual::Vec3 world{};
    bool savedPlatform = false;
    bool savedRotate = true;
    bool on = false;
};

static thread_local State state;

float dot(const visual::Vec3& a, const visual::Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

bool finite(const visual::Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Ardvark cam_basis(): columns of the camera rotation matrix, look vector is
// the negated third column
bool cameraBasis(const localplayer::Data& player, visual::Vec3& forward, visual::Vec3& right, visual::Vec3& up) {
    float frame[12]{};
    if (!memory::valid(player.cam) || !memory::read(player.cam + Offsets::Camera::CFrame, frame, sizeof(frame)))
        return false;

    for (float value : frame) {
        if (!std::isfinite(value))
            return false;
    }

    right = {frame[0], frame[3], frame[6]};
    up = {frame[1], frame[4], frame[7]};
    forward = {-frame[2], -frame[5], -frame[8]};
    return true;
}

void restore() {
    auto* client = api::current();
    if (state.on && client && state.humanoid && state.epoch == client->epoch &&
        gov::game(memory::base()) == client->game) {
        auto player = localplayer::get();
        if (memory::valid(state.humanoid) && player.humanoid == state.humanoid) {
            memory::write(state.humanoid + Offsets::Humanoid::CameraOffset, state.savedOffset);
            memory::write(state.humanoid + Offsets::Humanoid::PlatformStand, state.savedPlatform);
            memory::write(state.humanoid + Offsets::Humanoid::AutoRotate, state.savedRotate);
        }
    }

    state = {};
}

} // namespace

void reset() {
    restore();
}

bool update(float x, float y, float z, float seconds) {
    auto* client = api::current();
    auto player = localplayer::get();
    if (!memory::valid(player.humanoid) || !memory::valid(player.primitive) || !memory::valid(player.cam))
        return false;

    basepart::Data root{};
    if (!basepart::read(player.hrp, root))
        return false;

    auto epoch = client->epoch.load();
    if (!state.on || state.humanoid != player.humanoid || state.primitive != player.primitive || state.epoch != epoch) {
        reset();

        State data;
        data.humanoid = player.humanoid;
        data.primitive = player.primitive;
        data.epoch = epoch;

        if (!memory::read(player.humanoid + Offsets::Humanoid::CameraOffset, &data.savedOffset, sizeof(data.savedOffset)) ||
            !memory::read(player.humanoid + Offsets::Humanoid::PlatformStand, &data.savedPlatform, sizeof(data.savedPlatform)) ||
            !memory::read(player.humanoid + Offsets::Humanoid::AutoRotate, &data.savedRotate, sizeof(data.savedRotate)) ||
            !finite(data.savedOffset))
            return false;

        state = data;
        state.on = true;
    }

    // Ardvark: keep the humanoid still and stop its own movement
    memory::write(state.humanoid + Offsets::Humanoid::PlatformStand, true);
    memory::write(state.humanoid + Offsets::Humanoid::AutoRotate, false);
    memory::write(state.primitive + Offsets::Primitive::AssemblyLinearVelocity, visual::Vec3{});

    visual::Vec3 forward, right, up;
    if (!cameraBasis(player, forward, right, up))
        return true;

    // Ardvark fly_direction_from_keys for freecam: W/S forward, A/D right,
    // Space/Control world up/down (x, y, z already combined in run.mm)
    visual::Vec3 direction{
        forward.x * z + right.x * x,
        forward.y * z + right.y * x + y,
        forward.z * z + right.z * x
    };

    float speed = config::current().freecam.speed;
    if (input::key(56) || input::key(60)) // left or right shift
        speed *= 3.0f;

    float lengthSq = dot(direction, direction);
    if (lengthSq > 0.01f && std::isfinite(lengthSq) && seconds > 0) {
        float length = std::sqrt(lengthSq);
        float distance = speed * seconds;
        state.world.x += direction.x / length * distance;
        state.world.y += direction.y / length * distance;
        state.world.z += direction.z / length * distance;
    }

    // Ardvark: CameraOffset is relative to the root part rotation, so turn the
    // accumulated world offset into the root's local space
    const float* rot = root.rotation;
    visual::Vec3 rootRight{rot[0], rot[3], rot[6]};
    visual::Vec3 rootUp{rot[1], rot[4], rot[7]};
    visual::Vec3 rootBack{rot[2], rot[5], rot[8]};

    visual::Vec3 local{dot(state.world, rootRight), dot(state.world, rootUp), dot(state.world, rootBack)};
    visual::Vec3 offset{
        state.savedOffset.x + local.x,
        state.savedOffset.y + local.y,
        state.savedOffset.z + local.z
    };
    if (!finite(offset))
        return false;

    return memory::write(state.humanoid + Offsets::Humanoid::CameraOffset, offset);
}

}
