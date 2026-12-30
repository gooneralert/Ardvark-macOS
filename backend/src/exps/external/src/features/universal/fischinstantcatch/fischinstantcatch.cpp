#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <chrono>
#include <pthread.h>
#include <pthread/qos.h>
#include <thread>

// Fisch Instant catch. Two layers:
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
namespace fischinstantcatch {

namespace {

constexpr double kSpeed = 5000.0;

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

int run(bool) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    const std::vector<luagc::Item> items{
        {"progressefficiency", false, kSpeed, false},
    };

    pid_t patchPid = 0;
    uintptr_t patchBase = 0;
    uintptr_t patchGame = 0;
    bool patchSeen = false;
    bool patchConfirmed = false;
    int failedTries = 0;
    auto nextPatch = std::chrono::steady_clock::now();

    while (!api::stopping()) {
        if (!api::ready() || !config::current().fischinstantcatch.enabled || !fisch::inPlace()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        const pid_t pid = memory::machPid();
        const uintptr_t base = memory::base();
        const uintptr_t game = gov::game(base);
        const auto now = std::chrono::steady_clock::now();
        if (pid != patchPid || base != patchBase || game != patchGame) {
            patchPid = pid;
            patchBase = base;
            patchGame = game;
            patchSeen = false;
            patchConfirmed = false;
            failedTries = 0;
            nextPatch = now;
        }

        if (patchGame && !patchConfirmed && now >= nextPatch) {
            const int found = luagc::patchProto(protoPattern(), 3, kSpeed);
            if (found > 0) {
                failedTries = 0;
                if (patchSeen) {
                    patchConfirmed = true;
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

        luagc::setgc(items);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

} // namespace fischinstantcatch
