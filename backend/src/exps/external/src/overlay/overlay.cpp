#include "dm.hpp"
#include "fisch.hpp"

extern "C" int start(void* rbx);

// Silent aim (the game-aware aimbot::silent() check) draws its target
// helpers on the overlay. The FOV circle is a normal feature in the Combat tab.
static bool silentOverlay(void) {
    const auto& cfg = config::current();
    if (!features::on(features::Name::Aimbot) || !aimbot::silent())
        return false;
    return cfg.aimbot.silentHelpers;
}

extern "C" void updateFrames(uintptr_t base) {
    auto* client = api::current();
    if (!client)
        return;
    auto& frames = client->frames;
    frames.hasDesyncPosition = false;
    if (config::current().desync.enabled && config::current().desync.showPosition) {
        visual::Vec3 pos{};
        bool hasPos = false;
        {
            std::lock_guard hold(client->desyncLock);
            pos = client->desyncPosition;
            hasPos = client->hasDesyncPosition;
        }
        visual::State state{};
        if (hasPos && visual::state(base, state) && visual::project(state, pos, frames.desyncPosition))
            frames.hasDesyncPosition = true;
    }
    bool menu = false;
    bool open = localplayer::menuIsOpened(menu) && !menu;
    if (open && features::on(features::Name::Esp) && !config::current().chams.enabled)
        frames.frames = esp::frames(base);
    else
        frames.frames.clear();

    client->fischFrames.clear();
    if (open && fisch::extras::espOn() && fisch::inPlace())
        client->fischFrames = fisch::extras::frames(base);

    if (config::current().radar.enabled) {
        auto snap = radar::update(base);
        std::lock_guard hold(client->radarLock);
        client->radar = std::move(snap);
    } else {
        std::lock_guard hold(client->radarLock);
        client->radar = {};
    }

    if (!frames.frames.empty()) {
        frames.width = frames.frames[0].width;
        frames.height = frames.frames[0].height;
        return;
    }

    if (!client->fischFrames.empty()) {
        frames.width = client->fischFrames[0].width;
        frames.height = client->fischFrames[0].height;
        return;
    }

    visual::State state{};
    if (config::current().fovcircle.enabled || config::current().radar.enabled || (config::current().desync.enabled && config::current().desync.showPosition) || silentOverlay() || config::current().pftracers.enabled)
        visual::state(base, state);
    frames.width = state.width;
    frames.height = state.height;
}

extern "C" float frameWidth(void) {
    auto* client = api::current();
    return client ? client->frames.width : 0.f;
}

extern "C" float frameHeight(void) {
    auto* client = api::current();
    return client ? client->frames.height : 0.f;
}

extern "C" bool useRbx(void* rbx) {
    api::bind(static_cast<api::Client*>(rbx));
    return api::ready();
}

extern "C" pid_t rbxPid() { return memory::machPid(); }
extern "C" uintptr_t rbxBase() { return memory::base(); }

extern "C" bool showOverlay() {
    bool menu = false;
    bool open = localplayer::menuIsOpened(menu) && !menu;
    return (open && features::on(features::Name::Esp) && !config::current().chams.enabled) || config::current().fovcircle.enabled || config::current().radar.enabled || (config::current().desync.enabled && config::current().desync.showPosition) || (open && silentOverlay()) || (open && config::current().pftracers.enabled && games::phantomforces::inPlace()) || (open && fisch::extras::espOn() && fisch::inPlace());
}

namespace overlay {

int run(bool) {
    return start(api::current());
}

}
