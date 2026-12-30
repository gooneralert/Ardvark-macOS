#include "dm.hpp"
#include "propscan.hpp"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Low-level GUI property offset resolver (port of dumper/archs/arm64/property.cpp
// + dumper/src/core/rtti.cpp, extended for the GUI classes).
//
// How it works:
//  - Every RBX class is registered by a static init function that points the
//    property-descriptor table at the property name string (x1) and the getter
//    (x3) / setter (x5) functions. The getter is a member of `<Class>Prop`
//    (for example RBX::GuiObjectProp). Its first load from the `this` pointer
//    gives the field offset inside `<Class>Prop`; the final instance offset is
//    that field offset plus the RTTI base offset of `<Class>Prop` in the
//    instance's class.
//  - Class init functions are found through an anchor property that is unique
//    to the class (for example GuiState for GuiObject), then the requested
//    property is looked up in the same function. Text classes and Value
//    classes share identical property lists, so those are matched by getter
//    shape and checked against the RTTI base offset.
//  - The class layout was verified offline against the installed Roblox binary
//    (0.751.0): GuiBase2dProp 0xb8 + 0x3c = 0xf4 (AbsolutePosition), 0x44 =
//    AbsoluteSize; GuiObjectProp 0x250 + 0x58/0x78/0xf5/0xc0 = Position, Size,
//    Visible, GuiState; LayerCollectorProp 0x250 + 0x10 = Enabled; TextLabelProp
//    0xa08 + 0x68 = Text; TextButtonProp 0xc90 + 0x68 = Text; TextBoxProp 0xa08
//    + 0x80 = Text; ValueBase Prop subobjects 0x98 + 8 = Value; SoundProp 0x98
//    + 0x5c = PlaybackSpeed.
//
// All binary reads go through the backend memory reader. The __TEXT image is
// cached once per (pid, base) and everything derived from it is cached per
// (vtable, owner, field) so a failed lookup never rescans the binary.

namespace fisch::propscan {

namespace {

struct Segment {
    std::string name;
    uint64_t vmaddr = 0;
    uint64_t vmsize = 0;
    uint64_t fileoff = 0;
    uint64_t filesize = 0;
    uintptr_t start = 0;
    uintptr_t end = 0;
};

struct Xref {
    uintptr_t at = 0;
    uintptr_t getter = 0;
    uintptr_t setter = 0;
    uintptr_t fnStart = 0;
    uintptr_t fnEnd = 0;
};

struct Access {
    int32_t imm = 0;
    Kind kind = Kind::Unknown;
    uint8_t width = 0;
    bool load = false;
    bool address = false;
};

struct Decoded {
    bool ok = false;
    uint32_t offset = 0;
    Kind kind = Kind::Unknown;
    int32_t propBase = -1;
    bool stringField = false;
};

struct State {
    pid_t pid = 0;
    uintptr_t base = 0;
    bool loaded = false;
    std::vector<Segment> segs;
    uintptr_t textStart = 0;
    size_t textSize = 0;
    std::vector<uint8_t> text;
    std::vector<uintptr_t> funcs;
    std::unordered_map<std::string, std::vector<Xref>> xrefs;
    std::unordered_map<std::string, std::vector<Candidate>> resolved;
    std::unordered_map<std::string, uintptr_t> anchors;
    std::unordered_map<std::string, std::vector<uintptr_t>> stringAddrs;
};

std::mutex gLock;
State g;

enum class Mode { Anchor, TextClass, BoolValue, IntValue, NumberValue, StringValue };

struct Rule {
    const char* owner;
    const char* propClass;
    const char* mangled;
    const char* anchor;
    Mode mode;
};

// Owner names are the ones prop.cpp passes in. "GuiBase2D" is spelled
// "GuiBase2d" in the Roblox binary; Sound's Prop class lives in the
// RBX::Soundscape namespace.
const Rule kRules[] = {
    {"GuiBase2D", "GuiBase2dProp", nullptr, "TotalGroupScale", Mode::Anchor},
    {"GuiBase2d", "GuiBase2dProp", nullptr, "TotalGroupScale", Mode::Anchor},
    {"GuiObject", "GuiObjectProp", nullptr, "GuiState", Mode::Anchor},
    {"LayerCollector", "LayerCollectorProp", nullptr, "TabKeyboardNavigation", Mode::Anchor},
    {"ScreenGui", "ScreenGuiProp", nullptr, "ClipToDeviceSafeArea", Mode::Anchor},
    {"TextBox", "TextBoxProp", nullptr, "PlaceholderText", Mode::Anchor},
    {"Sound", "Soundscape::SoundProp", "N3RBX10Soundscape9SoundPropE", "PlayOnRemove", Mode::Anchor},
    {"TextLabel", "TextLabelProp", nullptr, nullptr, Mode::TextClass},
    {"TextButton", "TextButtonProp", nullptr, nullptr, Mode::TextClass},
    {"BoolValue", "BoolValueProp", nullptr, nullptr, Mode::BoolValue},
    {"IntValue", "IntValueProp", nullptr, nullptr, Mode::IntValue},
    {"NumberValue", "NumberValueProp", nullptr, nullptr, Mode::NumberValue},
    {"StringValue", "StringValueProp", nullptr, nullptr, Mode::StringValue},
};

const Rule* findRule(const char* owner) {
    if (!owner)
        return nullptr;
    for (const auto& rule : kRules)
        if (std::strcmp(rule.owner, owner) == 0)
            return &rule;
    return nullptr;
}

std::string makeMangled(const std::string& cls) {
    return "N3RBX" + std::to_string(cls.size()) + cls + "E";
}

void resetState() {
    g.segs.clear();
    g.textStart = 0;
    g.textSize = 0;
    g.text.clear();
    g.text.shrink_to_fit();
    g.funcs.clear();
    g.xrefs.clear();
    g.resolved.clear();
    g.anchors.clear();
    g.stringAddrs.clear();
    g.loaded = false;
}

// ---------------------------------------------------------------------------
// Memory helpers

bool inText(uintptr_t va) {
    return va >= g.textStart && va + 4 <= g.textStart + g.textSize;
}

uint32_t insn(uintptr_t va) {
    if (!inText(va))
        return 0;
    uint32_t op = 0;
    std::memcpy(&op, g.text.data() + (va - g.textStart), sizeof(op));
    return op;
}

bool inImage(uintptr_t va) {
    for (const auto& seg : g.segs)
        if (va >= seg.start && va < seg.end)
            return true;
    return false;
}

bool rawEquals(uintptr_t va, const std::string& wanted) {
    if (!va || wanted.size() > 512 || !memory::valid(va))
        return false;
    char buf[513]{};
    if (!memory::read(va, buf, wanted.size() + 1))
        return false;
    return std::memcmp(buf, wanted.data(), wanted.size()) == 0 && buf[wanted.size()] == '\0';
}

void readRange(uintptr_t start, size_t size, uint8_t* out) {
    for (size_t done = 0; done < size;) {
        size_t n = std::min<size_t>(size - done, 0x100000);
        if (!memory::read(start + done, out + done, n)) {
            for (size_t sub = 0; sub < n; sub += 0x10000) {
                size_t m = std::min<size_t>(0x10000, n - sub);
                if (!memory::read(start + done + sub, out + done + sub, m))
                    std::memset(out + done + sub, 0, m);
            }
        }
        done += n;
    }
}

// ---------------------------------------------------------------------------
// Instruction decoding

bool adrpDecode(uint32_t op, uintptr_t pc, unsigned reg, uintptr_t& out) {
    if ((op & 0x9f00001fu) != (0x90000000u | reg))
        return false;
    int64_t imm = ((op >> 29) & 3) | (((op >> 5) & 0x7ffff) << 2);
    if (imm & (1 << 20))
        imm -= 1 << 21;
    uintptr_t page = pc & ~static_cast<uintptr_t>(0xfff);
    out = static_cast<uintptr_t>(static_cast<intptr_t>(page) + imm * 0x1000);
    return true;
}

bool addDecode(uint32_t op, unsigned reg, uintptr_t page, uintptr_t& out) {
    if ((op & 0xffc003ffu) != (0x91000000u | (reg << 5) | reg))
        return false;
    out = page + ((op >> 10) & 0xfff);
    return true;
}

int32_t imm7(uint32_t op) {
    int32_t value = (op >> 15) & 0x7f;
    if (value & 0x40)
        value -= 0x80;
    return value;
}

int32_t imm9(uint32_t op) {
    int32_t value = (op >> 12) & 0x1ff;
    if (value & 0x100)
        value -= 0x200;
    return value;
}

enum class MemOp { None, Load, Store };

// Decodes a memory load/store with an immediate offset.
bool decodeMem(uint32_t op, MemOp want, int32_t& offset, Kind& kind, uint8_t& width) {
    const uint32_t m = op & 0xffc00000u;
    if (want == MemOp::Load) {
        switch (m) {
        case 0x39400000u: offset = (op >> 10) & 0xfff; kind = Kind::U8; width = 1; return true; // ldrb
        case 0x39c00000u: offset = (op >> 10) & 0xfff; kind = Kind::U8; width = 1; return true; // ldrsb
        case 0xb9400000u: offset = ((op >> 10) & 0xfff) * 4; kind = Kind::U32; width = 4; return true;
        case 0x79400000u: offset = ((op >> 10) & 0xfff) * 2; kind = Kind::U32; width = 2; return true; // ldrh
        case 0xf9400000u: offset = ((op >> 10) & 0xfff) * 8; kind = Kind::U64; width = 8; return true;
        case 0xb9800000u: offset = ((op >> 10) & 0xfff) * 4; kind = Kind::U32; width = 4; return true; // ldrsw
        case 0xbd400000u: offset = ((op >> 10) & 0xfff) * 4; kind = Kind::F32; width = 4; return true;
        case 0xfd400000u: offset = ((op >> 10) & 0xfff) * 8; kind = Kind::F64; width = 8; return true;
        case 0x3dc00000u: offset = ((op >> 10) & 0xfff) * 16; kind = Kind::Unknown; width = 16; return true; // ldr q
        case 0x3cc00000u: offset = imm9(op); kind = Kind::Unknown; width = 16; return true; // ldur q
        case 0x2d400000u: offset = imm7(op) * 4; kind = Kind::F32; width = 8; return true; // ldp s
        case 0x6d400000u: offset = imm7(op) * 8; kind = Kind::F64; width = 16; return true; // ldp d
        case 0xad400000u: offset = imm7(op) * 16; kind = Kind::Unknown; width = 32; return true; // ldp q
        case 0xa9400000u: offset = imm7(op) * 8; kind = Kind::U64; width = 16; return true; // ldp x
        case 0x29400000u: offset = imm7(op) * 4; kind = Kind::U32; width = 8; return true; // ldp w
        default: return false;
        }
    }
    if (want == MemOp::Store) {
        switch (m) {
        case 0x39000000u: offset = (op >> 10) & 0xfff; kind = Kind::U8; width = 1; return true; // strb
        case 0xb9000000u: offset = ((op >> 10) & 0xfff) * 4; kind = Kind::U32; width = 4; return true;
        case 0x79000000u: offset = ((op >> 10) & 0xfff) * 2; kind = Kind::U32; width = 2; return true; // strh
        case 0xf9000000u: offset = ((op >> 10) & 0xfff) * 8; kind = Kind::U64; width = 8; return true;
        case 0xbd000000u: offset = ((op >> 10) & 0xfff) * 4; kind = Kind::F32; width = 4; return true;
        case 0xfd000000u: offset = ((op >> 10) & 0xfff) * 8; kind = Kind::F64; width = 8; return true;
        case 0x3d800000u: offset = ((op >> 10) & 0xfff) * 16; kind = Kind::Unknown; width = 16; return true; // str q
        default: return false;
        }
    }
    return false;
}

// Tracks which registers hold the original `this` pointer (x0) and picks the
// first field access. Handles mov chains, sub/add immediates and calls.
std::vector<Access> collectAccesses(uintptr_t fn, MemOp kind, int32_t& propBase) {
    std::vector<Access> accesses;
    propBase = -1;
    if (!fn || !inText(fn))
        return accesses;

    uint32_t aliases = 1u; // x0
    for (int step = 0; step < 96; ++step) {
        uintptr_t pc = fn + static_cast<uintptr_t>(step) * 4;
        if (!inText(pc))
            break;
        uint32_t op = insn(pc);
        if (op == 0xd65f03c0u) // ret
            break;
        if (op == 0x00000000u)
            break;

        // mov xD, xM (ORR xD, xzr, xM)
        if ((op & 0xffe0ffe0u) == 0xaa0003e0u) {
            unsigned rd = op & 31;
            unsigned rm = (op >> 16) & 31;
            if (aliases & (1u << rm))
                aliases |= (1u << rd);
            else
                aliases &= ~(1u << rd);
            continue;
        }
        // bl / blr clobber x0..x18
        if ((op & 0xfc000000u) == 0x94000000u || (op & 0xfffffc1fu) == 0xd63f0000u) {
            aliases &= ~0x7ffffu;
            continue;
        }

        unsigned rn = (op >> 5) & 31;
        unsigned rd = op & 31;
        int32_t imm = 0;
        Kind k = Kind::Unknown;
        uint8_t width = 0;

        if (aliases & (1u << rn)) {
            if (decodeMem(op, kind, imm, k, width)) {
                accesses.push_back({imm, k, width, kind == MemOp::Load, false});
                aliases &= ~(1u << rd);
                continue;
            }
            // add xD, xN, #imm
            if ((op & 0xff800000u) == 0x91000000u) {
                uint32_t addImm = (op >> 10) & 0xfff;
                if (addImm == 0) {
                    aliases |= (1u << rd);
                } else {
                    accesses.push_back({static_cast<int32_t>(addImm), Kind::Addr, 0, false, true});
                    aliases &= ~(1u << rd);
                }
                continue;
            }
            // sub xD, xN, #imm (instance pointer = Prop - imm)
            if ((op & 0xff800000u) == 0xd1000000u) {
                uint32_t subImm = (op >> 10) & 0xfff;
                if (propBase < 0)
                    propBase = static_cast<int32_t>(subImm);
                aliases &= ~(1u << rd);
                continue;
            }
        }

        // Loads from other bases overwrite their destination register.
        if (decodeMem(op, MemOp::Load, imm, k, width))
            aliases &= ~(1u << rd);
    }
    return accesses;
}

// std::string fields: the getter/string access reads the libc++ short/long
// size byte at offset+0x17 and the data at offset (or offset+8). We detect
// a byte access at sb followed by an access/address at sb-0x17.
bool findStringField(const std::vector<Access>& accesses, uint32_t& out) {
    for (const auto& byte : accesses) {
        if (byte.load && byte.width != 1)
            continue;
        if (byte.imm < 0x17)
            continue;
        int32_t base = byte.imm - 0x17;
        for (const auto& other : accesses) {
            if (&other == &byte)
                continue;
            if (other.imm != base)
                continue;
            if (other.address)
                return out = static_cast<uint32_t>(base), true;
            if (other.load && other.width >= 8 && other.width <= 32)
                return out = static_cast<uint32_t>(base), true;
        }
    }
    return false;
}

Decoded decodeGetter(uintptr_t getter) {
    Decoded out;
    if (!getter || !inText(getter))
        return out;
    int32_t propBase = -1;
    auto accesses = collectAccesses(getter, MemOp::Load, propBase);
    out.propBase = propBase;

    uint32_t stringOffset = 0;
    if (findStringField(accesses, stringOffset)) {
        out.ok = true;
        out.offset = stringOffset;
        out.kind = Kind::Addr;
        out.stringField = true;
        return out;
    }
    for (const auto& access : accesses) {
        if (!access.load || access.width == 0 || access.width > 16)
            continue;
        if (access.imm < 0)
            continue;
        out.ok = true;
        out.offset = static_cast<uint32_t>(access.imm);
        out.kind = access.kind;
        return out;
    }
    return out;
}

Decoded decodeSetter(uintptr_t setter) {
    Decoded out;
    if (!setter || !inText(setter))
        return out;
    int32_t propBase = -1;
    auto accesses = collectAccesses(setter, MemOp::Store, propBase);
    out.propBase = propBase;
    for (const auto& access : accesses) {
        if (access.load || access.address || access.width == 0 || access.width > 16)
            continue;
        if (access.imm < 0)
            continue;
        out.ok = true;
        out.offset = static_cast<uint32_t>(access.imm);
        out.kind = access.kind;
        return out;
    }
    return out;
}

// Dumper fallback for a missing RTTI base: `sub xN, x0?, #imm` in the setter.
uint32_t adjustment(uintptr_t setter) {
    if (!setter || !inText(setter))
        return 0;
    for (uintptr_t at = setter; at < setter + 0xa0; at += 4) {
        uint32_t op = insn(at);
        if ((op & 0xffc003e0u) == 0xd1000000u)
            return (op >> 10) & 0xfff;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// RTTI

bool baseOffset(uintptr_t info, const std::string& wanted, int depth, intptr_t& out) {
    if (depth > 10 || !inImage(info))
        return false;
    uintptr_t self = memory::read<uintptr_t>(info + 8);
    if (rawEquals(self, wanted)) {
        out = 0;
        return true;
    }

    uintptr_t single = memory::read<uintptr_t>(info + 0x10);
    if (inImage(single)) {
        intptr_t value = 0;
        if (!baseOffset(single, wanted, depth + 1, value))
            return false;
        out = value;
        return true;
    }

    uint32_t count = memory::read<uint32_t>(info + 0x14);
    if (count > 64)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        uintptr_t parent = memory::read<uintptr_t>(info + 0x18 + i * 0x10);
        intptr_t flags = memory::read<intptr_t>(info + 0x20 + i * 0x10);
        if (flags & 1)
            continue;
        intptr_t value = 0;
        if (baseOffset(parent, wanted, depth + 1, value)) {
            out = (flags >> 8) + value;
            return true;
        }
    }
    return false;
}

bool rttiOffset(uintptr_t inst, const std::string& wanted, intptr_t& out) {
    uintptr_t table = memory::read<uintptr_t>(inst);
    if (!table || table < 16 || !inImage(table))
        return false;
    intptr_t delta = memory::read<intptr_t>(table - 16);
    if (delta > 0 || delta < -0x10000)
        return false;
    uintptr_t top = inst + delta;
    uintptr_t info = memory::read<uintptr_t>(table - 8);
    if (!inImage(info))
        return false;
    intptr_t value = 0;
    if (!baseOffset(info, wanted, 0, value))
        return false;
    out = value + static_cast<intptr_t>(top) - static_cast<intptr_t>(inst);
    return true;
}

// ---------------------------------------------------------------------------
// Image loading

bool loadImage() {
    uintptr_t base = memory::base();
    pid_t pid = memory::machPid();
    if (!base || pid <= 0)
        return false;
    if (g.loaded && g.pid == pid && g.base == base)
        return true;
    resetState();
    g.pid = pid;
    g.base = base;

    uint32_t magic = memory::read<uint32_t>(base);
    if (magic != 0xfeedfacfu)
        return false;
    uint32_t ncmds = memory::read<uint32_t>(base + 16);
    uint32_t sizeofcmds = memory::read<uint32_t>(base + 20);
    if (ncmds == 0 || ncmds > 512 || sizeofcmds < 8 || sizeofcmds > 0x100000)
        return false;

    std::vector<uint8_t> cmds(sizeofcmds);
    if (!memory::read(base + 32, cmds.data(), cmds.size()))
        return false;

    struct RawSeg {
        std::string name;
        uint64_t vmaddr, vmsize, fileoff, filesize;
    };
    std::vector<RawSeg> raw;
    uint32_t fnDataOff = 0, fnDataSize = 0;
    bool hasFn = false;
    for (uint32_t i = 0, at = 0; i < ncmds && at + 8 <= cmds.size(); ++i) {
        uint32_t cmd = 0, cmdsize = 0;
        std::memcpy(&cmd, cmds.data() + at, 4);
        std::memcpy(&cmdsize, cmds.data() + at + 4, 4);
        if (cmdsize < 8 || at + cmdsize > cmds.size())
            break;
        if (cmd == 0x19u && cmdsize >= 72) { // LC_SEGMENT_64
            RawSeg seg;
            char name[17]{};
            std::memcpy(name, cmds.data() + at + 8, 16);
            seg.name = name;
            std::memcpy(&seg.vmaddr, cmds.data() + at + 24, 8);
            std::memcpy(&seg.vmsize, cmds.data() + at + 32, 8);
            std::memcpy(&seg.fileoff, cmds.data() + at + 40, 8);
            std::memcpy(&seg.filesize, cmds.data() + at + 48, 8);
            raw.push_back(seg);
        } else if (cmd == 0x26u && cmdsize >= 16) { // LC_FUNCTION_STARTS
            std::memcpy(&fnDataOff, cmds.data() + at + 8, 4);
            std::memcpy(&fnDataSize, cmds.data() + at + 12, 4);
            hasFn = true;
        }
        at += cmdsize;
    }

    const RawSeg* textSeg = nullptr;
    const RawSeg* linkedit = nullptr;
    for (const auto& seg : raw) {
        if (seg.name == "__TEXT")
            textSeg = &seg;
        if (seg.name == "__LINKEDIT")
            linkedit = &seg;
    }
    if (!textSeg) {
        for (const auto& seg : raw) {
            if (seg.fileoff == 0 && seg.filesize > 0) {
                textSeg = &seg;
                break;
            }
        }
    }
    if (!textSeg || textSeg->filesize == 0)
        return false;

    // Runtime address of a segment = base + (seg.vmaddr - __TEXT.vmaddr).
    auto runtimeStart = [&](const RawSeg& seg) -> uintptr_t {
        return base + static_cast<uintptr_t>(seg.vmaddr - textSeg->vmaddr);
    };

    g.segs.reserve(raw.size());
    for (const auto& seg : raw) {
        Segment out;
        out.name = seg.name;
        out.vmaddr = seg.vmaddr;
        out.vmsize = seg.vmsize;
        out.fileoff = seg.fileoff;
        out.filesize = seg.filesize;
        out.start = runtimeStart(seg);
        out.end = out.start + static_cast<uintptr_t>(seg.vmsize);
        g.segs.push_back(out);
    }

    g.textStart = runtimeStart(*textSeg);
    g.textSize = static_cast<size_t>(textSeg->filesize);
    g.text.resize(g.textSize);
    readRange(g.textStart, g.textSize, g.text.data());

    if (hasFn && fnDataSize > 0 && fnDataSize < 0x1000000 && linkedit) {
        std::vector<uint8_t> bytes(fnDataSize);
        uintptr_t fnStart = runtimeStart(*linkedit) + static_cast<uintptr_t>(fnDataOff - linkedit->fileoff);
        if (memory::read(fnStart, bytes.data(), bytes.size())) {
            uint64_t cur = 0;
            size_t i = 0;
            while (i < bytes.size()) {
                uint64_t value = 0;
                int shift = 0;
                bool done = false;
                while (i < bytes.size() && shift < 64) {
                    uint8_t b = bytes[i++];
                    value |= static_cast<uint64_t>(b & 0x7f) << shift;
                    if (!(b & 0x80)) {
                        done = true;
                        break;
                    }
                    shift += 7;
                }
                if (!done || value == 0)
                    break;
                cur += value;
                if (cur >= g.textSize)
                    break;
                g.funcs.push_back(g.textStart + static_cast<uintptr_t>(cur));
            }
            std::sort(g.funcs.begin(), g.funcs.end());
        }
    }

    g.loaded = true;
    return true;
}

// ---------------------------------------------------------------------------
// Scans

bool funcBounds(uintptr_t va, uintptr_t& start, uintptr_t& end) {
    if (!g.funcs.empty()) {
        auto it = std::upper_bound(g.funcs.begin(), g.funcs.end(), va);
        if (it == g.funcs.begin())
            return false;
        --it;
        start = *it;
        ++it;
        end = it != g.funcs.end() ? *it : g.textStart + g.textSize;
        return true;
    }
    // Fallback: previous `ret` starts the function (init functions have no
    // early returns).
    if (!inText(va))
        return false;
    uintptr_t min = va > g.textStart + 0x4000 ? va - 0x4000 : g.textStart;
    uintptr_t pos = va & ~static_cast<uintptr_t>(3);
    for (; pos >= min + 4; pos -= 4) {
        if (insn(pos - 4) == 0xd65f03c0u)
            break;
    }
    start = pos;
    while (start < va) {
        uint32_t op = insn(start);
        if (op == 0u || op == 0xd65f03c0u)
            start += 4;
        else
            break;
    }
    uintptr_t limit = va + 0x4000 <= g.textStart + g.textSize ? va + 0x4000 : g.textStart + g.textSize;
    end = limit;
    for (uintptr_t at = va; at + 4 <= limit; at += 4) {
        if (insn(at) == 0xd65f03c0u) {
            end = at + 4;
            break;
        }
    }
    return start < end;
}

uintptr_t findRegAddr(uintptr_t at, unsigned reg) {
    for (uintptr_t i = at; i < at + 0x40; i += 4) {
        uintptr_t page = 0;
        if (!adrpDecode(insn(i), i, reg, page))
            continue;
        for (uintptr_t next = i + 4; next <= i + 16; next += 4) {
            uintptr_t out = 0;
            if (addDecode(insn(next), reg, page, out))
                return out;
        }
    }
    return 0;
}

const std::vector<uintptr_t>& stringAddresses(const std::string& text) {
    auto it = g.stringAddrs.find(text);
    if (it != g.stringAddrs.end())
        return it->second;

    std::vector<uintptr_t> exact;
    std::vector<uintptr_t> loose;
    if (!text.empty() && text.size() < 0x100 && !g.text.empty()) {
        const uint8_t* bytes = g.text.data();
        const size_t n = g.text.size();
        const size_t len = text.size();
        size_t at = 0;
        while (at + len < n) {
            const void* hit = std::memchr(bytes + at, text[0], n - at - len);
            if (!hit)
                break;
            size_t pos = static_cast<const uint8_t*>(hit) - bytes;
            if (std::memcmp(bytes + pos, text.data(), len) == 0 && bytes[pos + len] == '\0') {
                if (pos == 0 || bytes[pos - 1] == '\0')
                    exact.push_back(g.textStart + pos);
                else
                    loose.push_back(g.textStart + pos);
            }
            at = pos + 1;
        }
    }
    auto& out = g.stringAddrs[text];
    out = exact.empty() ? std::move(loose) : std::move(exact);
    std::sort(out.begin(), out.end());
    return out;
}

const std::vector<Xref>& xrefsFor(const std::string& name) {
    auto it = g.xrefs.find(name);
    if (it != g.xrefs.end())
        return it->second;

    std::vector<Xref> out;
    const auto& addrs = stringAddresses(name);
    if (!addrs.empty() && g.text.size() >= 20) {
        const uint8_t* bytes = g.text.data();
        const size_t n = g.text.size();
        for (size_t idx = 0; idx + 20 <= n; idx += 4) {
            uint32_t op = 0;
            std::memcpy(&op, bytes + idx, 4);
            if ((op & 0x9f00001fu) != 0x90000001u)
                continue;
            uintptr_t va = g.textStart + idx;
            uintptr_t page = 0;
            if (!adrpDecode(op, va, 1, page))
                continue;
            bool match = false;
            for (size_t next = idx + 4; next <= idx + 16; next += 4) {
                uint32_t addOp = 0;
                std::memcpy(&addOp, bytes + next, 4);
                uintptr_t value = 0;
                if (!addDecode(addOp, 1, page, value))
                    continue;
                if (std::binary_search(addrs.begin(), addrs.end(), value)) {
                    match = true;
                    break;
                }
            }
            if (!match)
                continue;

            Xref x;
            x.at = va;
            x.getter = findRegAddr(va, 3);
            x.setter = findRegAddr(va, 5);
            if (!funcBounds(va, x.fnStart, x.fnEnd))
                x.fnStart = x.fnEnd = 0;
            out.push_back(x);
        }
    }
    return g.xrefs.emplace(name, std::move(out)).first->second;
}

uintptr_t functionPoint(const Xref& x) {
    if (x.getter)
        return x.getter;
    return x.setter;
}

uintptr_t anchorFunction(const std::string& anchor) {
    auto it = g.anchors.find(anchor);
    if (it != g.anchors.end())
        return it->second;
    uintptr_t fn = 0;
    for (const auto& x : xrefsFor(anchor)) {
        if (functionPoint(x) && x.fnStart) {
            fn = x.fnStart;
            break;
        }
    }
    g.anchors.emplace(anchor, fn);
    return fn;
}

// True when the code in [fnStart, fnEnd) loads the address of the string
// `text` with any ADRP/ADD register pair (event names use x2, not x1).
bool codeReferences(uintptr_t fnStart, uintptr_t fnEnd, const std::string& text) {
    const auto& addrs = stringAddresses(text);
    if (addrs.empty())
        return false;
    const uintptr_t limit = std::min(fnEnd, g.textStart + g.textSize);
    for (uintptr_t va = fnStart; va + 20 <= limit; va += 4) {
        uint32_t op = insn(va);
        if ((op & 0x9f000000u) != 0x90000000u)
            continue;
        unsigned reg = op & 31;
        uintptr_t page = 0;
        if (!adrpDecode(op, va, reg, page))
            continue;
        for (uintptr_t next = va + 4; next <= va + 16; next += 4) {
            uintptr_t target = 0;
            if (addDecode(insn(next), reg, page, target) &&
                std::binary_search(addrs.begin(), addrs.end(), target))
                return true;
        }
    }
    return false;
}

void addCandidate(std::vector<Candidate>& out, uint32_t offset, Kind kind) {
    if (offset == 0 || offset >= 0x10000)
        return;
    for (const auto& known : out)
        if (known.offset == offset)
            return;
    out.push_back({offset, kind});
}

// Turns a decoded field access into an instance-relative offset.
bool finalize(const Decoded& decoded, uintptr_t setter, intptr_t rttiBase, uint32_t& out) {
    if (!decoded.ok)
        return false;
    intptr_t total = -1;
    if (rttiBase >= 0 && static_cast<intptr_t>(decoded.offset) + rttiBase < 0x10000)
        total = static_cast<intptr_t>(decoded.offset) + rttiBase;
    else if (setter)
        total = static_cast<intptr_t>(decoded.offset) + adjustment(setter);
    if (total <= 0 || total >= 0x10000)
        return false;
    out = static_cast<uint32_t>(total);
    return true;
}

std::vector<Candidate> resolveWithRule(const Rule& rule, uintptr_t inst, const std::string& field, intptr_t rttiBase) {
    std::vector<Candidate> out;
    (void)inst;

    if (rule.mode == Mode::Anchor) {
        uintptr_t fn = rule.anchor ? anchorFunction(rule.anchor) : 0;
        if (!fn)
            return out;
        for (const auto& x : xrefsFor(field)) {
            if (x.fnStart == 0 || x.fnStart != fn)
                continue;
            Decoded decoded;
            if (x.getter)
                decoded = decodeGetter(x.getter);
            if (!decoded.ok && x.setter)
                decoded = decodeSetter(x.setter);
            uint32_t offset = 0;
            if (finalize(decoded, x.setter, rttiBase, offset))
                addCandidate(out, offset, decoded.kind);
        }
        return out;
    }

    if (rule.mode == Mode::TextClass) {
        // TextLabel and TextButton register the same property names; the Text
        // getter computes the instance pointer with `sub xD, this, #PropOffset`.
        // Match that offset against the RTTI base of this class. TextBox has
        // its own init function (anchor PlaceholderText), so skip it.
        uintptr_t textboxFn = anchorFunction("PlaceholderText");
        for (const auto& x : xrefsFor("Text")) {
            if (!x.getter || x.fnStart == 0)
                continue;
            if (textboxFn && x.fnStart == textboxFn)
                continue;
            Decoded decoded = decodeGetter(x.getter);
            if (!decoded.ok || !decoded.stringField)
                continue;
            if (decoded.propBase < 0 || static_cast<intptr_t>(decoded.propBase) != rttiBase)
                continue;
            uint32_t offset = 0;
            if (finalize(decoded, x.setter, rttiBase, offset))
                addCandidate(out, offset, Kind::Addr);
        }
        return out;
    }

    // Value classes: all register just "Value" (plus the Changed event). Pick
    // the function whose Value getter has the shape of this value type.
    for (const auto& x : xrefsFor("Value")) {
        if (!x.getter || !x.fnStart)
            continue;
        if (!codeReferences(x.fnStart, x.fnEnd, "Changed"))
            continue;
        uintptr_t pc = x.getter;
        uint32_t op0 = insn(pc);
        uint32_t op1 = insn(pc + 4);
        bool simple = op1 == 0xd65f03c0u;
        unsigned rn = (op0 >> 5) & 31;
        unsigned rt = op0 & 31;

        if (rule.mode == Mode::BoolValue) {
            if (!simple || rn != 0 || rt != 0 || (op0 & 0xffc00000u) != 0x39400000u)
                continue;
            uint32_t offset = 0;
            if (finalize({true, (op0 >> 10) & 0xfff, Kind::U8, -1, false}, x.setter, rttiBase, offset))
                addCandidate(out, offset, Kind::U8);
            continue;
        }
        if (rule.mode == Mode::IntValue) {
            if (!simple || rn != 0 || rt != 0 || (op0 & 0xffc00000u) != 0xb9400000u)
                continue;
            uint32_t offset = 0;
            if (finalize({true, ((op0 >> 10) & 0xfff) * 4, Kind::U32, -1, false}, x.setter, rttiBase, offset))
                addCandidate(out, offset, Kind::U32);
            continue;
        }
        if (rule.mode == Mode::NumberValue) {
            if (!simple || rn != 0 || rt != 0 || (op0 & 0xffc00000u) != 0xfd400000u)
                continue;
            uint32_t offset = 0;
            if (finalize({true, ((op0 >> 10) & 0xfff) * 8, Kind::F64, -1, false}, x.setter, rttiBase, offset))
                addCandidate(out, offset, Kind::F64);
            continue;
        }
        if (rule.mode == Mode::StringValue) {
            Decoded decoded = decodeGetter(x.getter);
            if (!decoded.ok || !decoded.stringField)
                continue;
            uint32_t offset = 0;
            if (finalize(decoded, x.setter, rttiBase, offset))
                addCandidate(out, offset, Kind::Addr);
        }
    }
    return out;
}

} // namespace

bool resolve(uintptr_t inst, const char* owner, const char* field, std::vector<Candidate>& out) {
    out.clear();
    if (!inst || !owner || !field || !*field)
        return false;

    std::lock_guard<std::mutex> lock(gLock);
    if (!loadImage())
        return false;

    const Rule* rule = findRule(owner);
    if (!rule)
        return false;

    uintptr_t vtable = memory::read<uintptr_t>(inst);
    if (!vtable || !inImage(vtable))
        return false;

    std::string key = std::to_string(vtable);
    key += '|';
    key += rule->owner;
    key += '|';
    key += field;
    auto cached = g.resolved.find(key);
    if (cached != g.resolved.end()) {
        out = cached->second;
        return !out.empty();
    }

    std::vector<Candidate> result;
    intptr_t rttiBase = 0;
    std::string wanted = rule->mangled ? std::string(rule->mangled) : makeMangled(rule->propClass);
    if (rttiOffset(inst, wanted, rttiBase) && rttiBase >= 0 && rttiBase < 0x10000)
        result = resolveWithRule(*rule, inst, field, rttiBase);

    std::sort(result.begin(), result.end(), [](const Candidate& a, const Candidate& b) {
        return a.offset < b.offset;
    });
    g.resolved.emplace(key, result);
    out = result;
    return !out.empty();
}

void clear() {
    std::lock_guard<std::mutex> lock(gLock);
    resetState();
    g.pid = 0;
    g.base = 0;
}

}
