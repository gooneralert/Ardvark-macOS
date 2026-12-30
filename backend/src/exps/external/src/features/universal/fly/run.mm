#include "dm.hpp"
#include <chrono>
#include <thread>

namespace fly {

int run(bool) {
    bool wasOn = false;
    while (!api::stopping()) {
        if (api::current()->rescuing.load()) {
            if (wasOn || api::current()->flying.load())
                reset();
            wasOn = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        if (!api::ready() || !features::on(features::Name::Fly)) {
            if (wasOn || api::current()->flying.load())
                reset();
            wasOn = false;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        wasOn = true;
        if (!update()) {
            reset();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        // keep writing velocity continuously, like Ardvark's fly loop
        std::this_thread::yield();
    }

    reset();
    return 0;
}

}

