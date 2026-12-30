#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// Fisch extras ported from FischMego.luau (stats.buildExtras):
// - Big fishbar: write the reel table's scalar fields (barSize, barPosition)
//   through luagc::setgc. The Lua script also fills the _active_modifiers
//   bucket arrays; setgc only writes scalar keys, so those bucket lists are
//   not written here. (Instant reel is covered by the instant catch feature.)
//   During a forced normal catch the reel loop asks for a smaller bar parked
//   away from the fish instead (reel::slipBarSize / slipBarPos).
// - Spear / stab helper and harpoon helper (click the minigame GUIs).
// - Glowworm farm in the Lost Jungle (fly to bugs, hold E, F8 pause, F9 stop).
// - Isonade / Megalodon ESP frames, drawn by the overlay.
// - Hammyshork autofeed and the auto aquarium need lw.fire remotes; the
//   external has no Luau VM or remote-firing API, so they are not included.
namespace fisch::extras {

namespace {

using Clock = std::chrono::steady_clock;
using uptr = uintptr_t;

constexpr int kKeyE = 14;
constexpr float kRgbMegalodon[3] = {255.0f / 255.0f, 80.0f / 255.0f, 80.0f / 255.0f};
constexpr float kRgbIsonadeZone[3] = {120.0f / 255.0f, 220.0f / 255.0f, 255.0f / 255.0f};
constexpr float kRgbIsonade[3] = {80.0f / 255.0f, 170.0f / 255.0f, 255.0f / 255.0f};

bool isBasePart(const std::string& className) {
    return basepart::isaBasePart(className);
}

// Children are paged so one huge folder cannot freeze the feature loop.
template <typename Match>
uptr findPaged(uptr parent, Match match) {
    if (!memory::valid(parent))
        return 0;
    for (size_t offset = 0; offset < 8192; offset += 256) {
        bool more = false;
        auto list = instance::children(parent, offset, 256, &more);
        for (uptr child : list)
            if (memory::valid(child) && match(child))
                return child;
        if (!more)
            break;
    }
    return 0;
}

uptr childNamed(uptr parent, const std::string& name) {
    return findPaged(parent, [&](uptr child) { return instance::name(child) == name; });
}

// Bounded depth-first descendant walk. fn(child, depth) returns true to stop.
template <typename Fn>
bool walk(uptr root, size_t& budget, int maxDepth, Fn&& fn) {
    struct Node {
        uptr inst;
        int depth;
    };
    std::vector<Node> stack;
    stack.push_back({root, 0});
    while (!stack.empty() && budget > 0) {
        Node node = stack.back();
        stack.pop_back();
        for (size_t offset = 0; offset < 4096 && budget > 0; offset += 256) {
            bool more = false;
            auto list = instance::children(node.inst, offset, 256, &more);
            for (uptr child : list) {
                if (!memory::valid(child))
                    continue;
                if (--budget == 0)
                    return false;
                if (fn(child, node.depth + 1))
                    return true;
                if (node.depth + 1 < maxDepth && stack.size() < 4096)
                    stack.push_back({child, node.depth + 1});
            }
            if (!more)
                break;
        }
    }
    return false;
}

uptr descendantPart(uptr root, int maxDepth) {
    uptr found = 0;
    size_t budget = 512;
    walk(root, budget, maxDepth, [&](uptr child, int) {
        if (isBasePart(instance::className(child))) {
            found = child;
            return true;
        }
        return false;
    });
    return found;
}

bool partPos(uptr part, visual::Vec3& out, float maxSize = 5000.0f) {
    basepart::Data data{};
    if (!memory::valid(part) || !basepart::read(part, data, maxSize))
        return false;
    out = data.pos;
    return true;
}

std::string lower(std::string value) {
    for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

bool guiEnabled(uptr gui) {
    if (!gui)
        return false;
    bool on = true;
    prop::enabled(gui, on);
    return on;
}

bool guiVisible(uptr inst) {
    bool on = true;
    prop::visible(inst, on);
    return on;
}

bool rootPosition(visual::Vec3& out) {
    auto hrp = rootPart();
    return partPos(hrp, out, 1000.0f);
}

// Teleport-style root step used by the glowworm farm (the script sets
// root.CFrame = CFrame.new(root.Position + step) 30 times a second).
bool stepRoot(const visual::Vec3& target, float maxStep) {
    auto local = localplayer::get();
    if (!memory::valid(local.hrp) || !memory::valid(local.primitive))
        return false;
    basepart::Data data{};
    if (!basepart::read(local.hrp, data, 1000.0f))
        return false;

    float dx = target.x - data.pos.x;
    float dy = target.y - data.pos.y;
    float dz = target.z - data.pos.z;
    float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!std::isfinite(dist))
        return false;
    if (dist <= 0.001f)
        return true;

    float step = std::min(dist, maxStep) / dist;
    float frame[12]{};
    std::memcpy(frame, data.rotation, 9 * sizeof(float));
    frame[9] = data.pos.x + dx * step;
    frame[10] = data.pos.y + dy * step;
    frame[11] = data.pos.z + dz * step;

    if (!memory::write(local.primitive + Offsets::Primitive::CFrame, frame, sizeof(frame)))
        return false;
    visual::Vec3 zero{};
    memory::write(local.primitive + Offsets::Primitive::AssemblyLinearVelocity, &zero, sizeof(zero));
    memory::write(local.primitive + Offsets::Primitive::AssemblyAngularVelocity, &zero, sizeof(zero));
    return true;
}

// ---------------------------------------------------------------------------
// Instant reel / big fishbar
// ---------------------------------------------------------------------------

void applyReel(const config::Data& data) {
    const auto& cfg = data.fisch;
    const double slipSize = reel::slipBarSize();
    const double pct = std::clamp(cfg.bigBarPct, 0, 100);
    const bool fullBar = slipSize <= 0.0 && cfg.bigBar && pct >= 100.0;

    // Only ReelController minigame tables have progressLocked (StabController
    // data, harpoon data and library tables do not), so requireAll lists with
    // it as a matchOnly key touch reel tables only.
    static bool floorSet = false;
    if (fullBar) {
        // A full bar through the game's own minBarSize floor: ReelController
        // Update does barSize = math.max(barSize, minBarSize), then parks the
        // bar at 0.5 when barSize >= 1. The fish stays inside the bar on every
        // frame, so the game never clears the perfect flag on a missed write.
        // (A rod/fish that adds a minBarSize modifier overwrites the floor, so
        // those reels still rely on the barSize write and the instant thread.)
        static const std::vector<luagc::Item> items{
            {"barSize", false, 1.0, false, false, false},
            {"barPosition", false, 0.5, false, false, false},
            {"minBarSize", false, 1.0, false, false, false},
            {"progressLocked", true, 0.0, false, false, true},
        };
        luagc::setgc(items, true);
        floorSet = true;
        return;
    }

    if (floorSet) {
        // Big bar turned off or a slip started: drop the minBarSize floor.
        static const std::vector<luagc::Item> items{
            {"minBarSize", false, 0.0, false, false, false},
            {"progressLocked", true, 0.0, false, false, true},
        };
        luagc::setgc(items, true);
        floorSet = false;
    }

    if (!cfg.bigBar && slipSize <= 0.0)
        return;

    std::vector<luagc::Item> items;
    if (slipSize > 0.0) {
        // Forced normal catch: shrink and park the bar off the fish.
        items.push_back({"barSize", false, slipSize, false, false, false});
        items.push_back({"barPosition", false, reel::slipBarPos(), false, false, false});
    } else {
        double size = pct / 100.0;
        items.push_back({"barSize", false, size, false, false, false});
        if (size >= 1.0)
            items.push_back({"barPosition", false, 0.5, false, false, false});
    }
    items.push_back({"progressLocked", true, 0.0, false, false, true});
    luagc::setgc(items, true);
}

// ---------------------------------------------------------------------------
// Glowworm farm
// ---------------------------------------------------------------------------

struct Zone {
    visual::Vec3 pos{};
    visual::Vec3 half{};
};

struct Bug {
    uptr core = 0;
    std::string kind;
    int rank = 0;
    visual::Vec3 pos{};
};

bool bugKind(const std::string& name, std::string& kind, int& rank) {
    std::string n;
    for (unsigned char c : name) {
        if (std::isalnum(c) || c == '_')
            n.push_back(static_cast<char>(std::tolower(c)));
    }
    if (n == "glowworm") {
        kind = "Glowworm";
        rank = 1;
        return true;
    }
    if (n == "gombakbentwingedfirefly" || n == "firefly") {
        kind = "Gombak Bent-Winged Firefly";
        rank = 2;
        return true;
    }
    if (n == "loopyfivefirefly") {
        kind = "Loopy Five Firefly";
        rank = 2;
        return true;
    }
    if (n == "earthworm") {
        kind = "Earthworm";
        rank = 3;
        return true;
    }
    return false;
}

uptr lostJungle() {
    auto workspace = services::WorkspaceService();
    auto world = childNamed(workspace, "world");
    auto map = childNamed(world, "map");
    return childNamed(map, "Lost Jungle");
}

std::vector<Zone> toxicZones() {
    std::vector<Zone> zones;
    auto workspace = services::WorkspaceService();
    auto zonesFolder = childNamed(workspace, "zones");
    auto player = childNamed(zonesFolder, "player");
    if (!player)
        return zones;

    for (size_t offset = 0; offset < 1024; offset += 128) {
        bool more = false;
        auto list = instance::children(player, offset, 128, &more);
        for (uptr child : list) {
            if (!memory::valid(child))
                continue;
            auto name = lower(instance::name(child));
            if (name.find("toxic") == std::string::npos && name.find("poison") == std::string::npos)
                continue;
            if (!isBasePart(instance::className(child)))
                continue;
            basepart::Data data{};
            if (!basepart::read(child, data, 10000.0f))
                continue;
            zones.push_back({data.pos, {data.size.x * 0.5f, data.size.y * 0.5f, data.size.z * 0.5f}});
        }
        if (!more)
            break;
    }
    return zones;
}

bool unsafePos(const visual::Vec3& pos, const std::vector<Zone>& zones) {
    if (pos.y < 95.0f)
        return true;
    for (const auto& zone : zones) {
        if (std::fabs(pos.x - zone.pos.x) <= zone.half.x + 15.0f &&
            std::fabs(pos.y - zone.pos.y) <= zone.half.y + 15.0f &&
            std::fabs(pos.z - zone.pos.z) <= zone.half.z + 15.0f)
            return true;
    }
    return false;
}

std::vector<Bug> scanBugs() {
    std::vector<Bug> bugs;
    auto root = lostJungle();
    if (!root)
        return bugs;

    auto zones = toxicZones();
    size_t budget = 8000;
    walk(root, budget, 8, [&](uptr child, int) {
        std::string kind;
        int rank = 0;
        if (!bugKind(instance::name(child), kind, rank))
            return false;
        auto core = childNamed(child, "core");
        if (!core || !isBasePart(instance::className(core)))
            return false;
        visual::Vec3 pos{};
        if (!partPos(core, pos, 1000.0f))
            return false;
        if (pos.y < 95.0f || unsafePos(pos, zones))
            return false;
        bugs.push_back({core, kind, rank, pos});
        return false;
    });

    std::stable_sort(bugs.begin(), bugs.end(), [](const Bug& a, const Bug& b) { return a.rank < b.rank; });
    return bugs;
}

visual::Vec3 patrolPoint(size_t index) {
    int v = static_cast<int>(index / 7);
    int w = static_cast<int>(index % 7);
    int x = (v % 2 == 0) ? w : (6 - w);
    double hy = -395.0 + x * 790.0 / 6.0;
    double hz = -361.0 + v * 722.0 / 5.0;
    const double c = 0.7071067811865476; // cos(45 deg)
    const double s = 0.7071067811865476; // sin(45 deg)
    return {
        static_cast<float>(-2760.47 + hy * c + hz * s),
        260.0f,
        static_cast<float>(-2109.08 - hy * s + hz * c),
    };
}

std::optional<double> baitCount(const std::string& kind) {
    auto local = player();
    if (!memory::valid(local))
        return std::nullopt;
    auto workspace = services::WorkspaceService();
    auto stats = childNamed(workspace, "PlayerStats");
    auto playerName = instance::name(local);
    auto folder = childNamed(stats, playerName);
    if (!folder)
        return std::nullopt;

    auto want = "bait_" + kind;
    std::optional<double> out;
    size_t budget = 512;
    walk(folder, budget, 5, [&](uptr child, int) {
        if (instance::name(child) != want)
            return false;
        double value = 0;
        if (prop::number(child, value)) {
            out = value;
            return true;
        }
        return false;
    });
    return out;
}

struct Farm {
    bool running = false;
    bool paused = false;
    bool holdingE = false;
    bool flying = false;
    bool patrolMode = false;
    bool rehold = false;
    size_t patrol = 0;
    std::string kind;
    std::optional<double> beforeBait;
    visual::Vec3 flyTarget{};
    Clock::time_point flyStart{};
    Clock::time_point nextStep{};
    Clock::time_point nextScan{};
    Clock::time_point reholdAt{};
};

void setFarmE(Farm& farm, bool on) {
    if (on && farm.running && !farm.paused) {
        hold(kKeyE, true);
        farm.holdingE = true;
        return;
    }
    hold(kKeyE, false);
    farm.holdingE = false;
}

void tickFarm(Farm& farm) {
    if (farm.paused) {
        setFarmE(farm, false);
        farm.flying = false;
        farm.rehold = false;
        farm.nextScan = Clock::now();
        return;
    }

    auto now = Clock::now();

    if (farm.rehold && now >= farm.reholdAt) {
        farm.rehold = false;
        hold(kKeyE, false);
        hold(kKeyE, true);
        farm.holdingE = true;
        farm.nextScan = now + std::chrono::milliseconds(60);
        return;
    }

    if (farm.flying) {
        visual::Vec3 pos{};
        if (!rootPosition(pos)) {
            farm.flying = false;
            farm.nextScan = now;
            return;
        }
        float dx = farm.flyTarget.x - pos.x;
        float dy = farm.flyTarget.y - pos.y;
        float dz = farm.flyTarget.z - pos.z;
        float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        bool arrived = dist <= 6.0f;
        bool timedOut = now - farm.flyStart >= std::chrono::seconds(12);
        if (!arrived && !timedOut) {
            if (now >= farm.nextStep) {
                farm.nextStep = now + std::chrono::milliseconds(33);
                stepRoot(farm.flyTarget, 70.0f / 30.0f);
            }
            return;
        }

        farm.flying = false;
        if (farm.patrolMode) {
            farm.patrol = (farm.patrol + 1) % 42;
            farm.nextScan = now;
            return;
        }

        setFarmE(farm, true);
        auto after = baitCount(farm.kind);
        if (farm.beforeBait && after && *after <= *farm.beforeBait) {
            farm.rehold = true;
            farm.reholdAt = now + std::chrono::milliseconds(350);
            farm.nextScan = farm.reholdAt;
        } else {
            farm.nextScan = now + std::chrono::milliseconds(100);
        }
        return;
    }

    if (now < farm.nextScan)
        return;

    auto bugs = scanBugs();
    if (bugs.empty()) {
        farm.flying = true;
        farm.patrolMode = true;
        farm.flyTarget = patrolPoint(farm.patrol);
        farm.flyStart = now;
        farm.nextStep = now;
        return;
    }

    const Bug& bug = bugs.front();
    farm.kind = bug.kind;
    farm.beforeBait = baitCount(bug.kind);
    farm.flying = true;
    farm.patrolMode = false;
    farm.flyTarget = {bug.pos.x, bug.pos.y + 4.0f, bug.pos.z};
    farm.flyStart = now;
    farm.nextStep = now;
}

// ---------------------------------------------------------------------------
// Isonade / Megalodon ESP
// ---------------------------------------------------------------------------

struct EspTarget {
    uptr part = 0;
    bool usePartBox = false;
    bool fromWorldPos = false;
    float half = 18.0f;
    float color[3] = {1.0f, 1.0f, 1.0f};
    visual::Vec3 pos{};
    std::string label;
};

std::mutex espLock;
std::vector<EspTarget> espTargets;
uptr espGame = 0;
bool espForceScan = true;

void scanEsp(const config::Data& data, std::vector<EspTarget>& out) {
    const auto& cfg = data.fisch;
    auto workspace = services::WorkspaceService();
    if (!memory::valid(workspace))
        return;

    if (cfg.isonadeEsp) {
        std::vector<visual::Vec3> spots;
        auto zones = childNamed(workspace, "zones");
        auto fishing = childNamed(zones, "fishing");
        if (fishing) {
            for (size_t offset = 0; offset < 4096; offset += 256) {
                bool more = false;
                auto list = instance::children(fishing, offset, 256, &more);
                for (uptr child : list) {
                    if (!memory::valid(child) || instance::name(child) != "Isonade")
                        continue;
                    if (!isBasePart(instance::className(child)))
                        continue;
                    visual::Vec3 pos{};
                    if (!partPos(child, pos))
                        continue;
                    spots.push_back(pos);
                    EspTarget target;
                    target.part = child;
                    target.usePartBox = true;
                    target.half = 24.0f;
                    std::memcpy(target.color, kRgbIsonadeZone, sizeof(target.color));
                    target.pos = pos;
                    target.label = "Isonade zone";
                    out.push_back(std::move(target));
                }
                if (!more)
                    break;
            }
        }

        auto active = childNamed(workspace, "active");
        if (active) {
            for (size_t offset = 0; offset < 2048; offset += 128) {
                bool more = false;
                auto list = instance::children(active, offset, 128, &more);
                for (uptr child : list) {
                    if (!memory::valid(child))
                        continue;
                    auto cls = instance::className(child);
                    bool part = isBasePart(cls);
                    bool model = cls == "Model";
                    if (!part && !model)
                        continue;

                    visual::Vec3 pos{};
                    if (part) {
                        if (!partPos(child, pos))
                            continue;
                    } else {
                        auto bp = descendantPart(child, 4);
                        if (!bp || !partPos(bp, pos))
                            continue;
                    }

                    bool near = false;
                    for (const auto& spot : spots) {
                        double dx = pos.x - spot.x;
                        double dz = pos.z - spot.z;
                        if (dx * dx + dz * dz < 80.0 * 80.0) {
                            near = true;
                            break;
                        }
                    }
                    auto name = instance::name(child);
                    bool whale = name == "Whirlpool" ||
                        (near && name.find("Whirlpool") != std::string::npos);
                    if (!whale)
                        continue;

                    EspTarget target;
                    target.part = part ? child : 0;
                    target.usePartBox = part;
                    target.fromWorldPos = !part;
                    target.half = 24.0f;
                    std::memcpy(target.color, kRgbIsonade, sizeof(target.color));
                    target.pos = pos;
                    target.label = "Isonade";
                    out.push_back(std::move(target));
                }
                if (!more)
                    break;
            }
        }
    }

    if (cfg.megalodonEsp) {
        std::vector<uptr> roots;
        for (size_t offset = 0; offset < 1024; offset += 128) {
            bool more = false;
            auto list = instance::children(workspace, offset, 128, &more);
            for (uptr child : list) {
                if (!memory::valid(child))
                    continue;
                auto name = instance::name(child);
                if (name == "Terrain" || name == "Camera")
                    continue;
                roots.push_back(child);
            }
            if (!more)
                break;
        }
        auto zones = childNamed(workspace, "zones");
        auto fishing = childNamed(zones, "fishing");
        if (fishing)
            roots.push_back(fishing);
        auto active = childNamed(workspace, "active");
        if (active) {
            roots.push_back(active);
            auto bosses = childNamed(active, "bosses");
            if (bosses)
                roots.push_back(bosses);
        }

        std::unordered_set<uptr> seenParts;
        size_t budget = 25000;
        for (uptr root : roots) {
            if (budget == 0)
                break;
            walk(root, budget, 8, [&](uptr child, int) {
                auto name = lower(instance::name(child));
                if (name.find("megalodon") == std::string::npos)
                    return false;
                uptr part = 0;
                if (isBasePart(instance::className(child)))
                    part = child;
                else
                    part = descendantPart(child, 4);
                if (!part || !seenParts.insert(part).second)
                    return false;
                visual::Vec3 pos{};
                if (!partPos(part, pos))
                    return false;
                EspTarget target;
                target.part = part;
                target.half = 18.0f;
                std::memcpy(target.color, kRgbMegalodon, sizeof(target.color));
                target.pos = pos;
                target.label = "Megalodon";
                out.push_back(std::move(target));
                return budget == 0;
            });
        }
    }
}

} // namespace

bool espOn() {
    auto* client = api::current();
    if (!client)
        return false;
    const auto& cfg = config::current().fisch;
    return cfg.isonadeEsp || cfg.megalodonEsp;
}

std::vector<esp::Frame> frames(uintptr_t base) {
    auto* client = api::current();
    if (!client)
        return {};
    const auto& cfg = config::current().fisch;
    if (!cfg.isonadeEsp && !cfg.megalodonEsp)
        return {};

    std::vector<EspTarget> targets;
    {
        std::lock_guard lock(espLock);
        targets = espTargets;
    }
    if (targets.empty())
        return {};

    visual::State state{};
    if (!visual::state(base, state) || state.width <= 0 || state.height <= 0)
        return {};

    std::vector<esp::Frame> out;
    out.reserve(targets.size());
    for (const auto& target : targets) {
        if (!target.fromWorldPos && !memory::valid(target.part))
            continue;

        esp::Frame frame;
        frame.width = state.width;
        frame.height = state.height;
        frame.visible = true;
        frame.name = target.label;
        std::memcpy(frame.color, target.color, sizeof(frame.color));

        basepart::Data data{};
        bool haveData = !target.fromWorldPos && basepart::read(target.part, data, 5000.0f);
        visual::Vec3 pos = target.pos;
        if (haveData)
            pos = data.pos;

        bool boxed = false;
        if (haveData && target.usePartBox) {
            esp::Rect rect{};
            if (esp::partBox(data, state, rect) && rect.width > 0 && rect.height > 0 &&
                std::isfinite(rect.x) && std::isfinite(rect.y)) {
                frame.box = rect;
                boxed = true;
            }
        }
        if (!boxed) {
            visual::Vec2 point{};
            if (!visual::project(state, pos, point))
                continue;
            frame.box = {point.x - target.half, point.y - target.half, target.half * 2.0f, target.half * 2.0f};
        }
        if (!std::isfinite(frame.box.x) || !std::isfinite(frame.box.y) ||
            !std::isfinite(frame.box.width) || !std::isfinite(frame.box.height))
            continue;
        if (frame.box.x + frame.box.width < 0 || frame.box.y + frame.box.height < 0 ||
            frame.box.x > state.width || frame.box.y > state.height)
            continue;
        out.push_back(std::move(frame));
    }
    return out;
}

void invalidate() {
    std::lock_guard lock(espLock);
    espTargets.clear();
    espForceScan = true;
}

int run(bool) {
    Farm farm;
    Clock::time_point nextStab{};
    bool stabToggle = false;
    Clock::time_point nextEspScan{};

    while (!api::stopping()) {
        if (!api::ready() || !inPlace()) {
            if (farm.holdingE) {
                hold(kKeyE, false);
                farm.holdingE = false;
            }
            farm = Farm{};
            {
                std::lock_guard lock(espLock);
                espTargets.clear();
                espForceScan = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        const config::Data& data = config::current();
        const auto& cfg = data.fisch;

        applyReel(data);

        // Spear / stab helper: alternate mouse1 and mouse2 presses while the
        // stab ScreenGui is enabled (30 ms hold).
        if (cfg.stabHelper) {
            auto now = Clock::now();
            if (now >= nextStab) {
                uptr gui = childNamed(playerGui(), "stab");
                bool clsOk = !gui || instance::className(gui) == "ScreenGui";
                if (gui && clsOk && guiEnabled(gui) && focused()) {
                    stabToggle = !stabToggle;
                    if (stabToggle)
                        input::leftClick(30);
                    else
                        input::rightClick(30);
                    nextStab = Clock::now() + std::chrono::milliseconds(2);
                } else {
                    nextStab = now + std::chrono::milliseconds(50);
                }
            }
        } else {
            stabToggle = false;
            nextStab = Clock::now();
        }

        // Harpoon / gun helper: click the visible pull / darkpull GuiButton.
        if (cfg.harpoonHelper) {
            uptr gui = childNamed(playerGui(), "harpoonMinigame");
            bool found = false;
            visual::Vec2 hit{};
            if (gui && guiEnabled(gui) && focused()) {
                size_t budget = 1024;
                walk(gui, budget, 6, [&](uptr child, int) {
                    auto name = instance::name(child);
                    if (name != "pull" && name != "darkpull")
                        return false;
                    auto cls = instance::className(child);
                    if (cls != "TextButton" && cls != "ImageButton" && !cls.empty())
                        return false;
                    if (!guiVisible(child))
                        return false;
                    visual::Vec2 p{}, s{};
                    if (!prop::pos(child, p) || !prop::size(child, s))
                        return false;
                    if (s.x <= 0 || s.y <= 0)
                        return false;
                    hit = {p.x + s.x * 0.5f, p.y + s.y * 0.5f};
                    found = true;
                    return true;
                });
            }

            if (found) {
                if (input::moveTo(hit.x, hit.y)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    input::leftClick();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }

        // ESP target scan (the overlay thread only projects the cached parts).
        if (cfg.isonadeEsp || cfg.megalodonEsp) {
            auto now = Clock::now();
            bool force = false;
            uptr game = fisch::game();
            {
                std::lock_guard lock(espLock);
                if (espGame != game) {
                    espGame = game;
                    espTargets.clear();
                    espForceScan = true;
                }
                if (espForceScan) {
                    espForceScan = false;
                    force = true;
                }
            }
            if (force || now >= nextEspScan) {
                nextEspScan = now + std::chrono::milliseconds(250);
                std::vector<EspTarget> targets;
                scanEsp(data, targets);
                std::lock_guard lock(espLock);
                espTargets = std::move(targets);
            }
        } else {
            std::lock_guard lock(espLock);
            if (!espTargets.empty())
                espTargets.clear();
            espForceScan = true;
        }

        // Glowworm farm.
        if (cfg.farmGlowworm) {
            if (!farm.running) {
                farm = Farm{};
                farm.running = true;
            }
            int pauseCode = cfg.farmPauseKey.empty() ? 100 : cfg.farmPauseKey.front();
            int stopCode = cfg.farmStopKey.empty() ? 101 : cfg.farmStopKey.front();
            if (input::pressed(pauseCode) && !typing())
                farm.paused = !farm.paused;
            if (input::pressed(stopCode) && !typing()) {
                if (auto* client = api::current())
                    client->settings->update("fisch", R"({"farm_glowworm":false})");
                if (farm.holdingE) {
                    hold(kKeyE, false);
                    farm.holdingE = false;
                }
                farm = Farm{};
            } else {
                tickFarm(farm);
            }
        } else if (farm.running || farm.holdingE) {
            if (farm.holdingE) {
                hold(kKeyE, false);
                farm.holdingE = false;
            }
            farm = Farm{};
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (farm.holdingE)
        hold(kKeyE, false);
    return 0;
}

} // namespace fisch::extras
