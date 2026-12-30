#include "dm.hpp"
#include <cmath>

namespace aimbot {

static thread_local Silent saved;

static_assert(sizeof(Ray) == 64);
static_assert(offsetof(Ray, active) == 8);
static_assert(offsetof(Ray, on) == 16);
static_assert(offsetof(Ray, seq) == 20);
static_assert(offsetof(Ray, point) == 24);
static_assert(offsetof(Ray, origin) == 40);
static_assert(offsetof(Ray, radius) == 52);
static_assert(offsetof(Ray, hits) == 56);

bool silent() {
    return config::current().aimbot.mode == "Silent" || games::flingthingsandpeople::silent() || games::phantomforces::silent();
}

static std::string targetName(uptr target) {
    if (!memory::valid(target))
        return {};
    if (instance::className(target) == "Player") {
        auto display = memory::readString(target + Offsets::Player::DisplayName);
        if (!display.empty())
            return display;
    }
    return instance::name(target);
}

// Remember where the silent aim is redirecting shots so the overlay can draw
// the target helper (line, ring, name).
static void saveSilentPoint(uptr target, const visual::Vec3& point) {
    if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
        return;
    auto* client = api::current();
    if (!client)
        return;
    std::lock_guard hold(client->silentLock);
    if (client->silentNameFor != target || client->silentName.empty()) {
        auto name = targetName(target);
        if (name.size() > 63)
            name.resize(63);
        client->silentName = std::move(name);
        client->silentNameFor = target;
    }
    client->hasSilentPoint = true;
    client->silentPoint = point;
}

static bool install() {
    auto slot = memory::base() + Offsets::WorldRoot::RaycastBoundDesc + Offsets::WorldRoot::FunctionPointerOffset;
    auto fn = memory::base() + Offsets::WorldRoot::RaycastFn;
    std::vector<uint8_t> code;
    if (!(memory::isX86() ? codeX86(code) : codeArm(code)))
        return false;

    Ray ray;
    ray.fn = fn;
    auto epoch = api::current()->epoch.load();
    if (!memory::hooks::install(saved.hook, slot, fn, std::move(code), 0x000000004e454559, &ray, sizeof(ray)))
        return false;

    saved.epoch = epoch;
    return true;
}

void silentPause() {
    games::phantomforces::features::aimbot::silentStop();
    if (auto* client = api::current()) {
        client->silentTarget = 0;
        std::lock_guard hold(client->silentLock);
        client->hasSilentPoint = false;
        client->silentNameFor = 0;
    }
    if (saved.hook.block) {
        uint32_t on = 0;
        memory::hooks::write(saved.hook, saved.hook.block + memory::hooks::page + offsetof(Ray, on), &on, sizeof(on));
    }
}

bool silentReset() {
    silentPause();
    if (!memory::hooks::remove(saved.hook, offsetof(Ray, active)))
        return false;

    saved = {};
    return true;
}

// Silent aim picks around the mouse cursor, the same point the silent FOV
// circle is drawn at. Falls back to the screen centre when the cursor is unknown.
static visual::Vec2 pickCenter(const visual::State& state) {
    visual::Vec2 point{state.width * 0.5f, state.height * 0.5f};
    visual::Vec2 cursor{};
    if (input::position(state, cursor) && std::isfinite(cursor.x) && std::isfinite(cursor.y))
        return cursor;
    return point;
}

bool silentMode(uptr base, uptr& target) {
    if (games::phantomforces::silent()) {
        if (saved.hook.block && !silentReset()) {
            silentPause();
            return false;
        }

        visual::State state{};
        visual::Vec3 point{};
        uptr picked = target;
        if (!visual::state(base, state) ||
            !games::phantomforces::features::aimbot::pick(picked, state, pickCenter(state), point) ||
            !input::robloxFocused()) {
            games::phantomforces::features::aimbot::silentStop();
            silentPause();
            return false;
        }

        if (!games::phantomforces::features::aimbot::silentAim(point, triggerActive())) {
            silentPause();
            return false;
        }

        target = picked;
        api::current()->silentTarget = target;
        saveSilentPoint(target, point);
        return true;
    }

    if (saved.hook.block &&
        (saved.hook.task != memory::machTask() || saved.epoch != api::current()->epoch) &&
        !silentReset()) {
        silentPause();
        return false;
    }

    if (saved.hook.block) {
        uptr current = 0;
        if (!memory::read(saved.hook.task, saved.hook.slot, &current, sizeof(current)) || current != saved.hook.block) {
            silentReset();
            return false;
        }
    }

    visual::State state{};
    visual::Vec3 point{};

    bool grab = games::flingthingsandpeople::silent();
    if (!visual::state(base, state) || (grab ? !games::flingthingsandpeople::features::aimbot::pick(target, point) : !pick(target, state, pickCenter(state), point))) {
        silentPause();
        return false;
    }

    auto camera = localplayer::get().cam;
    visual::Vec3 origin{};

    if (!memory::valid(camera) ||
        !memory::read(camera + Offsets::Camera::CFrame + 9 * sizeof(float), &origin, sizeof(origin)) ||
        !std::isfinite(origin.x) || !std::isfinite(origin.y) || !std::isfinite(origin.z) ||
        !std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) ||
        !input::robloxFocused()) {
        silentPause();
        return false;
    }

    if (!saved.hook.block && !install()) {
        silentPause();
        return false;
    }

    auto data = saved.hook.block + memory::hooks::page;
    uint32_t seq = saved.seq + 1;
    uint32_t on = 1;
    if (!memory::hooks::write(saved.hook, data + offsetof(Ray, seq), &seq, sizeof(seq)) ||
        !memory::hooks::write(saved.hook, data + offsetof(Ray, point), &point, sizeof(point)) ||
        !memory::hooks::write(saved.hook, data + offsetof(Ray, origin), &origin, sizeof(origin)) ||
        !memory::hooks::write(saved.hook, data + offsetof(Ray, on), &on, sizeof(on))) {
        silentReset();
        return false;
    }

    saved.seq += 2;
    if (!memory::hooks::write(saved.hook, data + offsetof(Ray, seq), &saved.seq, sizeof(saved.seq))) {
        silentReset();
        return false;
    }

    if (saved.epoch != api::current()->epoch || !input::robloxFocused()) {
        silentPause();
        return false;
    }

    api::current()->silentTarget = target;
    saveSilentPoint(target, point);
    return true;
}

}
