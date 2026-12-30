#include "dm.hpp"
#include <cmath>
#include <cstdlib>
#include <limits>

namespace games::phantomforces::features::aimbot {

namespace {

const char* const names[] = {"Head", "Torso", "ArmL", "ArmR", "LegL", "LegR"};

uptr lookup(const Entry& entry, const std::string& name, Body& body) {
    body = Body::Limb;
    if (name == "Head") {
        body = Body::Head;
        return entry.head;
    }
    if (name == "Torso") {
        body = Body::Torso;
        return entry.torso;
    }
    if (name == "ArmL")
        return entry.armL;
    if (name == "ArmR")
        return entry.armR;
    if (name == "LegL")
        return entry.legL;
    if (name == "LegR")
        return entry.legR;
    return 0;
}

bool pickOne(const Entry& entry, const std::string& name, bool locked, const visual::State& state, const visual::Vec2& center, const visual::Vec2& fovCenter, const visual::Vec3& origin, const visual::Vec3& position, bool wall, float limit, float& best, visual::Vec3& point, bool& blocked) {
    Body body = Body::Limb;
    auto inst = lookup(entry, name, body);
    if (!inst)
        return false;

    basepart::Data data{};
    if (!games::phantomforces::part(inst, data, body))
        return false;

    const auto& pos = data.pos;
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
    float value = ::aimbot::rank(screenDistance, ::aimbot::distance(position, pos));
    if (!std::isfinite(value) || value >= best)
        return false;

    if (wall && !wallcheck::visible(origin, pos))
        return false;

    best = value;
    point = pos;
    return true;
}

}

bool pick(uptr& target, const visual::State& state, const visual::Vec2& center, visual::Vec3& point) {
    static thread_local std::string part;
    if (!target) {
        part = config::current().aimbot.part;
        if (part == "Random")
            part = names[arc4random_uniform(6)];
    }

    auto local = localplayer::get();
    if (!memory::valid(local.player) || !memory::valid(local.cam))
        return false;

    bool mostVisible = part == "Most Visible";
    bool wall = config::current().aimbot.wallcheck || mostVisible;
    bool byPlayer = config::current().aimbot.closestTo == "Player";
    bool hybrid = config::current().aimbot.closestTo == "Hybrid";

    visual::Vec3 origin{};
    if (wall && !memory::read(local.cam + Offsets::Camera::CFrame + 9 * sizeof(float), &origin, sizeof(origin)))
        return false;

    visual::Vec3 position{};
    if ((byPlayer || hybrid) && !games::phantomforces::localPosition(position))
        return false;

    // Aim from the crosshair at the screen center, not the OS cursor.
    visual::Vec2 cursor = center;

    bool isSilent = games::phantomforces::silent();
    bool locked = target && config::current().aimbot.lockOn && ::aimbot::triggerActive() && isSilent;
    // WeirdExt keeps the current target sticky while the aim key is held, even
    // with lock-on off. Drop it when it dies or leaves the aim circle.
    bool sticky = target && !isSilent;

    const auto& fov = config::current().fovcircle;
    float limit = fov.enabled ? fov.radius * fov.radius : (games::phantomforces::silent() ? std::numeric_limits<float>::infinity() : 140.0f * 140.0f);
    float best = std::numeric_limits<float>::infinity();
    uptr picked = 0;
    bool blocked = false;
    bool targetAlive = false;

    const bool teamcheck = config::current().aimbot.teamcheck;
    for (const auto& entry : games::phantomforces::players()) {
        // PF team check follows the existing Team Check toggle; it only runs
        // while Phantom Forces is the active game.
        if (teamcheck && entry.teammate)
            continue;
        if (locked && entry.model == target)
            targetAlive = true;
        if (locked && entry.model != target)
            continue;
        if (entry.player && checks::skip(entry.player, local.player, config::current().whitelist.aimbot, config::current().aimbot.friendcheck, config::current().whitelist.aimbotUniversal))
            continue;

        bool prefer = locked || (sticky && entry.model == target);
        bool hit = false;
        if (mostVisible) {
            for (auto name : names)
                hit = pickOne(entry, name, prefer, state, cursor, center, origin, position, true, limit, best, point, blocked) || hit;
        } else {
            hit = pickOne(entry, part, prefer, state, cursor, center, origin, position, wall, limit, best, point, blocked);
        }
        if (!hit)
            continue;

        picked = entry.model;
        if (prefer)
            break;
    }

    if (locked && !picked) {
        // Keep the lock if the target is still in the game but temporarily off
        // screen or blocked. Drop it only when the target died or left.
        if (targetAlive && !(blocked && games::phantomforces::silent()))
            return false;
        target = 0;
        return pick(target, state, center, point);
    }

    target = picked;
    return picked != 0;
}

}
