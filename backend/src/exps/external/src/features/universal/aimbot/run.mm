#include "dm.hpp"
#import <Cocoa/Cocoa.h>
#include <chrono>
#include <thread>

namespace aimbot {

static inline void spinPause() {
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

int run(bool) {
    uptr target = 0;
    std::string closest;
    auto next = std::chrono::steady_clock::now();

    while (!api::stopping()) {
        @autoreleasepool {
            bool menu = false;
            if (!api::ready() || !features::on(features::Name::Aimbot)) {
                activationReset();
                input::aimReset();
                silentReset();
                target = 0;
                input::wait(input::sequence(), 25);
                next = std::chrono::steady_clock::now();
                continue;
            }

            if (!localplayer::menuIsOpened(menu) || menu) {
                activationReset();
                input::aimReset();
                silentPause();
                target = 0;
                input::wait(input::sequence(), 10);
                next = std::chrono::steady_clock::now();
                continue;
            }

            bool silent = aimbot::silent();
            if (closest != config::current().aimbot.closestTo) {
                closest = config::current().aimbot.closestTo;
                target = 0;
            }
            bool focusedNow = input::focused();
            activationUpdate(focusedNow, input::button(config::current().aimbot.trigger));
            bool held = triggerActive();
            if (held && (!focusedNow || config::current().aimbot.mode != "Mouse"))
                input::traceLoop(focusedNow, held, config::current().aimbot.mode == "Mouse");

            if (!silent)
                silentReset();

            // if the trigger keybind is being held down, then we will keep aiming at the target's selected bodypart until the trigger is released
            if (focusedNow && held) {
                bool mouse = config::current().aimbot.mode == "Mouse";
                if (silent)
                    silentMode(memory::base(), target);
                else if (mouse)
                    mouseMode(memory::base(), target);
                else
                    cameraMode(memory::base(), target);

                // Mouse and camera aim run at a steady 240 Hz so small steps
                // reach Roblox between display frames. Silent aim keeps its
                // faster memory-write loop.
                if (silent) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    next = std::chrono::steady_clock::now();
                } else {
                    // macOS delays short sleep calls to ~100 ms for this
                    // background process. Spin to the next 4 ms deadline
                    // instead, while the aim key is held, so the aim stays
                    // smooth at 240 Hz.
                    auto now = std::chrono::steady_clock::now();
                    next += std::chrono::milliseconds(4);
                    if (next <= now)
                        next = now + std::chrono::milliseconds(4);
                    while (std::chrono::steady_clock::now() < next)
                        spinPause();
                }
            } else {
                if (!focusedNow)
                    input::aimReset();
                silentReset();
                target = 0;
                input::wait(input::sequence(), 5);
                next = std::chrono::steady_clock::now();
            }
        }
    }

    for (int i = 0; i < 1000 && !silentReset(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

    return 0;
}

}
