#include "dm.hpp"
#import <Cocoa/Cocoa.h>
#include <algorithm>
#include <chrono>
#include <mach/mach_time.h>
#include <thread>

namespace freecam {

namespace {

using Clock = std::chrono::steady_clock;

// Steady pacer: absolute deadlines avoid drift and keep the update cadence
// even, so the camera moves smoothly instead of in bursts.
struct Pacer {
    mach_timebase_info_data_t info{};
    uint64_t next = 0;

    Pacer() {
        mach_timebase_info(&info);
        next = mach_absolute_time();
    }

    uint64_t ticks(uint64_t nanoseconds) const {
        return nanoseconds * info.denom / info.numer;
    }

    void wait(uint64_t nanoseconds) {
        next += ticks(nanoseconds);
        uint64_t now = mach_absolute_time();
        if (next < now)
            next = now;
        mach_wait_until(next);
    }
};

} // namespace

int run(bool) {
    Pacer pacer;
    auto last = Clock::now();
    bool wasOn = false;

    while (!api::stopping()) {
        @autoreleasepool {
            if (!api::ready() || !features::on(features::Name::Freecam)) {
                if (wasOn)
                    reset();
                wasOn = false;
                last = Clock::now();
                pacer.wait(25'000'000);
                continue;
            }

            if (api::current()->flying) {
                last = Clock::now();
                pacer.wait(5'000'000);
                continue;
            }

            wasOn = true;
            auto now = Clock::now();
            float seconds = std::chrono::duration<float>(now - last).count();
            last = now;

            float x = 0;
            float y = 0;
            float z = 0;

            if (input::robloxFocused()) {
                const auto& keys = config::current().fly;
                x = input::key(keys.right) - input::key(keys.left);
                y = input::key(keys.up) - input::key(keys.down);
                z = input::key(keys.forward) - input::key(keys.back);
            } else {
                seconds = 0;
            }

            if (!update(x, y, z, std::min(seconds, 0.05f)))
                reset();
            pacer.wait(4'000'000);
        }
    }

    reset();
    return 0;
}

}
