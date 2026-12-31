// External Luau GC heap scanner, ported from Windows Ardvark's setgc
// (reference/Ardvark/src/src/features/lua/vm/LuaGcExt.cpp). It reads the game
// heap through the same GC offsets the dumper produces, so setgc works without
// running code inside Roblox: every matching table node is overwritten in
// place.
#include "dm.hpp"
#include <mach-o/loader.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace luagc {
namespace {

using uptr = uintptr_t;

constexpr uint8_t ttString = 5;
constexpr uint8_t ttTable = 6;
constexpr uint8_t ttProto = 14;
constexpr int32_t tvBool = 1;
constexpr int32_t tvNumber = 3;
constexpr int32_t tvString = 5;
constexpr uint8_t ttThread = 9;

struct Page {
    uptr addr = 0;
    uint32_t size = 0;
    uint32_t block = 0;
};

struct Table {
    uptr node = 0;
    uptr array = 0;
    int32_t sizearray = 0;
    uint8_t lsz = 0;
};

bool plausible(uptr addr) {
    return memory::valid(addr);
}

bool readBytes(uptr addr, void* out, size_t size) {
    return memory::read(addr, out, size);
}

template <class T>
bool read(uptr addr, T& out) {
    return readBytes(addr, &out, sizeof(T));
}

bool writeBytes(uptr addr, const void* in, size_t size) {
    return memory::write(addr, in, size);
}

uptr u64(const uint8_t* b) {
    uptr v = 0;
    std::memcpy(&v, b, 8);
    return v;
}

// Main image range (base .. end of the last LC_SEGMENT_64), used to reject the
// dummynode sentinel and other in-module pointers as table node arrays.
uptr moduleEnd() {
    static std::mutex lock;
    static uptr cachedBase = 0;
    static uptr cachedEnd = 0;

    uptr base = memory::base();
    if (!plausible(base))
        return 0;

    std::lock_guard hold(lock);
    if (cachedBase == base && cachedEnd > base)
        return cachedEnd;

    mach_header_64 header{};
    if (!readBytes(base, &header, sizeof(header)) || header.magic != MH_MAGIC_64)
        return 0;

    if (header.sizeofcmds == 0 || header.sizeofcmds > 0x100000)
        return 0;

    std::vector<uint8_t> cmds(header.sizeofcmds);
    if (!readBytes(base + sizeof(header), cmds.data(), cmds.size()))
        return 0;

    uptr end = base;
    size_t at = 0;
    for (uint32_t i = 0; i < header.ncmds && at + sizeof(load_command) <= cmds.size(); i++) {
        load_command cmd{};
        std::memcpy(&cmd, cmds.data() + at, sizeof(cmd));
        if (cmd.cmdsize < sizeof(load_command) || at + cmd.cmdsize > cmds.size())
            break;
        if (cmd.cmd == LC_SEGMENT_64 && cmd.cmdsize >= sizeof(segment_command_64)) {
            segment_command_64 seg{};
            std::memcpy(&seg, cmds.data() + at, sizeof(seg));
            if (seg.vmaddr >= base && seg.vmsize && seg.vmaddr <= UINTPTR_MAX - seg.vmsize) {
                uptr segEnd = (uptr)(seg.vmaddr + seg.vmsize);
                if (segEnd > end)
                    end = segEnd;
            }
        }
        at += cmd.cmdsize;
    }
    cachedBase = base;
    cachedEnd = end;
    return end;
}

bool inModule(uptr addr) {
    uptr base = memory::base();
    uptr end = moduleEnd();
    return base && end > base && addr >= base && addr < end;
}

// A lua_State (thread) is valid when its LuauGlobal points back to it through
// mainthread. Short windows keep the validation cheap on random heap data.
bool vmOk(uptr cand, uptr& global) {
    if (!plausible(cand))
        return false;

    uint8_t tt = 0;
    if (!read(cand + Offsets::LuauObject::tt, tt) || tt != ttThread)
        return false;

    const uptr offsets[] = {
        0x8, 0x18, 0x20, 0x28, 0x30, Offsets::LuaState::Global,
        0x40, 0x48, 0x50, 0x58, 0x60, 0x68, 0x70, 0x78, 0x80, 0x88, 0x90
    };
    for (uptr off : offsets) {
        uptr g = 0, main = 0;
        if (!read(cand + off, g) || !plausible(g))
            continue;
        if (read(g + Offsets::LuauGlobal::mainthread, main) && main == cand) {
            global = g;
            return true;
        }
    }
    return false;
}

// ScriptContext stores its lua_State pointers XOR-encoded with the address of
// the slot itself.
uptr decodeState(uptr field, uint64_t enc) {
    const uint64_t key = (uint32_t)field;
    return (uptr)(enc ^ (key | (key << 32)));
}

bool takeVm(uptr kid, uptr& vm, uptr& global) {
    if (instance::className(kid) != "ScriptContext")
        return false;

    const uptr slots[] = { Offsets::ScriptContext::LuaStateMain, Offsets::ScriptContext::LuaStateCore };
    for (uptr slot : slots) {
        uint64_t enc = 0;
        if (!read(kid + slot, enc) || !enc)
            continue;
        const uptr cands[] = {
            decodeState(kid + slot, enc),
            (uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32)),
            (uptr)enc
        };
        for (uptr cand : cands) {
            if (!vmOk(cand, global))
                continue;
            vm = cand;
            return true;
        }
    }
    return false;
}

void addGlobal(uptr cand, std::vector<uptr>& globals) {
    uptr global = 0;
    if (!vmOk(cand, global))
        return;
    if (std::find(globals.begin(), globals.end(), global) == globals.end())
        globals.push_back(global);
}

void scanWrapper(uptr base, uptr span, std::vector<uptr>& globals) {
    if (!plausible(base))
        return;
    for (uptr off = 0; off < span; off += 8) {
        uint64_t enc = 0;
        if (!read(base + off, enc) || !enc)
            continue;
        addGlobal((uptr)enc, globals);
        addGlobal((uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32)), globals);
    }
}

// Roblox runs game scripts in parallel Luau Actor VMs. ScriptContext keeps a
// small vector of Actor VM objects; each VM object stores its lua_State
// XOR-encoded with the address of the field. Find every such state so setgc
// reaches tables created by game scripts, not only CoreScripts.
void scanActorVms(uptr sc, std::vector<uptr>& globals) {
    constexpr uptr kSpan = 0x10000;
    constexpr size_t kChunk = 0x1000;
    std::vector<uint8_t> block;
    block.reserve(kSpan);
    for (uptr off = 0; off < kSpan; off += kChunk) {
        uint8_t chunk[kChunk];
        if (readBytes(sc + off, chunk, sizeof(chunk)))
            block.insert(block.end(), chunk, chunk + sizeof(chunk));
        else
            block.resize(block.size() + sizeof(chunk), 0);
    }
    auto q = [&](size_t off) {
        uptr v = 0;
        std::memcpy(&v, block.data() + off, 8);
        return v;
    };

    std::unordered_set<uptr> seenVm;
    int scanned = 0;
    for (size_t off = 0; off + 24 <= block.size(); off += 8) {
        const uptr b = q(off), e = q(off + 8), c = q(off + 16);
        if (!plausible(b) || !plausible(e) || e <= b || e - b > 0x400 || ((e - b) % 8))
            continue;
        if (!plausible(c) || c < e || c - b > 0x800)
            continue;
        for (uptr cur = b; cur < e; cur += 8) {
            uptr vm = 0;
            if (!read(cur, vm) || !plausible(vm) || !seenVm.insert(vm).second)
                continue;
            if (++scanned > 512)
                return;
            for (uptr voff = 0; voff < 0x200; voff += 8) {
                uint64_t enc = 0;
                if (!read(vm + voff, enc) || !enc)
                    continue;
                const uptr cands[] = {
                    decodeState(vm + voff, enc),
                    (uptr)enc,
                    (uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32))
                };
                for (uptr cand : cands) {
                    uptr g = 0;
                    if (!vmOk(cand, g))
                        continue;
                    if (std::find(globals.begin(), globals.end(), g) == globals.end())
                        globals.push_back(g);
                }
            }
        }
    }
}

void pushVm(uptr kid, std::vector<uptr>& globals) {
    if (instance::className(kid) != "ScriptContext")
        return;

    const uptr slots[] = { Offsets::ScriptContext::LuaStateMain, Offsets::ScriptContext::LuaStateCore };
    for (uptr slot : slots) {
        uint64_t enc = 0;
        if (!read(kid + slot, enc) || !enc)
            continue;
        const uptr cands[] = {
            decodeState(kid + slot, enc),
            (uptr)enc,
            (uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32))
        };
        for (uptr cand : cands) {
            addGlobal(cand, globals);
            scanWrapper(cand, 0x100, globals);
        }
    }

    std::unordered_set<uptr> visited;
    std::vector<uptr> todo;
    for (uptr off = 0; off < 0x2000; off += 8) {
        uint64_t enc = 0;
        if (!read(kid + off, enc) || !enc)
            continue;
        const uptr cands[] = {
            decodeState(kid + off, enc),
            (uptr)enc,
            (uptr)((uint32_t)enc ^ (uint32_t)(enc >> 32))
        };
        for (uptr cand : cands) {
            if (!plausible(cand))
                continue;
            uptr global = 0;
            if (vmOk(cand, global)) {
                if (std::find(globals.begin(), globals.end(), global) == globals.end())
                    globals.push_back(global);
                continue;
            }
            if (todo.size() < 256 && visited.insert(cand).second)
                todo.push_back(cand);
        }
    }

    for (size_t i = 0; i < todo.size() && i < 256; ++i) {
        uptr member = todo[i];
        scanWrapper(member, 0x100, globals);
        std::vector<uptr> nested;
        for (uptr off = 0; off < 0x100 && nested.size() < 32; off += 8) {
            uint64_t enc = 0;
            if (!read(member + off, enc) || !enc)
                continue;
            uptr cand = (uptr)enc;
            if (cand != member && plausible(cand))
                nested.push_back(cand);
        }
        for (uptr inner : nested) {
            uptr global = 0;
            if (vmOk(inner, global) && std::find(globals.begin(), globals.end(), global) == globals.end())
                globals.push_back(global);
        }
    }

    scanActorVms(kid, globals);
}

std::vector<uptr> findGlobals() {
    std::vector<uptr> globals;
    uptr game = gov::game(memory::base());
    if (!plausible(game))
        return globals;

    std::vector<uptr> kids = instance::children(game);
    for (uptr kid : kids) {
        pushVm(kid, globals);
        std::vector<uptr> sub = instance::children(kid);
        for (uptr child : sub)
            pushVm(child, globals);
    }

    if (globals.empty()) {
        for (uptr kid : kids) {
            uptr vm = 0, global = 0;
            if (takeVm(kid, vm, global)) {
                globals.push_back(global);
                break;
            }
        }
    }
    return globals;
}

bool globalValid(uptr g) {
    uptr main = 0;
    if (!plausible(g) || !read(g + Offsets::LuauGlobal::mainthread, main))
        return false;
    uptr back = 0;
    return vmOk(main, back) && back == g;
}

// The ScriptContext scan is cached per (pid, game) and re-validated on every
// use, so a recreated lua_State or a new place is picked up automatically.
std::mutex cacheLock;
pid_t cachePid = 0;
uptr cacheGame = 0;
std::vector<uptr> cacheGlobals;
std::chrono::steady_clock::time_point cacheScanned{};

bool sameGlobals(const std::vector<uptr>& left, const std::vector<uptr>& right) {
    if (left.size() != right.size())
        return false;
    for (uptr g : left) {
        if (std::find(right.begin(), right.end(), g) == right.end())
            return false;
    }
    return true;
}

std::vector<uptr> globals() {
    uptr game = gov::game(memory::base());
    pid_t pid = memory::machPid();
    std::lock_guard hold(cacheLock);
    const auto now = std::chrono::steady_clock::now();
    if (game && cacheGame == game && cachePid == pid && !cacheGlobals.empty()) {
        bool valid = true;
        for (uptr g : cacheGlobals)
            valid &= globalValid(g);
        if (valid) {
            // Actor VMs can appear or vanish while a place is running. Rescan
            // ScriptContext now and then so new game VMs are picked up even
            // when the cached globals still look valid.
            if (now - cacheScanned >= std::chrono::milliseconds(2000)) {
                std::vector<uptr> fresh = findGlobals();
                cacheScanned = now;
                if (!fresh.empty())
                    cacheGlobals = std::move(fresh);
            }
            return cacheGlobals;
        }
    }
    cachePid = pid;
    cacheGame = game;
    cacheGlobals = findGlobals();
    cacheScanned = now;
    return cacheGlobals;
}

bool readPage(uptr addr, Page& page, uptr (&links)[4]) {
    uint8_t h[0x48]{};
    if (!plausible(addr) || !readBytes(addr, h, sizeof(h)))
        return false;

    int32_t size = 0, block = 0;
    std::memcpy(&size, h + Offsets::LuauObject::page_size, 4);
    std::memcpy(&block, h + Offsets::LuauObject::page_block, 4);
    const int32_t data = (int32_t)Offsets::LuauObject::page_data;
    if (size < 0x40 || size > 0x10000000 || block < 16 || block > size - data)
        return false;
    if ((size - data) / block < 1)
        return false;

    page.size = (uint32_t)size;
    page.block = (uint32_t)block;
    std::memcpy(links, h, sizeof(links));
    page.addr = addr;
    return true;
}

std::vector<Page> pages(uptr global) {
    std::vector<Page> out;
    std::unordered_set<uptr> seen;
    std::vector<uptr> todo;
    auto consider = [&](uptr addr) {
        if (plausible(addr))
            todo.push_back(addr);
    };

    uptr head[0x300 / 8]{};
    if (readBytes(global, head, sizeof(head))) {
        for (uptr p : head)
            consider(p);
    }

    auto walkRoot = [&](uptr root) {
        uptr p = 0;
        if (!read(global + root, p))
            return;
        std::unordered_set<uptr> hops;
        for (int i = 0; i < 20000 && plausible(p); ++i) {
            if (!hops.insert(p).second)
                break;
            consider(p);
            uptr next = 0;
            if (!read(p + Offsets::LuauGlobal::page_next_all, next) || next == p)
                break;
            p = next;
        }
    };

    walkRoot(Offsets::LuauGlobal::gcopages);
    walkRoot(Offsets::LuauGlobal::gcopages_large);
    for (uptr i = 0; i < (uptr)Offsets::LuauGlobal::gcopages_domain_count; ++i)
        walkRoot(Offsets::LuauGlobal::gcopages_domains + i * Offsets::LuauGlobal::gcopages_domain_stride);

    while (!todo.empty()) {
        uptr addr = todo.back();
        todo.pop_back();
        Page page{};
        uptr links[4]{};
        if (!seen.insert(addr).second || !readPage(addr, page, links))
            continue;
        out.push_back(page);
        for (uptr link : links) {
            if (link)
                consider(link);
        }
    }
    return out;
}

// Parse a 0x30-byte table header. The page scanner (tableFromBlock) rejects
// the shared in-module dummy node that hash-empty tables point at; zeroRecoil
// accepts it with allowDummy and then skips the hash-node walk.
bool parseTable(const uint8_t* b, Table& t, bool allowDummy) {
    if (b[Offsets::LuauObject::tt] != ttTable)
        return false;
    t.lsz = b[Offsets::LuauObject::table_lsz];
    if (t.lsz > 18)
        return false;
    std::memcpy(&t.sizearray, b + Offsets::LuauObject::table_sizearray, 4);
    std::memcpy(&t.node, b + Offsets::LuauObject::table_node, 8);
    std::memcpy(&t.array, b + Offsets::LuauObject::table_array, 8);
    if (t.sizearray < 0 || t.sizearray > 1000000)
        return false;
    if (inModule(t.node))
        return allowDummy && t.lsz == 0;
    if (!plausible(t.node) || (t.node & 7))
        return false;
    return true;
}

bool tableFromBlock(const uint8_t* b, Table& t) {
    return parseTable(b, t, false);
}

bool readNodes(const Table& t, std::vector<uint8_t>& out) {
    out.clear();
    if (!plausible(t.node))
        return true;
    const size_t size = (size_t)Offsets::LuauObject::node_size << t.lsz;
    if (size == 0 || size > ((size_t)Offsets::LuauObject::node_size << 18))
        return false;
    out.resize(size);
    return readBytes(t.node, out.data(), size);
}

bool readTstring(uptr ts, std::string& out) {
    uint32_t len = 0;
    if (!plausible(ts) || !read(ts + Offsets::LuauObject::string_len, len) || len > 0x10000)
        return false;
    out.resize(len);
    return len == 0 || readBytes(ts + Offsets::LuauObject::string_data, out.data(), len);
}

std::vector<Page> allPages() {
    std::vector<Page> out;
    const std::vector<uptr> list = globals();
    std::unordered_set<uptr> seen;
    for (uptr g : list) {
        for (const Page& p : pages(g)) {
            if (seen.insert(p.addr).second)
                out.push_back(p);
        }
    }
    return out;
}

} // namespace

namespace {

struct Hit {
    uptr table = 0;
    uptr node = 0;
    uptr slot = 0;
    uptr keyStr = 0;
    uptr page = 0;
    uint8_t lsz = 0;
    // Deep root found since the last validateAndWrite(): zero it right away.
    bool fresh = false;
};

struct Entry {
    std::string key;
    bool isBool = false;
    double num = 0;
    bool flag = false;
    bool deep = false;
    bool matchOnly = false;
    std::vector<Hit> hits;
};

struct PageHdr {
    uint32_t size = 0;
    uint32_t block = 0;
    uptr freeList = 0;
    int32_t freeNext = 0;
    uint32_t busy = 0;
};

struct PageSnap {
    uptr addr = 0;
    uint32_t size = 0;
    uint64_t sig = 0;
    bool hasData = false;
    std::vector<uint64_t> hashes;
};

struct Watch {
    uptr table = 0;
    uptr page = 0;
    uint64_t sig = 0;
    uint8_t lsz = 0;
    int64_t expires = 0;
};

struct HeadSnap {
    uptr g = 0;
    std::vector<uint64_t> qwords;
};

struct SetCache {
    pid_t pid = 0;
    uptr base = 0;
    uptr game = 0;
    bool init = false;
    bool needText = true;
    bool requireAll = false;
    std::vector<uptr> globals;
    std::vector<Entry> entries;
    std::unordered_map<uptr, int> ptrToItem;
    std::unordered_map<uptr, PageSnap> pages;
    std::unordered_map<uptr, Watch> watch;
    std::vector<HeadSnap> heads;
    std::vector<uptr> chainHeads;
    std::chrono::steady_clock::time_point lastFull{};
    std::chrono::steady_clock::time_point lastBfs{};
    std::chrono::steady_clock::time_point lastText{};
    // Counts validateAndWrite() calls; rotates the deep-root refresh slice.
    uint64_t deepPass = 0;
    // Write counters for diagnostics (see stats()).
    uint64_t wroteLast = 0;
    uint64_t wroteTotal = 0;
    uint64_t valueOkLast = 0;
    uint64_t deepZeroedLast = 0;
    uint64_t deepZeroedTotal = 0;
};

std::mutex setLock;
std::vector<SetCache> setCaches;

bool sameItems(const std::vector<Entry>& entries, const std::vector<Item>& items) {
    if (entries.size() != items.size())
        return false;
    for (size_t i = 0; i < items.size(); ++i) {
        const Entry& e = entries[i];
        const Item& it = items[i];
        if (e.key != it.key || e.isBool != it.isBool || e.flag != it.flag || e.deep != it.deep ||
            e.matchOnly != it.matchOnly)
            return false;
        if (!it.isBool && e.num != it.num)
            return false;
    }
    return true;
}

bool readHdr(uptr addr, PageHdr& h) {
    uint8_t b[0x40];
    if (!plausible(addr) || !readBytes(addr, b, sizeof(b)))
        return false;
    std::memcpy(&h.size, b + 0x20, 4);
    std::memcpy(&h.block, b + 0x24, 4);
    std::memcpy(&h.freeList, b + 0x28, 8);
    std::memcpy(&h.freeNext, b + 0x30, 4);
    std::memcpy(&h.busy, b + 0x34, 4);
    if (h.size < 0x40 || h.size > 0x10000000)
        return false;
    if (h.block < 16 || h.block > h.size - 0x40)
        return false;
    if ((h.size - 0x40) / h.block < 1)
        return false;
    return true;
}

uint64_t pageSig(const PageHdr& h) {
    uint64_t x = (uint64_t)h.freeList;
    x ^= ((uint64_t)(uint32_t)h.freeNext << 32) ^ ((uint64_t)h.busy << 7) ^ ((uint64_t)h.block << 3) ^ ((uint64_t)h.size << 17);
    x *= 0x9e3779b97f4a7c15ull;
    return x ^ (x >> 29);
}

// Hash only the parts of a table block that change its key layout. The GC
// mark and gclist fields change on almost every collection and are ignored.
uint64_t blockSig(const uint8_t* b) {
    uint64_t h = 1469598103934665603ull;
    auto add = [&](const uint8_t* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    };
    if (b[Offsets::LuauObject::tt] == ttTable) {
        add(b, 1);
        add(b + 4, 12);
        add(b + 0x10, 8);
        add(b + 0x20, 16);
    } else {
        add(b, 0x30);
    }
    return h;
}

void collectKeyString(SetCache& c, const std::vector<Item>& items, uptr addr, const uint8_t* b, uint32_t block) {
    const size_t data = Offsets::LuauObject::string_data;
    if (block < data + 1)
        return;
    uint32_t len = 0;
    std::memcpy(&len, b + Offsets::LuauObject::string_len, 4);
    if (!len || len > block - data)
        return;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].key.size() == len && std::memcmp(b + data, items[i].key.data(), len) == 0) {
            c.ptrToItem[addr] = (int)i;
            return;
        }
    }
}

bool allKeysKnown(const SetCache& c, const std::vector<Item>& items) {
    std::vector<char> seen(items.size(), 0);
    for (const auto& kv : c.ptrToItem) {
        if (kv.second >= 0 && (size_t)kv.second < items.size())
            seen[(size_t)kv.second] = 1;
    }
    for (char v : seen) {
        if (!v)
            return false;
    }
    return true;
}

void removeTableHits(SetCache& c, uptr table) {
    for (Entry& e : c.entries) {
        auto& hits = e.hits;
        hits.erase(std::remove_if(hits.begin(), hits.end(), [&](const Hit& h) { return h.table == table; }), hits.end());
    }
}

void removePageHits(SetCache& c, uptr page) {
    for (Entry& e : c.entries) {
        auto& hits = e.hits;
        hits.erase(std::remove_if(hits.begin(), hits.end(), [&](const Hit& h) { return h.page == page; }), hits.end());
    }
    for (auto it = c.watch.begin(); it != c.watch.end();) {
        if (it->second.page == page)
            it = c.watch.erase(it);
        else
            ++it;
    }
}

// True when the table has a valid hit for every item of the list. Always true
// for plain lists; in requireAll mode a table with only some of the keys keeps
// getting watched so keys added right after creation are picked up.
bool tableComplete(const SetCache& c, uptr table) {
    if (!c.requireAll)
        return true;
    size_t matched = 0;
    for (const Entry& e : c.entries) {
        for (const Hit& h : e.hits) {
            if (h.table == table) {
                ++matched;
                break;
            }
        }
    }
    return matched == c.entries.size();
}

// New tables are watched for a short time so a table that is created empty
// and filled a few instructions later is still found immediately.
void addWatch(SetCache& c, uptr table, uptr page, const uint8_t* block, int64_t nowMs) {
    if (block[Offsets::LuauObject::tt] != ttTable)
        return;
    const uint8_t lsz = block[Offsets::LuauObject::table_lsz];
    if (lsz > 18)
        return;
    Watch w;
    w.table = table;
    w.page = page;
    w.sig = blockSig(block);
    w.lsz = lsz;
    w.expires = nowMs + 1200;
    c.watch[table] = w;
    if (c.watch.size() <= 512)
        return;
    // Evict the oldest entry, never the table just added.
    auto victim = c.watch.end();
    for (auto it = c.watch.begin(); it != c.watch.end(); ++it) {
        if (it->first == table)
            continue;
        if (victim == c.watch.end() || it->second.expires < victim->second.expires)
            victim = it;
    }
    if (victim != c.watch.end())
        c.watch.erase(victim);
}

// Zero the recoil impulse inside a table stored under the "recoil" key. A
// recoil table holds camera, rotation and translation sections; every axis
// holds layer tables {damping, speed, impulseMean, impulseVariance}. The kick
// the player sees is the impulse, so slots 3 and 4 are set to 0. Damping,
// speed and delays stay intact, so the recoil springs stay valid.
//
// Luau tables with an empty hash part (every axis table, and every layer
// tuple) keep the shared dummy node pointer inside the Roblox module.
// parseTable() accepts that dummy node for them and their hash-node walk is
// skipped; only the array part is read.
// Returns how many impulse slots were written to 0.
int zeroRecoil(uptr root) {
    std::unordered_set<uptr> seen;
    std::vector<uptr> todo;
    todo.push_back(root);
    int tables = 0;
    int zeroed = 0;
    while (!todo.empty() && tables < 1024) {
        const uptr addr = todo.back();
        todo.pop_back();
        if (!plausible(addr) || !seen.insert(addr).second)
            continue;
        uint8_t b[0x30];
        Table t{};
        if (!readBytes(addr, b, sizeof(b)) || !parseTable(b, t, true))
            continue;
        ++tables;
        if (t.sizearray > 0 && t.sizearray <= 16) {
            const size_t count = (size_t)t.sizearray;
            uint8_t arr[16 * 16];
            if (plausible(t.array) && readBytes(t.array, arr, count * 16)) {
                bool layer = count == 4;
                for (size_t i = 0; i < 4 && layer; ++i) {
                    int32_t vtt = 0;
                    std::memcpy(&vtt, arr + i * 16 + 12, 4);
                    layer = (vtt & 0xF) == tvNumber;
                }
                if (layer) {
                    for (size_t i = 2; i < 4; ++i) {
                        double cur = 0;
                        std::memcpy(&cur, arr + i * 16, 8);
                        if (cur == 0.0)
                            continue;
                        // Recheck the table and the slot right before the write
                        // so a block freed or reused by GC after the bulk read
                        // is skipped.
                        uint8_t hdr[0x30];
                        Table now{};
                        if (!readBytes(addr, hdr, sizeof(hdr)) || !parseTable(hdr, now, true) ||
                            now.lsz != t.lsz || now.sizearray != 4 || now.node != t.node || now.array != t.array)
                            continue;
                        uint8_t slot[16];
                        if (!readBytes(t.array + (uptr)i * 16, slot, sizeof(slot)))
                            continue;
                        int32_t tag = 0;
                        double live = 0;
                        std::memcpy(&tag, slot + 12, 4);
                        std::memcpy(&live, slot, 8);
                        if ((tag & 0xF) != tvNumber || live == 0.0)
                            continue;
                        const double zero = 0.0;
                        if (writeBytes(t.array + (uptr)i * 16, &zero, sizeof(zero)))
                            ++zeroed;
                    }
                }
                for (size_t i = 0; i < count; ++i) {
                    int32_t vtt = 0;
                    std::memcpy(&vtt, arr + i * 16 + 12, 4);
                    if ((vtt & 0xF) != ttTable)
                        continue;
                    uptr child = 0;
                    std::memcpy(&child, arr + i * 16, 8);
                    if (child)
                        todo.push_back(child);
                }
            }
        }
        // Dummy nodes (inside the module) have no hash entries to walk.
        std::vector<uint8_t> nodes;
        if (inModule(t.node) || !readNodes(t, nodes))
            continue;
        for (size_t o = 0; o + Offsets::LuauObject::node_size <= nodes.size(); o += Offsets::LuauObject::node_size) {
            int32_t vtt = 0;
            std::memcpy(&vtt, &nodes[o + Offsets::LuauObject::tv_tt], 4);
            if ((vtt & 0xF) != ttTable)
                continue;
            const uptr child = u64(&nodes[o]);
            if (child)
                todo.push_back(child);
        }
    }
    return zeroed;
}

int scanTable(SetCache& c, const std::vector<Item>& items, uptr tableAddr, uptr pageAddr, const uint8_t* block,
    bool allowText, std::unordered_map<uptr, std::string>* textCache, bool verifyBlock) {
    Table t{};
    if (!tableFromBlock(block, t))
        return 0;
    std::vector<uint8_t> nodes;
    if (!readNodes(t, nodes))
        return 0;
    if (verifyBlock) {
        uint8_t after[0x30];
        if (!readBytes(tableAddr, after, sizeof(after)))
            return 0;
        Table t2{};
        if (!tableFromBlock(after, t2) || t2.node != t.node || t2.lsz != t.lsz)
            return 0;
    }
    const size_t count = items.size();
    int found = 0;
    for (size_t o = 0; o + Offsets::LuauObject::node_size <= nodes.size(); o += Offsets::LuauObject::node_size) {
        if ((nodes[o + Offsets::LuauObject::node_keytt] & 0xF) != tvString)
            continue;
        const uptr ks = u64(&nodes[o + Offsets::LuauObject::node_key]);
        int ki = -1;
        auto pit = c.ptrToItem.find(ks);
        if (pit != c.ptrToItem.end() && pit->second >= 0 && (size_t)pit->second < count)
            ki = pit->second;
        if (ki < 0 && allowText) {
            std::string txt;
            bool have = false;
            if (textCache) {
                auto it = textCache->find(ks);
                if (it != textCache->end()) {
                    txt = it->second;
                    have = true;
                } else if (readTstring(ks, txt)) {
                    have = true;
                    if (textCache->size() < 200000)
                        textCache->emplace(ks, txt);
                }
            } else {
                have = readTstring(ks, txt);
            }
            if (have) {
                for (size_t i = 0; i < count; ++i) {
                    if (items[i].key == txt) {
                        ki = (int)i;
                        c.ptrToItem[ks] = ki;
                        break;
                    }
                }
            }
        }
        if (ki < 0)
            continue;
        int32_t vtt = 0;
        std::memcpy(&vtt, &nodes[o + Offsets::LuauObject::tv_tt], 4);
        const int kind = vtt & 0xF;
        const Item& it = items[(size_t)ki];
        if (it.deep) {
            // Record the table root as a hit: validateAndWrite() zeroes it on
            // every call, so an impulse the game rewrites (or a table re-created
            // in place) stays zeroed.
            if (kind != ttTable)
                continue;
            Hit h;
            h.table = tableAddr;
            h.node = t.node;
            h.slot = t.node + o;
            h.keyStr = ks;
            h.page = pageAddr;
            h.lsz = t.lsz;
            h.fresh = true;
            c.entries[(size_t)ki].hits.push_back(h);
            ++found;
            continue;
        }
        if ((it.isBool && kind == tvBool) || (!it.isBool && kind == tvNumber)) {
            Hit h;
            h.table = tableAddr;
            h.node = t.node;
            h.slot = t.node + o;
            h.keyStr = ks;
            h.page = pageAddr;
            h.lsz = t.lsz;
            c.entries[(size_t)ki].hits.push_back(h);
            ++found;
        }
    }
    return found;
}

void rebuild(SetCache& c, const std::vector<Item>& items, pid_t pid, uptr base, uptr game, bool requireAll, Progress* progress) {
    if (progress)
        progress->reset();
    c = SetCache{};
    c.pid = pid;
    c.base = base;
    c.game = game;
    c.requireAll = requireAll;
    for (const Item& item : items) {
        Entry e;
        e.key = item.key;
        e.isBool = item.isBool;
        e.num = item.num;
        e.flag = item.flag;
        e.deep = item.deep;
        e.matchOnly = item.matchOnly;
        c.entries.push_back(std::move(e));
    }
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    c.globals = globals();
    c.lastFull = std::chrono::steady_clock::now();
    c.lastBfs = c.lastFull;
    c.lastText = c.lastFull;
    c.init = true;
    for (uptr g : c.globals) {
        uptr head = 0;
        read(g + Offsets::LuauGlobal::gcopages, head);
        c.chainHeads.push_back(head);
    }
    if (c.globals.empty())
        return;

    const std::vector<Page> list = allPages();
    // One extra step is the write phase that follows the page scan, so the bar
    // never shows 100% before the values are written.
    const int steps = static_cast<int>(list.size()) + 1;
    std::unordered_map<uptr, std::string> textCache;
    std::vector<uint8_t> buf;
    const size_t dataOff = Offsets::LuauObject::page_data;
    for (size_t pi = 0; pi < list.size(); ++pi) {
        const Page& pg = list[pi];
        if (progress)
            progress->set(static_cast<int>(pi) + 1, steps);
        if (pg.block != 0x30)
            continue;
        if (pg.size <= dataOff || pg.size > 0x400000)
            continue;
        const size_t count = (pg.size - dataOff) / pg.block;
        if (count < 1 || count > 0x20000)
            continue;
        PageHdr before{};
        const bool beforeOk = readHdr(pg.addr, before) && before.block == 0x30;
        buf.resize(count * pg.block);
        if (!readBytes(pg.addr + dataOff, buf.data(), buf.size()))
            continue;
        PageSnap snap;
        snap.addr = pg.addr;
        snap.size = pg.size;
        snap.hashes.assign(count, 0);
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* b = buf.data() + i * pg.block;
            const uptr addr = pg.addr + dataOff + i * pg.block;
            snap.hashes[i] = blockSig(b);
            const uint8_t tt = b[Offsets::LuauObject::tt];
            if (tt == ttString)
                collectKeyString(c, items, addr, b, pg.block);
            if (tt == ttTable) {
                const size_t found = scanTable(c, items, addr, pg.addr, b, true, &textCache, false);
                if (c.requireAll && found > 0 && !tableComplete(c, addr))
                    addWatch(c, addr, pg.addr, b, nowMs);
            }
        }
        PageHdr after{};
        if (beforeOk && readHdr(pg.addr, after) && after.block == 0x30 && pageSig(before) == pageSig(after)) {
            snap.sig = pageSig(after);
            snap.hasData = true;
        }
        c.pages.emplace(pg.addr, std::move(snap));
    }
    c.needText = !allKeysKnown(c, items);
}

int validateAndWrite(SetCache& c, const std::vector<Item>& items, int64_t nowMs) {
    int valid = 0;
    c.valueOkLast = 0;
    c.deepZeroedLast = 0;
    std::vector<uptr> deadTables;
    // Writes only when the value read with the node differs, and re-reads the
    // slot right before the write so a slot that changed meanwhile is skipped.
    // Returns 1 when the slot already holds the target, 2 when it was written,
    // 0 when it could not be written.
    auto writeSlot = [](const Hit& h, const Item& it, const uint8_t* node) -> int {
        uint8_t slot[16];
        int32_t tag = 0;
        if (it.isBool) {
            uint32_t cur = 0;
            std::memcpy(&cur, node, 4);
            const uint32_t want = it.flag ? 1u : 0u;
            if ((cur != 0) == (want != 0))
                return 1;
            if (!readBytes(h.slot, slot, sizeof(slot)))
                return 0;
            std::memcpy(&tag, slot + 12, 4);
            if ((tag & 0xF) != tvBool)
                return 0;
            return writeBytes(h.slot, &want, sizeof(want)) ? 2 : 0;
        }
        double cur = 0;
        std::memcpy(&cur, node, 8);
        if (cur == it.num)
            return 1;
        if (!readBytes(h.slot, slot, sizeof(slot)))
            return 0;
        std::memcpy(&tag, slot + 12, 4);
        if ((tag & 0xF) != tvNumber)
            return 0;
        return writeBytes(h.slot, &it.num, sizeof(it.num)) ? 2 : 0;
    };
    // One table header check per table and call, not one per hit. The map
    // keeps the node pointer and lsz it was checked with, so a hit from a
    // rehashed table is still rejected.
    std::unordered_map<uptr, std::pair<uptr, uint8_t>> goodTables;
    std::unordered_set<uptr> badTables;
    // Deep recoil roots: zero fresh roots at once and a rotating 1/8 slice per
    // call, so a root rewritten in place is zeroed again within a few calls
    // without walking every root on every pass.
    constexpr uint64_t kDeepRefresh = 8;
    uint64_t deepSeen = 0;
    int wrote = 0;
    for (size_t i = 0; i < c.entries.size() && i < items.size(); ++i) {
        const Item& it = items[i];
        auto& hits = c.entries[i].hits;
        size_t keep = 0;
        for (size_t k = 0; k < hits.size(); ++k) {
            Hit h = hits[k];
            uint8_t node[0x20];
            bool ok = readBytes(h.slot, node, sizeof(node));
            if (ok) {
                auto gt = goodTables.find(h.table);
                if (gt != goodTables.end()) {
                    if (gt->second.first != h.node || gt->second.second != h.lsz)
                        ok = false;
                } else if (badTables.count(h.table)) {
                    ok = false;
                } else {
                    uint8_t tb[0x30];
                    Table owner{};
                    if (readBytes(h.table, tb, sizeof(tb)) && tableFromBlock(tb, owner) &&
                        owner.node == h.node && owner.lsz == h.lsz)
                        goodTables.emplace(h.table, std::make_pair(h.node, h.lsz));
                    else {
                        badTables.insert(h.table);
                        ok = false;
                    }
                }
            }
            if (ok) {
                if ((node[Offsets::LuauObject::node_keytt] & 0xF) != tvString)
                    ok = false;
                uptr ks = 0;
                std::memcpy(&ks, &node[Offsets::LuauObject::node_key], 8);
                if (ks != h.keyStr)
                    ok = false;
                int32_t vtt = 0;
                std::memcpy(&vtt, &node[Offsets::LuauObject::tv_tt], 4);
                const int kind = vtt & 0xF;
                if (ok && (it.deep ? kind != ttTable : (it.isBool ? kind != tvBool : kind != tvNumber)))
                    ok = false;
                if (ok) {
                    // The key text is rechecked once per key pointer at the
                    // start of incremental(); here the node key pointer only
                    // has to still map to this item.
                    auto pit = c.ptrToItem.find(h.keyStr);
                    if (pit == c.ptrToItem.end() || pit->second != (int)i)
                        ok = false;
                }
            }
            if (!ok) {
                if (h.table)
                    deadTables.push_back(h.table);
                continue;
            }
            if (!c.requireAll) {
                if (it.deep) {
                    if (h.fresh || ((deepSeen + c.deepPass) % kDeepRefresh) == 0) {
                        h.fresh = false;
                        c.deepZeroedLast += (uint64_t)zeroRecoil(u64(node));
                    }
                    ++deepSeen;
                } else {
                    const int r = writeSlot(h, it, node);
                    if (r)
                        ++c.valueOkLast;
                    if (r == 2)
                        ++wrote;
                }
                ++valid;
            }
            hits[keep++] = h;
        }
        hits.resize(keep);
    }
    c.deepPass++;
    c.wroteLast = (uint64_t)wrote;
    c.wroteTotal += (uint64_t)wrote;
    c.deepZeroedTotal += c.deepZeroedLast;
    if (c.requireAll) {
        // Only tables that matched every key of the list get written.
        std::unordered_map<uptr, size_t> counts;
        for (const Entry& e : c.entries)
            for (const Hit& h : e.hits)
                ++counts[h.table];
        const size_t need = c.entries.size();
        for (size_t i = 0; i < c.entries.size() && i < items.size(); ++i) {
            if (c.entries[i].matchOnly)
                continue;
            const Item& it = items[i];
            for (const Hit& h : c.entries[i].hits) {
                if (!h.table || counts[h.table] != need)
                    continue;
                uint8_t node[0x20];
                if (!readBytes(h.slot, node, sizeof(node)) ||
                    (node[Offsets::LuauObject::node_keytt] & 0xF) != tvString ||
                    u64(&node[Offsets::LuauObject::node_key]) != h.keyStr ||
                    (node[Offsets::LuauObject::tv_tt] & 0xF) != (it.deep ? ttTable : (it.isBool ? tvBool : tvNumber)))
                    continue;
                if (it.deep) {
                    c.deepZeroedLast += (uint64_t)zeroRecoil(u64(node));
                } else {
                    const int r = writeSlot(h, it, node);
                    if (r)
                        ++c.valueOkLast;
                    if (r == 2)
                        ++wrote;
                }
                ++valid;
            }
        }
    }
    std::unordered_set<uptr> seen;
    for (uptr table : deadTables) {
        if (!table || !seen.insert(table).second)
            continue;
        uint8_t b[0x30];
        if (!readBytes(table, b, sizeof(b)) || b[Offsets::LuauObject::tt] != ttTable)
            continue;
        removeTableHits(c, table);
        const size_t found = scanTable(c, items, table, 0, b, c.needText, nullptr, true);
        if (!found || !tableComplete(c, table))
            addWatch(c, table, 0, b, nowMs);
    }
    return valid;
}

int incremental(SetCache& c, const std::vector<Item>& items, int64_t nowMs) {
    if (c.globals.empty())
        return -1;
    if (!sameGlobals(globals(), c.globals))
        return -1;
    for (uptr g : c.globals) {
        if (!globalValid(g))
            return -1;
    }
    const auto nowTp = std::chrono::steady_clock::now();
    if (nowTp - c.lastBfs >= std::chrono::milliseconds(1000)) {
        c.lastBfs = nowTp;
        const std::vector<Page> list = allPages();
        for (const Page& pg : list) {
            if (pg.block != 0x30 || pg.size <= Offsets::LuauObject::page_data || pg.size > 0x400000)
                continue;
            if (c.pages.count(pg.addr))
                continue;
            PageSnap snap;
            snap.addr = pg.addr;
            snap.size = pg.size;
            c.pages.emplace(pg.addr, std::move(snap));
        }
    }
    for (auto it = c.ptrToItem.begin(); it != c.ptrToItem.end();) {
        std::string txt;
        if (it->second < 0 || (size_t)it->second >= items.size() || !readTstring(it->first, txt) || txt != items[it->second].key)
            it = c.ptrToItem.erase(it);
        else
            ++it;
    }
    if (nowTp - c.lastText >= std::chrono::milliseconds(3000)) {
        c.lastText = nowTp;
        c.needText = true;
    }
    c.needText = c.needText || !allKeysKnown(c, items);

    // New table pages are put at the front of page lists in the global, so a
    // cheap diff of the page-list head area finds new 48-byte pages.
    constexpr size_t kHeadStart = 0x60;
    constexpr size_t kHeadLen = 0x3a0;
    constexpr size_t kHeadWords = kHeadLen / 8;
    if (c.heads.size() != c.globals.size()) {
        c.heads.clear();
        for (uptr g : c.globals) {
            HeadSnap hs;
            hs.g = g;
            c.heads.push_back(std::move(hs));
        }
    }
    for (size_t gi = 0; gi < c.globals.size(); ++gi) {
        HeadSnap& hs = c.heads[gi];
        if (hs.g != c.globals[gi]) {
            hs.g = c.globals[gi];
            hs.qwords.clear();
        }
        uint64_t q[kHeadWords];
        if (!readBytes(hs.g + kHeadStart, q, sizeof(q)))
            continue;
        const bool fresh = hs.qwords.size() != kHeadWords;
        if (fresh)
            hs.qwords.assign(q, q + kHeadWords);
        for (size_t w = 0; w < kHeadWords; ++w) {
            if (!fresh && hs.qwords[w] == q[w])
                continue;
            hs.qwords[w] = q[w];
            const uptr v = (uptr)q[w];
            if (!plausible(v) || c.pages.count(v))
                continue;
            PageHdr h{};
            if (readHdr(v, h) && h.block == 0x30) {
                PageSnap snap;
                snap.addr = v;
                snap.size = h.size;
                c.pages.emplace(v, std::move(snap));
            }
        }
    }

    // New GC pages are prepended to allgcopages. A head snapshot only sees the
    // last page when several pages are created between passes, so walk the
    // chain from the current head down to the previous head and add every
    // new 48-byte page at once.
    if (c.chainHeads.size() != c.globals.size())
        c.chainHeads.assign(c.globals.size(), 0);
    for (size_t gi = 0; gi < c.globals.size(); ++gi) {
        uptr head = 0;
        if (!read(c.globals[gi] + Offsets::LuauGlobal::gcopages, head) || !plausible(head))
            continue;
        const uptr oldHead = c.chainHeads[gi];
        if (head == oldHead)
            continue;
        std::unordered_set<uptr> hops;
        uptr p = head;
        uptr lastVisited = 0;
        for (int step = 0; step < 1024 && plausible(p); ++step) {
            if (p == oldHead)
                break;
            if (!hops.insert(p).second)
                break;
            lastVisited = p;
            if (!c.pages.count(p)) {
                PageHdr h{};
                if (readHdr(p, h) && h.block == 0x30) {
                    PageSnap snap;
                    snap.addr = p;
                    snap.size = h.size;
                    c.pages.emplace(p, std::move(snap));
                }
            }
            uptr next = 0;
            if (!read(p + Offsets::LuauGlobal::page_next_all, next) || !next || next == p)
                break;
            p = next;
        }
        // Advance the cursor only to the last page actually visited, so a walk
        // cut by the hop cap resumes from there instead of rescanning the same
        // pages or stalling on an unreachable old head.
        if (lastVisited)
            c.chainHeads[gi] = lastVisited;
    }

    const size_t dataOff = Offsets::LuauObject::page_data;
    std::vector<uint8_t> buf;
    for (auto it = c.pages.begin(); it != c.pages.end();) {
        const uptr p = it->first;
        PageSnap& snap = it->second;
        PageHdr h{};
        if (!readHdr(p, h) || h.block != 0x30) {
            removePageHits(c, p);
            it = c.pages.erase(it);
            continue;
        }
        const uint64_t sig = pageSig(h);
        if (snap.hasData && snap.sig == sig && snap.size == h.size) {
            ++it;
            continue;
        }
        if (h.size <= dataOff) {
            ++it;
            continue;
        }
        const size_t count = (h.size - dataOff) / h.block;
        if (count < 1 || count > 0x20000) {
            ++it;
            continue;
        }
        buf.resize(count * h.block);
        if (!readBytes(p + dataOff, buf.data(), buf.size())) {
            ++it;
            continue;
        }
        PageHdr h2{};
        if (!readHdr(p, h2) || h2.block != 0x30 || pageSig(h2) != sig) {
            ++it;
            continue;
        }
        if (!snap.hasData || snap.hashes.size() != count) {
            if (snap.hasData)
                removePageHits(c, p);
            snap.hashes.assign(count, 0);
        }
        snap.addr = p;
        snap.size = h2.size;
        snap.sig = sig;
        snap.hasData = true;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* b = buf.data() + i * h2.block;
            const uptr addr = p + dataOff + i * h2.block;
            const uint64_t bs = blockSig(b);
            if (snap.hashes[i] == bs)
                continue;
            snap.hashes[i] = bs;
            if (b[Offsets::LuauObject::tt] != ttTable) {
                removeTableHits(c, addr);
                c.watch.erase(addr);
                continue;
            }
            removeTableHits(c, addr);
            c.watch.erase(addr);
            const size_t found = scanTable(c, items, addr, p, b, c.needText, nullptr, true);
            if (!found || !tableComplete(c, addr))
                addWatch(c, addr, p, b, nowMs);
        }
        ++it;
    }

    for (auto it = c.watch.begin(); it != c.watch.end();) {
        Watch& w = it->second;
        if (w.expires < nowMs) {
            it = c.watch.erase(it);
            continue;
        }
        uint8_t b[0x30];
        if (!readBytes(w.table, b, sizeof(b)) || b[Offsets::LuauObject::tt] != ttTable) {
            removeTableHits(c, w.table);
            it = c.watch.erase(it);
            continue;
        }
        const uint64_t bs = blockSig(b);
        if (bs == w.sig) {
            ++it;
            continue;
        }
        Table t{};
        if (!tableFromBlock(b, t)) {
            removeTableHits(c, w.table);
            const uint8_t lsz = b[Offsets::LuauObject::table_lsz];
            if (lsz > 18) {
                it = c.watch.erase(it);
                continue;
            }
            w.sig = bs;
            w.lsz = lsz;
            w.expires = nowMs + 1200;
            ++it;
            continue;
        }
        w.sig = bs;
        w.lsz = t.lsz;
        w.expires = nowMs + 1200;
        removeTableHits(c, w.table);
        const size_t found = scanTable(c, items, w.table, w.page, b, true, nullptr, true);
        if (found && tableComplete(c, w.table)) {
            it = c.watch.erase(it);
            continue;
        }
        ++it;
    }

    const int hits = validateAndWrite(c, items, nowMs);
    c.needText = !allKeysKnown(c, items);
    return hits;
}

} // namespace

int setgc(const std::vector<Item>& items, bool requireAll, Progress* progress) {
    if (items.empty())
        return 0;

    const pid_t pid = memory::machPid();
    const uptr base = memory::base();
    const uptr game = gov::game(base);
    if (!game) {
        if (progress)
            progress->finish();
        return 0;
    }
    std::lock_guard hold(setLock);
    // Every return below ends the pass, so close the progress bar.
    struct Finish {
        Progress* p;
        ~Finish() {
            if (p)
                p->finish();
        }
    } finish{progress};

    setCaches.erase(std::remove_if(setCaches.begin(), setCaches.end(), [&](const SetCache& c) {
        return c.pid != pid || c.base != base || c.game != game;
    }), setCaches.end());

    SetCache* cache = nullptr;
    for (SetCache& c : setCaches) {
        if (c.requireAll == requireAll && sameItems(c.entries, items)) {
            cache = &c;
            break;
        }
    }
    if (!cache) {
        // Fisch keeps several small item lists (big bar full/partial/slip, the
        // minBarSize floor reset, instant speed, instant perfect true/false).
        // Leave room for all of them so a live list is not evicted and rebuilt
        // with a full heap scan.
        constexpr size_t kMaxCaches = 12;
        if (setCaches.size() >= kMaxCaches)
            setCaches.erase(setCaches.begin());
        setCaches.emplace_back();
        cache = &setCaches.back();
    }

    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!cache->init) {
        rebuild(*cache, items, pid, base, game, requireAll, progress);
        if (cache->globals.empty())
            return 0;
        return validateAndWrite(*cache, items, nowMs);
    }
    if (cache->globals.empty()) {
        if (std::chrono::steady_clock::now() - cache->lastFull < std::chrono::milliseconds(500))
            return 0;
        rebuild(*cache, items, pid, base, game, requireAll, progress);
        if (cache->globals.empty())
            return 0;
        return validateAndWrite(*cache, items, nowMs);
    }
    const int result = incremental(*cache, items, nowMs);
    if (result < 0) {
        rebuild(*cache, items, pid, base, game, requireAll, progress);
        if (cache->globals.empty())
            return 0;
        return validateAndWrite(*cache, items, nowMs);
    }
    return result;
}

std::vector<int> hitCounts(const std::vector<Item>& items, bool requireAll) {
    std::vector<int> out(items.size(), 0);
    if (items.empty())
        return out;
    const pid_t pid = memory::machPid();
    const uptr base = memory::base();
    const uptr game = gov::game(base);
    if (!game)
        return out;
    // A running setgc() pass holds the lock for its whole scan. Status
    // requests must still answer, so skip the counters instead of waiting.
    std::unique_lock hold(setLock, std::try_to_lock);
    if (!hold.owns_lock())
        return out;
    for (const SetCache& c : setCaches) {
        if (c.pid != pid || c.base != base || c.game != game || c.requireAll != requireAll ||
            !sameItems(c.entries, items))
            continue;
        for (size_t i = 0; i < c.entries.size() && i < out.size(); ++i)
            out[i] = static_cast<int>(c.entries[i].hits.size());
        break;
    }
    return out;
}

CacheStats stats(const std::vector<Item>& items, bool requireAll) {
    CacheStats out{};
    if (items.empty())
        return out;
    const pid_t pid = memory::machPid();
    const uptr base = memory::base();
    const uptr game = gov::game(base);
    if (!game)
        return out;
    // Same as hitCounts(): never block a status request on a running scan.
    std::unique_lock hold(setLock, std::try_to_lock);
    if (!hold.owns_lock())
        return out;
    for (const SetCache& c : setCaches) {
        if (c.pid != pid || c.base != base || c.game != game || c.requireAll != requireAll ||
            !sameItems(c.entries, items))
            continue;
        for (const Entry& e : c.entries)
            out.hits += static_cast<int>(e.hits.size());
        out.wroteLast = static_cast<int>(c.wroteLast);
        out.wroteTotal = static_cast<int>(c.wroteTotal);
        out.valueOkLast = static_cast<int>(c.valueOkLast);
        out.deepZeroedLast = static_cast<int>(c.deepZeroedLast);
        out.deepZeroedTotal = static_cast<int>(c.deepZeroedTotal);
        break;
    }
    return out;
}

int patchProto(const std::vector<Constant>& pattern, size_t replaceIndex, double value) {
    if (pattern.size() < 2 || replaceIndex >= pattern.size() || pattern[replaceIndex].isString)
        return 0;

    const uptr base = memory::base();
    const uptr game = gov::game(base);
    if (!game || !plausible(game))
        return 0;

    static std::mutex protoLock;
    std::lock_guard hold(protoLock);

    const std::vector<Page> list = allPages();
    const size_t dataOff = Offsets::LuauObject::page_data;
    const size_t patSize = pattern.size();
    // Luau Proto layout on this build: 0xf0-byte GC block, header bytes
    // maxstack @4, nups @5, numparams @7, k pointer @0x48, sizek (u32) @0xa4
    // (matched constructors had sizek 125/121/119). A header that fails the
    // sanity filter falls back to scanning 160 slots.
    constexpr size_t kProtoBlock = 0xf0;
    constexpr size_t kOffMaxStack = 4, kOffNups = 5, kOffNumParams = 7;
    constexpr uptr kOffK = 0x48, kOffNks = 0xa4;
    constexpr uint32_t kFallbackSlots = 160;
    std::unordered_set<uptr> seenEntries;
    std::vector<uint8_t> buf;
    std::vector<uint8_t> kb;
    int patched = 0;

    for (const Page& pg : list) {
        if (pg.block != kProtoBlock || pg.size <= dataOff || pg.size > 0x400000)
            continue;
        const size_t count = (pg.size - dataOff) / pg.block;
        if (count < 1 || count > 0x20000)
            continue;
        buf.resize(count * pg.block);
        if (!readBytes(pg.addr + dataOff, buf.data(), buf.size()))
            continue;
        for (size_t i = 0; i < count; ++i) {
            const uptr blockAddr = pg.addr + dataOff + i * pg.block;
            const uint8_t* b = buf.data() + i * pg.block;
            if (b[Offsets::LuauObject::tt] != ttProto)
                continue;
            const uint8_t maxStack = b[kOffMaxStack], nups = b[kOffNups], numParams = b[kOffNumParams];
            if (maxStack < 2 || maxStack > 64 || nups < 4 || nups > 32 || numParams > 16)
                continue;
            const uptr k = u64(b + kOffK);
            if (!plausible(k) || (k & 7))
                continue;
            uint32_t nks = 0;
            std::memcpy(&nks, b + kOffNks, 4);
            if (nks < patSize || nks > 4096)
                nks = kFallbackSlots;
            const size_t slots = nks;
            kb.resize(slots * 16);
            if (!readBytes(k, kb.data(), kb.size()))
                continue;
            for (size_t j = 0; j + patSize <= slots; ++j) {
                const uint8_t* e = kb.data() + j * 16;
                bool ok = true;
                for (size_t p = 0; p < patSize && ok; ++p) {
                    const uint8_t* tv = e + p * 16;
                    uint32_t tag = 0;
                    std::memcpy(&tag, tv + 0xc, 4);
                    const Constant& c = pattern[p];
                    if (c.isString) {
                        if ((tag & 0xF) != tvString) {
                            ok = false;
                            break;
                        }
                        std::string text;
                        if (!readTstring(u64(tv), text) || text != c.text)
                            ok = false;
                    } else {
                        if ((tag & 0xF) != tvNumber) {
                            ok = false;
                            break;
                        }
                        double cur = 0;
                        std::memcpy(&cur, tv, 8);
                        if (p == replaceIndex ? (cur != c.number && cur != value) : cur != c.number)
                            ok = false;
                    }
                }
                if (!ok)
                    continue;
                const uptr entry = k + j * 16 + replaceIndex * 16;
                if (!seenEntries.insert(entry).second)
                    continue;
                double cur = 0;
                uint32_t tag = 0;
                if (!readBytes(entry, &cur, 8) || !read(entry + 0xc, tag) || (tag & 0xF) != tvNumber)
                    continue;
                if (cur != value) {
                    // Recheck the Proto and target slot right before writing so a
                    // block freed or reused by GC after the bulk read is skipped.
                    uint8_t hdrNow[8]{};
                    uptr kNow = 0;
                    uint32_t tagNow = 0;
                    double curNow = 0;
                    if (!readBytes(blockAddr, hdrNow, sizeof(hdrNow)) ||
                        hdrNow[Offsets::LuauObject::tt] != ttProto ||
                        hdrNow[kOffMaxStack] != maxStack || hdrNow[kOffNups] != nups ||
                        hdrNow[kOffNumParams] != numParams ||
                        !read(blockAddr + kOffK, kNow) || kNow != k ||
                        !readBytes(entry, &curNow, 8) || !read(entry + 0xc, tagNow) ||
                        (tagNow & 0xF) != tvNumber || curNow != cur)
                        continue;
                    if (!writeBytes(entry, &value, sizeof(value)) || !readBytes(entry, &cur, 8))
                        continue;
                }
                if (cur == value)
                    ++patched;
                break;
            }
        }
    }
    return patched;
}

} // namespace luagc
