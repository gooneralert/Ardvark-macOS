#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Low-level GUI property offset resolver (port of dumper/archs/arm64/property.cpp
// + dumper/src/core/rtti.cpp). Implemented in propscan.cpp.
namespace fisch::propscan {

enum class Kind : uint32_t {
    Unknown = 0,
    U8,
    U32,
    U64,
    F32,
    F64,
    Addr,
};

struct Candidate {
    uint32_t offset = 0; // relative to the instance pointer
    Kind kind = Kind::Unknown;
};

// Resolve candidate offsets for property `field` on instance `inst`.
// `owner` is the Roblox class name without the "Prop" suffix, for example
// "GuiBase2D", "GuiObject", "TextLabel", "ScreenGui", "NumberValue",
// "IntValue", "StringValue", "BoolValue", "Sound". The instance's RTTI chain
// must contain `<owner>Prop` (checked with the mangled name N3RBX<len><owner>PropE).
// Cached per (pid, base, instance vtable, owner, field); safe to call from
// several threads.
bool resolve(uintptr_t inst, const char* owner, const char* field, std::vector<Candidate>& out);

void clear();

}
