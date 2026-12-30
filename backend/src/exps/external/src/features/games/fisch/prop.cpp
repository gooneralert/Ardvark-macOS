#include "dm.hpp"
#include "fisch.hpp"
#include "propscan.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Runtime GUI property reads for the Fisch macro. The low-level offset
// resolution (binary scan + RTTI base offset, ported from the dumper) lives in
// propscan.cpp; this file maps Roblox classes and value layouts onto it.
//
// Layout notes:
//  - std::string values (Text, StringValue.Value) use the same layout as
//    memory::readString: short strings keep the size in byte 0x17 and the
//    characters inline from byte 0; long strings store the pointer at +0 and
//    the length at +8, with bit 0x80 set in byte 0x17.
//  - UDim2 is read as four 32-bit cells. Roblox stores UDim { float scale; int
//    offset; }, so X.Scale is cell 0 and Y.Scale is cell 2, with the int offset
//    bits sitting in cells 1 and 3. If cells 2/3 do not look like floats and
//    cell 1 does, the packed { xScale, yScale, xOffset, yOffset } order is used
//    instead.
namespace fisch::prop {

namespace {

using propscan::Candidate;
using propscan::Kind;

struct Entry {
    pid_t pid = 0;
    uintptr_t base = 0;
    std::vector<Candidate> candidates; // empty = negative result
};

std::mutex cacheLock;
std::unordered_map<std::string, Entry> cache;
pid_t cachePid = 0;
uintptr_t cacheBase = 0;

int kindOrder(Kind kind, std::initializer_list<Kind> prefs) {
    int index = 0;
    for (Kind want : prefs) {
        if (want == kind)
            return index;
        ++index;
    }
    return 1000;
}

// Ordered candidate offsets for (instance class, field). Empty when the field
// cannot be resolved. Results (including failures) are cached per process,
// image base, class and field so a failure never rescans the binary.
std::vector<Candidate> candidatesFor(uintptr_t inst, const std::vector<const char*>& owners,
    const char* field, std::initializer_list<Kind> prefs) {
    if (!inst || !memory::valid(inst) || !field)
        return {};

    std::string cls = instance::className(inst);
    std::string key = cls;
    key += '|';
    key += field;

    const pid_t pid = memory::machPid();
    const uintptr_t base = memory::base();

    std::lock_guard lock(cacheLock);
    if (pid != cachePid || base != cacheBase) {
        cache.clear();
        cachePid = pid;
        cacheBase = base;
    }

    auto it = cache.find(key);
    if (it != cache.end())
        return it->second.candidates;

    std::vector<Candidate> all;
    for (const char* owner : owners) {
        if (!owner)
            continue;
        std::vector<Candidate> out;
        if (!propscan::resolve(inst, owner, field, out) || out.empty())
            continue;
        for (const auto& cand : out) {
            bool duplicate = false;
            for (const auto& known : all) {
                if (known.offset == cand.offset) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate)
                all.push_back(cand);
        }
        if (!all.empty())
            break;
    }

    std::stable_sort(all.begin(), all.end(), [&](const Candidate& left, const Candidate& right) {
        int a = kindOrder(left.kind, prefs);
        int b = kindOrder(right.kind, prefs);
        if (a != b)
            return a < b;
        return left.kind != Kind::Unknown && right.kind == Kind::Unknown;
    });

    Entry entry;
    entry.pid = pid;
    entry.base = base;
    entry.candidates = std::move(all);
    auto inserted = cache.emplace(std::move(key), std::move(entry));
    return inserted.first->second.candidates;
}

bool finitePair(float a, float b, float limit) {
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a) <= limit && std::fabs(b) <= limit;
}

bool plausibleText(const std::string& text) {
    if (text.size() > 4096)
        return false;
    for (unsigned char c : text) {
        if (c == '\n' || c == '\r' || c == '\t')
            continue;
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return true;
}

// Reads a libc++ std::string stored at addr (same layout as memory::readString
// on arm64). Handles empty strings and returns false when the bytes do not
// look like a string.
bool readStdString(uintptr_t addr, std::string& out, size_t limit = 4096) {
    if (!addr || !memory::valid(addr))
        return false;

    uint8_t raw[24]{};
    if (!memory::read(addr, raw, sizeof(raw)))
        return false;

    const uint8_t flag = raw[0x17];
    if (flag & 0x80) {
        uintptr_t data = 0;
        int64_t len = 0;
        std::memcpy(&data, raw, sizeof(data));
        std::memcpy(&len, raw + 8, sizeof(len));
        if (len < 0 || static_cast<uint64_t>(len) > limit)
            return false;
        if (len == 0) {
            out.clear();
            return true;
        }
        if (!memory::valid(data))
            return false;
        std::string text(static_cast<size_t>(len), '\0');
        if (!memory::read(data, text.data(), static_cast<size_t>(len)))
            return false;
        if (!plausibleText(text))
            return false;
        out = std::move(text);
        return true;
    }

    if (flag > 22)
        return false;
    std::string text(reinterpret_cast<const char*>(raw), flag);
    if (!plausibleText(text))
        return false;
    out = std::move(text);
    return true;
}

bool readCString(uintptr_t addr, std::string& out, size_t limit = 4096) {
    if (!addr || !memory::valid(addr))
        return false;
    std::string text;
    text.reserve(32);
    for (size_t i = 0; i < limit; ++i) {
        char c = 0;
        if (!memory::read(addr + i, &c, 1))
            return false;
        if (c == '\0') {
            if (!plausibleText(text))
                return false;
            out = std::move(text);
            return true;
        }
        text.push_back(c);
    }
    return false;
}

// Reads a string property stored at inst + offset. Accepts an inline
// std::string, a pointer to a std::string object, or a plain char pointer.
bool readTextAt(uintptr_t addr, std::string& out) {
    if (!addr || !memory::valid(addr))
        return false;

    if (readStdString(addr, out))
        return true;

    const uintptr_t ptr = memory::read<uintptr_t>(addr);
    if (ptr && ptr != addr && memory::valid(ptr)) {
        if (readStdString(ptr, out))
            return true;
        if (readCString(ptr, out))
            return true;
    }

    return readCString(addr, out);
}

bool readBoolValue(uintptr_t inst, const Candidate& cand, bool& out) {
    switch (cand.kind) {
    case Kind::U8: {
        uint8_t v = 0;
        if (!memory::read(inst + cand.offset, &v, sizeof(v)))
            return false;
        out = v != 0;
        return true;
    }
    case Kind::U32: {
        uint32_t v = 0;
        if (!memory::read(inst + cand.offset, &v, sizeof(v)))
            return false;
        out = v != 0;
        return true;
    }
    case Kind::U64: {
        uint64_t v = 0;
        if (!memory::read(inst + cand.offset, &v, sizeof(v)))
            return false;
        out = v != 0;
        return true;
    }
    default:
        break;
    }
    return false;
}

bool readVec2Value(uintptr_t inst, const Candidate& cand, visual::Vec2& out) {
    float v[2]{};
    if (!memory::read(inst + cand.offset, v, sizeof(v)))
        return false;
    if (!finitePair(v[0], v[1], 100000.0f))
        return false;
    out.x = v[0];
    out.y = v[1];
    return true;
}

bool readUDim2Scale(uintptr_t address, float& x, float& y) {
    uint32_t raw[4]{};
    if (!memory::read(address, raw, sizeof(raw)))
        return false;

    float f[4]{};
    std::memcpy(f, raw, sizeof(f));

    auto scaleLike = [](float value) {
        if (!std::isfinite(value))
            return false;
        float mag = std::fabs(value);
        if (mag > 1024.0f)
            return false;
        // Offset bits stored as an int read back as a denormal float (or NaN
        // when negative); treat those as not-a-scale.
        return mag == 0.0f || mag >= 1e-5f;
    };

    // Layout B: { xScale, yScale, xOffset(int), yOffset(int) }.
    if (!scaleLike(f[2]) && scaleLike(f[1]) && scaleLike(f[0])) {
        x = f[0];
        y = f[1];
        return true;
    }

    // Layout A (Roblox default): { xScale, xOffset(int), yScale, yOffset(int) }.
    if (scaleLike(f[0]) && scaleLike(f[2])) {
        x = f[0];
        y = f[2];
        return true;
    }
    if (!std::isfinite(f[0]) || std::fabs(f[0]) > 1e5f)
        return false;

    // Fall back to whichever pair is finite.
    if (std::isfinite(f[2]) && std::fabs(f[2]) <= 1e5f) {
        x = f[0];
        y = f[2];
        return true;
    }
    if (std::isfinite(f[1]) && std::fabs(f[1]) <= 1e5f) {
        x = f[0];
        y = f[1];
        return true;
    }
    return false;
}

} // namespace

bool pos(uintptr_t inst, visual::Vec2& out) {
    auto cands = candidatesFor(inst, {"GuiBase2D", "GuiObject"}, "AbsolutePosition",
        {Kind::F64, Kind::U64, Kind::F32, Kind::Addr});
    for (const auto& cand : cands) {
        visual::Vec2 value{};
        if (!readVec2Value(inst, cand, value))
            continue;
        out = value;
        return true;
    }
    return false;
}

bool size(uintptr_t inst, visual::Vec2& out) {
    auto cands = candidatesFor(inst, {"GuiBase2D", "GuiObject"}, "AbsoluteSize",
        {Kind::F64, Kind::U64, Kind::F32, Kind::Addr});
    for (const auto& cand : cands) {
        visual::Vec2 value{};
        if (!readVec2Value(inst, cand, value))
            continue;
        out = value;
        return true;
    }
    return false;
}

bool visible(uintptr_t inst, bool& out) {
    out = true;
    auto cands = candidatesFor(inst, {"GuiObject"}, "Visible",
        {Kind::U8, Kind::U32, Kind::U64});
    for (const auto& cand : cands) {
        bool value = true;
        if (readBoolValue(inst, cand, value)) {
            out = value;
            return true;
        }
    }
    return false;
}

bool enabled(uintptr_t inst, bool& out) {
    out = true;
    auto cands = candidatesFor(inst, {"ScreenGui", "LayerCollector"}, "Enabled",
        {Kind::U8, Kind::U32});
    for (const auto& cand : cands) {
        bool value = true;
        if (readBoolValue(inst, cand, value)) {
            out = value;
            return true;
        }
    }
    return false;
}

bool text(uintptr_t inst, std::string& out) {
    if (!inst || !memory::valid(inst))
        return false;

    const std::string cls = instance::className(inst);
    const std::vector<const char*> owners = cls == "TextBox"
        ? std::vector<const char*>{"TextBox", "TextLabel", "TextButton"}
        : cls == "TextButton"
            ? std::vector<const char*>{"TextButton", "TextLabel"}
            : std::vector<const char*>{"TextLabel", "TextButton", "TextBox"};

    auto cands = candidatesFor(inst, owners, "Text",
        {Kind::Addr, Kind::U64, Kind::F64, Kind::U32, Kind::F32});
    for (const auto& cand : cands) {
        std::string value;
        if (readTextAt(inst + cand.offset, value)) {
            out = std::move(value);
            return true;
        }
    }
    return false;
}

bool stringValue(uintptr_t inst, std::string& out) {
    auto cands = candidatesFor(inst, {"StringValue", "ValueBase"}, "Value",
        {Kind::Addr, Kind::U64, Kind::F64, Kind::U32});
    for (const auto& cand : cands) {
        std::string value;
        if (readTextAt(inst + cand.offset, value)) {
            out = std::move(value);
            return true;
        }
    }
    return false;
}

bool number(uintptr_t inst, double& out) {
    if (!inst || !memory::valid(inst))
        return false;

    const std::string cls = instance::className(inst);
    const bool isInt = cls == "IntValue";

    auto cands = isInt
        ? candidatesFor(inst, {"IntValue", "ValueBase"}, "Value", {Kind::U32, Kind::U64, Kind::U8})
        : candidatesFor(inst, {"NumberValue", "ValueBase"}, "Value", {Kind::F64, Kind::U64, Kind::F32});

    for (const auto& cand : cands) {
        if (isInt) {
            // Roblox IntValue stores a signed 64-bit integer even when the
            // getter loads only the low word of it.
            int64_t v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v))) {
                out = static_cast<double>(v);
                return true;
            }
            continue;
        }

        if (cand.kind == Kind::F32) {
            float v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v)) && std::isfinite(v)) {
                out = static_cast<double>(v);
                return true;
            }
            continue;
        }
        if (cand.kind == Kind::F64 || cand.kind == Kind::U64 || cand.kind == Kind::Addr || cand.kind == Kind::Unknown) {
            double v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v)) && std::isfinite(v)) {
                out = v;
                return true;
            }
            continue;
        }
        // U32/U8 on a NumberValue is unexpected; try a float read.
        float v = 0;
        if (memory::read(inst + cand.offset, &v, sizeof(v)) && std::isfinite(v)) {
            out = static_cast<double>(v);
            return true;
        }
    }
    return false;
}

bool boolean(uintptr_t inst, bool& out) {
    auto cands = candidatesFor(inst, {"BoolValue", "ValueBase"}, "Value",
        {Kind::U8, Kind::U32, Kind::U64});
    for (const auto& cand : cands) {
        bool value = false;
        if (readBoolValue(inst, cand, value)) {
            out = value;
            return true;
        }
    }
    return false;
}

bool scale(uintptr_t inst, float& x, float& y) {
    auto cands = candidatesFor(inst, {"GuiObject", "GuiBase2D"}, "Size",
        {Kind::F64, Kind::U64, Kind::F32, Kind::Addr, Kind::U32});
    for (const auto& cand : cands) {
        float sx = 0, sy = 0;
        if (!readUDim2Scale(inst + cand.offset, sx, sy))
            continue;
        x = sx;
        y = sy;
        return true;
    }
    return false;
}

bool positionScale(uintptr_t inst, float& x, float& y) {
    auto cands = candidatesFor(inst, {"GuiObject", "GuiBase2D"}, "Position",
        {Kind::F64, Kind::U64, Kind::F32, Kind::Addr, Kind::U32});
    for (const auto& cand : cands) {
        float sx = 0, sy = 0;
        if (!readUDim2Scale(inst + cand.offset, sx, sy))
            continue;
        x = sx;
        y = sy;
        return true;
    }
    return false;
}

bool soundSpeed(uintptr_t inst, float& out) {
    auto cands = candidatesFor(inst, {"Sound"}, "PlaybackSpeed",
        {Kind::F32, Kind::U32, Kind::F64});
    for (const auto& cand : cands) {
        if (cand.kind == Kind::F64 || cand.kind == Kind::U64) {
            double v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v)) && std::isfinite(v)) {
                out = static_cast<float>(v);
                return true;
            }
            continue;
        }
        float v = 0;
        if (memory::read(inst + cand.offset, &v, sizeof(v)) && std::isfinite(v)) {
            out = v;
            return true;
        }
    }
    return false;
}

bool guiState(uintptr_t inst, int& out) {
    auto cands = candidatesFor(inst, {"GuiObject"}, "GuiState",
        {Kind::U32, Kind::U8, Kind::U64});
    for (const auto& cand : cands) {
        if (cand.kind == Kind::U8) {
            uint8_t v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v))) {
                out = v;
                return true;
            }
            continue;
        }
        if (cand.kind == Kind::U64) {
            int64_t v = 0;
            if (memory::read(inst + cand.offset, &v, sizeof(v))) {
                out = static_cast<int>(v);
                return true;
            }
            continue;
        }
        int32_t v = 0;
        if (memory::read(inst + cand.offset, &v, sizeof(v))) {
            out = v;
            return true;
        }
    }
    return false;
}

void clear() {
    {
        std::lock_guard lock(cacheLock);
        cache.clear();
        cachePid = 0;
        cacheBase = 0;
    }
    propscan::clear();
}

} // namespace fisch::prop
