#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Rod modes for Fisch: Stellarwave Melody zodiac auto click and Tranquility
// rhythm chart detection. Port of FischMego.luau.
namespace fisch::rodmodes {

namespace {

constexpr int kEdge = 32;

double nowSec() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

std::string lowered(std::string value) {
    for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

std::mutex rodLock;
std::string rodCache;
double rodAt = -1e9;

std::string rodName() {
    std::lock_guard lock(rodLock);
    double now = nowSec();
    if (now - rodAt > 0.25) {
        rodAt = now;
        rodCache = lowered(fisch::toolName());
    }
    return rodCache;
}

bool stellarRod() {
    return rodName().find("stellarwave") != std::string::npos;
}

visual::Vec2 viewport() {
    visual::State state{};
    if (visual::state(memory::base(), state) && state.width > 0 && state.height > 0)
        return {state.width, state.height};
    return {2560.0f, 1440.0f};
}

visual::Vec2 clampAim(visual::Vec2 aim) {
    auto vs = viewport();
    aim.x = std::clamp(aim.x, static_cast<float>(kEdge), std::max(static_cast<float>(kEdge), vs.x - kEdge));
    aim.y = std::clamp(aim.y, static_cast<float>(kEdge), std::max(static_cast<float>(kEdge), vs.y - kEdge));
    return aim;
}

// ---- sign box lookup -------------------------------------------------------

struct SignBox {
    uintptr_t gui = 0;
    uintptr_t box = 0;
};

SignBox fromGui(uintptr_t gui) {
    if (!gui || !memory::valid(gui))
        return {};
    auto bar = findChild(gui, "bar");
    if (!bar)
        return {};
    auto box = findChild(bar, "signContainer");
    return box ? SignBox{gui, box} : SignBox{};
}

SignBox findSignBox() {
    auto pg = playerGui();
    if (!pg)
        return {};
    auto direct = fromGui(findChild(pg, "reel"));
    if (direct.box)
        return direct;
    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(pg, offset, 64, &more);
        for (auto g : list) {
            auto found = fromGui(g);
            if (found.box)
                return found;
        }
        if (!more)
            break;
    }
    return {};
}

// TotalGroupScale is not readable from the external. Use the observed pop
// scale: UDim2 size scale when it looks like an animation, plus an absolute
// pixel proxy so fixed layouts still pass the ready threshold.
float groupScale(uintptr_t inst, const visual::Vec2& size) {
    float best = 0;
    if (std::isfinite(size.x) && size.x > 0)
        best = std::clamp(size.x / 56.0f, 0.0f, 1.0f);
    float sx = 0, sy = 0;
    if (prop::scale(inst, sx, sy) && std::isfinite(sx) && sx > 0)
        best = std::max(best, std::min(sx, 2.0f));
    return best;
}

bool signLive(double g, const visual::Vec2& size) {
    return g > 0.08 && size.x > 20.0f;
}

// ---- zodiacOpen / rhythmActive / tranquilityRod ----------------------------

std::mutex openLock;
double openAt = -1e9;
bool openVal = false;

bool computeZodiacOpen() {
    if (!stellarRod())
        return false;
    auto sb = findSignBox();
    if (!sb.box)
        return false;
    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(sb.box, offset, 64, &more);
        for (auto c : list) {
            if (!memory::valid(c))
                continue;
            auto nm = instance::name(c);
            if (nm.size() < 4 || nm.compare(0, 4, "sign") != 0)
                continue;
            visual::Vec2 sz{};
            if (!prop::size(c, sz))
                continue;
            if (signLive(groupScale(c, sz), sz))
                return true;
        }
        if (!more)
            break;
    }
    return false;
}

std::mutex chartLock;
double chartAt = -1e9;
bool chartVal = false;

bool computeChart() {
    auto pg = playerGui();
    if (!pg)
        return false;
    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(pg, offset, 64, &more);
        for (auto g : list) {
            if (!memory::valid(g))
                continue;
            if (instance::className(g) != "ScreenGui")
                continue;
            bool en = true;
            if (prop::enabled(g, en) && !en)
                continue;
            auto frame = findChild(g, "RhythmGame");
            if (!frame)
                continue;
            if (!findChild(frame, "LaneContainer"))
                continue;
            bool vis = true;
            if (prop::visible(frame, vis) && !vis)
                continue;
            return true;
        }
        if (!more)
            break;
    }
    return false;
}

// ---- zodiac tap ------------------------------------------------------------

struct SignInfo {
    uintptr_t inst = 0;
    std::string name;
    double g = 0;
    visual::Vec2 pos{};
    visual::Vec2 sz{};
};

bool tapSign(const SignInfo& s, bool addInset, int insetY, int offX, int offY, int holdMs) {
    // Signs come first: drop the reel hold before clicking.
    reel::setHold(false, true);
    fisch::hold(49, false);
    fisch::mouse(false, true);
    sleepMs(20);

    visual::Vec2 aim{};
    aim.x = s.pos.x + s.sz.x * 0.5f + static_cast<float>(offX);
    aim.y = s.pos.y + s.sz.y * 0.5f + (addInset ? static_cast<float>(insetY) : 0.0f) + static_cast<float>(offY);
    aim = clampAim(aim);
    input::moveTo(aim.x, aim.y);
    sleepMs(20);

    int hoverState = -1;
    bool haveHover = prop::guiState(s.inst, hoverState);
    input::leftDown();

    bool pressed = false;
    double deadline = nowSec() + 0.22;
    while (nowSec() < deadline) {
        int state = -1;
        if (prop::guiState(s.inst, state)) {
            // Enum.GuiState: Idle=0, Hover=1, Press=2, NonInteractable=3.
            if (state == 2) {
                pressed = true;
                break;
            }
            if (haveHover && state != hoverState && state != 0) {
                pressed = true;
                break;
            }
        }
        sleepMs(16);
    }

    sleepMs(std::max(40, std::clamp(holdMs, 0, 500)));
    input::leftUp();
    sleepMs(30);
    return pressed;
}

struct ZodiacState {
    uintptr_t boxRef = 0;
    std::unordered_map<uintptr_t, double> appeared;
    std::unordered_set<uintptr_t> seen;
    bool hasIdle = false;
    double idleSince = 0;
    double lastClick = -1e9;
};

void freshWheel(ZodiacState& Z) {
    Z.appeared.clear();
    Z.seen.clear();
    Z.hasIdle = false;
    Z.idleSince = 0;
}

} // namespace

// ---- public API ------------------------------------------------------------

bool zodiacOpen() {
    std::lock_guard lock(openLock);
    double now = nowSec();
    if (now - openAt > 0.02) {
        openAt = now;
        openVal = computeZodiacOpen();
    }
    return openVal;
}

bool rhythmActive() {
    if (!config::current().fisch.tranqRhythm)
        return false;
    std::lock_guard lock(chartLock);
    double now = nowSec();
    if (now - chartAt > 0.1) {
        chartAt = now;
        chartVal = computeChart();
    }
    return chartVal;
}

bool tranquilityRod() {
    return rodName().find("tranquility") != std::string::npos;
}

int run(bool) {
    ZodiacState Z;

    while (!api::stopping()) {
        if (!api::ready() || !fisch::inPlace()) {
            Z = ZodiacState{};
            sleepMs(50);
            continue;
        }

        const auto& cfg = config::current().fisch;
        if (!cfg.stellarAutoClick) {
            if (Z.boxRef || !Z.seen.empty() || !Z.appeared.empty()) {
                Z = ZodiacState{};
            }
            sleepMs(60);
            continue;
        }

        if (!stellarRod()) {
            if (Z.boxRef || !Z.seen.empty() || !Z.appeared.empty()) {
                Z = ZodiacState{};
            }
            sleepMs(80);
            continue;
        }

        if (!zodiacOpen()) {
            freshWheel(Z);
            Z.boxRef = 0;
            sleepMs(30);
            continue;
        }

        auto sb = findSignBox();
        if (!sb.box) {
            if (Z.boxRef) {
                freshWheel(Z);
                Z.boxRef = 0;
            }
            sleepMs(40);
            continue;
        }
        if (sb.box != Z.boxRef) {
            freshWheel(Z);
            Z.boxRef = sb.box;
        }

        double now = nowSec();
        std::vector<SignInfo> signs;
        std::unordered_set<uintptr_t> present;

        for (size_t offset = 0; offset < 512; offset += 64) {
            bool more = false;
            auto list = instance::children(sb.box, offset, 64, &more);
            for (auto c : list) {
                if (!memory::valid(c))
                    continue;
                auto nm = instance::name(c);
                if (nm.size() < 4 || nm.compare(0, 4, "sign") != 0)
                    continue;
                SignInfo s;
                s.inst = c;
                s.name = nm;
                if (!prop::pos(c, s.pos) || !prop::size(c, s.sz))
                    continue;
                s.g = groupScale(c, s.sz);
                signs.push_back(s);
                present.insert(c);
                if (s.g > 0.08 && s.sz.x > 20 && !Z.appeared.count(c))
                    Z.appeared[c] = now;
            }
            if (!more)
                break;
        }

        for (auto it = Z.appeared.begin(); it != Z.appeared.end();) {
            if (!present.count(it->first))
                it = Z.appeared.erase(it);
            else
                ++it;
        }
        for (auto it = Z.seen.begin(); it != Z.seen.end();) {
            if (!present.count(*it))
                it = Z.seen.erase(it);
            else
                ++it;
        }

        double readyFrac = std::clamp(cfg.stellarReady, 1, 100) / 100.0;
        int readyCount = 0;
        int freshCount = 0;
        for (const auto& s : signs) {
            if (s.g > 0.08 && !Z.seen.count(s.inst))
                ++freshCount;
            if (s.g >= readyFrac)
                ++readyCount;
        }

        bool frozen = false;
        if (readyCount > 0 && freshCount == 0) {
            if (!Z.hasIdle) {
                Z.hasIdle = true;
                Z.idleSince = now;
            }
            frozen = (now - Z.idleSince) > 0.8;
        } else {
            Z.hasIdle = false;
        }
        if (frozen) {
            freshWheel(Z);
            sleepMs(16);
            continue;
        }

        SignInfo* target = nullptr;
        double bestT = 0;
        double bestG = 0;
        for (auto& s : signs) {
            if (Z.seen.count(s.inst))
                continue;
            auto it = Z.appeared.find(s.inst);
            if (it == Z.appeared.end())
                continue;
            if (s.g < readyFrac)
                continue;
            double t = it->second;
            bool better = false;
            if (!target)
                better = true;
            else if (t < bestT - 0.05)
                better = true;
            else if (std::fabs(t - bestT) <= 0.05 && s.g > bestG)
                better = true;
            if (better) {
                target = &s;
                bestT = t;
                bestG = s.g;
            }
        }

        if (!target) {
            sleepMs(30);
            continue;
        }
        if (now - Z.lastClick < cfg.stellarGap / 1000.0) {
            sleepMs(12);
            continue;
        }
        if (!fisch::focused()) {
            sleepMs(40);
            continue;
        }

        double popWait = cfg.stellarWait / 1000.0;
        if (popWait > 0) {
            auto it = Z.appeared.find(target->inst);
            double born = it != Z.appeared.end() ? it->second : now;
            double left = popWait - (now - born);
            if (left > 0)
                sleepMs(static_cast<int>(std::lround(left * 1000.0)));
        }

        bool pressed = tapSign(*target, cfg.stellarInset, cfg.guiInsetY, cfg.stellarOffX, cfg.stellarOffY, cfg.stellarHold);
        Z.lastClick = nowSec();
        if (pressed)
            Z.seen.insert(target->inst);

        sleepMs(std::clamp(cfg.stellarGap, 0, 300) + 10);
    }

    reel::setHold(false, true);
    return 0;
}

} // namespace fisch::rodmodes
