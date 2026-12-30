#include "dm.hpp"
#include <cstring>
#include <string>
#include <vector>

// Btools ported from Windows Ardvark (reference/Ardvark/src/src/features/local/Btools.cpp).
//
// The Windows version finds the tool vtables with a PE RTTI scan. On macOS the
// dumper already resolves them from the Mach-O Itanium RTTI, so the backend
// reads the dumped RVAs (memory::base() + Offsets::Btools::*VTable).
//
// Fake shared_ptr control block on macOS arm64 is libc++:
//   +0x00  vptr                    (never called while the counts stay high)
//   +0x08  __shared_owners_        (int64, atomic add/sub; virtual call only
//                                   when the count reaches -1)
//   +0x10  __shared_weak_owners_   (int64, atomic add/sub; same rule)
// Both counts start at 0x7FFFFFF0, so no reference-count drop can reach -1 and
// the null vptr is never touched.

namespace btools {

namespace {

using uptr = uintptr_t;

constexpr int64_t kToolRefCount = -1;       // refcount field the tool ctor writes at +8
constexpr size_t kControlBlockSize = 0x20;
constexpr size_t kSharedOwners = 0x8;
constexpr size_t kWeakOwners = 0x10;
constexpr int64_t kImmortalCount = 0x7FFFFFF0; // stays far from -1 on release
constexpr size_t kNameContainerSize = 0x40;
constexpr const char* kToolName = "Tool";

struct State {
    uptr workspace = 0;
    uptr tool = 0;
    uptr ctrl = 0;
    uptr name = 0;
    uptr origCurObj = 0;
    uptr origCurCtrl = 0;
    uptr origStkObj = 0;
    uptr origStkCtrl = 0;
    std::string selected;
};

thread_local State state;

uptr resolveWorkspace() {
    auto workspace = services::WorkspaceService();
    return memory::valid(workspace) ? workspace : 0;
}

uptr toolVTable(const std::string& tool) {
    if (tool == "Grab")
        return Offsets::Btools::GrabVTable;
    if (tool == "Clone")
        return Offsets::Btools::CloneVTable;
    return Offsets::Btools::HammerVTable;
}

std::string toolName(const config::Data& settings) {
    auto tool = settings.btools.tool;
    if (tool == "Grab" || tool == "Clone" || tool == "Hammer")
        return tool;
    return "Hammer";
}

uptr allocateZeroed(size_t size) {
    auto address = memory::allocate(size);
    if (!address)
        return 0;

    std::vector<uint8_t> zero(size, 0);
    if (!memory::write(address, zero.data(), zero.size()))
        return 0;
    return address;
}

uptr makeNameContainer() {
    auto container = allocateZeroed(kNameContainerSize);
    if (!container)
        return 0;

    const uptr nameOffset = Offsets::Instance::Name;
    const uptr flagOffset = Offsets::Instance::Name + Offsets::Misc::StringFlag;
    const size_t length = std::strlen(kToolName);
    if (flagOffset >= kNameContainerSize || nameOffset + length >= flagOffset)
        return 0;

    std::vector<uint8_t> bytes(kNameContainerSize, 0);
    std::memcpy(bytes.data() + nameOffset, kToolName, length);
    bytes[flagOffset] = static_cast<uint8_t>(length);
    if (!memory::write(container, bytes.data(), bytes.size()))
        return 0;

    return container;
}

uptr makeControlBlock() {
    auto block = allocateZeroed(kControlBlockSize);
    if (!block)
        return 0;

    int64_t owners = kImmortalCount;
    if (!memory::write<int64_t>(block + kSharedOwners, owners) ||
        !memory::write<int64_t>(block + kWeakOwners, owners))
        return 0;
    return block;
}

void restoreSlot(uptr workspace, uptr objectOffset, uptr ctrlOffset, uptr object, uptr ctrl,
                 uptr savedObject, uptr savedCtrl) {
    auto currentObject = memory::read<uptr>(workspace + objectOffset);
    auto currentCtrl = memory::read<uptr>(workspace + ctrlOffset);
    // Only put the original pair back if this slot still holds our fake pair.
    if (currentObject != object || currentCtrl != ctrl)
        return;
    memory::write<uptr>(workspace + objectOffset, savedObject);
    memory::write<uptr>(workspace + ctrlOffset, savedCtrl);
}

void deactivate() {
    if (state.tool && memory::valid(state.workspace)) {
        auto workspace = state.workspace;
        restoreSlot(workspace,
                    Offsets::Btools::WorkspaceCurrentCommand,
                    Offsets::Btools::WorkspaceCurrentRefCount,
                    state.tool, state.ctrl, state.origCurObj, state.origCurCtrl);
        restoreSlot(workspace,
                    Offsets::Btools::WorkspaceStickyCommand,
                    Offsets::Btools::WorkspaceStickyRefCount,
                    state.tool, state.ctrl, state.origStkObj, state.origStkCtrl);
    }
    // Deliberately do not free the fake tool, name container or control block:
    // the game still holds shared_ptr references to them (same as Windows).
    state = {};
}

bool activate(uptr workspace, uptr vtable) {
    if (!memory::valid(workspace) || !vtable)
        return false;

    const uptr toolSize = Offsets::Btools::ToolAllocationSize;
    const uptr workspaceOffset = Offsets::Btools::MouseCommandWorkspace;
    if (toolSize < 0x60 || toolSize > 0x1000 || workspaceOffset + sizeof(uptr) > toolSize)
        return false;

    auto originalCurObj = memory::read<uptr>(workspace + Offsets::Btools::WorkspaceCurrentCommand);
    auto originalCurCtrl = memory::read<uptr>(workspace + Offsets::Btools::WorkspaceCurrentRefCount);
    auto originalStkObj = memory::read<uptr>(workspace + Offsets::Btools::WorkspaceStickyCommand);
    auto originalStkCtrl = memory::read<uptr>(workspace + Offsets::Btools::WorkspaceStickyRefCount);

    auto tool = allocateZeroed(toolSize);
    if (!tool)
        return false;

    if (!memory::write<uptr>(tool, vtable) ||
        !memory::write<int64_t>(tool + 0x8, kToolRefCount) ||
        !memory::write<uptr>(tool + workspaceOffset, workspace))
        return false;

    if (Offsets::Instance::NameContainer + sizeof(uptr) > toolSize)
        return false;
    auto name = makeNameContainer();
    if (!name)
        return false;
    if (!memory::write<uptr>(tool + Offsets::Instance::NameContainer, name))
        return false;

    auto ctrl = makeControlBlock();
    if (!ctrl)
        return false;

    // shared_ptr pair per slot: [object @ Command, ctrl @ Command + 8]
    if (!memory::write<uptr>(workspace + Offsets::Btools::WorkspaceCurrentCommand, tool) ||
        !memory::write<uptr>(workspace + Offsets::Btools::WorkspaceCurrentRefCount, ctrl) ||
        !memory::write<uptr>(workspace + Offsets::Btools::WorkspaceStickyCommand, tool) ||
        !memory::write<uptr>(workspace + Offsets::Btools::WorkspaceStickyRefCount, ctrl)) {
        memory::write<uptr>(workspace + Offsets::Btools::WorkspaceCurrentCommand, originalCurObj);
        memory::write<uptr>(workspace + Offsets::Btools::WorkspaceCurrentRefCount, originalCurCtrl);
        memory::write<uptr>(workspace + Offsets::Btools::WorkspaceStickyCommand, originalStkObj);
        memory::write<uptr>(workspace + Offsets::Btools::WorkspaceStickyRefCount, originalStkCtrl);
        return false;
    }

    state.workspace = workspace;
    state.tool = tool;
    state.ctrl = ctrl;
    state.name = name;
    state.origCurObj = originalCurObj;
    state.origCurCtrl = originalCurCtrl;
    state.origStkObj = originalStkObj;
    state.origStkCtrl = originalStkCtrl;
    return true;
}

} // namespace

void run() {
    const auto& settings = config::current();
    const bool enabled = settings.btools.enabled;

    if (memory::isX86() || !Offsets::Btools::MouseCommandWorkspace || !Offsets::Btools::ToolAllocationSize) {
        if (state.tool)
            deactivate();
        return;
    }

    if (!enabled) {
        if (state.tool)
            deactivate();
        return;
    }

    const auto wanted = toolName(settings);
    const uptr vtableRva = toolVTable(wanted);
    const uptr base = memory::base();
    if (!base || !vtableRva) {
        if (state.tool)
            deactivate();
        return;
    }

    const auto workspace = resolveWorkspace();
    // A transient miss (the 1 s service cache lookup can fail once) must not
    // drop the saved originals while our fake pair is still installed.
    if (!memory::valid(workspace))
        return;
    if (state.tool && state.workspace != workspace) {
        // New game / Workspace: the old pointers are gone.
        state = {};
    }

    if (!state.tool || state.selected != wanted) {
        if (state.tool)
            deactivate();
        if (!activate(workspace, base + vtableRva))
            return;
        state.selected = wanted;
    }
}

} // namespace btools
