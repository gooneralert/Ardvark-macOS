#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <pthread.h>
#include <pthread/qos.h>
#include <string>
#include <thread>
#include <vector>

// Fisch Instant catch. Three layers:
// 1. A one-time patch of the minigame constructors' Lua constant tables changes
//    the initial true progress efficiency from 1.0 to 5000.0. The plain
//    progressefficiency add is masked by the game's force=1 modifier, but the
//    patched value becomes trueprogressefficiency, which feeds the progress
//    force_multiply modifier, so every new cast reaches 100 on its first
//    update. The patch stays in Roblox memory after this external closes,
//    until the player rejoins.
// 2. The fast incremental setgc loop still writes progressefficiency = 5000 to
//    minigame tables that already exist (casts started before the patch), so
//    an already running cast is covered too.
// 3. Perfect catch chance. An instant reel ends on its first update, before
//    the fish can leave the bar, so every catch would count as a Perfect
//    Catch!. The Lua script this port is based on (FischMego.luau) had the
//    same result and no roll for a normal catch: its instant reel wrote
//    reel.perfect = true. Here each shown reel is rolled once against the
//    perfect catch chance slider (fisch.perfect_pct). For a normal catch the
//    reel object's boolean `perfect` field is set to false through setgc
//    while that reel is up. It is the flag the game sends with the catch
//    result, and the field the original script wrote true.
namespace fischinstantcatch {

namespace {

constexpr double kSpeed = 5000.0;

// An instant reel ends about 1.2 s after its bar is shown, and the perfect
// flag stays false once written, so the write window closes after a while.
constexpr auto kForcedWindow = std::chrono::milliseconds(2500);
// The reel bar must stay hidden this long before a shown bar counts as a new
// reel. It filters one-frame read glitches.
constexpr auto kHiddenGap = std::chrono::milliseconds(250);
// A shown reel ends in about 2.5 s. A bar still up this long after its roll
// belongs to a new reel even if a slow loop pass missed the hidden bar.
constexpr auto kReelLifetime = std::chrono::milliseconds(4000);

std::atomic<int> dShown{0}, dArmed{0}, dHits{0}, dPatchConfirmed{0}, dPatchFound{0};
std::atomic<unsigned long long> dRolls{0}, dNormalRolls{0};

const std::vector<luagc::Constant>& protoPattern() {
    static const std::vector<luagc::Constant> pattern{
        {true, "progressefficiency", 0},
        {true, "force", 0},
        {true, "trueprogressefficiency", 0},
        {false, "", 1.0},
        {false, "", 100.0},
        {true, "stats", 0},
        {true, "TrueProgressSpeed", 0},
        {true, "ProgressSpeed", 0},
        {true, "force_add", 0},
        {true, "ForcedProgressSpeed", 0},
    };
    return pattern;
}

} // namespace

std::string diag() {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
        "{\"reelShown\":%s,\"armed\":%s,\"rolls\":%llu,\"normalRolls\":%llu,\"hits\":%d,"
        "\"patchConfirmed\":%s,\"patchFound\":%d}",
        dShown.load() ? "true" : "false", dArmed.load() ? "true" : "false", dRolls.load(), dNormalRolls.load(),
        dHits.load(), dPatchConfirmed.load() ? "true" : "false", dPatchFound.load());
    return buf;
}

int run(bool) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    const std::vector<luagc::Item> speedItems{
        {"progressefficiency", false, kSpeed, false, false},
    };
    const std::vector<luagc::Item> perfectItems{
        {"perfect", true, 0.0, false, false},
    };

    pid_t patchPid = 0;
    uintptr_t patchBase = 0;
    uintptr_t patchGame = 0;
    bool patchSeen = false;
    bool patchConfirmed = false;
    int failedTries = 0;
    auto nextPatch = std::chrono::steady_clock::now();

    bool haveRoll = false;
    bool armed = false;
    bool hidden = false;
    std::chrono::steady_clock::time_point hiddenSince{};
    std::chrono::steady_clock::time_point rolledAt{};

    while (!api::stopping()) {
        if (!api::ready() || !config::current().fischinstantcatch.enabled || !fisch::inPlace()) {
            haveRoll = false;
            armed = false;
            hidden = false;
            dShown.store(0);
            dArmed.store(0);
            dHits.store(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        const pid_t pid = memory::machPid();
        const uintptr_t base = memory::base();
        const uintptr_t game = gov::game(base);
        auto now = std::chrono::steady_clock::now();
        if (pid != patchPid || base != patchBase || game != patchGame) {
            patchPid = pid;
            patchBase = base;
            patchGame = game;
            patchSeen = false;
            patchConfirmed = false;
            failedTries = 0;
            nextPatch = now;
            haveRoll = false;
            armed = false;
            hidden = false;
            dRolls.store(0);
            dNormalRolls.store(0);
            dHits.store(0);
            dPatchConfirmed.store(0);
            dPatchFound.store(0);
        }

        if (patchGame && !patchConfirmed && now >= nextPatch) {
            const int found = luagc::patchProto(protoPattern(), 3, kSpeed);
            dPatchFound.store(found);
            if (found > 0) {
                failedTries = 0;
                if (patchSeen) {
                    patchConfirmed = true;
                    dPatchConfirmed.store(1);
                } else {
                    // Confirm once two seconds later so constructors that load
                    // late also get patched.
                    patchSeen = true;
                    nextPatch = now + std::chrono::milliseconds(2000);
                }
            } else {
                patchSeen = false;
                ++failedTries;
                nextPatch = now + std::chrono::milliseconds(std::min(5000, 1000 * failedTries));
            }
        }

        // Roll once per shown reel: true means this catch must be normal. A new
        // reel needs a hidden bar observed for kHiddenGap first, so a slow loop
        // pass (first setgc scan) cannot roll the same reel twice.
        const bool shown = fisch::reel::barShown();
        if (shown) {
            const bool newReel = !haveRoll || (hidden && now - hiddenSince >= kHiddenGap) ||
                now - rolledAt >= kReelLifetime;
            if (newReel) {
                armed = fisch::reel::rollNormalCatch(config::current().fisch.perfectPct);
                haveRoll = true;
                rolledAt = now;
                ++dRolls;
                if (armed)
                    ++dNormalRolls;
            }
            hidden = false;
        } else if (!hidden) {
            hidden = true;
            hiddenSince = now;
        } else if (haveRoll && now - hiddenSince >= kHiddenGap) {
            haveRoll = false;
            armed = false;
        }
        dShown.store(shown ? 1 : 0);
        dArmed.store(armed ? 1 : 0);

        luagc::setgc(speedItems);
        if (shown && armed && now - rolledAt < kForcedWindow)
            dHits.store(luagc::setgc(perfectItems));
        else
            dHits.store(0);

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

} // namespace fischinstantcatch
