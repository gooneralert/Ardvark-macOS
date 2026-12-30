#include "dm.hpp"
#include <cmath>

namespace spectate {

static thread_local Saved saved;

static constexpr float spectateMaxZoom = 500.0f;
static constexpr float spectateMinZoom = 0.5f;

static uintptr_t target(const std::string& username) {
    // Phantom Forces uses custom rigs under Workspace.Players with no Humanoid;
    // the camera can follow the torso (or head) BasePart directly.
    if (games::phantomforces::active()) {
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
    }

    for (auto player : gov::players()) {
        if (instance::name(player) != username)
            continue;

        auto humanoid = gov::humanoid(gov::character(player));
        if (memory::valid(humanoid))
            return humanoid;
    }

    return 0;
}

static uintptr_t restoreSubject(const localplayer::Data& local) {
    if (saved.humanoid && memory::valid(local.humanoid))
        return local.humanoid;
    if (!saved.humanoid && memory::valid(local.hrp))
        return local.hrp;
    if (memory::valid(saved.original))
        return saved.original;
    if (memory::valid(local.humanoid))
        return local.humanoid;
    return local.hrp;
}

static void restoreType(uintptr_t camera) {
    if (!saved.hasType)
        return;

    int32_t current = 0;
    if (!memory::read(camera + Offsets::Camera::CameraType, &current, sizeof(current)))
        return;
    // Do not overwrite a camera type that some other script set meanwhile.
    if (current == 5 || current == saved.cameraType)
        memory::write<int32_t>(camera + Offsets::Camera::CameraType, saved.cameraType);
}

static void enforceType(uintptr_t camera) {
    int32_t current = 0;
    if (!memory::read(camera + Offsets::Camera::CameraType, &current, sizeof(current)))
        return;
    if (current != 5)
        memory::write<int32_t>(camera + Offsets::Camera::CameraType, 5);
}

static void saveZoom(const localplayer::Data& local) {
    if (!memory::valid(local.player))
        return;

    saved.hasMinZoom = memory::read(local.player + Offsets::Player::MinZoomDistance, &saved.minZoom, sizeof(saved.minZoom)) &&
        std::isfinite(saved.minZoom) && saved.minZoom >= 0.0f;
    saved.hasMaxZoom = memory::read(local.player + Offsets::Player::MaxZoomDistance, &saved.maxZoom, sizeof(saved.maxZoom)) &&
        std::isfinite(saved.maxZoom) && saved.maxZoom > 0.0f;
    int32_t mode = 0;
    saved.hasCameraMode = memory::read(local.player + Offsets::Player::CameraMode, &mode, sizeof(mode));
    saved.cameraMode = mode;
}

// While spectating, allow zooming out even in first-person-locked games.
// Only raise the limits and release LockFirstPerson; values already wider or
// set by another feature (unlocked zoom) are left alone.
static void allowZoom(const localplayer::Data& local) {
    if (!memory::valid(local.player))
        return;

    int32_t mode = 0;
    if (memory::read(local.player + Offsets::Player::CameraMode, &mode, sizeof(mode)) && mode != 0)
        memory::write<int32_t>(local.player + Offsets::Player::CameraMode, 0);

    float maxZoom = 0;
    if (memory::read(local.player + Offsets::Player::MaxZoomDistance, &maxZoom, sizeof(maxZoom)) && maxZoom < spectateMaxZoom)
        memory::write<float>(local.player + Offsets::Player::MaxZoomDistance, spectateMaxZoom);

    float minZoom = 0;
    if (memory::read(local.player + Offsets::Player::MinZoomDistance, &minZoom, sizeof(minZoom)) && minZoom > 1.0f)
        memory::write<float>(local.player + Offsets::Player::MinZoomDistance, spectateMinZoom);
}

static void restoreZoom(const localplayer::Data& local) {
    if (!memory::valid(local.player))
        return;

    if (saved.hasMinZoom)
        memory::write<float>(local.player + Offsets::Player::MinZoomDistance, saved.minZoom);
    if (saved.hasMaxZoom)
        memory::write<float>(local.player + Offsets::Player::MaxZoomDistance, saved.maxZoom);
    if (saved.hasCameraMode)
        memory::write<int32_t>(local.player + Offsets::Player::CameraMode, saved.cameraMode);
}

void run() {
    auto* client = api::current();
    auto game = client ? client->game.load() : 0;
    auto local = localplayer::get();
    auto camera = localplayer::camera();
    auto& settings = config::current().spectate;

    if (saved.game && saved.game != game)
        saved = {};
    else if (saved.game && saved.camera != camera) {
        restoreZoom(local);
        saved = {};
    }

    if (!memory::valid(game) || !memory::valid(camera))
        return;

    uintptr_t subject = 0;
    if (!memory::read(camera + Offsets::Camera::CameraSubject, &subject, sizeof(subject)))
        return;

    auto restoreCamera = [&](bool restoreSubjectValue) {
        auto restore = restoreSubject(local);
        if (restoreSubjectValue && subject == saved.subject && memory::valid(restore))
            memory::write(camera + Offsets::Camera::CameraSubject, restore);
        restoreType(camera);
        restoreZoom(local);
        saved = {};
    };

    bool enabled = settings.enabled && !settings.username.empty();
    if (saved.subject && (!enabled || saved.username != settings.username)) {
        restoreCamera(true);

        if (!enabled)
            return;

        subject = memory::read<uintptr_t>(camera + Offsets::Camera::CameraSubject);
    }

    if (!enabled)
        return;

    auto humanoid = target(settings.username);
    if (!memory::valid(humanoid)) {
        // Target died or left: return to the local camera instead of keeping
        // the view stuck on a stale part. Reattach when the target returns.
        if (saved.subject)
            restoreCamera(true);
        return;
    }

    if (saved.subject) {
        bool ours = subject == saved.subject || subject == saved.original || subject == local.humanoid || subject == local.hrp || subject == 0;
        if (!ours) {
            restoreCamera(false);
            return;
        }

        enforceType(camera);
        allowZoom(local);
        // Re-apply the subject every tick. Some games reset it to the local
        // character, and the default camera reads it again every frame.
        if (subject != humanoid && !memory::write(camera + Offsets::Camera::CameraSubject, humanoid)) {
            restoreCamera(true);
            return;
        }
        if (humanoid != saved.subject)
            saved.subject = humanoid;

        return;
    }

    saved.game = game;
    saved.camera = camera;
    saved.original = subject;
    saved.humanoid = subject == local.humanoid;
    saved.username = settings.username;
    saved.cameraType = 0;
    saved.hasType = memory::read(camera + Offsets::Camera::CameraType, &saved.cameraType, sizeof(saved.cameraType));
    saveZoom(local);

    // Change the subject before the camera type. If the subject write fails,
    // nothing was changed and the saved state is simply dropped.
    if (!memory::write(camera + Offsets::Camera::CameraSubject, humanoid)) {
        saved = {};
        return;
    }
    saved.subject = humanoid;
    memory::write<int32_t>(camera + Offsets::Camera::CameraType, 5);
    allowZoom(local);
}

}
