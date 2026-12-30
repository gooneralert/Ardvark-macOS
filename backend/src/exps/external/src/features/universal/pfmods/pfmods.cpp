#include "dm.hpp"
#include <chrono>
#include <initializer_list>
#include <thread>
#include <vector>

// Phantom Forces weapon helpers. Each enabled mod overwrites numeric fields in
// the game's Luau tables through luagc::setgc. No recoil zeroes the impulse
// mean and variance inside every gun's "recoil" table. It runs only in place
// 292439477, like the "Phantom Forces" UI category.
namespace pfmods {

namespace {

void append(std::vector<luagc::Item>& items, std::initializer_list<const char*> keys, double value = 0.0) {
    for (const char* key : keys)
        items.push_back({key, false, value, false});
}

void addCrosshair(std::vector<luagc::Item>& items, double size) {
    items.push_back({"crosssize", false, size, false});
    items.push_back({"crossexpansion", false, 0.0, false});
    items.push_back({"crossspeed", false, 100.0, false});
    items.push_back({"crossdamper", false, 1.0, false});
}

} // namespace

int run(bool) {
    while (!api::stopping()) {
        if (!api::ready() || !games::phantomforces::inPlace()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        const auto& settings = config::current().pfmods;
        std::vector<luagc::Item> items;
        if (settings.sway)
            append(items, {"walkswayampaimmult", "walkswayrothipmult", "walkswayrothipmul", "walkswayamphipmult"});
        if (settings.recoil)
            items.push_back({"recoil", false, 0.0, false, true});
        if (settings.instantReload)
            append(items, {"timescale"});
        if (settings.aimWalkSpeed)
            append(items, {"aimwalkspeedmult"}, settings.aimWalkSpeedMult);
        if (settings.crosshair == "Small")
            addCrosshair(items, 1.0);
        else if (settings.crosshair == "No Crosshair")
            addCrosshair(items, 1000000000.0);

        if (items.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        luagc::setgc(items);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

} // namespace pfmods
