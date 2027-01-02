#pragma once

#include "roblox.hpp"

namespace games::flingthingsandpeople {

using uptr = uintptr_t;

bool active();
bool silent();

namespace features::aimbot {

bool pick(uintptr_t& target, visual::Vec3& point);

}

}

namespace games::phantomforces {

using uptr = uintptr_t;

enum class Body {
    Head,
    Torso,
    Limb
};

struct Entry {
    uptr model = 0;
    uptr player = 0;
    uptr folder = 0;
    uptr head = 0;
    uptr torso = 0;
    uptr armL = 0;
    uptr armR = 0;
    uptr legL = 0;
    uptr legR = 0;
    bool teammate = false;
    std::string name;
    float color[3] = {0.949f, 0.953f, 0.953f};
};

bool active();
bool inPlace();
bool silent();
bool part(uptr inst, basepart::Data& out, Body body);
bool localPosition(visual::Vec3& out);
bool localTracer(visual::Vec3& out);
std::vector<Entry> players();

namespace features::aimbot {

bool pick(uptr& target, const visual::State& state, const visual::Vec2& center, visual::Vec3& point);
bool silentAim(const visual::Vec3& point, bool clicking);
void silentStop();

}

namespace tracers {

int run(bool background = false);
// Live diagnostics for /pftracers/state.
std::string state();

}

}
