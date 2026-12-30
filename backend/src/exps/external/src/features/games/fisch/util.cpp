#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <mutex>

namespace fisch {

namespace {

std::string lowered(std::string value) {
    for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

template <typename Match>
uintptr_t findPaged(uintptr_t parent, Match match) {
    if (!memory::valid(parent))
        return 0;

    for (size_t offset = 0; offset < 8192; offset += 256) {
        bool more = false;
        auto list = instance::children(parent, offset, 256, &more);
        for (auto child : list)
            if (memory::valid(child) && match(child))
                return child;
        if (!more)
            break;
    }
    return 0;
}

std::mutex inputLock;
std::array<bool, 128> ourKeys{};
bool ourMouse = false;

struct InputEvent {
    int kind;
    int code;
    bool on;
    long long at;
};
std::array<InputEvent, 64> inputRing{};
size_t inputNext = 0;
std::atomic<unsigned long long> keyDowns{0}, keyUps{0}, mouseDowns{0}, mouseUps{0};

long long monoMs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch()).count();
}

void logInput(int kind, int code, bool on) {
    inputRing[inputNext] = {kind, code, on, monoMs()};
    inputNext = (inputNext + 1) % inputRing.size();
}

} // namespace

bool inPlace() {
    auto* client = api::current();
    if (!client || !api::ready())
        return false;
    auto game = client->game.load();
    return game && datamodel::placeId(game) == 16732694052ULL;
}

uintptr_t game() {
    auto* client = api::current();
    return client ? client->game.load() : 0;
}

uintptr_t player() {
    return localplayer::get().player;
}

uintptr_t character() {
    return localplayer::get().character;
}

uintptr_t playerGui() {
    // localplayer::get().gui is GuiService; PlayerGui is a child of the local
    // Player object.
    auto player = localplayer::get().player;
    if (!player)
        return 0;
    return findChild(player, "PlayerGui");
}

uintptr_t rootPart() {
    return localplayer::get().hrp;
}

bool rootPos(visual::Vec3& out) {
    auto hrp = rootPart();
    basepart::Data data{};
    if (!hrp || !basepart::read(hrp, data, 1000.0f))
        return false;
    out = data.pos;
    return true;
}

uintptr_t findChild(uintptr_t parent, const std::string& name) {
    return findPaged(parent, [&](uintptr_t child) { return instance::name(child) == name; });
}

uintptr_t findChildOfClass(uintptr_t parent, const std::string& className) {
    return findPaged(parent, [&](uintptr_t child) { return instance::className(child) == className; });
}

uintptr_t findGui(const std::string& name) {
    auto pg = playerGui();
    if (!pg)
        return 0;

    uintptr_t match = 0;
    uintptr_t partial = 0;
    auto lower = lowered(name);
    for (size_t offset = 0; offset < 2048 && !match; offset += 128) {
        bool more = false;
        auto list = instance::children(pg, offset, 128, &more);
        for (auto child : list) {
            if (!memory::valid(child))
                continue;
            auto childName = instance::name(child);
            if (childName == name) {
                match = child;
                break;
            }
            if (!partial && lowered(childName).find(lower) != std::string::npos)
                partial = child;
        }
        if (!more)
            break;
    }

    if (!match)
        match = partial;
    if (!match)
        return 0;

    bool on = true;
    if (prop::enabled(match, on) && !on)
        return 0;
    return match;
}

std::string toolName() {
    auto ch = character();
    if (!ch)
        return {};
    auto tool = findChildOfClass(ch, "Tool");
    return tool ? instance::name(tool) : std::string{};
}

bool toolExists() {
    return !toolName().empty();
}

bool typing() {
    return input::typing();
}

bool focused() {
    return input::focused();
}

bool guiShown(uintptr_t inst) {
    if (!memory::valid(inst))
        return false;
    auto pg = playerGui();
    if (!pg)
        return false;

    uintptr_t cur = inst;
    for (int depth = 0; depth < 16; ++depth) {
        if (!memory::valid(cur))
            return false;
        if (cur == pg)
            return true;
        const std::string cls = instance::className(cur);
        if (cls == "ScreenGui" || cls == "SurfaceGui" || cls == "BillboardGui") {
            bool en = true;
            if (prop::enabled(cur, en) && !en)
                return false;
        }
        if (cls == "Frame" || cls == "ImageLabel" || cls == "TextLabel" || cls == "TextButton" ||
            cls == "ImageButton" || cls == "TextBox" || cls == "ScrollingFrame" || cls == "CanvasGroup" ||
            cls == "ViewportFrame" || cls == "VideoFrame") {
            bool vis = true;
            if (prop::visible(cur, vis) && !vis)
                return false;
        }
        cur = instance::parent(cur);
    }
    return false;
}

void hold(int code, bool on) {
    if (code < 0 || code > 127)
        return;
    std::lock_guard lock(inputLock);
    if (ourKeys[code] == on)
        return;
    ourKeys[code] = on;
    if (on) {
        ++keyDowns;
        input::down(code);
    } else {
        ++keyUps;
        input::up(code);
    }
    logInput(1, code, on);
}

bool heldByUs(int code) {
    if (code < 0 || code > 127)
        return false;
    std::lock_guard lock(inputLock);
    return ourKeys[code];
}

void mouse(bool down, bool force) {
    std::lock_guard lock(inputLock);
    if (!force && ourMouse == down)
        return;
    if (force && ourMouse == down && down) {
        input::leftDown();
        return;
    }
    ourMouse = down;
    if (down) {
        ++mouseDowns;
        input::leftDown();
    } else {
        ++mouseUps;
        input::leftUp();
    }
    logInput(2, 1, down);
}

bool mouseHeld() {
    std::lock_guard lock(inputLock);
    return ourMouse;
}

void releaseAll() {
    std::array<bool, 128> keys;
    {
        std::lock_guard lock(inputLock);
        keys = ourKeys;
        ourKeys.fill(false);
        if (ourMouse) {
            ourMouse = false;
            input::leftUp();
        }
    }
    for (int code = 0; code < 128; ++code)
        if (keys[code])
            input::up(code);
}

std::string inputDiag() {
    std::lock_guard lock(inputLock);
    long long now = monoMs();
    char buf[4096];
    std::snprintf(buf, sizeof(buf),
        "{\"keyDowns\":%llu,\"keyUps\":%llu,\"mouseDowns\":%llu,\"mouseUps\":%llu,\"spaceHeld\":%s,\"enterHeld\":%s,\"mouseHeld\":%s,\"events\":[",
        keyDowns.load(), keyUps.load(), mouseDowns.load(), mouseUps.load(),
        ourKeys[49] ? "true" : "false", ourKeys[36] ? "true" : "false", ourMouse ? "true" : "false");
    std::string out = buf;
    bool first = true;
    for (size_t i = 0; i < inputRing.size(); ++i) {
        size_t idx = (inputNext + inputRing.size() - 1 - i) % inputRing.size();
        const auto& e = inputRing[idx];
        if (e.kind == 0)
            continue;
        long long age = now - e.at;
        if (age > 120000)
            break;
        char item[128];
        std::snprintf(item, sizeof(item), "%s{\"k\":%d,\"c\":%d,\"on\":%s,\"ageMs\":%lld}",
            first ? "" : ",", e.kind, e.code, e.on ? "true" : "false", age);
        out += item;
        first = false;
        if (out.size() > 3600)
            break;
    }
    out += "]}";
    return out;
}

} // namespace fisch
