#include "dm.hpp"
#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

namespace arm64 {
namespace {

struct RefEntry {
    uptr target;
    uptr pc;
    uint32_t reg; // ADRP destination register
    uint32_t addReg;
    uint32_t dist;
};

std::vector<RefEntry> refs;
std::vector<std::pair<uptr, size_t>> refKeys;
pid_t refPid = 0;
bool indexed = false;

void ensureIndex() {
    std::vector<std::pair<uptr, size_t>> now;
    for (const auto& seg : memory::segments) {
        if (seg.name == "__TEXT")
            now.push_back({seg.start, seg.size});
    }
    if (indexed && memory::pid == refPid && now == refKeys)
        return;

    refPid = memory::pid;
    refKeys = std::move(now);
    refs.clear();
    indexed = true;

    for (const auto& seg : text::cached()) {
        const uint32_t* words = reinterpret_cast<const uint32_t*>(seg.bytes.data());
        const size_t n = seg.bytes.size() / 4;
        for (size_t i = 0; i < n; ++i) {
            uint32_t op = words[i];
            if ((op & 0x9f000000u) != 0x90000000u)
                continue;

            uint32_t source = op & 31u;
            int64_t pages = ((op >> 29) & 3) | (((op >> 5) & 0x7ffff) << 2);
            if (pages & (1 << 20))
                pages -= 1 << 21;

            uptr pc = seg.start + uptr(i) * 4;
            uptr page = uptr(int64_t(pc & ~uptr(0xfff)) + pages * 0x1000);
            size_t last = std::min<size_t>(n, i + 5);
            for (size_t j = i + 1; j < last; ++j) {
                uint32_t add = words[j];
                if ((add & 0xffc003e0u) != (0x91000000u | (source << 5)))
                    continue;
                uptr target = page + ((add >> 10) & 0xfff);
                refs.push_back({target, pc, source, add & 31u, uint32_t(j - i)});
            }
        }
    }

    std::sort(refs.begin(), refs.end(), [](const RefEntry& a, const RefEntry& b) {
        if (a.target != b.target)
            return a.target < b.target;
        return a.pc < b.pc;
    });
}

} // namespace

std::vector<uptr> textReferences(uptr target, unsigned reg, unsigned steps, bool same) {
    steps = std::min(steps, 4u);
    ensureIndex();

    std::vector<uptr> found;
    if (!steps)
        return found;

    auto it = std::lower_bound(refs.begin(), refs.end(), target, [](const RefEntry& entry, uptr value) {
        return entry.target < value;
    });
    for (; it != refs.end() && it->target == target; ++it) {
        if (reg < 32 && it->reg != reg)
            continue;
        if (it->dist > steps)
            continue;
        if (same && it->addReg != it->reg)
            continue;
        found.push_back(it->pc);
    }

    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

}
