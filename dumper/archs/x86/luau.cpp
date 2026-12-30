#include "dm.hpp"
#include <iostream>

namespace x86 {

// The Luau GC (setgc) resolvers are implemented for ARM64 on macOS. The
// Windows/x86 counterpart lives in the Windows dumper (resolve-luau-gc).
void luau() {
    std::cout << "[luau] x86 luau scan not supported\n";
}

} // namespace x86
