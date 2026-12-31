#include "dm.hpp"
#include <atomic>
#include <chrono>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>

// Phantom Forces weapon helpers. Each enabled mod overwrites numeric fields in
// the game's Luau tables through luagc::setgc. It runs only in place 292439477,
// like the "Phantom Forces" UI category.
//
// No recoil:
//  - "recoil" (deep): zeroes the impulse mean and variance of every recoil
//    layer (camera head/body, rotation, translation; hip and aim), so neither
//    the camera nor the gun model gets a kick. luagc re-zeroes the recorded
//    roots on every pass.
//  - hipfirespread / aimfirespread: zeroes the spread that accelerates the
//    gun's spread spring. The spring rotates the gun model, and the bullet
//    leaves along the barrel, so a still camera alone still scattered bullets.
//  - spread: zeroes the optional cone spread some guns carry.
// Sway: the walk and idle sway amplitudes of the gun model.
namespace pfmods {

namespace {

std::atomic<int> dHits{0};
std::atomic<int> dCalls{0};
std::atomic<int> dItems{0};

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

template <typename Settings>
void buildItems(const Settings& settings, std::vector<luagc::Item>& items) {
    if (settings.sway)
        append(items, {"walkswayamphipmult", "walkswayampaimmult", "walkswayrothipmult", "walkswayrotaimmult",
                          "idleswayamphipmult", "idleswayampaimmult"});
    if (settings.recoil) {
        items.push_back({"recoil", false, 0.0, false, true});
        append(items, {"hipfirespread", "aimfirespread", "spread"});
    }
    if (settings.instantReload)
        append(items, {"timescale"});
    if (settings.aimWalkSpeed)
        append(items, {"aimwalkspeedmult"}, settings.aimWalkSpeedMult);
    if (settings.crosshair == "Small")
        addCrosshair(items, 1.0);
    else if (settings.crosshair == "No Crosshair")
        addCrosshair(items, 1000000000.0);
}

} // namespace

int run(bool) {
    while (!api::stopping()) {
        if (!api::ready() || !games::phantomforces::inPlace()) {
            dHits.store(-1);
            dItems.store(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        std::vector<luagc::Item> items;
        buildItems(config::current().pfmods, items);

        dItems.store(static_cast<int>(items.size()));
        if (items.empty()) {
            dHits.store(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        dHits.store(luagc::setgc(items));
        dCalls.fetch_add(1);
        // One pass walks every hit, so keep it at 10 passes a second: new
        // weapon tables and fresh recoil roots are still picked up right away.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 0;
}

std::string state() {
    std::vector<luagc::Item> items;
    buildItems(config::current().pfmods, items);
    const std::vector<int> counts = luagc::hitCounts(items);
    const luagc::CacheStats st = luagc::stats(items);
    std::string out = "{\"hits\":" + std::to_string(dHits.load()) + ",\"calls\":" + std::to_string(dCalls.load()) +
        ",\"items\":" + std::to_string(dItems.load()) + ",\"valueOk\":" + std::to_string(st.valueOkLast) +
        ",\"wroteLast\":" + std::to_string(st.wroteLast) + ",\"wroteTotal\":" + std::to_string(st.wroteTotal) +
        ",\"deepZeroedLast\":" + std::to_string(st.deepZeroedLast) +
        ",\"deepZeroedTotal\":" + std::to_string(st.deepZeroedTotal) + ",\"keys\":{";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i)
            out += ',';
        out += '"' + items[i].key + "\":" + std::to_string(i < counts.size() ? counts[i] : 0);
    }
    return out + "}}";
}

} // namespace pfmods
