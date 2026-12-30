#include "dm.hpp"
#include <atomic>
#include <cmath>
#include <limits>
#include <stdlib.h>

namespace aimbot {

// Hold / Toggle / Always activation state shared by the aim loop and the
// aim pickers. Toggle flips on each trigger press and resets when Roblox
// loses focus, the menu opens, or the aimbot turns off.
static std::atomic<bool> gToggled{false};
static std::atomic<bool> gTriggerHeld{false};

void activationReset() {
    gToggled.store(false);
    gTriggerHeld.store(input::button(config::current().aimbot.trigger));
}

void activationUpdate(bool focused, bool triggerHeld) {
    auto activation = config::current().aimbot.activation;
    if (activation != "Toggle" || !focused) {
        gToggled.store(false);
        gTriggerHeld.store(triggerHeld);
        return;
    }

    bool was = gTriggerHeld.exchange(triggerHeld);
    if (triggerHeld && !was)
        gToggled.store(!gToggled.load());
}

bool triggerActive() {
    auto activation = config::current().aimbot.activation;
    if (activation == "Always")
        return true;
    if (activation == "Toggle")
        return gToggled.load();
    return input::button(config::current().aimbot.trigger);
}

float distance(const visual::Vec3& a, const visual::Vec3& b) {
    float x = a.x - b.x;
    float y = a.y - b.y;
    float z = a.z - b.z;
    return x * x + y * y + z * z;
}

float rank(float screenDistance, float playerDistance) {
    const auto& closest = config::current().aimbot.closestTo;
    if (closest == "Player")
        return playerDistance;
    if (closest != "Hybrid")
        return screenDistance;

    // Hybrid: prefer the target nearest the crosshair, with a small bias to
    // close players. Screen distance is in pixels (100 px costs 1.0). Player
    // distance is squared, so convert it to studs first. The old mix was
    // almost 100% player distance and pulled aim far away from the crosshair.
    float screen = std::sqrt(std::fmaxf(screenDistance, 0.0f)) / 100.0f;
    float studs = std::sqrt(std::fmaxf(playerDistance, 0.0f));
    float player = studs / (studs + 100.0f);
    return screen + player;
}

static bool pickOne(uptr character, uptr humanoid, const std::string& name, bool locked, const visual::State& state, const visual::Vec2& center, const visual::Vec2& fovCenter, const visual::Vec3& origin, const visual::Vec3& player, bool wall, float limit, float& best, visual::Vec3& point, bool& blocked) {
    auto type = name == "Head" ? rig::Type::Unknown : rig::type(humanoid);
    auto wanted = rig::part(name, type);
    if (!*wanted)
        return false;

    auto inst = instance::findFirstChild(character, wanted);
    auto part = memory::read<uptr>(inst + Offsets::BasePart::Primitive);
    visual::Vec3 pos{};
    if (!memory::valid(part) || !memory::read(part + Offsets::Primitive::Position, &pos, sizeof(pos)))
        return false;

    visual::Vec2 screen{};
    if (!visual::project(state, pos, screen))
        return false;
    if (screen.x < 0 || screen.x > state.width)
        return false;
    if (screen.y < 0 || screen.y > state.height)
        return false;

    float fx = screen.x - fovCenter.x;
    float fy = screen.y - fovCenter.y;
    if (fx * fx + fy * fy >= limit)
        return false;

    if (locked) {
        if (wall && !wallcheck::visible(origin, pos)) {
            blocked = true;
            return false;
        }
        point = pos;
        return true;
    }

    float x = screen.x - center.x;
    float y = screen.y - center.y;
    float screenDistance = x * x + y * y;
    float value = rank(screenDistance, distance(player, pos));
    if (!std::isfinite(value) || value >= best)
        return false;

    if (wall && !wallcheck::visible(origin, pos))
        return false;

    best = value;
    point = pos;
    return true;
}

static bool pickPart(uptr character, uptr humanoid, const std::string& name, bool locked, const visual::State& state, const visual::Vec2& center, const visual::Vec2& fovCenter, const visual::Vec3& origin, const visual::Vec3& player, bool wall, float limit, float& best, visual::Vec3& point, bool& blocked) {
    if (name != "Most Visible")
        return pickOne(character, humanoid, name, locked, state, center, fovCenter, origin, player, wall, limit, best, point, blocked);

    static const char* parts[] = {"Head", "Torso", "ArmL", "ArmR", "LegL", "LegR"};
    bool picked = false;
    for (const char* part : parts)
        picked = pickOne(character, humanoid, part, locked, state, center, fovCenter, origin, player, true, limit, best, point, blocked) || picked;
    return picked;
}

bool pick(uptr& target, const visual::State& state, const visual::Vec2& center, visual::Vec3& point) {
    if (games::phantomforces::active())
        return games::phantomforces::features::aimbot::pick(target, state, center, point);

    static thread_local std::string part;
    if (!target) {
        part = config::current().aimbot.part;
        if (part == "Random") {
            static const char* parts[] = {"Head", "Torso", "ArmL", "ArmR", "LegL", "LegR"};
            part = parts[arc4random_uniform(6)];
        }
    }

    auto localplayer = localplayer::get();
    if (!memory::valid(localplayer.player) || !memory::valid(localplayer.cam))
        return false;

    bool mostVisible = part == "Most Visible";
    bool wall = config::current().aimbot.wallcheck || mostVisible;
    bool byPlayer = config::current().aimbot.closestTo == "Player";
    bool hybrid = config::current().aimbot.closestTo == "Hybrid";
    visual::Vec3 origin{};
    if (wall && !memory::read(localplayer.cam + Offsets::Camera::CFrame + 9 * sizeof(float), &origin, sizeof(origin)))
        return false;

    visual::Vec3 position{};
    if ((byPlayer || hybrid) &&
        (!memory::valid(localplayer.primitive) ||
        !memory::read(localplayer.primitive + Offsets::Primitive::Position, &position, sizeof(position))))
        return false;

    visual::Vec2 cursor = center;

    bool isSilent = silent();
    bool locked = target && config::current().aimbot.lockOn && triggerActive() && isSilent;
    // WeirdExt keeps the current target sticky while the aim key is held, even
    // with lock-on off. Drop it when it dies or leaves the aim circle.
    bool sticky = target && !isSilent;

    // Silent modes always use the FOV circle radius, so the FOV circle in the
    // Combat tab shows the real target range.
    const auto& fov = config::current().fovcircle;
    float limit = (fov.enabled || isSilent) ? fov.radius * fov.radius : 140.0f * 140.0f;
    float best = std::numeric_limits<float>::infinity();
    uptr picked = 0;
    uptr character = 0;
    bool blocked = false;

    for (auto player : gov::players()) {
        if (player == localplayer.player)
            continue;

        if (locked && player != target)
            continue;
        if (checks::skip(player, localplayer.player, config::current().whitelist.aimbot, config::current().aimbot.friendcheck, config::current().whitelist.aimbotUniversal))
            continue;

        auto model = gov::character(player);
        if (config::current().aimbot.teamcheck && checks::sameTeam(player, localplayer.player))
            continue;
        if (config::current().aimbot.forcefieldcheck && instance::findFirstChildOfClass(model, "ForceField"))
            continue;
        auto humanoid = config::current().aimbot.alivecheck || part != "Head" ? gov::humanoid(model) : 0;
        if (config::current().aimbot.alivecheck && !checks::alive(humanoid))
            continue;

        bool prefer = locked || (sticky && player == target);
        if (!pickPart(model, humanoid, part, prefer, state, cursor, center, origin, position, wall, limit, best, point, blocked))
            continue;

        picked = player;
        character = model;
        if (prefer)
            break;
    }

    if (config::current().aimbot.humanoids && (!locked || !picked) && !(sticky && picked == target)) {
        for (const auto& model : humanoids::models()) {
            if (model.inst == localplayer.character || (locked && model.inst != target))
                continue;
            if (config::current().aimbot.alivecheck && !checks::alive(model.humanoid))
                continue;

            bool prefer = locked || (sticky && model.inst == target);
            if (!pickPart(model.inst, model.humanoid, part, prefer, state, cursor, center, origin, position, wall, limit, best, point, blocked))
                continue;

            picked = model.inst;
            character = model.inst;
            if (prefer)
                break;
        }
    }

    if (locked && !picked && blocked && silent()) {
        target = 0;
        return pick(target, state, center, point);
    }

    if (locked && (!picked || (picked != character && gov::character(picked) != character)))
        return false;

    target = picked;
    if (!target || (target != character && gov::character(target) != character)) {
        target = 0;
        return false;
    }

    return true;
}

}
