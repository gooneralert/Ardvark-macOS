#include "dm.hpp"
#include <cmath>

namespace tptoplayer {

namespace {

bool finitePos(const visual::Vec3& pos) {
    return std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z);
}

// Ardvark BasePart::GetPosition: read the primitive position.
bool partPosition(uintptr_t part, visual::Vec3& out) {
    if (!memory::valid(part))
        return false;

    auto primitive = memory::read<uintptr_t>(part + Offsets::BasePart::Primitive);
    if (!memory::valid(primitive) || !memory::read(primitive + Offsets::Primitive::Position, &out, sizeof(out)))
        return false;

    return finitePos(out);
}

// Phantom Forces rigs have no HumanoidRootPart. The torso is the Part with
// a SpotLight child and the head is the Part with a BillboardGui child.
uintptr_t pfPart(uintptr_t model, const char* markerClass) {
    if (!memory::valid(model))
        return 0;

    for (auto child : instance::children(model)) {
        if (instance::className(child) != "Part")
            continue;
        for (auto node : instance::children(child)) {
            if (instance::className(node) == markerClass)
                return child;
        }
    }
    return 0;
}

uintptr_t pfModelPart(uintptr_t model) {
    auto torso = pfPart(model, "SpotLight");
    if (memory::valid(torso))
        return torso;
    return pfPart(model, "BillboardGui");
}

uintptr_t pfTargetPart(const std::string& username) {
    if (!games::phantomforces::active())
        return 0;

    for (const auto& entry : games::phantomforces::players()) {
        bool match = entry.name == username;
        if (!match && entry.player)
            match = instance::name(entry.player) == username;
        if (!match)
            continue;

        if (memory::valid(entry.torso))
            return entry.torso;
        if (memory::valid(entry.head))
            return entry.head;
    }

    // Snapshot may not be ready yet: check the live Player.ModelInstance.
    for (auto player : gov::players()) {
        if (instance::name(player) != username)
            continue;
        auto part = pfModelPart(gov::character(player));
        if (memory::valid(part))
            return part;
    }
    return 0;
}

uintptr_t rootPart(uintptr_t model) {
    if (!memory::valid(model))
        return 0;

    auto root = instance::findFirstChild(model, "HumanoidRootPart");
    if (memory::valid(root))
        return root;
    return instance::findFirstChild(model, "Torso");
}

uintptr_t targetRoot(uintptr_t player) {
    auto character = gov::character(player);
    auto root = rootPart(character);
    if (memory::valid(root))
        return root;

    // Ardvark also falls back to the Humanoid root part field when a rig
    // does not use a child named HumanoidRootPart.
    auto humanoid = gov::humanoid(character);
    if (!memory::valid(humanoid))
        return 0;
    return memory::read<uintptr_t>(humanoid + Offsets::Humanoid::RootPart);
}

} // namespace

// Ardvark do_teleport (players_window.cpp) reads the target root position and
// adds 3 studs. A raw position write can lose a race with the physics step, so
// first apply the position through Roblox's CFrame setter (tasks::moveTo) and
// fall back to Ardvark's SetPosition if the setter is not available.
Result set(const std::string& username) {
    if (!api::ready())
        return Result::Unavailable;

    auto local = localplayer::get();
    auto localModel = local.character;
    if (!memory::valid(localModel) && memory::valid(local.player))
        localModel = memory::read<uintptr_t>(local.player + Offsets::Player::ModelInstance);

    uintptr_t localRoot = rootPart(localModel);
    if (!memory::valid(localRoot) && games::phantomforces::active())
        localRoot = pfModelPart(localModel);
    if (!memory::valid(localRoot) && memory::valid(local.hrp))
        localRoot = local.hrp;
    if (!memory::valid(localRoot))
        return Result::Unavailable;

    uintptr_t target = 0;
    if (games::phantomforces::active()) {
        target = pfTargetPart(username);
    } else {
        for (auto player : gov::players()) {
            if (instance::name(player) != username)
                continue;
            target = targetRoot(player);
            break;
        }
    }

    if (!memory::valid(target))
        return Result::Missing;

    visual::Vec3 pos{};
    if (!partPosition(target, pos))
        return Result::Unavailable;

    pos.y += 3.0f;

    auto mover = local;
    mover.hrp = localRoot;
    mover.primitive = memory::read<uintptr_t>(localRoot + Offsets::BasePart::Primitive);
    if (memory::valid(mover.primitive)) {
        tasks::Frame frame{};
        frame.value[9] = pos.x;
        frame.value[10] = pos.y;
        frame.value[11] = pos.z;
        if (tasks::moveTo(mover, frame))
            return Result::Done;
    }

    return basepart::setPosition(localRoot, pos) ? Result::Done : Result::Failed;
}

}
