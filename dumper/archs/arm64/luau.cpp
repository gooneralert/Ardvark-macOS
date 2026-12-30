#include "dm.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Luau GC offsets (for the external's setgc) derived from ARM64 code shapes.
// This is the ARM64 counterpart of the Windows dumper's resolve-luau-gc
// resolvers: every field offset comes from an instruction pattern in Roblox's
// cached image (handles + function starts), never from a module address. The
// only fixed field value is LuauGlobal::page_next_free (+0x18), which the
// Windows resolver also emits as a constant from the page free-list helper.

namespace arm64 {
namespace {

using uptr = uintptr_t;

struct Image {
    std::vector<uint32_t> words; // __text instructions, word index = (rva - start) / 4
    uptr start = 0;
    uptr end = 0;
    uptr base = 0;
    std::vector<uptr> funcs; // function starts (RVA), sorted

    // Read-only data outside __text (rest of __TEXT and __DATA_CONST), read
    // once from the process so lookups never do small remote reads.
    struct Piece {
        uptr start = 0; // RVA
        std::vector<uint8_t> bytes;
        bool text = false;
    };
    std::vector<Piece> pieces;

    uptr wordsEnd() const { return start + (uptr)words.size() * 4; }

    const uint8_t* bytes(uptr rva, size_t size) const {
        if (!size || rva > UINTPTR_MAX - size)
            return nullptr;
        uptr we = wordsEnd();
        if (!words.empty() && rva >= start && rva < we && size <= we - rva)
            return reinterpret_cast<const uint8_t*>(words.data()) + (rva - start);
        for (const auto& piece : pieces) {
            if (rva < piece.start)
                continue;
            uptr off = rva - piece.start;
            if (off < piece.bytes.size() && size <= piece.bytes.size() - off)
                return piece.bytes.data() + off;
        }
        return nullptr;
    }

    bool byteAt(uptr rva, uint8_t& out) const {
        const uint8_t* p = bytes(rva, 1);
        if (!p)
            return false;
        out = *p;
        return true;
    }

    bool has(uptr rva) const { return rva >= start && rva < end && ((rva - start) & 3) == 0; }
    uint32_t at(uptr rva) const { return has(rva) ? words[(rva - start) >> 2] : 0; }

    uptr fnOf(uptr rva) const {
        auto it = std::upper_bound(funcs.begin(), funcs.end(), rva);
        if (it == funcs.begin())
            return 0;
        --it;
        if (rva < *it || rva - *it > 0x40000)
            return 0;
        return *it;
    }

    uptr fnSize(uptr fn) const {
        auto it = std::upper_bound(funcs.begin(), funcs.end(), fn);
        if (it == funcs.end())
            return end > fn ? end - fn : 0;
        return *it - fn;
    }
};

// ---- instruction decoders -------------------------------------------------

bool signExtend(int64_t& v, int bits) {
    int64_t m = 1LL << (bits - 1);
    v = (v ^ m) - m;
    return true;
}

// ADD (immediate), 64-bit only: add xD, xN, #imm{, lsl #12}
bool addImmX(uint32_t op, uint32_t& rd, uint32_t& rn, int64_t& imm) {
    if ((op & 0xff800000u) != 0x91000000u)
        return false;
    rd = op & 31;
    rn = (op >> 5) & 31;
    imm = (int64_t)((op >> 10) & 0xfff) << (((op >> 22) & 1) ? 12 : 0);
    return true;
}

// SUB (immediate): w or x by sf.
bool subImm(uint32_t op, bool& sf, uint32_t& rd, uint32_t& rn, int64_t& imm) {
    if ((op & 0x7f800000u) != 0x51000000u)
        return false;
    sf = (op >> 31) & 1;
    rd = op & 31;
    rn = (op >> 5) & 31;
    imm = (int64_t)((op >> 10) & 0xfff) << (((op >> 22) & 1) ? 12 : 0);
    return true;
}

// CMP (immediate, SUBS with Rd = 31).
bool cmpImm(uint32_t op, bool& sf, uint32_t& rn, int64_t& imm) {
    if ((op & 0x7f800000u) != 0x71000000u || (op & 31) != 31)
        return false;
    sf = (op >> 31) & 1;
    rn = (op >> 5) & 31;
    imm = (int64_t)((op >> 10) & 0xfff) << (((op >> 22) & 1) ? 12 : 0);
    return true;
}

// MOVZ wD, #imm16.
bool movzW(uint32_t op, uint32_t& rd, uint32_t& imm) {
    if ((op & 0x7f800000u) != 0x52800000u)
        return false;
    rd = op & 31;
    imm = (op >> 5) & 0xffff;
    return true;
}

// MOVN wD, #imm16 (used for -1).
bool movnW(uint32_t op) {
    return (op & 0x7f800000u) == 0x12800000u;
}

// LDR Xt, [Xn, #imm] (unsigned offset).
bool ldrX(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xf9400000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff) * 8;
    return true;
}

// STR Xt, [Xn, #imm].
bool strX(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xf9000000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff) * 8;
    return true;
}

// LDR Wt, [Xn, #imm].
bool ldrW(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xb9400000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff) * 4;
    return true;
}

// STR Wt, [Xn, #imm].
bool strW(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xb9000000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff) * 4;
    return true;
}

// LDRSW Xt, [Xn, #imm].
bool ldrsw(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xb9800000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff) * 4;
    return true;
}

// LDRB Wt, [Xn, #imm].
bool ldrb(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0x39400000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff);
    return true;
}

// STRB Wt, [Xn, #imm].
bool strb(uint32_t op, uint32_t& rt, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0x39000000u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 10) & 0xfff);
    return true;
}

// LDP Xt, Xt2, [Xn, #imm] (signed offset).
bool ldpX(uint32_t op, uint32_t& rt, uint32_t& rt2, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xa9400000u)
        return false;
    rt = op & 31;
    rt2 = (op >> 10) & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 15) & 0x7f);
    signExtend(d, 7);
    d *= 8;
    return true;
}

// STP Xt, Xt2, [Xn, #imm] (signed offset).
bool stpX(uint32_t op, uint32_t& rt, uint32_t& rt2, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0xa9000000u)
        return false;
    rt = op & 31;
    rt2 = (op >> 10) & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 15) & 0x7f);
    signExtend(d, 7);
    d *= 8;
    return true;
}

// LDPSW Xt, Xt2, [Xn, #imm] (signed offset).
bool ldpsw(uint32_t op, uint32_t& rt, uint32_t& rt2, uint32_t& rn, int64_t& d) {
    if ((op & 0xffc00000u) != 0x69400000u)
        return false;
    rt = op & 31;
    rt2 = (op >> 10) & 31;
    rn = (op >> 5) & 31;
    d = (int64_t)((op >> 15) & 0x7f);
    signExtend(d, 7);
    d *= 4;
    return true;
}

// ADD Xd, Xn, Xm (shifted register).
bool addRegX(uint32_t op, uint32_t& rd, uint32_t& rn, uint32_t& rm) {
    if ((op & 0xffe0fc00u) != 0x8b000000u)
        return false;
    rd = op & 31;
    rn = (op >> 5) & 31;
    rm = (op >> 16) & 31;
    return true;
}

// SUB Xd, Xn, Xm (shifted register).
bool subRegX(uint32_t op, uint32_t& rd, uint32_t& rn, uint32_t& rm) {
    if ((op & 0xffe0fc00u) != 0xcb000000u)
        return false;
    rd = op & 31;
    rn = (op >> 5) & 31;
    rm = (op >> 16) & 31;
    return true;
}

// CMP Xn, Xm (SUBS shifted register, Rd = 31).
bool cmpRegX(uint32_t op, uint32_t& rn, uint32_t& rm) {
    if ((op & 0xffe0fc00u) != 0xeb000000u || (op & 31) != 31)
        return false;
    rn = (op >> 5) & 31;
    rm = (op >> 16) & 31;
    return true;
}

// MOV Xd, Xm (ORR Xd, XZR, Xm).
bool movX(uint32_t op, uint32_t& rd, uint32_t& rm) {
    if ((op & 0xffe0ffe0u) != 0xaa0003e0u)
        return false;
    rd = op & 31;
    rm = (op >> 16) & 31;
    return true;
}

// MUL (64-bit): mul xD, xN, xM.
bool mulX(uint32_t op, uint32_t& rd, uint32_t& rn, uint32_t& rm) {
    if ((op & 0xffe0fc00u) != 0x9b007c00u)
        return false;
    rd = op & 31;
    rn = (op >> 5) & 31;
    rm = (op >> 16) & 31;
    return true;
}

// LDR (register, 64-bit): ldr xT, [xN, xM].
bool ldrRegX(uint32_t op, uint32_t& rt, uint32_t& rn, uint32_t& rm) {
    if ((op & 0xffe0fc00u) != 0xf8606800u)
        return false;
    rt = op & 31;
    rn = (op >> 5) & 31;
    rm = (op >> 16) & 31;
    return true;
}

// Logical (immediate) group: returns opc (0 AND, 1 ORR, 2 EOR, 3 ANDS), sf and imm.
bool logicalImm(uint32_t op, uint32_t& opc, bool& sf, uint32_t& rd, uint32_t& rn, uint64_t& imm) {
    if ((op & 0x1f800000u) != 0x12000000u)
        return false;
    sf = (op >> 31) & 1;
    opc = (op >> 29) & 3;
    rd = op & 31;
    rn = (op >> 5) & 31;
    uint32_t N = (op >> 22) & 1;
    uint32_t immr = (op >> 16) & 63;
    uint32_t imms = (op >> 10) & 63;
    uint32_t x = (N << 6) | ((~imms) & 0x3f);
    if (!x)
        return false;
    int l = 31 - __builtin_clz(x);
    if (l < 1)
        return false;
    uint32_t esize = 1u << l;
    if (esize > 64)
        return false;
    uint32_t levels = esize - 1;
    uint32_t S = imms & levels;
    uint32_t R = immr & levels;
    if (S == levels)
        return false;
    uint64_t welem = (S + 1 >= 64) ? ~0ULL : ((1ULL << (S + 1)) - 1);
    uint32_t r = R % esize;
    if (r)
        welem = ((welem >> r) | (welem << (esize - r))) & ((esize >= 64) ? ~0ULL : ((1ULL << esize) - 1));
    uint32_t width = sf ? 64 : 32;
    uint64_t out = welem;
    for (uint32_t w = esize; w < width; w += esize)
        out |= welem << w;
    if (width < 64)
        out &= (1ULL << width) - 1;
    imm = out;
    return true;
}

bool bl(uint32_t op, uptr pc, uptr& target) {
    if ((op & 0xfc000000u) != 0x94000000u)
        return false;
    int64_t imm = op & 0x3ffffff;
    if (imm & (1 << 25))
        imm -= 1 << 26;
    target = (uptr)((int64_t)pc + imm * 4);
    return true;
}

// ADRP + optional ADD target (RVA domain).
bool adrpTarget(const Image& img, uptr pc, uptr& target, uint32_t& reg) {
    uint32_t op = img.at(pc);
    if ((op & 0x9f000000u) != 0x90000000u)
        return false;
    reg = op & 31;
    int64_t pages = ((int64_t)(((op >> 5) & 0x7ffff) << 2 | ((op >> 29) & 3)));
    signExtend(pages, 21);
    int64_t page = (int64_t)(pc & ~(uptr)0xfff) + pages * 0x1000;
    target = (uptr)page;
    for (uptr next = pc + 4; next <= pc + 12; next += 4) {
        uint32_t rd = 0, rn = 0;
        int64_t imm = 0;
        uint32_t o2 = img.at(next);
        if (!addImmX(o2, rd, rn, imm))
            continue;
        if (rn == reg && rd == reg) {
            target = (uptr)(page + imm);
            return true;
        }
    }
    return true;
}

// ---- image loading --------------------------------------------------------

void readRange(Image& img, uptr startRva, uptr endRva, bool text) {
    if (endRva <= startRva)
        return;
    Image::Piece piece;
    piece.start = startRva;
    piece.text = text;
    piece.bytes.resize((size_t)(endRva - startRva));
    const size_t chunk = 8u << 20;
    size_t done = 0;
    while (done < piece.bytes.size()) {
        size_t n = std::min(chunk, piece.bytes.size() - done);
        if (!memory::read(img.base + startRva + done, piece.bytes.data() + done, n)) {
            // Fall back to 64 KiB reads so unreadable pages only affect themselves.
            size_t sub = 0;
            while (sub < n) {
                size_t m = std::min<size_t>(0x10000, n - sub);
                if (!memory::read(img.base + startRva + done + sub, piece.bytes.data() + done + sub, m))
                    std::memset(piece.bytes.data() + done + sub, 0, m);
                sub += m;
            }
        }
        done += n;
    }
    img.pieces.push_back(std::move(piece));
}

Image loadImage() {
    Image img;
    img.start = macho.textStart;
    img.end = macho.textEnd;
    if (!img.start || img.end <= img.start)
        return img;

    img.base = memory::base();
    if (!img.base)
        return img;

    size_t bytes = (size_t)(img.end - img.start) & ~(size_t)3;
    img.words.assign(bytes / 4, 0);
    const size_t chunk = 8u << 20;
    for (size_t off = 0; off < bytes; off += chunk) {
        size_t n = std::min(chunk, bytes - off);
        memory::read(img.base + img.start + off, (uint8_t*)img.words.data() + off, n);
    }

    // Snapshot the read-only segments around __text once in large reads.
    uptr wordsStop = img.start + (uptr)img.words.size() * 4;
    for (const auto& seg : memory::segments) {
        bool text = seg.name == "__TEXT";
        bool dataConst = seg.name == "__DATA_CONST";
        if ((!text && !dataConst) || !seg.size || seg.start < img.base)
            continue;
        uptr segStart = seg.start - img.base;
        uptr segEnd = segStart + seg.size;
        if (!text) {
            readRange(img, segStart, segEnd, false);
            continue;
        }
        uptr t0 = std::max(img.start, segStart);
        uptr t1 = std::min(wordsStop, segEnd);
        if (t0 >= t1) {
            readRange(img, segStart, segEnd, true);
        } else {
            readRange(img, segStart, t0, true);
            readRange(img, t1, segEnd, true);
        }
    }

    if (macho.funcStarts && macho.funcStartsSize) {
        std::vector<uint8_t> raw(macho.funcStartsSize);
        if (memory::read(img.base + macho.funcStarts, raw.data(), raw.size())) {
            size_t at = 0;
            uptr cur = 0;
            while (at < raw.size()) {
                uint64_t delta = 0;
                int shift = 0;
                while (at < raw.size()) {
                    uint8_t b = raw[at++];
                    delta |= (uint64_t)(b & 0x7f) << shift;
                    if (!(b & 0x80))
                        break;
                    shift += 7;
                }
                if (!delta)
                    break;
                cur += (uptr)delta;
                if (cur >= img.start && cur < img.end)
                    img.funcs.push_back(cur);
            }
        }
    }
    std::sort(img.funcs.begin(), img.funcs.end());
    img.funcs.erase(std::unique(img.funcs.begin(), img.funcs.end()), img.funcs.end());
    return img;
}

// ---- generic function helpers ---------------------------------------------

std::vector<uptr> callees(const Image& img, uptr fn) {
    std::vector<uptr> out;
    uptr size = std::min<uptr>(img.fnSize(fn), 0x30000);
    for (uptr off = 0; off + 4 <= size; off += 4) {
        uptr target = 0;
        if (!bl(img.at(fn + off), fn + off, target))
            continue;
        if (target == fn || !img.has(target) || img.fnOf(target) != target)
            continue;
        if (std::find(out.begin(), out.end(), target) == out.end())
            out.push_back(target);
    }
    return out;
}

// All direct BL call pairs (caller function, target function).
std::vector<std::pair<uptr, uptr>> callPairs(const Image& img) {
    std::vector<std::pair<uptr, uptr>> out;
    size_t fi = 0;
    uptr caller = 0;
    for (size_t i = 0; i < img.words.size(); ++i) {
        uptr pc = img.start + (uptr)i * 4;
        while (fi < img.funcs.size() && img.funcs[fi] <= pc) {
            caller = img.funcs[fi];
            ++fi;
        }
        uint32_t op = img.words[i];
        if ((op & 0xfc000000u) != 0x94000000u)
            continue;
        uptr target = 0;
        if (!bl(op, pc, target))
            continue;
        if (!img.has(target) || img.fnOf(target) != target)
            continue;
        if (!caller || pc - caller > 0x40000 || caller == target)
            continue;
        out.push_back({caller, target});
    }
    return out;
}

// Same result as text::strings() for this binary (every NUL-terminated match
// in __TEXT), scanned from the cached image instead of re-reading the segment.
std::vector<uptr> findTextStrings(const Image& img, const std::string& wanted) {
    std::vector<uptr> found;
    if (wanted.empty() || wanted.size() + 1 > 0x100 || !img.base || img.words.empty())
        return found;

    struct Block {
        uptr start;
        const uint8_t* data;
        size_t size;
    };
    std::vector<Block> blocks;
    for (const auto& piece : img.pieces) {
        if (piece.text && !piece.bytes.empty())
            blocks.push_back({piece.start, piece.bytes.data(), piece.bytes.size()});
    }
    blocks.push_back({img.start, reinterpret_cast<const uint8_t*>(img.words.data()),
                      (size_t)(img.wordsEnd() - img.start)});
    std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.start < b.start; });

    const size_t wantLen = wanted.size();
    auto addIfMatch = [&](uptr rva) {
        for (size_t k = 0; k < wantLen; ++k) {
            uint8_t b = 0;
            if (!img.byteAt(rva + k, b) || b != (uint8_t)wanted[k])
                return;
        }
        uint8_t nul = 1;
        if (!img.byteAt(rva + wantLen, nul) || nul != 0)
            return;
        found.push_back(img.base + rva);
    };

    for (const auto& block : blocks) {
        if (block.size < wantLen)
            continue;
        size_t at = 0;
        while (at + wantLen <= block.size) {
            const void* hit = memmem(block.data + at, block.size - at, wanted.data(), wantLen);
            if (!hit)
                break;
            size_t pos = (size_t)(static_cast<const uint8_t*>(hit) - block.data);
            addIfMatch(block.start + pos);
            at = pos + 1;
        }
        // Matches that cross into the next block.
        size_t tail = block.size >= wantLen ? block.size - (wantLen - 1) : 0;
        for (size_t pos = tail; pos < block.size; ++pos)
            addIfMatch(block.start + pos);
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

// ---- lua_newstate ---------------------------------------------------------

struct Newstate {
    bool ok = false;
    uptr fn = 0;
    uint32_t l_global = 0;
    uint32_t g_off = 0;
    uint32_t mainthread = 0;
    uint32_t gcpause = 0;
    uint32_t gcstepmul = 0;
    uint32_t gcstepsize = 0;
    uint32_t lua_tt = 0;
};

Newstate findNewstate(const Image& img) {
    Newstate best;
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x80 || size > 0x800)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };

        // movi.2s vD, #0xc8 (gcpause/gcstepmul pair init)
        int movi = -1;
        for (uint32_t i = 0; i < n; i++) {
            if ((W(i) & 0xbff8ffe0u) == 0x0f000500u) {
                movi = (int)i;
                break;
            }
        }
        if (movi < 0)
            continue;

        // str dD, [xG, #pause_raw]
        int64_t pauseRaw = -1;
        for (uint32_t k = (uint32_t)movi + 1; k < n && k <= (uint32_t)movi + 4; k++) {
            uint32_t op = W(k);
            if ((op & 0xffc00000u) == 0xfd000000u && ((op >> 5) & 31) != 31) {
                pauseRaw = (int64_t)((op >> 10) & 0xfff) * 8;
                break;
            }
        }
        if (pauseRaw < 0)
            continue;

        // movz wR, #0x400; str wR, [xG, #step_raw]
        int64_t stepRaw = -1;
        for (uint32_t i = 0; i < n && stepRaw < 0; i++) {
            uint32_t rd = 0, imm = 0;
            if (!movzW(W(i), rd, imm) || imm != 0x400)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 3; k++) {
                uint32_t rt = 0, rn = 0;
                int64_t d = 0;
                if (strW(W(k), rt, rn, d) && rt == rd && rn != 31 && d > 0) {
                    stepRaw = d;
                    break;
                }
            }
        }
        if (stepRaw < 0)
            continue;

        // str xL, [xL, #main_raw] (main thread back pointer)
        int64_t selfRaw = -1;
        uint32_t selfBase = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t rt = 0, rn = 0;
            int64_t d = 0;
            if (strX(W(i), rt, rn, d) && rt == rn && rn != 31 && d >= 0x100 && d < 0x1000) {
                selfRaw = d;
                selfBase = rn;
                break;
            }
        }
        if (selfRaw < 0)
            continue;

        // add xA, xL, #g_off; str xA, [xL, #l_global]
        for (uint32_t i = 0; i < n; i++) {
            uint32_t rd = 0, rn = 0;
            int64_t g = 0;
            uint32_t op = W(i);
            if (!addImmX(op, rd, rn, g) || rn != selfBase || rd == rn || rn == 31)
                continue;
            if (g < 0x20 || g > 0x1000)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 10; k++) {
                uint32_t rt = 0, rn2 = 0;
                int64_t lg = 0;
                if (!strX(W(k), rt, rn2, lg) || rt != rd || rn2 != rn || lg < 8 || lg > 0x40)
                    continue;
                int64_t main = selfRaw - g;
                int64_t pause = pauseRaw - g;
                int64_t step = stepRaw - g;
                if (main < 0x40 || main > 0x400 || pause < 0x20 || pause > 0x100 || step < 0x20 || step > 0x100)
                    continue;
                if (step == pause || step == pause + 4)
                    continue;

                // movz wR, #9; strb wR, [xL] (lua_State tag = thread)
                uint32_t tt = 0;
                for (uint32_t m = 0; m + 1 < n; m++) {
                    uint32_t r3 = 0, imm3 = 0;
                    if (!movzW(W(m), r3, imm3) || imm3 != 9)
                        continue;
                    uint32_t rt4 = 0, rn4 = 0;
                    int64_t d4 = 0;
                    if (strb(W(m + 1), rt4, rn4, d4) && rt4 == r3 && rn4 == rn && d4 == 0) {
                        tt = 9;
                        break;
                    }
                }

                Newstate c;
                c.ok = true;
                c.fn = fn;
                c.l_global = (uint32_t)lg;
                c.g_off = (uint32_t)g;
                c.mainthread = (uint32_t)main;
                c.gcpause = (uint32_t)pause;
                c.gcstepmul = (uint32_t)(pause + 4);
                c.gcstepsize = (uint32_t)step;
                c.lua_tt = tt;
                if (!best.ok || c.g_off + c.l_global + c.gcpause < best.g_off + best.l_global + best.gcpause)
                    best = c;
                break;
            }
        }
    }
    return best;
}

// ---- luaC_fullgc: list heads + gcstate ------------------------------------

struct Fullgc {
    bool ok = false;
    uptr fn = 0;
    uint32_t gcstate = 0;
    uint32_t gray = 0;
    uint32_t weak = 0;
    uint32_t grayagain = 0;
};

Fullgc findFullgc(const Image& img) {
    Fullgc out;
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x100 || size > 0x4000)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };
        for (uint32_t i = 0; i < n && !out.ok; i++) {
            uint32_t rt = 0, rt2 = 0, rn = 0;
            int64_t d1 = 0;
            if (!stpX(W(i), rt, rt2, rn, d1) || rt != 31 || rt2 != 31 || rn == 31 || d1 <= 0 || d1 >= 0x400)
                continue;
            // str xzr, [xG, #d2]
            int64_t d2 = -1;
            for (uint32_t k = i + 1; k < n && k <= i + 8; k++) {
                uint32_t r3 = 0, r4 = 0;
                int64_t dd = 0;
                if (strX(W(k), r3, r4, dd) && r3 == 31 && r4 == rn && dd > 0 && dd < 0x400 && dd != d1 && dd != d1 + 8) {
                    d2 = dd;
                    break;
                }
            }
            if (d2 < 0)
                continue;
            // movz wR, #4; strb wR, [xG, #dState]
            int64_t ds = -1;
            for (uint32_t k = i + 1; k < n && k <= i + 12; k++) {
                uint32_t r3 = 0, imm = 0;
                if (!movzW(W(k), r3, imm) || imm != 4)
                    continue;
                for (uint32_t m = k + 1; m < n && m <= k + 2; m++) {
                    uint32_t r4 = 0, r5 = 0;
                    int64_t dd = 0;
                    if (strb(W(m), r4, r5, dd) && r4 == r3 && r5 == rn && dd > 0 && dd < 0x200) {
                        ds = dd;
                        break;
                    }
                }
                if (ds >= 0)
                    break;
            }
            if (ds < 0)
                continue;
            out.ok = true;
            out.fn = fn;
            out.gcstate = (uint32_t)ds;
            out.gray = (uint32_t)d1;
            out.weak = (uint32_t)(d1 + 8);
            out.grayagain = (uint32_t)d2;
        }
        if (out.ok)
            break;
    }
    return out;
}

std::vector<uptr> gcTree(const Image& img, uptr root) {
    std::vector<uptr> out;
    std::vector<std::pair<uptr, int>> q;
    out.push_back(root);
    q.push_back({root, 0});
    for (size_t qi = 0; qi < q.size() && out.size() < 400; qi++) {
        uptr fn = q[qi].first;
        int depth = q[qi].second;
        if (depth >= 3)
            continue;
        uptr sz = img.fnSize(fn);
        if (!sz || sz > 0x6000)
            continue;
        for (uptr c : callees(img, fn)) {
            if (std::find(out.begin(), out.end(), c) != out.end())
                continue;
            out.push_back(c);
            q.push_back({c, depth + 1});
        }
    }
    return out;
}

// gcstate/currentwhite: byte fields in the GC call tree. gcstate is set to 4
// by luaC_fullgc (already found); currentwhite is flipped with eor #3.
struct White {
    bool ok = false;
    uint32_t off = 0;
};

White findCurrentwhite(const Image& img, const std::vector<uptr>& tree) {
    White out;
    std::map<uint32_t, int> counts;
    for (uptr fn : tree) {
        uptr size = std::min<uptr>(img.fnSize(fn), 0x10000);
        uint32_t n = (uint32_t)(size / 4);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t op = img.at(fn + (uptr)i * 4);
            uint32_t opc = 0, rd = 0, rn = 0;
            bool sf = false;
            uint64_t imm = 0;
            if (!logicalImm(op, opc, sf, rd, rn, imm) || sf || opc != 2 || imm != 3)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 4; k++) {
                uint32_t rt = 0, rx = 0;
                int64_t d = 0;
                if (strb(img.at(fn + (uptr)k * 4), rt, rx, d) && rt == rd && rx != 31) {
                    if (d > 2 && d < 0x200)
                        counts[(uint32_t)d]++;
                    break;
                }
            }
        }
    }
    int bestCount = 0;
    for (const auto& [off, count] : counts) {
        if (count > bestCount) {
            bestCount = count;
            out.ok = true;
            out.off = off;
        }
    }
    return out;
}

// ---- luaC_step: totalbytes - GCthreshold ----------------------------------

struct Step {
    bool ok = false;
    uptr fn = 0;
    uint32_t threshold = 0;
    uint32_t totalbytes = 0;
};

Step findStep(const Image& img, const Newstate& ns, const Fullgc& full) {
    Step out;
    if (!ns.ok || !full.ok)
        return out;
    std::vector<uptr> fullCallees = callees(img, full.fn);
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x80 || size > 0x1000 || fn == full.fn)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };

        // ldr xG, [xL, #Global] near entry
        uint32_t g = 32;
        for (uint32_t i = 0; i < n && i < 12; i++) {
            uint32_t rt = 0, rn = 0;
            int64_t d = 0;
            if (ldrX(W(i), rt, rn, d) && (uint32_t)d == ns.l_global && rn != 31) {
                g = rt;
                break;
            }
        }
        if (g == 32)
            continue;

        bool gcRead = false;
        for (uint32_t i = 0; i < n && !gcRead; i++) {
            uint32_t rt = 0, rn = 0;
            int64_t d = 0;
            if (ldrb(W(i), rt, rn, d) && rn == g && (uint32_t)d == full.gcstate)
                gcRead = true;
        }
        if (!gcRead)
            continue;

        bool callsGc = false;
        for (uptr c : callees(img, fn)) {
            if (std::find(fullCallees.begin(), fullCallees.end(), c) != fullCallees.end()) {
                callsGc = true;
                break;
            }
        }
        if (!callsGc)
            continue;

        // ldp xA, xB, [xG, #0]; ...; sub x?, xB, xA
        for (uint32_t i = 0; i < n && !out.ok; i++) {
            uint32_t rt = 0, rt2 = 0, rn = 0;
            int64_t d = 0;
            if (!ldpX(W(i), rt, rt2, rn, d) || rn != g || rt == rt2 || d != 0)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 24; k++) {
                uint32_t rd = 0, r1 = 0, r2 = 0;
                if (!subRegX(W(k), rd, r1, r2))
                    continue;
                if ((r1 == rt && r2 == rt2) || (r1 == rt2 && r2 == rt)) {
                    out.ok = true;
                    out.fn = fn;
                    out.threshold = (uint32_t)d;
                    out.totalbytes = (uint32_t)(d + 8);
                    break;
                }
            }
        }
        if (out.ok)
            break;
    }
    return out;
}

// ---- mark/traverse: object + table fields ---------------------------------

struct Mark {
    int score = 0;
    bool has_marked = false, has_tt = false, has_gclist = false, has_array = false, has_tvtt = false;
    bool has_node = false, has_keytt = false, has_key = false, has_nodesize = false;
    bool has_lsz = false, has_sizearray = false;
    uint32_t marked = 0, tt = 0, table_gclist = 0, table_array = 0, tv_tt = 0;
    uint32_t table_node = 0, node_keytt = 0, node_key = 0, node_size = 0;
    uint32_t table_lsz = 0, table_sizearray = 0;
};

Mark analyzeMark(const Image& img, uptr fn, const Fullgc& full) {
    Mark m;
    uptr size = std::min<uptr>(img.fnSize(fn), 0x10000);
    uint32_t n = (uint32_t)(size / 4);
    auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };

    // Header mark: ldrb wA, [xO, #marked]; orr #4; strb [xO, #marked].
    // Then ldrb wT, [xO]; cmp wT, #6..#13 (tag switch).
    uint32_t obj = 32;
    for (uint32_t i = 0; i < n && !m.has_marked; i++) {
        uint32_t rt = 0, rn = 0;
        int64_t dM = 0;
        if (!ldrb(W(i), rt, rn, dM) || rn == 31 || dM < 1 || dM > 8)
            continue;
        bool hit = false;
        for (uint32_t k = i + 1; k < n && k <= i + 6 && !hit; k++) {
            uint32_t opc = 0, rd = 0, rn2 = 0;
            bool sf = false;
            uint64_t imm = 0;
            if (!logicalImm(W(k), opc, sf, rd, rn2, imm) || sf || opc != 1 || imm != 4)
                continue;
            for (uint32_t j = k + 1; j < n && j <= k + 3; j++) {
                uint32_t rt2 = 0, rn3 = 0;
                int64_t d2 = 0;
                if (strb(W(j), rt2, rn3, d2) && rt2 == rd && rn3 == rn && d2 == dM) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit)
            continue;
        int ttIdx = -1;
        for (uint32_t k = i + 1; k < n && k <= i + 8; k++) {
            uint32_t r1 = 0, r2 = 0;
            int64_t d = 0;
            if (ldrb(W(k), r1, r2, d) && r2 == rn && d == 0) {
                ttIdx = (int)k;
                break;
            }
        }
        if (ttIdx < 0)
            continue;
        uint32_t treg = W((uint32_t)ttIdx) & 31;
        int cmps = 0;
        for (uint32_t k = (uint32_t)ttIdx + 1; k < n && k <= (uint32_t)ttIdx + 18; k++) {
            bool sf = false;
            uint32_t r1 = 0;
            int64_t imm = 0;
            if (cmpImm(W(k), sf, r1, imm) && !sf && r1 == treg && imm >= 5 && imm <= 13)
                cmps++;
        }
        if (cmps < 2)
            continue;
        m.has_marked = true;
        m.marked = (uint32_t)dM;
        m.has_tt = true;
        m.tt = 0;
        obj = rn;
    }
    if (!m.has_marked || obj == 32)
        return m;

    // Table gclist: ldp xA, xB, [xO, #d]; str xB, [xG, #gray] (gray list head).
    for (uint32_t i = 0; i < n && !m.has_gclist; i++) {
        uint32_t rt = 0, rt2 = 0, rn = 0;
        int64_t d = 0;
        if (!ldpX(W(i), rt, rt2, rn, d) || rn != obj || rt2 == 31 || d < 8 || d > 0x38)
            continue;
        for (uint32_t k = i + 1; k < n && k <= i + 4; k++) {
            uint32_t r3 = 0, r4 = 0;
            int64_t dd = 0;
            if (strX(W(k), r3, r4, dd) && r3 == rt2 && r4 != 31 && (uint32_t)dd == full.gray) {
                m.has_gclist = true;
                m.table_gclist = (uint32_t)(d + 8);
                break;
            }
        }
    }

    // Array walk: ldr xA, [xO, #array]; add xR, xA, idx; ldr wT, [xR, #tv_tt]; cmp wT, #5.
    struct ArrCand {
        uint32_t dA, tv;
    };
    std::vector<ArrCand> arrs;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t A = 0, rn = 0;
        int64_t dA = 0;
        if (!ldrX(W(i), A, rn, dA) || rn != obj || A == obj || dA < 0x10 || dA > 0x60)
            continue;
        uint32_t bases[4] = {A, 0, 0, 0};
        int nb = 1;
        for (uint32_t k = i + 1; k < n && k <= i + 6 && nb < 4; k++) {
            uint32_t rd = 0, r1 = 0, r2 = 0;
            if (addRegX(W(k), rd, r1, r2) && (r1 == A || r2 == A))
                bases[nb++] = rd;
        }
        for (uint32_t k = i + 1; k < n && k <= i + 14; k++) {
            uint32_t T = 0, rn2 = 0;
            int64_t dt = 0;
            if (!ldrW(W(k), T, rn2, dt) || dt < 0 || dt > 0x20)
                continue;
            bool baseOk = false;
            for (int b = 0; b < nb; b++)
                baseOk |= bases[b] == rn2;
            if (!baseOk)
                continue;
            for (uint32_t j = k + 1; j < n && j <= k + 6; j++) {
                bool sf = false;
                uint32_t r1 = 0;
                int64_t imm = 0;
                if (cmpImm(W(j), sf, r1, imm) && !sf && r1 == T && imm == 5) {
                    bool dup = false;
                    for (const auto& c : arrs)
                        dup |= c.dA == (uint32_t)dA;
                    if (!dup)
                        arrs.push_back({(uint32_t)dA, (uint32_t)dt});
                    break;
                }
            }
        }
    }

    // Hash node walk: ldr xN, [xO, #table_node]; ...; ldr wV, [xR, #keytt];
    // and wV, #0xf; cmp wV, #5..8; ldr xK, [xR, #node_key].
    struct NodeCand {
        uint32_t dN, dK, dKey;
        bool hasKey;
    };
    std::vector<NodeCand> nodes;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t A = 0, rn = 0;
        int64_t dN = 0;
        if (!ldrX(W(i), A, rn, dN) || rn != obj || A == obj || dN < 0x10 || dN > 0x60)
            continue;
        bool dupN = false;
        for (const auto& c : nodes)
            dupN |= c.dN == (uint32_t)dN;
        if (dupN)
            continue;
        for (uint32_t k = i + 1; k < n && k <= i + 40; k++) {
            uint32_t opc = 0, V = 0, rnAnd = 0;
            bool sf = false;
            uint64_t immAnd = 0;
            if (!logicalImm(W(k), opc, sf, V, rnAnd, immAnd) || sf || opc != 0 || immAnd != 0xf)
                continue;
            bool cmpOk = false;
            for (uint32_t j = k + 1; j < n && j <= k + 5; j++) {
                uint32_t r1 = 0;
                int64_t imm = 0;
                bool sf2 = false;
                if (cmpImm(W(j), sf2, r1, imm) && !sf2 && r1 == V && imm >= 5 && imm <= 8) {
                    cmpOk = true;
                    break;
                }
            }
            if (!cmpOk)
                continue;
            uint32_t bases[8];
            int nb = 0;
            bases[nb++] = A;
            for (uint32_t t = i + 1; t < k; t++) {
                uint32_t rd = 0, r1 = 0, r2 = 0;
                if (!addRegX(W(t), rd, r1, r2))
                    continue;
                bool derived = false;
                for (int b = 0; b < nb; b++)
                    derived |= bases[b] == r1 || bases[b] == r2;
                if (!derived)
                    continue;
                bool have = false;
                for (int b = 0; b < nb; b++)
                    have |= bases[b] == rd;
                if (!have && nb < 8)
                    bases[nb++] = rd;
            }
            int64_t dK = -1;
            uint32_t baseK = 0;
            for (int t = (int)k - 1; t >= (int)i && t >= (int)k - 8; t--) {
                uint32_t rtW = 0, rnW = 0;
                int64_t dd = 0;
                if (!ldrW(W((uint32_t)t), rtW, rnW, dd) || rtW != V || dd < 0 || dd > 0x3c)
                    continue;
                bool bOk = false;
                for (int b = 0; b < nb; b++)
                    bOk |= bases[b] == rnW;
                if (!bOk)
                    continue;
                dK = dd;
                baseK = rnW;
                break;
            }
            if (dK < 0)
                continue;
            int64_t dKey = -1;
            for (uint32_t j = k + 1; j < n && j <= k + 10; j++) {
                uint32_t rk = 0, rnK = 0;
                int64_t dd = 0;
                if (ldrX(W(j), rk, rnK, dd) && rnK == baseK && dd >= 0 && dd <= 0x3c && dd != dK) {
                    dKey = dd;
                    break;
                }
            }
            nodes.push_back({(uint32_t)dN, (uint32_t)dK, (uint32_t)(dKey < 0 ? 0 : dKey), dKey >= 0});
            break;
        }
    }

    // A table's node and array pointers sit next to each other: array = node + 8.
    // Other object types also walk TValue arrays (e.g. thread stacks), so pair
    // the array with the node field it belongs to.
    bool picked = false;
    for (const auto& nc : nodes) {
        for (const auto& ac : arrs) {
            if (ac.dA == nc.dN + 8) {
                m.has_node = true;
                m.table_node = nc.dN;
                m.has_keytt = true;
                m.node_keytt = nc.dK;
                if (nc.hasKey) {
                    m.has_key = true;
                    m.node_key = nc.dKey;
                }
                m.has_array = true;
                m.has_tvtt = true;
                m.table_array = ac.dA;
                m.tv_tt = ac.tv;
                picked = true;
                break;
            }
        }
        if (picked)
            break;
    }
    if (!picked && !nodes.empty() && !arrs.empty()) {
        const auto& nc = nodes.front();
        m.has_node = true;
        m.table_node = nc.dN;
        m.has_keytt = true;
        m.node_keytt = nc.dK;
        if (nc.hasKey) {
            m.has_key = true;
            m.node_key = nc.dKey;
        }
        for (const auto& ac : arrs) {
            if (ac.dA == nc.dN)
                continue;
            m.has_array = true;
            m.has_tvtt = true;
            m.table_array = ac.dA;
            m.tv_tt = ac.tv;
            break;
        }
    }

    // Table lsize: ldrb wL, [xO, #lsz]; mov w, #-1; lsl w, w, wL; ...
    // ubfiz x, x, #k, #32 -> node_size = 1 << k.
    for (uint32_t i = 0; i < n && !m.has_lsz; i++) {
        uint32_t L = 0, rn = 0;
        int64_t dL = 0;
        if (!ldrb(W(i), L, rn, dL) || rn != obj || dL < 1 || dL > 8 || (uint32_t)dL == m.marked)
            continue;
        bool hasLsl = false, hasNeg = false;
        for (uint32_t k = i + 1; k < n && k <= i + 14; k++) {
            uint32_t op = W(k);
            if ((op & 0xffe0fc00u) == 0x1ac02000u && ((op >> 16) & 31) == L)
                hasLsl = true;
            if (movnW(op))
                hasNeg = true;
        }
        if (!hasLsl || !hasNeg)
            continue;
        uint32_t nodeSize = 0;
        for (uint32_t k = i + 1; k < n && k <= i + 12; k++) {
            uint32_t op = W(k);
            if ((op & 0x7f800000u) != 0x53000000u || !(op & 0x80000000u))
                continue;
            uint32_t immr = (op >> 16) & 63;
            uint32_t imms = (op >> 10) & 63;
            uint32_t lsb = (64 - immr) & 63;
            if (lsb >= 1 && lsb <= 8 && imms >= 15) {
                nodeSize = 1u << lsb;
                break;
            }
        }
        if (!nodeSize)
            continue;
        m.has_lsz = true;
        m.table_lsz = (uint32_t)dL;
        m.has_nodesize = true;
        m.node_size = nodeSize;
    }

    // Array size: ldrsw xD, [xO, #sizearray]; lsl/ubfm x using D.
    for (uint32_t i = 0; i < n && !m.has_sizearray; i++) {
        uint32_t D = 0, rn = 0;
        int64_t dSA = 0;
        if (!ldrsw(W(i), D, rn, dSA) || rn != obj || dSA < 1 || dSA > 0x20)
            continue;
        if (m.has_lsz && (uint32_t)dSA == m.table_lsz)
            continue;
        bool ok = false;
        for (uint32_t k = i + 1; k < n && k <= i + 10; k++) {
            uint32_t op = W(k);
            if ((op & 0x7f800000u) == 0x53000000u && (op & 0x80000000u) && ((op >> 5) & 31) == D) {
                ok = true;
                break;
            }
        }
        if (!ok)
            continue;
        m.has_sizearray = true;
        m.table_sizearray = (uint32_t)dSA;
    }

    m.score = (m.has_marked ? 2 : 0) + (m.has_tt ? 2 : 0) + (m.has_gclist ? 2 : 0) + (m.has_array ? 2 : 0) +
              (m.has_tvtt ? 1 : 0) + (m.has_node ? 3 : 0) + (m.has_keytt ? 2 : 0) + (m.has_key ? 2 : 0) +
              (m.has_nodesize ? 2 : 0) + (m.has_lsz ? 3 : 0) + (m.has_sizearray ? 2 : 0);
    return m;
}

// ---- string intern: string_len / string_data + strt_size / strt_hash -------

struct Strt {
    bool ok = false;
    uint32_t size_off = 0;
    uint32_t hash_off = 0;
};

// Finds the string hash table pair: ldr wS, [xG, #size]; sub wS, wS, #1;
// and wS, wS, wH; ...; ldr xH, [xG, #size + 8].
Strt findStrt(const Image& img) {
    Strt out;
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x80 || size > 0x4000)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };
        for (uint32_t i = 0; i < n && !out.ok; i++) {
            uint32_t S = 0, G = 0;
            int64_t dS = 0;
            if (!ldrW(W(i), S, G, dS) || G == 31 || dS < 0x20 || dS > 0x100 || (dS & 3))
                continue;
            bool hasSub = false, hasAnd = false;
            for (uint32_t k = i + 1; k < n && k <= i + 4; k++) {
                bool sf = false;
                uint32_t rd = 0, rn = 0;
                int64_t imm = 0;
                if (subImm(W(k), sf, rd, rn, imm) && !sf && rd == S && rn == S && imm == 1)
                    hasSub = true;
            }
            if (!hasSub)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 6; k++) {
                uint32_t op = W(k);
                if ((op & 0xffe0fc00u) == 0x0a000000u && (op & 31) == S && ((op >> 5) & 31) == S)
                    hasAnd = true;
            }
            if (!hasAnd)
                continue;
            bool hasHash = false;
            int lo = i >= 6 ? (int)i - 6 : 0;
            for (int k = lo; k <= (int)i + 8 && k < (int)n; k++) {
                if (k == (int)i)
                    continue;
                uint32_t H = 0, rn = 0;
                int64_t d = 0;
                if (ldrX(W((uint32_t)k), H, rn, d) && rn == G && d == dS + 8)
                    hasHash = true;
            }
            if (!hasHash)
                continue;
            out.ok = true;
            out.size_off = (uint32_t)dS;
            out.hash_off = (uint32_t)(dS + 8);
        }
        if (out.ok)
            break;
    }
    return out;
}

struct Strings {
    bool ok = false;
    uint32_t len = 0;
    uint32_t data = 0;
};

// String interning: ldr wL, [xS, #len]; cmp; add xD, xS, #len + 4; chain via
// ldr xNext, [xS, #8].
Strings findStrings(const Image& img) {
    Strings out;
    std::map<uptr, int> scores;
    std::map<uptr, std::pair<uint32_t, uint32_t>> found;
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x40 || size > 0x1000)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };
        for (uint32_t i = 0; i < n; i++) {
            uint32_t L = 0, S = 0;
            int64_t dL = 0;
            if (!ldrW(W(i), L, S, dL) || S == 31 || dL < 0x10 || dL > 0x20 || (dL & 3))
                continue;
            // compare the loaded length right after
            bool hasCmp = false;
            uint32_t cmping = i + 1;
            for (uint32_t k = i + 1; k < n && k <= i + 4; k++) {
                uint32_t op = W(k);
                bool sf = false;
                uint32_t r1 = 0;
                int64_t imm = 0;
                if (cmpImm(op, sf, r1, imm) && r1 == L) {
                    hasCmp = true;
                    cmping = k;
                    break;
                }
                if ((op & 0xffe0fc00u) == 0xeb000000u &&
                    (((op >> 5) & 31) == L || ((op >> 16) & 31) == L)) {
                    hasCmp = true;
                    cmping = k;
                    break;
                }
            }
            if (!hasCmp)
                continue;
            // add xD, xS, #len + 4 after the compare
            bool hasData = false;
            for (uint32_t k = cmping + 1; k < n && k <= cmping + 6; k++) {
                uint32_t rd = 0, rn = 0;
                int64_t imm = 0;
                if (addImmX(W(k), rd, rn, imm) && rn == S && imm == dL + 4)
                    hasData = true;
            }
            if (!hasData)
                continue;
            // hash bucket chain pointer load in the same function
            bool hasChain = false;
            for (uint32_t k = 0; k < n; k++) {
                uint32_t rt = 0, rn = 0;
                int64_t d = 0;
                if (ldrX(W(k), rt, rn, d) && d == 8 && rn != 31 && rt != rn)
                    hasChain = true;
            }
            if (!hasChain)
                continue;
            scores[fn]++;
            found[fn] = {(uint32_t)dL, (uint32_t)(dL + 4)};
        }
    }
    int best = 0;
    uptr bestFn = 0;
    for (const auto& [fn, score] : scores) {
        if (score > best) {
            best = score;
            bestFn = fn;
        }
    }
    if (bestFn) {
        out.ok = true;
        out.len = found[bestFn].first;
        out.data = found[bestFn].second;
    }
    return out;
}

// ---- GC pages: walker + page header iterator ------------------------------

struct PageIter {
    bool ok = false;
    uptr fn = 0;
    uint32_t size = 0;
    uint32_t block = 0;
    uint32_t data = 0;
};

std::vector<PageIter> findPageIters(const Image& img) {
    std::vector<PageIter> all;
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x40 || size > 0x400)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };
        PageIter out;
        for (uint32_t i = 0; i < n && !out.ok; i++) {
            uint32_t r1 = 0, r2 = 0, P = 0;
            int64_t dP = 0;
            if (!ldpsw(W(i), r1, r2, P, dP) || P == 31 || dP < 0x10 || dP > 0x60 || (dP & 7))
                continue;
            bool udiv = false;
            for (uint32_t k = i; k < n && k <= i + 20; k++) {
                if ((W(k) & 0xffe0fc00u) == 0x9ac00800u)
                    udiv = true;
            }
            if (!udiv)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 20 && !out.ok; k++) {
                uint32_t rd = 0, rn = 0;
                int64_t imm = 0;
                if (!addImmX(W(k), rd, rn, imm) || rn != P || rd == P || imm <= dP || imm > 0x100)
                    continue;
                bool cmp1 = false, ldx = false, subOk = false;
                for (uint32_t j = k + 1; j < n && j <= k + 6; j++) {
                    bool sf = false;
                    uint32_t r = 0;
                    int64_t v = 0;
                    if (cmpImm(W(j), sf, r, v) && !sf && v == 1)
                        cmp1 = true;
                    uint32_t rt = 0, rn2 = 0;
                    int64_t d = 0;
                    if (ldrX(W(j), rt, rn2, d) && rt == rd && rn2 == rd && d == 0)
                        ldx = true;
                }
                for (uint32_t j = 0; j < n && !subOk; j++) {
                    bool sf = false;
                    uint32_t rrd = 0, rrn = 0;
                    int64_t v = 0;
                    if (subImm(W(j), sf, rrd, rrn, v) && sf && v == imm)
                        subOk = true;
                }
                if (cmp1 && ldx && subOk) {
                    out.ok = true;
                    out.fn = fn;
                    out.size = (uint32_t)dP;
                    out.block = (uint32_t)(dP + 4);
                    out.data = (uint32_t)imm;
                }
            }
        }
        if (out.ok)
            all.push_back(out);
    }
    return all;
}

struct PageWalker {
    bool ok = false;
    uptr fn = 0;
    uint32_t root1 = 0;
    uint32_t root2 = 0;
    bool has_root2 = false;
    uint32_t domains = 0;
    uint32_t stride = 0;
    uint32_t count = 0;
    uint32_t next = 0;
    uptr iterFn = 0;
};

PageWalker findPageWalker(const Image& img, const Newstate& ns, const std::vector<PageIter>& iters) {
    PageWalker out;
    if (!ns.ok || iters.empty())
        return out;
    auto isIter = [&](uptr fn) {
        for (const auto& it : iters)
            if (it.fn == fn)
                return true;
        return false;
    };
    for (uptr fn : img.funcs) {
        uptr size = img.fnSize(fn);
        if (size < 0x40 || size > 0x400)
            continue;
        uptr iterCallee = 0;
        {
            uptr span = std::min<uptr>(size, 0x30000);
            for (uptr off = 0; off + 4 <= span; off += 4) {
                uptr target = 0;
                if (!bl(img.at(fn + off), fn + off, target))
                    continue;
                if (target == fn || !img.has(target) || img.fnOf(target) != target)
                    continue;
                if (isIter(target)) {
                    iterCallee = target;
                    break;
                }
            }
        }
        if (!iterCallee)
            continue;
        uint32_t n = (uint32_t)(size / 4);
        auto W = [&](uint32_t i) { return img.at(fn + (uptr)i * 4); };

        // ldr xG, [xL, #Global] near entry
        uint32_t G = 32;
        for (uint32_t i = 0; i < n && i < 12; i++) {
            uint32_t rt = 0, rn = 0;
            int64_t d = 0;
            if (ldrX(W(i), rt, rn, d) && (uint32_t)d == ns.l_global && rn != 31) {
                G = rt;
                break;
            }
        }
        if (G == 32)
            continue;

        // Domain table loop:
        //   mov wA, #domains; add xG, xG, xA
        //   mov wS, #stride; mul xI, xIdx, xS; ldr xT, [xG, xI]
        uint32_t domains = 0, stride = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t A = 0, imm = 0;
            if (!movzW(W(i), A, imm) || imm < 0x20 || imm > 0x10000)
                continue;
            if (!domains) {
                for (uint32_t k = i + 1; k < n && k <= i + 4; k++) {
                    uint32_t rd = 0, r1 = 0, r2 = 0;
                    if (addRegX(W(k), rd, r1, r2) && rd == G &&
                        ((r1 == G && r2 == A) || (r1 == A && r2 == G))) {
                        domains = imm;
                        break;
                    }
                }
            }
            if (stride)
                continue;
            for (uint32_t k = i + 1; k < n && k <= i + 8; k++) {
                uint32_t rd = 0, r1 = 0, r2 = 0;
                if (!mulX(W(k), rd, r1, r2) || (r1 != A && r2 != A))
                    continue;
                for (uint32_t j = k + 1; j < n && j <= k + 4; j++) {
                    uint32_t rt = 0, rn = 0, rm = 0;
                    if (ldrRegX(W(j), rt, rn, rm) && rn == G && rm == rd) {
                        stride = imm;
                        break;
                    }
                }
                if (stride)
                    break;
            }
        }
        bool hasNext = false;
        uint32_t next = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (!hasNext) {
                uint32_t T = 0, P = 0;
                int64_t dNext = 0;
                if (ldrX(W(i), T, P, dNext) && P != 31 && dNext >= 1 && dNext <= 0x40 && T != P) {
                    for (uint32_t k = i + 1; k < n && k <= i + 12; k++) {
                        uint32_t rdm = 0, rmm = 0;
                        if (movX(W(k), rdm, rmm) && rdm == P && rmm == T) {
                            hasNext = true;
                            next = (uint32_t)dNext;
                            break;
                        }
                    }
                }
            }
        }
        if (!domains || !stride || !hasNext)
            continue;

        // gcopages roots: ldr xT, [xG, #disp] with disp >= 0x40
        std::vector<uint32_t> roots;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t T = 0, rn = 0;
            int64_t d = 0;
            if (ldrX(W(i), T, rn, d) && rn == G && d >= 0x40 && d < 0x2000) {
                if (std::find(roots.begin(), roots.end(), (uint32_t)d) == roots.end())
                    roots.push_back((uint32_t)d);
            }
        }
        if (roots.empty())
            continue;

        // domain loop count: add xN, xN, #1; cmp xN, #count
        uint32_t count = 0;
        for (uint32_t i = 0; i < n && !count; i++) {
            bool sf = false;
            uint32_t N = 0;
            int64_t c = 0;
            if (!cmpImm(W(i), sf, N, c) || !sf || c < 2 || c > 64)
                continue;
            for (int k = (int)i - 1; k >= 0 && k >= (int)i - 6; k--) {
                uint32_t rd = 0, rn = 0;
                int64_t imm = 0;
                if (addImmX(W((uint32_t)k), rd, rn, imm) && rd == N && rn == N && imm == 1) {
                    count = (uint32_t)c;
                    break;
                }
            }
        }
        if (!count)
            continue;

        out.ok = true;
        out.fn = fn;
        out.root1 = roots[0];
        if (roots.size() >= 2) {
            out.has_root2 = true;
            out.root2 = roots[1];
        }
        out.domains = domains;
        out.stride = stride;
        out.count = count;
        out.next = next;
        out.iterFn = iterCallee;
        break;
    }
    return out;
}

// ---- dummynode ------------------------------------------------------------

struct Dummy {
    bool ok = false;
    uptr rva = 0;
    int evidence = 0;
};

Dummy findDummy(const Image& img, uint32_t tableNode) {
    Dummy out;
    if (!tableNode)
        return out;
    std::map<uptr, int> evidence;
    std::unordered_map<uptr, int> refs;
    std::unordered_map<uptr, int> zeroCache;

    auto zero32 = [&](uptr rva) {
        auto it = zeroCache.find(rva);
        if (it != zeroCache.end())
            return it->second != 0;
        bool ok = false;
        // Shared sentinels live in read-only data (__TEXT/__DATA_CONST), never
        // in the zero-filled writable segment. The cached pieces cover exactly
        // those segments' bytes, so no remote read is needed per target.
        if (rva >= 0x1000) {
            const uint8_t* buf = img.bytes(rva, 32);
            if (buf) {
                ok = true;
                for (size_t k = 0; k < 32; ++k)
                    if (buf[k]) {
                        ok = false;
                        break;
                    }
            }
        }
        zeroCache[rva] = ok ? 1 : 0;
        return ok;
    };

    for (size_t wi = 0; wi < img.words.size(); wi++) {
        uptr pc = img.start + (uptr)wi * 4;
        uint32_t op = img.words[wi];
        if ((op & 0x9f000000u) != 0x90000000u)
            continue;
        uptr target = 0;
        uint32_t reg = 0;
        if (!adrpTarget(img, pc, target, reg))
            continue;
        if (target < 0x1000)
            continue;
        // find the actual instruction that materialised the target register
        uptr addPc = pc;
        uint32_t treg = reg;
        for (uptr nxt = pc + 4; nxt <= pc + 12; nxt += 4) {
            uint32_t rd = 0, rn = 0;
            int64_t imm = 0;
            if (addImmX(img.at(nxt), rd, rn, imm) && rn == reg && rd == reg) {
                addPc = nxt;
                treg = rd;
                break;
            }
        }
        refs[target]++;
        if (!zero32(target))
            continue;
        // evidence: ldr xT, [xM, #table_node]; cmp xT, xTarget around this site
        size_t lo = (addPc - img.start) / 4;
        lo = lo > 6 ? lo - 6 : 0;
        size_t hi = std::min(img.words.size(), (addPc - img.start) / 4 + 7);
        for (size_t k = lo; k < hi; k++) {
            uptr kpc = img.start + (uptr)k * 4;
            uint32_t T = 0, M = 0;
            int64_t d = 0;
            if (!ldrX(img.at(kpc), T, M, d) || d != (int64_t)tableNode || M == 31)
                continue;
            for (uptr c = kpc + 4; c <= kpc + 16; c += 4) {
                uint32_t r1 = 0, r2 = 0;
                if (!cmpRegX(img.at(c), r1, r2))
                    continue;
                if ((r1 == T && r2 == treg) || (r1 == treg && r2 == T))
                    evidence[target]++;
            }
        }
    }

    int bestEv = 0;
    for (const auto& [rva, ev] : evidence) {
        if (ev <= 0)
            continue;
        if (!out.ok || ev > bestEv || (ev == bestEv && refs[rva] > refs[out.rva])) {
            out.ok = true;
            out.rva = rva;
            out.evidence = ev;
            bestEv = ev;
        }
    }
    return out;
}

// ---- luaV_settable --------------------------------------------------------

struct Settable {
    bool ok = false;
    uptr fn = 0;
};

Settable findSettable(const Image& img, const std::vector<std::pair<uptr, uptr>>& calls) {
    Settable out;
    std::vector<uptr> strings = findTextStrings(img, "attempt to modify a readonly table");
    if (strings.empty())
        return out;

    std::set<uptr> helpers;
    for (uptr s : strings) {
        uptr want = s - img.base;
        for (size_t wi = 0; wi < img.words.size(); wi++) {
            uptr pc = img.start + (uptr)wi * 4;
            uint32_t op = img.words[wi];
            if ((op & 0x9f000000u) != 0x90000000u)
                continue;
            uptr target = 0;
            uint32_t reg = 0;
            if (!adrpTarget(img, pc, target, reg) || target != want)
                continue;
            uptr fn = img.fnOf(pc);
            if (!fn || img.fnSize(fn) > 0x400)
                continue;
            helpers.insert(fn);
        }
    }
    if (helpers.empty())
        return out;

    std::set<uptr> candidates;
    for (const auto& [caller, target] : calls) {
        if (helpers.count(target) == 0)
            continue;
        if (img.fnSize(caller) < 0x40 || img.fnSize(caller) > 0x6000)
            continue;
        candidates.insert(caller);
    }
    if (candidates.empty())
        return out;

    struct Cand {
        uptr fn;
        uptr size;
        int big;
    };
    std::vector<Cand> rank;
    for (uptr fn : candidates) {
        std::set<uptr> big;
        for (const auto& [caller, target] : calls) {
            if (target != fn || caller == fn)
                continue;
            if (img.fnSize(caller) > 0x4000)
                big.insert(caller);
        }
        if (big.size() >= 2)
            rank.push_back({fn, img.fnSize(fn), (int)big.size()});
    }
    if (rank.empty())
        return out;
    std::sort(rank.begin(), rank.end(), [](const Cand& a, const Cand& b) {
        if (a.big != b.big)
            return a.big > b.big;
        if (a.size != b.size)
            return a.size > b.size;
        return a.fn < b.fn;
    });
    out.ok = true;
    out.fn = rank.front().fn;
    return out;
}

// ---- ScriptContext Lua states (live, after instance scan) -----------------

struct StateSlots {
    bool ok = false;
    uptr main = 0;
    uptr core = 0;
};

StateSlots findStateSlots(const Newstate& ns, const Fullgc& full, const Step& step) {
    StateSlots out;
    if (!ns.ok || !full.ok || !step.ok || !dump::game)
        return out;
    uptr sc = 0;
    try {
        for (uptr child : instance::children(dump::game)) {
            if (!memory::valid(child))
                continue;
            if (instance::className(child) == "ScriptContext") {
                sc = child;
                break;
            }
        }
    } catch (...) {
        return out;
    }
    if (!sc)
        return out;

    auto vmOk = [&](uptr L) {
        if (!L || (L & 7) || !memory::valid(L))
            return false;
        if (ns.lua_tt && memory::read<uint8_t>(L) != (uint8_t)ns.lua_tt)
            return false;
        uptr G = memory::read<uptr>(L + ns.l_global);
        if (!G || (G & 7) || !memory::valid(G))
            return false;
        if (memory::read<uptr>(G + ns.mainthread) != L)
            return false;
        if (memory::read<uint8_t>(G + full.gcstate) > 6)
            return false;
        uint64_t total = memory::read<uint64_t>(G + step.totalbytes);
        if (total < 0x100 || total > (1ULL << 40))
            return false;
        return true;
    };

    // One read covers the whole slot area; fall back to per-slot reads if the
    // block is not readable as a whole.
    std::vector<uint8_t> block(0x2000);
    if (!memory::read(sc, block.data(), block.size()))
        block.clear();

    std::vector<uptr> slots;
    for (uptr off = 0; off < 0x2000; off += 8) {
        uint64_t enc = 0;
        if (!block.empty())
            std::memcpy(&enc, block.data() + off, sizeof(enc));
        else
            enc = memory::read<uint64_t>(sc + off);
        if (!enc)
            continue;
        uptr key = (uint32_t)(sc + off);
        uptr cands[3] = {
            (uptr)enc,
            (uptr)(enc ^ ((uint64_t)key | ((uint64_t)key << 32))),
            (uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32)),
        };
        for (uptr cand : cands) {
            if (vmOk(cand)) {
                slots.push_back(off);
                break;
            }
        }
    }
    if (slots.size() < 2)
        return out;
    // Two VM slots live in sibling entries (main + core); prefer that layout.
    for (size_t i = 0; i < slots.size(); i++)
        for (size_t j = i + 1; j < slots.size(); j++)
            if (slots[j] - slots[i] == 0x320) {
                out.ok = true;
                out.main = slots[i];
                out.core = slots[j];
                return out;
            }
    out.ok = true;
    out.main = slots[0];
    out.core = slots[1];
    return out;
}

// ---- emit -----------------------------------------------------------------

void put(const char* name, intptr_t value) {
    dump::add(name, value);
}

} // namespace

void luau() {
    std::cout << "[luau] scanning lua vm gc offsets\n";
    Image img = loadImage();
    if (img.words.empty() || img.funcs.empty()) {
        std::cout << "[luau] __text image not available\n";
        return;
    }

    Newstate ns = findNewstate(img);
    if (ns.ok) {
        put("LuaState::Global", ns.l_global);
        put("LuauGlobal::gcpause", ns.gcpause);
        put("LuauGlobal::gcstepmul", ns.gcstepmul);
        put("LuauGlobal::gcstepsize", ns.gcstepsize);
        put("LuauGlobal::mainthread", ns.mainthread);
    } else {
        std::cout << "[luau] lua_newstate not found\n";
    }

    Fullgc full = findFullgc(img);
    std::vector<uptr> tree;
    White white;
    if (full.ok) {
        put("LuauGlobal::gcstate", full.gcstate);
        put("LuauGlobal::gray", full.gray);
        put("LuauGlobal::weak", full.weak);
        put("LuauGlobal::grayagain", full.grayagain);
        tree = gcTree(img, full.fn);
        white = findCurrentwhite(img, tree);
        if (white.ok)
            put("LuauGlobal::currentwhite", white.off);
    } else {
        std::cout << "[luau] luaC_fullgc not found\n";
    }

    Step step = findStep(img, ns, full);
    if (step.ok) {
        put("LuauGlobal::GCthreshold", step.threshold);
        put("LuauGlobal::totalbytes", step.totalbytes);
    } else {
        std::cout << "[luau] luaC_step not found\n";
    }

    Mark best;
    if (full.ok && !tree.empty()) {
        uptr bestFn = 0;
        for (uptr fn : tree) {
            uptr sz = img.fnSize(fn);
            if (!sz || sz > 0x8000 || fn == full.fn)
                continue;
            Mark m = analyzeMark(img, fn, full);
            if (m.score > best.score) {
                best = m;
                bestFn = fn;
            }
        }
        if (bestFn && best.has_marked && best.has_tt && best.has_node && best.has_lsz && best.has_sizearray &&
            best.has_array && best.has_keytt && best.has_key && best.has_gclist) {
            put("LuauObject::tt", best.tt);
            if (best.tt == 0 && best.marked == 2)
                put("LuauObject::memcat", 1);
            put("LuauObject::marked", best.marked);
            put("LuauObject::table_lsz", best.table_lsz);
            put("LuauObject::table_sizearray", best.table_sizearray);
            put("LuauObject::tv_tt", best.tv_tt);
            put("LuauObject::node_key", best.node_key);
            put("LuauObject::node_keytt", best.node_keytt);
            put("LuauObject::table_gclist", best.table_gclist);
            put("LuauObject::node_size", best.node_size);
            put("LuauObject::table_node", best.table_node);
            put("LuauObject::table_array", best.table_array);
        } else {
            std::cout << "[luau] mark/traverse not found\n";
        }

        bool freeHelper = false;
        for (uptr fn : tree) {
            uptr sz = img.fnSize(fn);
            if (!sz || sz > 0x600)
                continue;
            uint32_t n = (uint32_t)(sz / 4);
            bool s10 = false, s18 = false;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t rt = 0, rn = 0;
                int64_t d = 0;
                if (!strX(img.at(fn + (uptr)i * 4), rt, rn, d) || rn == 31 || rt == 31)
                    continue;
                if (d == 0x10)
                    s10 = true;
                if (d == 0x18)
                    s18 = true;
            }
            if (s10 && s18)
                freeHelper = true;
        }
        if (freeHelper)
            put("LuauGlobal::page_next_free", 0x18);
    }

    Strt strt = findStrt(img);
    if (strt.ok) {
        put("LuauGlobal::strt_size", strt.size_off);
        put("LuauGlobal::strt_hash", strt.hash_off);
    } else {
        std::cout << "[luau] string table not found\n";
    }

    Strings strings = findStrings(img);
    if (strings.ok) {
        put("LuauObject::string_len", strings.len);
        put("LuauObject::string_data", strings.data);
    } else {
        std::cout << "[luau] string intern not found\n";
    }

    std::vector<PageIter> iters = findPageIters(img);
    PageWalker walker = findPageWalker(img, ns, iters);
    PageIter iter = iters.empty() ? PageIter{} : iters.front();
    for (const auto& it : iters)
        if (walker.ok && it.fn == walker.iterFn)
            iter = it;
    if (iter.ok) {
        put("LuauObject::page_size", iter.size);
        put("LuauObject::page_block", iter.block);
        put("LuauObject::page_data", iter.data);
    } else {
        std::cout << "[luau] page iterator not found\n";
    }
    if (walker.ok) {
        put("LuauGlobal::gcopages", walker.root1);
        if (walker.has_root2)
            put("LuauGlobal::gcopages_large", walker.root2);
        put("LuauGlobal::gcopages_domains", walker.domains);
        put("LuauGlobal::gcopages_domain_stride", walker.stride);
        put("LuauGlobal::gcopages_domain_count", walker.count);
        put("LuauGlobal::page_next_all", walker.next);
        put("LuauObject::page_next", walker.next);
    } else {
        std::cout << "[luau] page walker not found\n";
    }

    uint32_t tableNode = best.has_node ? best.table_node : 0;
    Dummy dummy = findDummy(img, tableNode);
    if (dummy.ok)
        put("LuauGlobal::dummynode", (intptr_t)dummy.rva);
    else
        std::cout << "[luau] dummynode not found\n";

    std::vector<std::pair<uptr, uptr>> calls = callPairs(img);
    Settable settable = findSettable(img, calls);
    if (settable.ok)
        put("Luau::luaV_settable", (intptr_t)settable.fn);
    else
        std::cout << "[luau] luaV_settable not found\n";

    StateSlots slots = findStateSlots(ns, full, step);
    if (slots.ok) {
        put("ScriptContext::LuaState", slots.main);
        put("ScriptContext::LuaState2", slots.main);
        put("ScriptContext::LuaStateMain", slots.main);
        put("ScriptContext::LuaStateAlt", slots.core);
        put("ScriptContext::LuaStateCore", slots.core);
    } else {
        std::cout << "[luau] ScriptContext lua state slots not found\n";
    }

    // Every setgc offset must resolve: a missing field aborts the dump instead
    // of silently shrinking the regenerated offsets.hpp.
    static const char* const required[] = {
        "LuaState::Global",
        "Luau::luaV_settable",
        "LuauGlobal::GCthreshold",
        "LuauGlobal::currentwhite",
        "LuauGlobal::dummynode",
        "LuauGlobal::gcopages",
        "LuauGlobal::gcopages_domain_count",
        "LuauGlobal::gcopages_domain_stride",
        "LuauGlobal::gcopages_domains",
        "LuauGlobal::gcopages_large",
        "LuauGlobal::gcpause",
        "LuauGlobal::gcstate",
        "LuauGlobal::gcstepmul",
        "LuauGlobal::gcstepsize",
        "LuauGlobal::gray",
        "LuauGlobal::grayagain",
        "LuauGlobal::mainthread",
        "LuauGlobal::page_next_all",
        "LuauGlobal::page_next_free",
        "LuauGlobal::strt_hash",
        "LuauGlobal::strt_size",
        "LuauGlobal::totalbytes",
        "LuauGlobal::weak",
        "LuauObject::marked",
        "LuauObject::memcat",
        "LuauObject::node_key",
        "LuauObject::node_keytt",
        "LuauObject::node_size",
        "LuauObject::page_block",
        "LuauObject::page_data",
        "LuauObject::page_next",
        "LuauObject::page_size",
        "LuauObject::string_data",
        "LuauObject::string_len",
        "LuauObject::table_array",
        "LuauObject::table_gclist",
        "LuauObject::table_lsz",
        "LuauObject::table_node",
        "LuauObject::table_sizearray",
        "LuauObject::tt",
        "LuauObject::tv_tt",
        "ScriptContext::LuaState",
        "ScriptContext::LuaState2",
        "ScriptContext::LuaStateAlt",
        "ScriptContext::LuaStateCore",
        "ScriptContext::LuaStateMain",
    };
    for (const char* name : required)
        dump::get(name);
}

} // namespace arm64
