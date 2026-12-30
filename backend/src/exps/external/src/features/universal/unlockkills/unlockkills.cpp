#include "dm.hpp"
#include <chrono>
#include <thread>

// Phantom Forces unlock helper. The game checks two numeric table fields:
// "unlockkills" in attachment data and "unlockrank" in weapon data. Zeroing
// every table entry with these keys lets the game treat all unlocks as earned.
namespace unlockkills {

int run(bool) {
    const std::vector<luagc::Item> items{
        {"unlockkills", false, 0.0, false},
        {"unlockrank", false, 0.0, false},
    };

    while (!api::stopping()) {
        if (!api::ready() || !games::phantomforces::inPlace() || !config::current().unlockkills.enabled) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        luagc::setgc(items);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return 0;
}

} // namespace unlockkills
