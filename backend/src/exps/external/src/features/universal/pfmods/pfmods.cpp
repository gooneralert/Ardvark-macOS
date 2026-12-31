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
//
// The apply progress is reported through /pfmods/state for the loading bar in
// the Phantom Forces tab: a new mod list (or a new game) starts a setgc scan
// and the bar follows its page count until the pass is done. Unlock kills runs
// its own list in unlockkills.cpp and its progress is merged into the same bar.
namespace pfmods {

namespace {

std::atomic<int> dHits{0};
std::atomic<int> dCalls{0};
std::atomic<int> dItems{0};
std::atomic<bool> dApplying{false};
luagc::Progress dProgress;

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

bool sameItems(const std::vector<luagc::Item>& left, const std::vector<luagc::Item>& right) {
    if (left.size() != right.size())
        return false;
    for (size_t i = 0; i < left.size(); ++i) {
        const luagc::Item& a = left[i];
        const luagc::Item& b = right[i];
        if (a.key != b.key || a.isBool != b.isBool || a.flag != b.flag || a.deep != b.deep ||
            a.matchOnly != b.matchOnly || (!a.isBool && a.num != b.num))
            return false;
    }
    return true;
}

} // namespace

int run(bool) {
    // After the pass for a new mod list reaches a table, keep the bar full for
    // a moment so the panel can show it finish instead of flashing away. If no
    // table matches (lobby, loading screen, missing key), keep the bar in the
    // applying state for a short search window and never claim it is applied.
    constexpr auto holdTime = std::chrono::milliseconds(900);
    constexpr auto searchTime = std::chrono::milliseconds(3000);
    std::vector<luagc::Item> lastItems;
    bool haveLast = false;
    bool applied = false;
    bool holding = false;
    std::chrono::steady_clock::time_point holdUntil{};
    std::chrono::steady_clock::time_point searchUntil{};
    while (!api::stopping()) {
        if (!api::ready() || !games::phantomforces::inPlace()) {
            dHits.store(-1);
            dItems.store(0);
            dApplying.store(false);
            dProgress.reset();
            lastItems.clear();
            haveLast = false;
            applied = false;
            holding = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        std::vector<luagc::Item> items;
        buildItems(config::current().pfmods, items);

        dItems.store(static_cast<int>(items.size()));
        if (items.empty()) {
            dHits.store(0);
            dApplying.store(false);
            dProgress.reset();
            lastItems.clear();
            haveLast = false;
            applied = false;
            holding = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // A changed mod list (a toggle, a slider value or a new game) runs a
        // new scan, so start the loading bar from zero for that pass.
        const bool changed = !haveLast || !sameItems(items, lastItems);
        if (changed) {
            lastItems = items;
            haveLast = true;
            applied = false;
            holding = false;
            dProgress.reset();
            dApplying.store(true);
            searchUntil = std::chrono::steady_clock::now() + searchTime;
        }
        const int hits = luagc::setgc(items, false, &dProgress);
        dHits.store(hits);
        dCalls.fetch_add(1);
        if (!applied && hits > 0) {
            // At least one table matched, so the mods are in effect now.
            applied = true;
            holding = false;
            dProgress.finish();
        }
        if (applied) {
            if (!holding) {
                holding = true;
                holdUntil = std::chrono::steady_clock::now() + holdTime;
                dApplying.store(true);
            } else if (dApplying.load() && std::chrono::steady_clock::now() >= holdUntil) {
                dApplying.store(false);
            }
        } else if (std::chrono::steady_clock::now() >= searchUntil) {
            dApplying.store(false);
        } else {
            dProgress.reset();
            dApplying.store(true);
        }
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
    const bool unlockEnabled = config::current().unlockkills.enabled;
    const unlockkills::Status unlock = unlockkills::status();
    const bool pfApplying = dApplying.load();
    const bool unlockApplying = unlock.applying && unlockEnabled;
    const bool applying = pfApplying || unlockApplying;
    int percent = 0;
    if (pfApplying && unlockApplying)
        percent = (dProgress.percent() + unlock.percent) / 2;
    else if (pfApplying)
        percent = dProgress.percent();
    else if (unlockApplying)
        percent = unlock.percent;

    std::string out = "{\"hits\":" + std::to_string(dHits.load()) + ",\"calls\":" + std::to_string(dCalls.load()) +
        ",\"items\":" + std::to_string(dItems.load()) + ",\"valueOk\":" + std::to_string(st.valueOkLast) +
        ",\"wroteLast\":" + std::to_string(st.wroteLast) + ",\"wroteTotal\":" + std::to_string(st.wroteTotal) +
        ",\"deepZeroedLast\":" + std::to_string(st.deepZeroedLast) +
        ",\"deepZeroedTotal\":" + std::to_string(st.deepZeroedTotal) +
        ",\"applying\":" + (applying ? "true" : "false") + ",\"percent\":" + std::to_string(percent) +
        ",\"unlock\":{\"enabled\":" + (unlockEnabled ? "true" : "false") +
        ",\"applying\":" + (unlockApplying ? "true" : "false") +
        ",\"percent\":" + std::to_string(unlock.percent) + ",\"hits\":" + std::to_string(unlock.hits) + "},\"keys\":{";
    for (size_t i = 0; i < items.size(); ++i) {
        if (i)
            out += ',';
        out += '"' + items[i].key + "\":" + std::to_string(i < counts.size() ? counts[i] : 0);
    }
    return out + "}}";
}

} // namespace pfmods
