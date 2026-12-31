#include "dm.hpp"
#include <atomic>
#include <chrono>
#include <thread>

// Phantom Forces unlock helper. The game checks two numeric table fields:
// "unlockkills" in attachment data and "unlockrank" in weapon data. Zeroing
// every table entry with these keys lets the game treat all unlocks as earned.
// Its apply progress is merged into the Phantom Forces loading bar by
// pfmods::state().
namespace unlockkills {

namespace {

std::atomic<bool> dApplying{false};
std::atomic<int> dHits{-1};
luagc::Progress dProgress;

} // namespace

int run(bool) {
    const std::vector<luagc::Item> items{
        {"unlockkills", false, 0.0, false},
        {"unlockrank", false, 0.0, false},
    };
    // Same bar rules as the weapon mods: hold the full bar for a moment after
    // a pass reaches a table, and never claim applied when nothing matched.
    constexpr auto holdTime = std::chrono::milliseconds(900);
    constexpr auto searchTime = std::chrono::milliseconds(3000);
    bool fresh = true;
    bool applied = false;
    bool holding = false;
    std::chrono::steady_clock::time_point holdUntil{};
    std::chrono::steady_clock::time_point searchUntil{};
    while (!api::stopping()) {
        if (!api::ready() || !games::phantomforces::inPlace() || !config::current().unlockkills.enabled) {
            dApplying.store(false);
            dHits.store(-1);
            dProgress.reset();
            fresh = true;
            applied = false;
            holding = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        if (fresh) {
            fresh = false;
            applied = false;
            holding = false;
            dProgress.reset();
            dApplying.store(true);
            searchUntil = std::chrono::steady_clock::now() + searchTime;
        }
        const int hits = luagc::setgc(items, false, &dProgress);
        dHits.store(hits);
        if (!applied && hits > 0) {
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
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

Status status() {
    Status out;
    out.applying = dApplying.load();
    out.percent = dProgress.percent();
    out.hits = dHits.load();
    return out;
}

} // namespace unlockkills
