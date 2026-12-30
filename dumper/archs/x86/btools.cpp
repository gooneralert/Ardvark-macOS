#include "dm.hpp"
#include <iostream>

namespace x86 {

// The Btools scan is implemented for ARM64 Mach-O images. The x86
// counterpart is not implemented in the Mac dumper, so emit the field names
// with zero values. The backend skips Btools on x86; keeping the names in the
// x86 header lets the shared offsets.hpp keep its OFFSET entries.
void btools() {
    std::cout << "[btools] x86 btools scan not supported\n";

    const char* const fields[] = {
        "Btools::MouseCommandWorkspace",
        "Btools::ToolAllocationSize",
        "Btools::WorkspaceCurrentCommand",
        "Btools::WorkspaceCurrentRefCount",
        "Btools::WorkspaceStickyCommand",
        "Btools::WorkspaceStickyRefCount",
        "Btools::HammerVTable",
        "Btools::GrabVTable",
        "Btools::CloneVTable",
    };
    for (const char* field : fields)
        dump::add(field, 0);
}

} // namespace x86
