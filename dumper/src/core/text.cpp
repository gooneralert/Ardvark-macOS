#include "dm.hpp"
#include <algorithm>
#include <cstring>
#include <string.h>
#include <utility>

namespace text {

namespace {

std::vector<Cached> segments;
std::vector<std::pair<uintptr_t, size_t>> keys;
pid_t cachedPid = 0;
bool hasCache = false;

// Read a range in large chunks (few syscalls). If a chunk fails, retry it in
// small pieces so only the unmapped part is zero-filled.
void readRange(uintptr_t start, size_t size, uint8_t* out) {
    auto* dst = reinterpret_cast<char*>(out);
    for (size_t done = 0; done < size;) {
        size_t n = std::min<size_t>(size - done, 0x100000);
        if (!memory::read(start + done, dst + done, n)) {
            for (size_t sub = 0; sub < n; sub += 0x10000) {
                size_t m = std::min<size_t>(0x10000, n - sub);
                if (!memory::read(start + done + sub, dst + done + sub, m))
                    std::memset(dst + done + sub, 0, m);
            }
        }
        done += n;
    }
}

} // namespace

const std::vector<Cached>& cached() {
    std::vector<std::pair<uintptr_t, size_t>> now;
    for (const auto& seg : memory::segments) {
        if (seg.name == "__TEXT")
            now.push_back({seg.start, seg.size});
    }

    if (hasCache && memory::pid == cachedPid && now == keys)
        return segments;

    cachedPid = memory::pid;
    hasCache = true;
    keys = std::move(now);
    segments.clear();
    segments.reserve(keys.size());
    for (const auto& [start, size] : keys) {
        Cached seg;
        seg.start = start;
        seg.size = size;
        seg.bytes.resize(size);
        if (size)
            readRange(start, size, seg.bytes.data());
        segments.push_back(std::move(seg));
    }
    return segments;
}

std::vector<uintptr_t> strings(const std::string& wanted) {
    std::vector<uintptr_t> found;
    auto size = wanted.size() + 1;
    if (size > 0x100)
        return found;

    if (arch::isX86()) {
        for (const auto& chunk : x86::textChunks()) {
            for (size_t i = 0; i < chunk.owned && i + size <= chunk.bytes.size(); ++i) {
                if (!std::memcmp(chunk.bytes.data() + i, wanted.data(), wanted.size()) && chunk.bytes[i + wanted.size()] == 0)
                    found.push_back(chunk.start + i);
            }
        }
        return found;
    }

    for (const auto& seg : cached()) {
        const uint8_t* bytes = seg.bytes.data();
        const size_t count = seg.bytes.size();
        if (count < size)
            continue;
        const size_t limit = count - size + 1;
        if (wanted.empty()) {
            for (size_t at = 0; at < limit;) {
                const void* hit = std::memchr(bytes + at, 0, limit - at);
                if (!hit)
                    break;
                size_t pos = static_cast<const uint8_t*>(hit) - bytes;
                found.push_back(seg.start + pos);
                at = pos + 1;
            }
            continue;
        }
        const uint8_t first = wanted[0];
        const size_t wsize = wanted.size();
        size_t at = 0;
        while (at < limit) {
            const void* hit = std::memchr(bytes + at, first, limit - at);
            if (!hit)
                break;
            size_t pos = static_cast<const uint8_t*>(hit) - bytes;
            if (std::memcmp(bytes + pos, wanted.data(), wsize) == 0 && bytes[pos + wsize] == 0)
                found.push_back(seg.start + pos);
            at = pos + 1;
        }
    }

    return found;
}

}
