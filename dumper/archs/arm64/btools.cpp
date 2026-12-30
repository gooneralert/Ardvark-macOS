#include "dm.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Static port of roblox-dumper 3.5 stages/btools.cpp for the ARM64 macOS
// client. Every offset is derived from RTTI data and code shapes in the
// image, so no tool object has to be equipped (the Windows dumper's dynamic
// fallback is not used at all):
//   - tool vtables come from Itanium RTTI (typeinfo -> vtable[-1] -> refs)
//   - the constructor is the vtable-referencing function with an allocating
//     caller (mov w0, #size; bl alloc; ...; bl ctor)
//   - MouseCommandWorkspace is the x1 store in MouseCommand's base ctor
//   - ToolAllocationSize is the largest allocation among Hammer/Grab/Clone
//   - the workspace command slots come from the ChangeMouseCommand log refs
//
// The scan reads the whole __TEXT segment and the data segments once into
// local snapshots, and builds an ADRP/ADD reference index once, so the remote
// process is read a few large chunks instead of re-reading the image for
// every string/reference/data-pointer lookup.

namespace arm64 {
namespace {

using uptr = uintptr_t;

constexpr uptr kNone = ~uptr(0);

// ---- instruction helpers --------------------------------------------------

bool isBL(uint32_t w) {
    return (w & 0xfc000000u) == 0x94000000u;
}

bool blTarget(uptr pc, uint32_t w, uptr& target) {
    if (!isBL(w))
        return false;
    int64_t imm = int64_t(w & 0x03ffffffu);
    if (imm & (1 << 25))
        imm -= 1 << 26;
    target = pc + uptr(imm * 4);
    return true;
}

bool isCallOrReturn(uint32_t w) {
    if (isBL(w))
        return true;
    if ((w & 0xfffffc1fu) == 0xd63f0000u) // BLR
        return true;
    if ((w & 0xfffffc1fu) == 0xd65f0000u) // RET
        return true;
    if ((w & 0xfc000000u) == 0x14000000u) // B
        return true;
    return false;
}

// MOV Xd, Xm (alias of ORR Xd, XZR, Xm)
bool movAlias(uint32_t w, uint32_t& rd, uint32_t& rm) {
    if ((w & 0xffe0ffe0u) != 0xaa0003e0u)
        return false;
    rd = w & 31u;
    rm = (w >> 16) & 31u;
    return true;
}

// ADD (immediate), 64-bit
bool addImm(uint32_t w, uint32_t& rd, uint32_t& rn, int64_t& imm, bool& shifted) {
    if ((w & 0xff800000u) != 0x91000000u)
        return false;
    rd = w & 31u;
    rn = (w >> 5) & 31u;
    shifted = ((w >> 22) & 1u) != 0;
    imm = int64_t((w >> 10) & 0xfffu) << (shifted ? 12 : 0);
    return true;
}

// LDR Xt, [Xn, #imm] (unsigned offset); ldrGpr also accepts the 32-bit form.
bool ldrX(uint32_t w, uint32_t& rt, uint32_t& rn, int64_t& disp) {
    if ((w & 0xffc00000u) != 0xf9400000u)
        return false;
    rt = w & 31u;
    rn = (w >> 5) & 31u;
    disp = int64_t((w >> 10) & 0xfffu) * 8;
    return true;
}

bool ldrGpr(uint32_t w, uint32_t& rt) {
    auto op = w & 0xffc00000u;
    if (op != 0xf9400000u && op != 0xb9400000u)
        return false;
    rt = w & 31u;
    return true;
}

bool ldpGpr(uint32_t w, uint32_t& rt, uint32_t& rt2) {
    auto op = w & 0xffc00000u;
    if (op != 0xa9400000u && op != 0x29400000u)
        return false;
    rt = w & 31u;
    rt2 = (w >> 10) & 31u;
    return true;
}

// STR Xt, [Xn, #imm]
bool strX(uint32_t w, uint32_t& rt, uint32_t& rn, int64_t& disp) {
    if ((w & 0xffc00000u) != 0xf9000000u)
        return false;
    rt = w & 31u;
    rn = (w >> 5) & 31u;
    disp = int64_t((w >> 10) & 0xfffu) * 8;
    return true;
}

// STP Xt, Xt2, [Xn, #imm]
bool stpX(uint32_t w, uint32_t& rt, uint32_t& rt2, uint32_t& rn, int64_t& disp) {
    if ((w & 0xffc00000u) != 0xa9000000u)
        return false;
    rt = w & 31u;
    rn = (w >> 5) & 31u;
    rt2 = (w >> 10) & 31u;
    int64_t imm7 = int64_t((w >> 15) & 0x7fu);
    if (imm7 & 0x40)
        imm7 -= 0x80;
    disp = imm7 * 8;
    return true;
}

// MOVZ Wd/Xd, #imm16, lsl #0
bool movz(uint32_t w, uint32_t& rd, uint32_t& imm) {
    if ((w & 0x7f800000u) != 0x52800000u)
        return false;
    if (((w >> 21) & 3u) != 0)
        return false;
    rd = w & 31u;
    imm = (w >> 5) & 0xffffu;
    return true;
}

bool isMovImm(uint32_t w) {
    return (w & 0x1f800000u) == 0x12800000u; // MOVZ / MOVN / MOVK
}

bool isAdrp(uint32_t w) {
    return (w & 0x9f000000u) == 0x90000000u;
}

// CBZ Xt/Wt, label (not CBNZ)
bool cbz(uint32_t w, uint32_t& rt, int64_t& off) {
    if ((w & 0x7f000000u) != 0x34000000u)
        return false;
    rt = w & 31u;
    int64_t imm19 = int64_t((w >> 5) & 0x7ffffu);
    if (imm19 & (1 << 18))
        imm19 -= 1 << 19;
    off = imm19 * 4;
    return true;
}

// ---- cached image ---------------------------------------------------------

struct TextImage {
    uptr base = 0;
    uptr start = 0; // RVA of __text
    uptr end = 0;   // RVA of __text end
    uptr segBase = 0; // absolute start of the __TEXT snapshot
    std::vector<uint8_t> bytes; // full __TEXT segment
    std::vector<uptr> funcs;    // sorted function start RVAs

    bool ready() const { return !bytes.empty() && !funcs.empty(); }

    bool has(uptr rva) const {
        return rva >= start && rva < end && ((rva - start) & 3u) == 0;
    }

    uint32_t at(uptr rva) const {
        if (!has(rva))
            return 0;
        uptr abs = base + rva;
        if (abs < segBase)
            return 0;
        uptr off = abs - segBase;
        if (off + 4 > bytes.size())
            return 0;
        uint32_t w = 0;
        std::memcpy(&w, bytes.data() + off, 4);
        return w;
    }

    uptr funcOf(uptr rva) const {
        auto it = std::upper_bound(funcs.begin(), funcs.end(), rva);
        if (it == funcs.begin())
            return kNone;
        --it;
        return *it;
    }

    uptr funcEnd(uptr fn) const {
        auto it = std::upper_bound(funcs.begin(), funcs.end(), fn);
        return it == funcs.end() ? end : *it;
    }
};

TextImage loadText() {
    TextImage img;
    img.base = memory::base();
    img.start = macho.textStart;
    img.end = macho.textEnd;
    if (!img.base || !img.end || img.end <= img.start)
        return img;

    const memory::Segment* text = nullptr;
    for (const auto& seg : memory::segments) {
        if (seg.name == "__TEXT" && seg.size) {
            text = &seg;
            break;
        }
    }
    if (!text)
        return img;

    img.segBase = text->start;
    img.bytes.assign(text->size, 0);
    const size_t chunk = 8u << 20;
    for (size_t off = 0; off < text->size; off += chunk) {
        size_t n = std::min(chunk, text->size - off);
        memory::read(text->start + off, img.bytes.data() + off, n);
    }

    uptr codeStart = img.base + img.start;
    uptr codeEnd = img.base + img.end;
    if (codeStart < img.segBase || codeEnd > img.segBase + img.bytes.size())
        return TextImage{};

    if (macho.funcStarts && macho.funcStartsSize) {
        std::vector<uint8_t> raw(macho.funcStartsSize);
        if (memory::read(img.base + macho.funcStarts, raw.data(), raw.size())) {
            size_t at = 0;
            uptr cur = 0;
            while (at < raw.size()) {
                uint64_t delta = 0;
                unsigned shift = 0;
                while (at < raw.size()) {
                    uint8_t b = raw[at++];
                    delta |= uint64_t(b & 0x7fu) << shift;
                    if (!(b & 0x80u))
                        break;
                    shift += 7;
                    if (shift > 63)
                        break;
                }
                if (!delta)
                    break;
                cur += uptr(delta);
                if (cur >= img.start && cur < img.end)
                    img.funcs.push_back(cur);
            }
        }
    }
    std::sort(img.funcs.begin(), img.funcs.end());
    img.funcs.erase(std::unique(img.funcs.begin(), img.funcs.end()), img.funcs.end());
    return img;
}

bool isDataSegment(const memory::Segment& seg) {
    return seg.name.rfind("__DATA", 0) == 0 || seg.name.rfind("__AUTH", 0) == 0;
}

struct DataBlock {
    uptr start = 0;
    std::vector<uint8_t> bytes;
};

struct DataImage {
    std::vector<DataBlock> blocks;
    std::unordered_map<uptr, std::vector<uptr>> cache;
};

DataImage loadData() {
    DataImage data;
    const size_t chunk = 4u << 20;
    for (const auto& seg : memory::segments) {
        if (!isDataSegment(seg) || !seg.size)
            continue;
        DataBlock block;
        block.start = seg.start;
        block.bytes.assign(seg.size, 0);
        for (size_t off = 0; off < seg.size; off += chunk) {
            size_t n = std::min(chunk, seg.size - off);
            memory::read(seg.start + off, block.bytes.data() + off, n);
        }
        data.blocks.push_back(std::move(block));
    }
    return data;
}

std::vector<uptr> dataPointers(DataImage& data, uptr value) {
    auto cached = data.cache.find(value);
    if (cached != data.cache.end())
        return cached->second;

    std::vector<uptr> out;
    if (value) {
        for (const auto& block : data.blocks) {
            size_t n = block.bytes.size() & ~size_t(7);
            const uint8_t* bytes = block.bytes.data();
            for (size_t i = 0; i < n; i += 8) {
                uptr q = 0;
                std::memcpy(&q, bytes + i, sizeof(q));
                if (q == value)
                    out.push_back(block.start + i);
            }
        }
    }
    data.cache.emplace(value, out);
    return out;
}

// ---- __TEXT string search over the cached snapshot -------------------------

std::vector<uptr> strings(const TextImage& img, const std::string& wanted) {
    std::vector<uptr> found;
    auto size = wanted.size() + 1;
    if (size > 0x100 || img.bytes.empty())
        return found;

    const size_t bytes = img.bytes.size();
    if (size > bytes)
        return found;
    const char* base = reinterpret_cast<const char*>(img.bytes.data());
    const char first = wanted.empty() ? '\0' : wanted[0];
    const size_t last = bytes - size; // highest valid match offset

    size_t at = 0;
    while (at <= last) {
        const char* hit = static_cast<const char*>(memchr(base + at, first, last - at + 1));
        if (!hit)
            break;
        size_t pos = size_t(hit - base);
        if ((wanted.empty() || std::memcmp(hit, wanted.data(), wanted.size()) == 0) &&
            img.bytes[pos + wanted.size()] == 0)
            found.push_back(img.segBase + pos);
        at = pos + 1;
    }
    return found;
}

// Fallback when the log prefix changes: find every C-string that contains
// `needle` and return its start address.
std::vector<uptr> stringsContaining(const TextImage& img, const std::string& needle) {
    std::vector<uptr> starts;
    if (needle.empty() || needle.size() > 0x100 || img.bytes.empty())
        return starts;

    const size_t size = needle.size();
    const size_t bytes = img.bytes.size();
    if (size > bytes)
        return starts;

    const char* base = reinterpret_cast<const char*>(img.bytes.data());
    const char first = needle[0];
    const size_t last = bytes - size;

    size_t at = 0;
    while (at <= last) {
        const char* hit = static_cast<const char*>(memchr(base + at, first, last - at + 1));
        if (!hit)
            break;
        size_t pos = size_t(hit - base);
        at = pos + 1;
        if (std::memcmp(hit, needle.data(), size) != 0)
            continue;

        size_t back = 0;
        while (back < 0x200 && back < pos) {
            char prev = base[pos - back - 1];
            if (prev == '\0' || prev < 0x20 || prev > 0x7e)
                break;
            ++back;
        }
        uptr start = img.segBase + pos - back;
        if (std::find(starts.begin(), starts.end(), start) == starts.end())
            starts.push_back(start);
    }
    return starts;
}

// ---- ADRP/ADD reference index over the cached __TEXT snapshot --------------

struct RefEntry {
    uptr target;
    uptr pc;
    uint8_t adrpReg;
    uint8_t addReg;
    uint8_t steps;
};

std::vector<RefEntry> buildRefs(const TextImage& img) {
    std::vector<RefEntry> out;
    const size_t count = img.bytes.size() / 4;
    if (count < 2)
        return out;

    const uint8_t* bytes = img.bytes.data();
    for (size_t i = 0; i + 1 < count; ++i) {
        uint32_t op = 0;
        std::memcpy(&op, bytes + i * 4, 4);
        if ((op & 0x9f000000u) != 0x90000000u)
            continue;

        uint32_t source = op & 31u;
        int64_t pages = int64_t((op >> 29) & 3u) | (int64_t((op >> 5) & 0x7ffffu) << 2);
        if (pages & (1 << 20))
            pages -= 1 << 21;

        uptr pc = img.segBase + uptr(i) * 4;
        uptr page = (pc & ~uptr(0xfff)) + uptr(pages) * 0x1000;
        size_t maxj = std::min<size_t>(count, i + 5);
        for (size_t j = i + 1; j < maxj; ++j) {
            uint32_t add = 0;
            std::memcpy(&add, bytes + j * 4, 4);
            if ((add & 0xffc003e0u) != (0x91000000u | (source << 5)))
                continue;
            out.push_back({page + ((add >> 10) & 0xfffu), pc, uint8_t(source), uint8_t(add & 31u), uint8_t(j - i)});
        }
    }

    std::sort(out.begin(), out.end(), [](const RefEntry& a, const RefEntry& b) {
        if (a.target != b.target)
            return a.target < b.target;
        if (a.pc != b.pc)
            return a.pc < b.pc;
        return a.steps < b.steps;
    });
    return out;
}

std::vector<uptr> textReferences(const std::vector<RefEntry>& refs, uptr target, unsigned reg, unsigned steps, bool same) {
    std::vector<uptr> found;
    steps = std::min(steps, 4u);

    auto it = std::lower_bound(refs.begin(), refs.end(), target, [](const RefEntry& e, uptr value) {
        return e.target < value;
    });
    for (; it != refs.end() && it->target == target; ++it) {
        if (it->steps > steps)
            continue;
        if (reg < 32 && it->adrpReg != reg)
            continue;
        if (same && it->addReg != it->adrpReg)
            continue;
        found.push_back(it->pc);
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

// ---- RTTI: typeinfo -> vtable ---------------------------------------------

std::vector<uptr> findTypeinfos(const TextImage& img, DataImage& data, const std::string& mangled) {
    std::vector<uptr> out;
    for (auto name : strings(img, mangled)) {
        for (auto slot : dataPointers(data, name)) {
            if (slot < 8)
                continue;
            uptr ti = slot - 8;
            if (memory::read<uptr>(ti + 8) != name)
                continue;
            if (std::find(out.begin(), out.end(), ti) == out.end())
                out.push_back(ti);
        }
    }
    return out;
}

// vtable[-1] holds the typeinfo pointer (the slot found by dataPointers) and
// the address point is slot + 8. Validate the offset-to-top and that the first
// entries are real code pointers.
std::optional<uptr> findVtable(const TextImage& img, DataImage& data, uptr ti) {
    uptr best = 0;
    size_t bestCount = 0;
    const uptr codeLo = img.base + img.start;
    const uptr codeHi = img.base + img.end;
    for (auto slot : dataPointers(data, ti)) {
        if (slot < 8)
            continue;
        if (memory::read<uptr>(slot - 8) != 0)
            continue;
        uptr ap = slot + 8;
        size_t count = 0;
        for (size_t k = 0; k < 256; ++k) {
            uptr entry = memory::read<uptr>(ap + k * 8);
            if (entry < codeLo || entry >= codeHi || (entry & 3))
                break;
            ++count;
        }
        if (count < 4)
            continue;
        if (count > bestCount) {
            bestCount = count;
            best = ap;
        }
    }
    if (!best)
        return std::nullopt;
    return best;
}

std::optional<uptr> findClassVtable(const TextImage& img, DataImage& data, const std::string& mangled) {
    for (auto ti : findTypeinfos(img, data, mangled)) {
        if (auto vt = findVtable(img, data, ti))
            return vt;
    }
    return std::nullopt;
}

std::vector<uptr> vtableRefFuncs(const TextImage& img, const std::vector<RefEntry>& refs, uptr vtable) {
    std::vector<uptr> fns;
    for (auto pc : textReferences(refs, vtable, 32, 4, false)) {
        uptr fn = img.funcOf(pc - img.base);
        if (fn == kNone)
            continue;
        if (std::find(fns.begin(), fns.end(), fn) == fns.end())
            fns.push_back(fn);
    }
    return fns;
}

// ---- string anchors -------------------------------------------------------

std::vector<uptr> anchorStrings(const TextImage& img, const std::string& exact, const std::string& needle) {
    auto found = strings(img, exact);
    if (!found.empty())
        return found;
    return stringsContaining(img, needle);
}

std::vector<uptr> anchorRefs(const TextImage& img, const std::vector<RefEntry>& refs,
                             const std::string& exact, const std::string& needle) {
    std::vector<uptr> out;
    for (auto str : anchorStrings(img, exact, needle))
        for (auto pc : textReferences(refs, str, 32, 4, false))
            out.push_back(pc);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---- tool constructor and allocation size ---------------------------------

// All direct BL call sites for any of `targets`, found in one __text pass.
std::vector<std::pair<uptr, uptr>> callSitesFor(const TextImage& img, const std::vector<uptr>& targets) {
    std::vector<std::pair<uptr, uptr>> out;
    if (targets.empty())
        return out;

    uptr start = img.base + img.start;
    size_t count = size_t(img.end - img.start) / 4;
    const uint8_t* bytes = img.bytes.data();
    uptr baseOff = start - img.segBase;
    for (size_t i = 0; i < count; ++i) {
        uint32_t w = 0;
        std::memcpy(&w, bytes + baseOff + i * 4, 4);
        if (!isBL(w))
            continue;
        uptr pc = start + uptr(i) * 4;
        uptr target = 0;
        if (!blTarget(pc, w, target))
            continue;
        if (std::find(targets.begin(), targets.end(), target) == targets.end())
            continue;
        out.push_back({target, pc});
    }
    return out;
}

// The factory does `mov w0, #size; bl allocator; ...; bl ctor`. Look back
// from every direct caller of the constructor for that size immediate.
std::optional<uptr> allocationSize(const TextImage& img,
                                   const std::vector<std::pair<uptr, uptr>>& sites,
                                   uptr ctorVM) {
    std::optional<uptr> best;
    for (const auto& [target, pc] : sites) {
        if (target != ctorVM)
            continue;
        uptr rva = pc - img.base;
        uptr caller = img.funcOf(rva);
        if (caller == kNone)
            continue;
        uptr idx = (rva - caller) >> 2;
        size_t limit = std::min<size_t>(idx, 32);
        unsigned calls = 0;
        for (size_t back = 1; back <= limit; ++back) {
            uint32_t w = img.at(rva - back * 4);
            if (isBL(w)) {
                ++calls;
                continue;
            }
            uint32_t rd = 0, imm = 0;
            if (movz(w, rd, imm) && rd == 0) {
                if (calls && imm >= 0x40 && imm <= 0x1000 && (imm % 8) == 0) {
                    if (!best || imm > *best)
                        best = uptr(imm);
                }
                break;
            }
        }
    }
    return best;
}

struct ToolInfo {
    uptr ctor = 0; // RVA
    uptr alloc = 0;
    uptr vtable = 0; // absolute address point
};

std::optional<ToolInfo> findTool(const TextImage& img, DataImage& data, const std::vector<RefEntry>& refs,
                                 const std::string& name, const std::string& mangled) {
    auto vtable = findClassVtable(img, data, mangled);
    if (!vtable)
        return std::nullopt;

    struct Candidate {
        uptr fn;
        uptr alloc;
    };
    std::vector<Candidate> qualified;
    auto fns = vtableRefFuncs(img, refs, *vtable);
    std::vector<uptr> targets;
    for (auto fn : fns)
        targets.push_back(img.base + fn);
    auto sites = callSitesFor(img, targets);
    for (auto fn : fns) {
        if (auto alloc = allocationSize(img, sites, img.base + fn))
            qualified.push_back({fn, *alloc});
    }

    if (qualified.size() != 1) {
        // Fallback anchor: the "<Tool> created: %p" log call sits in the ctor.
        std::string exact = std::string("[FLog::MouseCommandLifetime] ") + name + " created: %p";
        std::vector<uptr> logFns;
        for (auto str : strings(img, exact)) {
            for (auto pc : textReferences(refs, str, 32, 4, false)) {
                uptr fn = img.funcOf(pc - img.base);
                if (fn != kNone && std::find(logFns.begin(), logFns.end(), fn) == logFns.end())
                    logFns.push_back(fn);
            }
        }
        if (logFns.size() == 1) {
            uptr ctorVM = img.base + logFns.front();
            auto logSites = callSitesFor(img, {ctorVM});
            if (auto alloc = allocationSize(img, logSites, ctorVM)) {
                qualified.clear();
                qualified.push_back({logFns.front(), *alloc});
            }
        }
    }

    if (qualified.size() != 1)
        return std::nullopt;
    return ToolInfo{qualified[0].fn, qualified[0].alloc, *vtable};
}

// ---- MouseCommandWorkspace ------------------------------------------------

// Track the incoming x0 (this) and x1 (workspace) through simple moves and
// find a store of workspace into [this + disp].
std::optional<uptr> findWorkspaceStore(const TextImage& img, uptr fn) {
    if (fn == kNone)
        return std::nullopt;
    constexpr uint8_t kUnknown = 0, kThis = 1, kWorkspace = 2;
    uint8_t org[32] = {};
    org[0] = kThis;
    org[1] = kWorkspace;

    uptr end = std::min<uptr>(img.funcEnd(fn), fn + 0x1000);
    std::set<uptr> found;
    for (uptr rva = fn; rva + 4 <= end; rva += 4) {
        uint32_t w = img.at(rva);

        if (isBL(w) || (w & 0xfffffc1fu) == 0xd63f0000u) { // BL / BLR
            for (int r = 0; r <= 18; ++r)
                org[r] = kUnknown;
            continue;
        }

        uint32_t rd = 0, rm = 0;
        if (movAlias(w, rd, rm)) {
            org[rd] = org[rm];
            continue;
        }

        uint32_t ad = 0, an = 0, rt = 0, rn = 0, rt2 = 0;
        int64_t imm = 0, disp = 0;
        bool shifted = false;
        if (addImm(w, ad, an, imm, shifted)) {
            org[ad] = (!shifted && imm == 0) ? org[an] : kUnknown;
            continue;
        }
        if ((w & 0x7f800000u) == 0x11000000u || (w & 0x7f800000u) == 0x51000000u ||
            (w & 0x1f000000u) == 0x0a000000u) { // 32-bit ADD, SUB, logical ops
            org[w & 31u] = kUnknown;
            continue;
        }

        if (strX(w, rt, rn, disp)) {
            if (org[rn] == kThis && org[rt] == kWorkspace)
                found.insert(uptr(disp));
            continue;
        }

        if (stpX(w, rt, rt2, rn, disp)) {
            if (org[rn] == kThis) {
                if (org[rt] == kWorkspace)
                    found.insert(uptr(disp));
                if (org[rt2] == kWorkspace)
                    found.insert(uptr(disp + 8));
            }
            continue;
        }

        if (ldrGpr(w, rt)) {
            org[rt] = kUnknown;
            continue;
        }

        if (ldpGpr(w, rt, rt2)) {
            org[rt] = kUnknown;
            org[rt2] = kUnknown;
            continue;
        }

        if (isMovImm(w) || isAdrp(w)) {
            org[w & 31u] = kUnknown;
            continue;
        }
    }

    std::vector<uptr> values;
    for (auto d : found) {
        if (d >= 0x10 && d <= 0x400 && (d % 8) == 0)
            values.push_back(d);
    }
    if (values.size() != 1)
        return std::nullopt;
    return values[0];
}

std::optional<uptr> mouseCommandWorkspace(const TextImage& img, DataImage& data,
                                          const std::vector<RefEntry>& refs,
                                          const std::vector<ToolInfo>& tools) {
    std::set<uptr> found;
    for (const auto& tool : tools) {
        if (auto direct = findWorkspaceStore(img, tool.ctor))
            found.insert(*direct);

        // The tool ctor calls the base MouseCommand ctor first; that function
        // stores the workspace argument.
        uptr end = std::min<uptr>(img.funcEnd(tool.ctor), tool.ctor + 0x400);
        for (uptr rva = tool.ctor; rva + 4 <= end; rva += 4) {
            uptr target = 0;
            if (!blTarget(img.base + rva, img.at(rva), target))
                continue;
            uptr trva = target - img.base;
            if (trva < img.start || trva >= img.end)
                continue;
            if (auto off = findWorkspaceStore(img, trva))
                found.insert(*off);
            break;
        }
    }

    // Cross-check with the base MouseCommand vtable.
    if (auto vtable = findClassVtable(img, data, "N3RBX12MouseCommandE")) {
        for (auto fn : vtableRefFuncs(img, refs, *vtable)) {
            if (auto off = findWorkspaceStore(img, fn))
                found.insert(*off);
        }
    }

    if (found.size() != 1)
        return std::nullopt;
    return *found.begin();
}

// ---- workspace command slots ----------------------------------------------

uint32_t thisRegOf(const TextImage& img, uptr fn) {
    uptr end = std::min<uptr>(img.funcEnd(fn), fn + 0x200);
    for (uptr rva = fn; rva + 4 <= end; rva += 4) {
        uint32_t w = img.at(rva);
        if (isCallOrReturn(w))
            break;
        uint32_t rd = 0, rm = 0;
        if (movAlias(w, rd, rm) && rm == 0 && rd < 31)
            return rd;
    }
    return 0;
}

// Workspace::Process loads the current command then branches with CBZ to the
// block that logs "got nullptr currentCommand".
std::optional<uptr> processCurrentAt(const TextImage& img, uptr refPC) {
    uptr refRva = refPC - img.base;
    uptr fn = img.funcOf(refRva);
    if (fn == kNone)
        return std::nullopt;
    uptr fnEnd = img.funcEnd(fn);
    uptr scanEnd = std::min<uptr>(fnEnd, fn + 0x2000);
    uint32_t treg = thisRegOf(img, fn);
    std::set<uptr> found;

    for (uptr rva = fn; rva + 12 <= scanEnd; rva += 4) {
        uint32_t rt = 0, rn = 0;
        int64_t disp = 0;
        if (!ldrX(img.at(rva), rt, rn, disp))
            continue;
        if (rn != treg || disp < 0x100 || disp > 0x4000 || (disp % 8) != 0)
            continue;

        for (uptr next = rva + 4; next <= rva + 8; next += 4) {
            uint32_t crt = 0;
            int64_t off = 0;
            if (!cbz(img.at(next), crt, off) || crt != rt || off <= 0)
                continue;
            uptr targetRva = next + uptr(off);
            if (targetRva < fn || targetRva >= fnEnd)
                continue;
            if (refRva >= targetRva && refRva < targetRva + 0x200)
                found.insert(uptr(disp));
        }
    }

    if (found.size() != 1)
        return std::nullopt;
    return *found.begin();
}

// ChangeMouseCommand builds `this + offset` (ADD) right before each log call.
std::optional<uptr> backWalkAddAt(const TextImage& img, uptr refPC) {
    uptr refRva = refPC - img.base;
    uptr fn = img.funcOf(refRva);
    if (fn == kNone)
        return std::nullopt;
    uint32_t treg = thisRegOf(img, fn);
    uptr low = std::max<uptr>(fn, refRva > 0x100 ? refRva - 0x100 : 0);

    for (uptr rva = refRva; rva > low;) {
        rva -= 4;
        uint32_t rd = 0, rn = 0;
        int64_t imm = 0;
        bool shifted = false;
        if (!addImm(img.at(rva), rd, rn, imm, shifted))
            continue;
        if (shifted || rn != treg || rd == 31)
            continue;
        if (imm < 0x100 || imm > 0x4000 || (imm % 8) != 0)
            continue;
        return uptr(imm);
    }
    return std::nullopt;
}

struct WorkspaceCommands {
    uptr current = 0;
    uptr currentRef = 0;
    uptr sticky = 0;
    uptr stickyRef = 0;
};

std::optional<WorkspaceCommands> findCommands(const TextImage& img, const std::vector<RefEntry>& refs) {
    std::set<uptr> current;
    std::set<uptr> sticky;

    for (auto pc : anchorRefs(img, refs,
                              "[FLog::ChangeMouseCommand] Workspace process got nullptr "
                              "currentCommand",
                              "Workspace process got nullptr currentCommand")) {
        if (auto v = processCurrentAt(img, pc))
            current.insert(*v);
    }
    for (auto pc : anchorRefs(img, refs, "[FLog::ChangeMouseCommand] Changing mouse command from {} to {}",
                              "Changing mouse command")) {
        if (auto v = backWalkAddAt(img, pc))
            current.insert(*v);
    }
    for (auto pc : anchorRefs(img, refs, "[FLog::ChangeMouseCommand] Changing sticky command from {} to {}",
                              "Changing sticky command")) {
        if (auto v = backWalkAddAt(img, pc))
            sticky.insert(*v);
    }
    for (auto pc : anchorRefs(img, refs, "[FLog::ChangeMouseCommand] New mouse command was nullptr, have "
                                         "sticky command {}, generated new mouse command {}",
                              "New mouse command was nullptr")) {
        if (auto v = backWalkAddAt(img, pc))
            sticky.insert(*v);
    }

    if (current.size() != 1 || sticky.size() != 1)
        return std::nullopt;
    uptr cur = *current.begin();
    uptr stk = *sticky.begin();
    if (cur < 0x100 || cur > 0x4000 || (cur % 8) != 0 || stk != cur + 0x10)
        return std::nullopt;
    return WorkspaceCommands{cur, cur + 8, stk, stk + 8};
}

} // namespace

void btools() {
    std::cout << "[btools] scanning static btools offsets\n";

    auto img = loadText();
    if (!img.ready()) {
        std::cout << "[btools] __text image or function starts not available\n";
        return;
    }

    DataImage data = loadData();
    std::vector<RefEntry> refs = buildRefs(img);

    const std::pair<const char*, const char*> wanted[] = {
        {"HammerTool", "N3RBX10HammerToolE"},
        {"GrabTool", "N3RBX8GrabToolE"},
        {"CloneTool", "N3RBX9CloneToolE"},
    };

    std::vector<ToolInfo> tools;
    for (const auto& entry : wanted) {
        auto tool = findTool(img, data, refs, entry.first, entry.second);
        if (!tool) {
            std::cout << "[btools] failed to find " << entry.first
                      << " vtable/constructor/allocation\n";
            return;
        }
        tools.push_back(*tool);
    }

    auto workspace = mouseCommandWorkspace(img, data, refs, tools);
    if (!workspace) {
        std::cout << "[btools] failed to find MouseCommandWorkspace\n";
        return;
    }

    uptr allocSize = 0;
    for (const auto& tool : tools)
        allocSize = std::max(allocSize, tool.alloc);
    if (!allocSize || allocSize <= *workspace || allocSize > 0x1000) {
        std::cout << "[btools] failed to find a valid ToolAllocationSize\n";
        return;
    }

    auto commands = findCommands(img, refs);
    if (!commands) {
        std::cout << "[btools] failed to find workspace command offsets\n";
        return;
    }

    uptr hammerVTable = tools[0].vtable - img.base;
    uptr grabVTable = tools[1].vtable - img.base;
    uptr cloneVTable = tools[2].vtable - img.base;

    dump::add("Btools::MouseCommandWorkspace", *workspace);
    dump::add("Btools::ToolAllocationSize", allocSize);
    dump::add("Btools::WorkspaceCurrentCommand", commands->current);
    dump::add("Btools::WorkspaceCurrentRefCount", commands->currentRef);
    dump::add("Btools::WorkspaceStickyCommand", commands->sticky);
    dump::add("Btools::WorkspaceStickyRefCount", commands->stickyRef);
    dump::add("Btools::HammerVTable", hammerVTable);
    dump::add("Btools::GrabVTable", grabVTable);
    dump::add("Btools::CloneVTable", cloneVTable);

    std::cout << "[btools] MouseCommandWorkspace=0x" << std::hex << *workspace
              << " ToolAllocationSize=0x" << allocSize << " WorkspaceCurrentCommand=0x"
              << commands->current << " WorkspaceCurrentRefCount=0x" << commands->currentRef
              << " WorkspaceStickyCommand=0x" << commands->sticky
              << " WorkspaceStickyRefCount=0x" << commands->stickyRef
              << " HammerVTable=0x" << hammerVTable << " GrabVTable=0x" << grabVTable
              << " CloneVTable=0x" << cloneVTable << std::dec << "\n";
}

} // namespace arm64
