#include <cmath>
#include <algorithm>
#include <limits>
#include <unordered_map>
#include <chrono>
#include "dm.hpp"

namespace esp {

namespace stabilizer {

bool box(uintptr_t inst, uintptr_t character, uintptr_t humanoid, rig::Type rigType, uintptr_t hrp, const std::vector<uintptr_t>& parts, const visual::State& state, Rect& out);
void clean(const std::vector<uintptr_t>& instances);
void clear();

}

struct RigInfo {
    uintptr_t character = 0;
    uintptr_t humanoid = 0;
    uintptr_t hrp = 0;
    rig::Type type = rig::Type::Unknown;
    std::chrono::steady_clock::time_point next{};
    std::vector<std::pair<std::string, uintptr_t>> parts;
    std::vector<uintptr_t> body;
};

static std::unordered_map<uintptr_t, RigInfo> gRigs;

// the body parts and humanoid of a character never change while it lives,
// so scan for them once and reuse them instead of walking children every tick
static RigInfo* rigInfo(uintptr_t character) {
    if (!memory::valid(character))
        return nullptr;

    auto now = std::chrono::steady_clock::now();
    auto& info = gRigs[character];
    if (info.character == character && info.humanoid && info.type != rig::Type::Unknown && now < info.next &&
        instance::parent(info.humanoid) == character && (!info.hrp || instance::parent(info.hrp) == character))
        return &info;

    if (info.character == character && !info.humanoid && now < info.next)
        return nullptr;

    info = {};
    info.character = character;
    info.humanoid = gov::humanoid(character);
    info.type = rig::type(info.humanoid);
    if (!memory::valid(info.humanoid) || info.type == rig::Type::Unknown) {
        info.humanoid = 0;
        info.next = now + std::chrono::milliseconds(250);
        return nullptr;
    }

    for (auto child : instance::children(character)) {
        auto name = instance::name(child);
        if (name == "HumanoidRootPart")
            info.hrp = child;
        if (rig::bodyPart(name, info.type)) {
            info.body.push_back(child);
            info.parts.emplace_back(std::move(name), child);
        }
    }
    info.next = now + std::chrono::seconds(5);
    return &info;
}

bool partBox(const basepart::Data& part, const visual::State& state, Rect& out) {
    float left = std::numeric_limits<float>::max();
    float top = left;
    float right = -left;
    float bottom = -left;

    for (int i = 0; i < 8; i++) {
        visual::Vec3 p{
            part.size.x * ((i & 1) ? 0.5f : -0.5f),
            part.size.y * ((i & 2) ? 0.5f : -0.5f),
            part.size.z * ((i & 4) ? 0.5f : -0.5f)
        };
        auto at = basepart::world(part, p);
        visual::Vec2 point{};
        if (!visual::project(state, at, point))
            return false;

        left = std::min(left, point.x);
        top = std::min(top, point.y);
        right = std::max(right, point.x);
        bottom = std::max(bottom, point.y);
    }

    out = {left, top, right - left, bottom - top};
    return true;
}

void addBox(Rect& out, const Rect& box, bool& first) {
    if (first) {
        out = box;
        first = false;
        return;
    }

    float right = std::max(out.x + out.width, box.x + box.width);
    float bottom = std::max(out.y + out.height, box.y + box.height);
    out.x = std::min(out.x, box.x);
    out.y = std::min(out.y, box.y);
    out.width = right - out.x;
    out.height = bottom - out.y;
}

static bool instanceBox(uptr part, const visual::State& state, Rect& out) {
    basepart::Data data{};
    if (!basepart::read(part, data))
        return false;

    return partBox(data, state, out);
}

static bool finitePart(const basepart::Data& part) {
    if (!std::isfinite(part.pos.x) || !std::isfinite(part.pos.y) || !std::isfinite(part.pos.z))
        return false;
    for (float value : part.rotation)
        if (!std::isfinite(value)) return false;
    return true;
}

static void geometryParts(const std::unordered_map<std::string, basepart::Data>& points, const basepart::Data* root, rig::Type type, const visual::State& state, Frame& out) {
    bool oriented = root != nullptr;
    visual::Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};

    for (const auto& entry : points) {
        const auto& part = entry.second;
        for (int i = 0; i < 8; i++) {
            auto pos = basepart::world(part, {part.size.x * ((i & 1) ? 0.5f : -0.5f), part.size.y * ((i & 2) ? 0.5f : -0.5f), part.size.z * ((i & 4) ? 0.5f : -0.5f)});
            if (oriented)
                pos = basepart::local(*root, pos);
            lo.x = std::min(lo.x, pos.x);
            lo.y = std::min(lo.y, pos.y);
            lo.z = std::min(lo.z, pos.z);
            hi.x = std::max(hi.x, pos.x);
            hi.y = std::max(hi.y, pos.y);
            hi.z = std::max(hi.z, pos.z);
        }
    }

    if (std::isfinite(lo.x) && std::isfinite(hi.x)) {
        out.box3d = false;
        for (int i = 0; i < 8; i++) {
            visual::Vec3 pos{(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z};
            if (oriented)
                pos = basepart::world(*root, pos);
            if (visual::project(state, pos, out.corners[i]))
                out.box3d = true;
            else
                out.corners[i] = {NAN, NAN};
        }
    }

    auto line = [&](visual::Vec3 a, visual::Vec3 b) {
        visual::Vec2 p{}, q{};
        if (visual::project(state, a, p) && visual::project(state, b, q))
            out.bones.emplace_back(p, q);
    };

    auto get = [&](const char* name, visual::Vec3& pos) {
        auto part = points.find(name);
        if (part == points.end())
            return false;
        pos = part->second.pos;
        return true;
    };

    auto end = [](const basepart::Data& part, float y) { return basepart::world(part, {0, part.size.y * y, 0}); };

    if (type == rig::Type::R6) {
        auto torso = points.find("Torso");
        if (torso == points.end())
            return;
        auto upper = end(torso->second, 0.35f), lower = end(torso->second, -0.35f);
        line(upper, lower);

        for (const char* name : {"Left Arm", "Right Arm"}) {
            auto part = points.find(name);
            if (part == points.end())
                continue;
            auto shoulder = end(part->second, 0.35f);
            line(upper, shoulder);
            line(shoulder, end(part->second, -0.4f));
        }

        for (const char* name : {"Left Leg", "Right Leg"}) {
            auto part = points.find(name);
            if (part == points.end())
                continue;
            auto hip = end(part->second, 0.35f);
            line(lower, hip);
            line(hip, end(part->second, -0.4f));
        }
    } else {
        visual::Vec3 torso{}, hips{};
        if (!get("UpperTorso", torso) || !get("LowerTorso", hips))
            return;
        line(torso, hips);

        for (int i = 0; i < 4; i++) {
            auto parts = rig::chain(i);
            visual::Vec3 a{}, b{}, c{};
            if (!get(parts[0], a))
                continue;
            line(i < 2 ? torso : hips, a);
            if (get(parts[1], b)) {
                line(a, b);
                if (get(parts[2], c))
                    line(b, c);
            }
        }
    }
}

static void geometry(const RigInfo& rig, const visual::State& state, Frame& out) {
    std::unordered_map<std::string, basepart::Data> points;
    for (const auto& [name, inst] : rig.parts) {
        basepart::Data part{};
        if (!basepart::read(inst, part) || !finitePart(part))
            continue;
        points[name] = part;
    }

    basepart::Data root{};
    bool oriented = rig.hrp && basepart::read(rig.hrp, root) && finitePart(root);
    geometryParts(points, oriented ? &root : nullptr, rig.type, state, out);
}

static void makeTracer(const visual::State& state, bool fromTorso, const visual::Vec3& from, const visual::Vec3& to, Frame& out) {
    out.tracer[0] = {state.width * 0.5f, state.height * 0.5f};
    if (fromTorso)
        visual::project(state, from, out.tracer[0]);
    out.tracer[0].x = std::clamp(out.tracer[0].x, 0.0f, state.width);
    out.tracer[0].y = std::clamp(out.tracer[0].y, 0.0f, state.height);
    if (!visual::project(state, to, out.tracer[1])) {
        const float* m = state.matrix;
        float x = to.x * m[0] + to.y * m[1] + to.z * m[2] + m[3];
        float y = to.x * m[4] + to.y * m[5] + to.z * m[6] + m[7];
        float len = std::max(std::abs(x), std::abs(y));
        if (len < 0.0001f) { y = -1; len = 1; }
        out.tracer[1] = {state.width * (0.5f + 2 * x / len), state.height * (0.5f - 2 * y / len)};
    }
    auto& a = out.tracer[0];
    auto& b = out.tracer[1];
    float dx = b.x - a.x, dy = b.y - a.y;
    if (std::isfinite(dx) && std::isfinite(dy)) {
        if (b.x < 0 || b.x > state.width || b.y < 0 || b.y > state.height) {
            float t = 1;
            if (dx > 0) t = std::min(t, (state.width - a.x) / dx);
            if (dx < 0) t = std::min(t, -a.x / dx);
            if (dy > 0) t = std::min(t, (state.height - a.y) / dy);
            if (dy < 0) t = std::min(t, -a.y / dy);
            b = {a.x + dx * std::clamp(t, 0.0f, 1.0f), a.y + dy * std::clamp(t, 0.0f, 1.0f)};
        }
        out.hasTracer = true;
    }
}

static Frame pfFrame(const games::phantomforces::Entry& entry, const visual::State& state) {
    Frame out;
    out.name = entry.name;
    out.width = state.width;
    out.height = state.height;
    out.healthKnown = false;
    out.color[0] = entry.color[0];
    out.color[1] = entry.color[1];
    out.color[2] = entry.color[2];

    using Body = games::phantomforces::Body;
    std::unordered_map<std::string, basepart::Data> points;
    bool first = true;
    auto add = [&](const char* name, uptr inst, Body body) {
        if (!inst)
            return;
        basepart::Data part{};
        if (!games::phantomforces::part(inst, part, body) || !finitePart(part))
            return;
        points[name] = part;
        Rect box{};
        if (partBox(part, state, box))
            addBox(out.box, box, first);
    };
    add("Head", entry.head, Body::Head);
    add("Torso", entry.torso, Body::Torso);
    add("Left Arm", entry.armL, Body::Limb);
    add("Right Arm", entry.armR, Body::Limb);
    add("Left Leg", entry.legL, Body::Limb);
    add("Right Leg", entry.legR, Body::Limb);
    if (first)
        return out;
    if (out.box.width <= 0 || out.box.height <= 0)
        return out;
    if (out.box.x + out.box.width < 0 || out.box.y + out.box.height < 0)
        return out;
    if (out.box.x > out.width || out.box.y > out.height)
        return out;
    if (out.box.width > out.width * 2 || out.box.height > out.height * 2)
        return out;

    if (config::current().boolean("esp", "tracers")) {
        auto pivot = points.find("Torso");
        if (pivot == points.end())
            pivot = points.find("Head");
        if (pivot != points.end()) {
            visual::Vec3 from{};
            bool fromTorso = config::current().text("esp", "tracer_origin") == "Torso" && games::phantomforces::localTracer(from);
            makeTracer(state, fromTorso, from, pivot->second.pos, out);
        }
    }

    const auto& cfg = config::current().esp;
    if ((cfg.box && cfg.style == "3D_Box") || config::current().boolean("esp", "skeleton")) {
        auto root = points.find("Torso");
        geometryParts(points, root == points.end() ? nullptr : &root->second, rig::Type::R6, state, out);
    }

    out.visible = true;
    return out;
}

// this is the normal moving box for reference
static bool animatedBox(const RigInfo& rig, const visual::State& state, Rect& out) {
    bool first = true;

    for (auto part : rig.body) {
        Rect box;
        if (!instanceBox(part, state, box))
            continue;
        addBox(out, box, first);
    }

    return !first;
}

static Frame frame(uintptr_t inst, uintptr_t character, const visual::State& state) {
    Frame out;
    if (!memory::valid(character))
        return out;

    auto rig = rigInfo(character);
    if (!rig)
        return out;

    auto humanoid = rig->humanoid;
    auto rigType = rig->type;

    out.name = instance::name(inst);
    out.width = state.width;
    out.height = state.height;
    const auto& cfg = config::current().esp;
    if (!memory::read(humanoid + Offsets::Humanoid::Health, &out.health, sizeof(out.health)) || !memory::read(humanoid + Offsets::Humanoid::MaxHealth, &out.maxHealth, sizeof(out.maxHealth)) || !std::isfinite(out.health) || !std::isfinite(out.maxHealth) || out.health <= 0 || out.maxHealth <= 0)
        return out;

    if (config::current().boolean("esp", "tracers")) {
        auto local = localplayer::get();
        auto torso = [&](uptr model, rig::Type type, visual::Vec3& pos) {
            basepart::Data part{};
            auto name = rig::part("Torso", type);
            if (!*name || !basepart::read(instance::findFirstChild(model, name), part)) return false;
            pos = part.pos;
            return true;
        };
        visual::Vec3 from{}, to{};
        if (local.character != character && torso(character, rigType, to)) {
            bool fromTorso = config::current().text("esp", "tracer_origin") == "Torso" && memory::valid(local.character) && torso(local.character, rig::type(local.humanoid), from);
            makeTracer(state, fromTorso, from, to, out);
        }
    }

    bool gotBox = false;
    if (cfg.stabilizer && memory::valid(rig->hrp))
        gotBox = stabilizer::box(inst, character, humanoid, rigType, rig->hrp, rig->body, state, out.box);
    // this uses the normal box until the stablized one is ready
    if (!gotBox)
        gotBox = animatedBox(*rig, state, out.box);
    if (!gotBox)
        return out;
    if (out.box.width <= 0 || out.box.height <= 0)
        return out;
    if (out.box.x + out.box.width < 0 || out.box.y + out.box.height < 0)
        return out;
    if (out.box.x > out.width || out.box.y > out.height)
        return out;
    if (out.box.width > out.width * 2 || out.box.height > out.height * 2)
        return out;

    if ((cfg.box && cfg.style == "3D_Box") || config::current().boolean("esp", "skeleton"))
        geometry(*rig, state, out);

    out.visible = true;
    return out;
}

static Frame playerFrame(uintptr_t player, const visual::State& state) {
    if (!memory::valid(player))
        return {};

    auto character = gov::character(player);
    auto out = frame(player, character, state);
    if (gov::character(player) != character)
        return {};
    if (out.visible || out.hasTracer)
        teams::color(player, out.color);
    return out;
}

static bool arrowPoint(uptr character, visual::Vec3& target) {
    auto humanoid = gov::humanoid(character);
    if (!memory::valid(humanoid))
        return false;

    float health = 0, maxHealth = 0;
    if (!memory::read(humanoid + Offsets::Humanoid::Health, &health, sizeof(health)) ||
        !memory::read(humanoid + Offsets::Humanoid::MaxHealth, &maxHealth, sizeof(maxHealth)) ||
        !std::isfinite(health) || !std::isfinite(maxHealth) || health <= 0 || maxHealth <= 0)
        return false;

    auto root = instance::findFirstChild(character, "HumanoidRootPart");
    if (!memory::valid(root))
        return false;

    auto prim = memory::read<uptr>(root + Offsets::BasePart::Primitive);
    if (!memory::valid(prim) || !memory::read(prim + Offsets::Primitive::Position, &target, sizeof(target)))
        return false;

    return std::isfinite(target.x) && std::isfinite(target.y) && std::isfinite(target.z);
}

// off-screen arrows point from the screen centre toward targets ESP cannot draw on screen
static bool arrowFrame(uptr player, const visual::State& state, const visual::Vec3& camera, const visual::Vec3& base, Frame& out) {
    visual::Vec3 target{};
    if (!arrowPoint(gov::character(player), target))
        return false;

    float dx = target.x - camera.x, dy = target.y - camera.y, dz = target.z - camera.z;
    const float* m = state.matrix;
    float across = dx * m[0] + dy * m[1] + dz * m[2];
    float rise = dx * m[4] + dy * m[5] + dz * m[6];
    float length = std::hypot(across, rise);
    if (!std::isfinite(length) || length <= 0.0001f)
        return false;

    out = Frame{};
    out.name = instance::name(player);
    out.width = state.width;
    out.height = state.height;
    out.visible = false;
    out.offscreen = true;
    out.arrowX = across / length;
    out.arrowY = -rise / length;

    float px = target.x - base.x, py = target.y - base.y, pz = target.z - base.z;
    out.arrowDistance = std::sqrt(px * px + py * py + pz * pz);
    if (!std::isfinite(out.arrowDistance))
        return false;

    teams::color(player, out.color);
    return true;
}

static bool inRange(uptr inst, const visual::Vec3& pos, float maxDist) {
    if (maxDist <= 0)
        return true;
    if (!memory::valid(inst))
        return false;

    auto root = instance::findFirstChild(inst, "HumanoidRootPart");
    if (!memory::valid(root))
        return false;

    auto prim = memory::read<uptr>(root + Offsets::BasePart::Primitive);
    visual::Vec3 partPos{};
    if (!memory::valid(prim) || !memory::read(prim + Offsets::Primitive::Position, &partPos, sizeof(partPos)))
        return false;

    if (!std::isfinite(partPos.x) || !std::isfinite(partPos.y) || !std::isfinite(partPos.z))
        return false;

    float x = partPos.x - pos.x;
    float y = partPos.y - pos.y;
    float z = partPos.z - pos.z;
    return x * x + y * y + z * z <= maxDist * maxDist;
}

std::vector<Frame> frames(uptr base) {
    std::vector<Frame> out;
    auto players = gov::players();
    std::vector<uptr> instances;

    const auto& cfg = config::current().esp;
    if (!cfg.stabilizer)
        stabilizer::clear();

    visual::State state{};
    if (!visual::state(base, state))
        return out;
    bool friendcheck = cfg.friendcheck;
    bool allowLocal = cfg.allowLocalplayer;
    bool allowTeam = cfg.allowLocalplayerTeam;
    bool humanoidsOn = cfg.humanoids;

    auto lp = localplayer::get();
    auto local = lp.player;
    visual::Vec3 pos{};
    bool gotPos = memory::valid(lp.primitive) && memory::read(lp.primitive + Offsets::Primitive::Position, &pos, sizeof(pos)) && std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z);
    float maxDist = cfg.distanceLimitMax;
    if (maxDist > 0 && !gotPos && !games::phantomforces::active())
        return out;

    for (auto player : players) {
        if (checks::skip(player, local, config::current().whitelist.esp, friendcheck, config::current().whitelist.espUniversal))
            continue;

        if (player == local) {
            if (!allowLocal)
                continue;
        } else if (!allowTeam && checks::sameTeam(player, local)) {
            continue;
        }
        auto inst = gov::character(player);
        if (!inRange(inst, pos, maxDist))
            continue;

        auto frame = playerFrame(player, state);
        if (frame.visible || frame.hasTracer) {
            instances.push_back(player);
            out.push_back(std::move(frame));
        } else if (cfg.offscreenArrows && player != local && gotPos) {
            visual::Vec3 camera = pos;
            if (memory::valid(lp.cam)) {
                visual::Vec3 read{};
                if (memory::read(lp.cam + Offsets::Camera::CFrame + 9 * sizeof(float), &read, sizeof(read)) &&
                    std::isfinite(read.x) && std::isfinite(read.y) && std::isfinite(read.z))
                    camera = read;
            }
            if (arrowFrame(player, state, camera, pos, frame))
                out.push_back(std::move(frame));
        }
    }

    if (games::phantomforces::active()) {
        visual::Vec3 basePos = pos;
        bool baseKnown = gotPos;
        if (!baseKnown && memory::valid(lp.cam))
            baseKnown = memory::read(lp.cam + Offsets::Camera::CFrame + 9 * sizeof(float), &basePos, sizeof(basePos)) &&
                std::isfinite(basePos.x) && std::isfinite(basePos.y) && std::isfinite(basePos.z);

        for (const auto& entry : games::phantomforces::players()) {
            if (entry.teammate && !allowTeam)
                continue;
            if (entry.player && checks::skip(entry.player, local, config::current().whitelist.esp, friendcheck, config::current().whitelist.espUniversal))
                continue;

            if (maxDist > 0) {
                basepart::Data torso{};
                bool ok = entry.torso && games::phantomforces::part(entry.torso, torso, games::phantomforces::Body::Torso);
                if (!ok)
                    ok = entry.head && games::phantomforces::part(entry.head, torso, games::phantomforces::Body::Head);
                if (!ok || !baseKnown)
                    continue;
                float dx = torso.pos.x - basePos.x;
                float dy = torso.pos.y - basePos.y;
                float dz = torso.pos.z - basePos.z;
                if (dx * dx + dy * dy + dz * dz > maxDist * maxDist)
                    continue;
            }

            auto current = pfFrame(entry, state);
            if (current.visible || current.hasTracer) {
                instances.push_back(entry.model);
                out.push_back(std::move(current));
            }
        }
    }

    if (humanoidsOn) {
        for (const auto& model : humanoids::models()) {
            if (!inRange(model.inst, pos, maxDist))
                continue;

            auto current = frame(model.inst, model.inst, state);
            if (current.visible || current.hasTracer) {
                instances.push_back(model.inst);
                out.push_back(std::move(current));
            }
        }
    }

    if (cfg.stabilizer)
        stabilizer::clean(instances);

    return out;
}

}
