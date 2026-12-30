#include "dm.hpp"

namespace aimbot {

bool mouseMode(uptr base, uptr& target) {
    visual::State state{};
    if (!visual::state(base, state)) {
        input::tracePick(false, 0, target);
        return false;
    }

    visual::Vec2 center{state.width * 0.5f, state.height * 0.5f};

    visual::Vec3 point{};
    if (!pick(target, state, center, point)) {
        input::tracePick(false, 1, target);
        return false;
    }

    // Aim in camera-angle space. Mouse deltas are converted with a learned
    // scale, so Roblox mouse sensitivity cannot make the loop overshoot.
    bool ok = input::aim(localplayer::get().cam, point, config::current().aimbot.sensitivity);
    input::tracePick(ok, 2, target);
    return ok;
}

}
