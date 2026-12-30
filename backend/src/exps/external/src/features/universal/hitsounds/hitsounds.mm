#include "dm.hpp"
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <thread>

// Hit sounds: plays a macOS system sound when you hit an enemy or shoot.
// Nothing is written to the game (same model as WeirdExt).

namespace hitsounds {

static constexpr double kHitWindow = 0.35; // seconds after a click in which an enemy health drop counts as your hit
static NSSound* hitPlayer = nil; // main thread only

static bool validSound(const std::string& name) {
    if (name.empty() || name.size() > 64)
        return false;

    for (unsigned char c : name) {
        if (c >= 128 || !(std::isalnum(c) || c == ' ' || c == '_' || c == '-'))
            return false;
    }
    return true;
}

// AppKit sounds are played on the main queue; the hit loop only posts here.
static void play(const std::string& sound, float volume) {
    if (!validSound(sound))
        return;

    NSString* file = [NSString stringWithFormat:@"/System/Library/Sounds/%s.aiff", sound.c_str()];
    float level = std::clamp(volume, 0.0f, 100.0f) / 100.0f;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            if (![[NSFileManager defaultManager] fileExistsAtPath:file])
                return;

            NSSound* next = [[NSSound alloc] initWithContentsOfFile:file byReference:YES];
            if (!next)
                return;

            next.volume = level;
            [hitPlayer stop];
            hitPlayer = next;
            [hitPlayer play];
        }
    });
}

int run(bool) {
    using clock = std::chrono::steady_clock;

    struct Previous {
        uintptr_t character = 0;
        float health = 0;
    };

    std::map<uintptr_t, Previous> health;
    bool clickDown = false;
    double lastClick = -1e9;

    while (!api::stopping()) {
        @autoreleasepool {
            if (!api::ready()) {
                health.clear();
                clickDown = false;
                lastClick = -1e9;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            const auto& settings = config::current();
            if (!settings.hitsounds.enabled) {
                health.clear();
                clickDown = false;
                lastClick = -1e9;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }

            double now = std::chrono::duration<double>(clock::now().time_since_epoch()).count();
            bool focused = input::focused();
            bool click = focused && input::button(0);
            if (click)
                lastClick = now;

            bool shoot = settings.hitsounds.mode == "Shoot";
            bool hit = false;

            if (shoot) {
                hit = click && !clickDown;
            } else {
                auto local = localplayer::get().player;
                std::map<uintptr_t, Previous> current;

                for (auto player : gov::players()) {
                    auto character = gov::character(player);
                    auto humanoid = gov::humanoid(character);
                    if (!memory::valid(humanoid))
                        continue;

                    float value = 0;
                    if (!memory::read(humanoid + Offsets::Humanoid::Health, &value, sizeof(value)) || !std::isfinite(value))
                        continue;

                    auto found = health.find(player);
                    bool dropped = found != health.end() && found->second.character == character &&
                        value < found->second.health - 1e-4f;
                    bool enemy = player != local && !(memory::valid(local) && checks::sameTeam(player, local));
                    if (dropped && enemy && now - lastClick < kHitWindow)
                        hit = true;

                    current[player] = {character, value};
                }

                health = std::move(current);
            }

            clickDown = click;

            if (hit)
                play(settings.hitsounds.sound, settings.hitsounds.volume);

            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    return 0;
}

}
