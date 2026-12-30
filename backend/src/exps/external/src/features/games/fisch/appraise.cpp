#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// Auto appraise, recreated from FischMego.luau (lines 5560-6383).
// The external has no Lua VM, so every read goes through the runtime GUI
// property resolver (fisch::prop) and every click is a real cursor click.
namespace fisch::appraise {

namespace {

using Clock = std::chrono::steady_clock;
using Cfg = config::Values;

double now() {
    static const auto start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(std::max(0, ms)));
}

std::string lower(std::string value) {
    for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

// Lua plain(): drop <...> tags, collapse and trim whitespace.
std::string plainText(const std::string& in) {
    std::string stripped;
    stripped.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        if (in[i] == '<') {
            auto close = in.find('>', i + 1);
            if (close != std::string::npos) {
                stripped.push_back(' ');
                i = close + 1;
                continue;
            }
        }
        stripped.push_back(in[i++]);
    }

    std::string out;
    bool space = false;
    for (unsigned char c : stripped) {
        if (std::isspace(c)) {
            space = !out.empty();
            continue;
        }
        if (space) {
            out.push_back(' ');
            space = false;
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

bool wordMatch(const std::string& hay, const std::string& needle) {
    if (needle.empty())
        return false;
    auto h = lower(hay);
    auto n = lower(needle);
    size_t pos = 0;
    while ((pos = h.find(n, pos)) != std::string::npos) {
        size_t end = pos + n.size();
        bool beforeOk = pos == 0 || !std::isalnum(static_cast<unsigned char>(h[pos - 1]));
        bool afterOk = end >= h.size() || !std::isalnum(static_cast<unsigned char>(h[end]));
        if (beforeOk && afterOk)
            return true;
        pos = end;
    }
    return false;
}

struct Locked {
    bool locked = false;
    std::string attr;
};

Locked hasLockedAttr(const std::string& subText) {
    auto p = plainText(subText);
    if (wordMatch(p, "shiny"))
        return {true, "Shiny"};
    if (wordMatch(p, "sparkling"))
        return {true, "Sparkling"};
    return {};
}

// Scan the first number (digits with optional decimal part) in s.
bool parseNumberAt(const std::string& s, size_t i, double& out, size_t& end) {
    if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
        return false;
    size_t j = i;
    while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j])))
        ++j;
    if (j < s.size() && s[j] == '.') {
        size_t k = j + 1;
        if (k < s.size() && std::isdigit(static_cast<unsigned char>(s[k]))) {
            j = k;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j])))
                ++j;
        }
    }
    out = std::strtod(s.substr(i, j - i).c_str(), nullptr);
    end = j;
    return std::isfinite(out);
}

bool parseWeightText(std::string text, double& out) {
    for (char& c : text)
        if (c == ',')
            c = '.';

    bool haveFallback = false;
    double fallback = 0;
    for (size_t i = 0; i < text.size();) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
            ++i;
            continue;
        }
        double value = 0;
        size_t end = i;
        if (!parseNumberAt(text, i, value, end))
            break;
        size_t k = end;
        while (k < text.size() && std::isspace(static_cast<unsigned char>(text[k])))
            ++k;
        if (k + 1 < text.size() && (text[k] == 'k' || text[k] == 'K') && (text[k + 1] == 'g' || text[k + 1] == 'G')) {
            out = value;
            return true;
        }
        if (!haveFallback) {
            fallback = value;
            haveFallback = true;
        }
        i = end;
    }
    if (haveFallback) {
        out = fallback;
        return true;
    }
    return false;
}

bool targetWeight(const Cfg& cfg, double& out) {
    auto raw = cfg.fisch.appraiseWeight;
    if (raw.empty() || raw.find("e.g.") != std::string::npos)
        return false;
    for (char& c : raw)
        if (c == ',')
            c = '.';
    for (size_t i = 0; i < raw.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(raw[i])))
            continue;
        double value = 0;
        size_t end = i;
        if (!parseNumberAt(raw, i, value, end))
            return false;
        if (value > 0) {
            out = value;
            return true;
        }
        return false;
    }
    return false;
}

bool mutationMet(const std::string& subText, const std::string& target) {
    auto p = lower(plainText(subText));
    if (p.empty())
        return false;
    if (target == "Any Mutation" || target.empty()) {
        static const std::unordered_set<std::string> attrs{
            "shiny", "sparkling", "alpha", "giant", "big", "tiny", "small", "possessed", "glitched"};
        std::istringstream stream(p);
        std::string token;
        while (stream >> token)
            if (!attrs.count(token))
                return true;
        return false;
    }
    return wordMatch(p, target);
}

double digitsValue(const std::string& s) {
    std::string digits;
    for (unsigned char c : s)
        if (std::isdigit(c))
            digits.push_back(static_cast<char>(c));
    return digits.empty() ? 0.0 : std::strtod(digits.c_str(), nullptr);
}

uintptr_t workspaceRoot() {
    auto ws = services::WorkspaceService();
    if (memory::valid(ws))
        return ws;
    auto game = fisch::game();
    return game ? fisch::findChild(game, "Workspace") : 0;
}

struct Fish {
    bool valid = false;
    std::string weightText;
    std::string subText;
    std::string name;
};

Fish readFish() {
    Fish out;
    auto ch = fisch::character();
    if (!ch)
        return out;
    auto tool = fisch::findChildOfClass(ch, "Tool");
    if (!tool)
        return out;

    auto ws = workspaceRoot();
    auto self = fisch::player();
    if (!ws || !self)
        return out;
    auto model = fisch::findChild(ws, instance::name(self));
    auto fi = fisch::findChild(model, "fishinfo");
    if (!fi)
        return out;

    auto weight = fisch::findChild(fi, "Weight");
    auto info = fisch::findChild(fi, "Info");
    auto sub = fisch::findChild(info, "Subvalues");
    if (!weight || !sub)
        return out;

    auto nm = fisch::findChild(info, "_Name");
    std::string nmText;
    if (nm)
        prop::text(nm, nmText);
    auto toolName = instance::name(tool);
    bool nameOk = nm && nmText == toolName;
    if (!fisch::findChild(tool, "Fish") && !nameOk)
        return out;

    prop::text(weight, out.weightText);
    prop::text(sub, out.subText);
    out.name = !nmText.empty() ? nmText : toolName;
    out.valid = true;
    return out;
}

struct Option {
    uintptr_t frame = 0;
    uintptr_t button = 0;
    std::string text;
    int idx = 0;
};

uintptr_t optionsGui() {
    auto pg = fisch::playerGui();
    return pg ? fisch::findChild(pg, "options") : 0;
}

bool optionsOpen() {
    auto g = optionsGui();
    if (!g)
        return false;
    bool on = true;
    prop::enabled(g, on);
    return on;
}

bool optionIndex(const std::string& name, int& idx) {
    size_t i = 0;
    while (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i])))
        ++i;
    if (i == 0 || i >= name.size())
        return false;
    if (name.compare(i, std::string::npos, "option") != 0)
        return false;
    idx = std::atoi(name.substr(0, i).c_str());
    return true;
}

// false = options GUI is closed; true = open (list may be empty).
bool getOptions(std::vector<Option>& out) {
    out.clear();
    auto g = optionsGui();
    if (!g)
        return false;
    bool on = true;
    prop::enabled(g, on);
    if (!on)
        return false;

    auto sz = fisch::findChild(g, "safezone");
    if (!sz)
        return true;

    for (size_t offset = 0; offset < 2048; offset += 128) {
        bool more = false;
        auto list = instance::children(sz, offset, 128, &more);
        for (auto c : list) {
            int idx = 0;
            if (!optionIndex(instance::name(c), idx))
                continue;
            auto btn = fisch::findChild(c, "button");
            auto txt = fisch::findChild(c, "text");
            if (!btn || !txt)
                continue;
            Option o;
            o.frame = c;
            o.button = btn;
            o.idx = idx;
            prop::text(txt, o.text);
            out.push_back(std::move(o));
        }
        if (!more)
            break;
    }
    std::sort(out.begin(), out.end(), [](const Option& a, const Option& b) { return a.idx < b.idx; });
    return true;
}

const Option* findOpt(const std::vector<Option>& opts, const std::string& needle) {
    auto n = lower(needle);
    for (const auto& o : opts)
        if (lower(plainText(o.text)).find(n) != std::string::npos)
            return &o;
    return nullptr;
}

bool isDescendant(uintptr_t inst, uintptr_t ancestor) {
    if (!ancestor)
        return false;
    uintptr_t cur = instance::parent(inst);
    for (int i = 0; i < 16 && memory::valid(cur); ++i) {
        if (cur == ancestor)
            return true;
        cur = instance::parent(cur);
    }
    return false;
}

bool aliveOption(const Option& o) {
    auto g = optionsGui();
    if (!g || !memory::valid(o.frame) || !memory::valid(o.button))
        return false;
    return isDescendant(o.frame, g);
}

int countOptions() {
    auto g = optionsGui();
    auto sz = g ? fisch::findChild(g, "safezone") : 0;
    if (!sz)
        return 0;
    int count = 0;
    for (size_t offset = 0; offset < 2048; offset += 128) {
        bool more = false;
        auto list = instance::children(sz, offset, 128, &more);
        for (auto c : list) {
            int idx = 0;
            if (optionIndex(instance::name(c), idx))
                ++count;
        }
        if (!more)
            break;
    }
    return count;
}

struct Sample {
    bool ok = false;
    visual::Vec2 pos{};
    float width = 0;
    float height = 0;
    int count = 0;
};

// The options GUI is a BillboardGui: its child buttons report AbsolutePosition
// relative to the BillboardGui, so the screen point is billboard top-left plus
// button position plus half the button size.
Sample sampleOption(const Option& o) {
    Sample s;
    if (!aliveOption(o))
        return s;
    auto g = optionsGui();
    visual::Vec2 origin{}, bp{}, bs{};
    if (!g || !prop::pos(g, origin) || !prop::pos(o.button, bp) || !prop::size(o.button, bs))
        return s;
    s.pos.x = origin.x + bp.x + bs.x * 0.5f;
    s.pos.y = origin.y + bp.y + bs.y * 0.5f;
    s.width = bs.x;
    s.height = bs.y;
    s.count = countOptions();
    if (!std::isfinite(s.pos.x) || !std::isfinite(s.pos.y) || !std::isfinite(bs.x) || !std::isfinite(bs.y))
        return s;
    s.ok = true;
    return s;
}

bool clickOption(const Option& o) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        bool havePos = false;
        visual::Vec2 pos{};
        float prevW = 0, prevH = 0;
        int prevCount = -1;
        int stable = 0;

        for (int i = 0; i < 15; ++i) {
            sleepMs(35);
            auto s = sampleOption(o);
            if (!s.ok)
                return false;
            if (havePos) {
                float dx = s.pos.x - pos.x, dy = s.pos.y - pos.y;
                if (dx * dx + dy * dy <= 0.25f * 0.25f && s.width == prevW && s.height == prevH && s.count == prevCount)
                    ++stable;
                else
                    stable = 0;
            }
            pos = s.pos;
            prevW = s.width;
            prevH = s.height;
            prevCount = s.count;
            havePos = true;
            if (stable >= 3)
                break;
        }
        if (!havePos || !aliveOption(o))
            return false;

        int tx = static_cast<int>(std::floor(pos.x + 0.5f));
        int ty = static_cast<int>(std::floor(pos.y + 0.5f));
        if (!fisch::focused() || fisch::typing())
            return false;
        input::moveTo(static_cast<float>(tx), static_cast<float>(ty));
        sleepMs(25);
        if (!aliveOption(o))
            return false;
        input::leftClick(30);
        for (int i = 0; i < 20; ++i) {
            sleepMs(20);
            if (!aliveOption(o))
                return true;
        }
    }
    return false;
}

double getCoins() {
    auto pg = fisch::playerGui();
    auto hud = fisch::findChild(pg, "hud");
    auto sz = fisch::findChild(hud, "safezone");
    auto c = fisch::findChild(sz, "coins");
    std::string text;
    if (c)
        prop::text(c, text);
    return digitsValue(text);
}

visual::Vec3 npcPos() {
    visual::Vec3 fallback{447.39f, 150.55f, 207.13f};
    auto ws = workspaceRoot();
    if (!ws)
        return fallback;
    auto world = fisch::findChild(ws, "world");
    auto npcs = world ? fisch::findChild(world, "npcs") : 0;
    auto inst = npcs ? fisch::findChild(npcs, "Appraiser") : 0;
    auto root = inst ? fisch::findChild(inst, "HumanoidRootPart") : 0;
    basepart::Data data{};
    if (root && basepart::read(root, data, 1000.0f))
        return data.pos;
    return fallback;
}

void goNearIfFar() {
    auto root = fisch::rootPart();
    basepart::Data data{};
    if (!root || !basepart::read(root, data, 1000.0f))
        return;
    auto npc = npcPos();
    float dx = data.pos.x - npc.x, dy = data.pos.y - npc.y, dz = data.pos.z - npc.z;
    if (std::sqrt(dx * dx + dy * dy + dz * dz) <= 6.5f)
        return;
    fisch::teleport::go(npc.x, npc.y + 3.0f, npc.z + 3.0f);
}

void tapE() {
    if (!fisch::focused() || fisch::typing())
        return;
    input::tap(14);
}

void setAppraise(bool on) {
    auto* client = api::current();
    if (client && client->settings)
        client->settings->update("fisch", on ? "{\"appraise\":true}" : "{\"appraise\":false}");
}

// Equip a clean fish of the same name from the Backpack. The external cannot
// call Humanoid:EquipTool, so it taps the matching Backpack hotbar slot.
bool swapClean(std::string name, Fish& out) {
    if (name.empty()) {
        auto ws = workspaceRoot();
        auto self = fisch::player();
        auto model = ws && self ? fisch::findChild(ws, instance::name(self)) : 0;
        auto fi = fisch::findChild(model, "fishinfo");
        auto info = fisch::findChild(fi, "Info");
        auto nm = fisch::findChild(info, "_Name");
        std::string nmText;
        if (nm)
            prop::text(nm, nmText);
        if (!nmText.empty())
            name = nmText;
    }
    if (name.empty())
        return false;

    auto ch = fisch::character();
    auto self = fisch::player();
    if (!ch || !self)
        return false;
    auto hum = fisch::findChildOfClass(ch, "Humanoid");
    auto bp = fisch::findChild(self, "Backpack");
    if (!hum || !bp)
        return false;

    std::vector<uintptr_t> tools;
    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(bp, offset, 64, &more);
        for (auto c : list)
            if (instance::className(c) == "Tool")
                tools.push_back(c);
        if (!more)
            break;
    }

    static const int digits[9] = {18, 19, 20, 21, 23, 22, 26, 28, 25};
    for (size_t i = 0; i < tools.size() && i < 9; ++i) {
        auto cand = tools[i];
        if (instance::name(cand) != name)
            continue;
        if (instance::parent(cand) != bp)
            continue;
        if (!fisch::focused() || fisch::typing())
            return false;

        input::tap(digits[i]);
        double t0 = now();
        while (instance::parent(cand) != ch && now() - t0 < 0.8)
            sleepMs(50);
        if (instance::parent(cand) != ch) {
            // Retry the slot once, like the script's unequip + equip retry.
            input::tap(digits[i]);
            t0 = now();
            while (instance::parent(cand) != ch && now() - t0 < 1.2)
                sleepMs(50);
        }
        if (instance::parent(cand) == ch) {
            Fish fish;
            double t1 = now();
            while (!(fish = readFish()).valid && now() - t1 < 1.2)
                sleepMs(100);
            double left = 0.55 - (now() - t1);
            if (left > 0)
                sleepMs(static_cast<int>(left * 1000));
            fish = readFish();
            if (fish.valid && !hasLockedAttr(fish.subText).locked) {
                out = fish;
                return true;
            }
        }
    }
    return false;
}

void closeDialogBriefly() {
    double t0 = now();
    while (now() - t0 < 1.8) {
        std::vector<Option> opts;
        if (getOptions(opts) && !opts.empty()) {
            if (auto* never = findOpt(opts, "nevermind")) {
                clickOption(*never);
                sleepMs(50);
                return;
            }
        }
        sleepMs(50);
    }
}

bool closeDialogAfterRoll() {
    double t0 = now();
    while (now() - t0 < 4.5) {
        std::vector<Option> opts;
        if (getOptions(opts) && !opts.empty()) {
            if (auto* never = findOpt(opts, "nevermind")) {
                clickOption(*never);
                break;
            }
        }
        sleepMs(50);
    }
    double t1 = now();
    while (now() - t1 < 1.5) {
        if (!optionsOpen())
            return true;
        sleepMs(50);
    }
    return !optionsOpen();
}

struct State {
    bool running = false;
    bool latch = false;
    int rolls = 0;
    std::string phase = "idle";
    double lastE = -10.0;
    double emptySince = -1.0;
    double stuckSince = -1.0;
    double confirmAt = 0.0;
    double clickAt = 0.0;
    double reappAt = 0.0;
    std::string preWeight;
    std::string preSub;
    bool sawEmpty = false;
    double missingSince = -1.0;
};

void resetRun(State& st) {
    st.running = false;
    st.phase = "idle";
    st.rolls = 0;
    st.emptySince = -1.0;
    st.stuckSince = -1.0;
    st.sawEmpty = false;
    st.missingSince = -1.0;
    st.lastE = -10.0;
}

void failStart(State& st) {
    setAppraise(false);
    resetRun(st);
    st.latch = true;
}

bool currentMet(const Fish& fish, const Cfg& cfg) {
    if (cfg.fisch.appraiseUntil == "Weight") {
        double target = 0, cur = 0;
        return targetWeight(cfg, target) && parseWeightText(fish.weightText, cur) && cur >= target;
    }
    if (hasLockedAttr(fish.subText).locked)
        return true;
    return mutationMet(fish.subText, cfg.fisch.appraiseMutation);
}

bool startRun(Fish fish, const Cfg& cfg, State& st) {
    if (cfg.fisch.appraiseUntil == "Weight") {
        double target = 0;
        if (!targetWeight(cfg, target)) {
            failStart(st);
            return false;
        }
        double cur = 0;
        if (parseWeightText(fish.weightText, cur) && cur >= target) {
            failStart(st);
            return false;
        }
    } else {
        auto locked = hasLockedAttr(fish.subText);
        if (locked.locked) {
            if (cfg.fisch.appraiseSwap) {
                if (optionsOpen()) {
                    closeDialogBriefly();
                    double tc = now();
                    while (optionsOpen() && now() - tc < 1.0)
                        sleepMs(50);
                }
                Fish swapped;
                if (swapClean(fish.name, swapped)) {
                    fish = swapped;
                    locked = hasLockedAttr(fish.subText);
                } else {
                    failStart(st);
                    return false;
                }
            }
            if (locked.locked) {
                failStart(st);
                return false;
            }
        }
        if (mutationMet(fish.subText, cfg.fisch.appraiseMutation)) {
            failStart(st);
            return false;
        }
    }

    st.running = true;
    st.latch = false;
    st.rolls = 0;
    st.phase = "open";
    st.lastE = -10.0;
    st.emptySince = -1.0;
    st.stuckSince = -1.0;
    st.sawEmpty = false;
    return true;
}

void finishSuccess(const Fish& fish, const Cfg& cfg, State& st) {
    setAppraise(false);
    resetRun(st);
    st.latch = true;
    (void)fish;
    (void)cfg;
    closeDialogBriefly();
}

void step(State& st, const Cfg& cfg) {
    Fish fish = readFish();
    if (!st.running) {
        st.latch = false;
        if (!fish.valid) {
            failStart(st);
            return;
        }
        if (cfg.fisch.enabled) {
            failStart(st);
            return;
        }
        startRun(fish, cfg, st);
        return;
    }

    if (!fish.valid) {
        double nf = now();
        if (st.missingSince < 0)
            st.missingSince = nf;
        if (nf - st.missingSince <= 2.5)
            return;
        failStart(st);
        return;
    }
    st.missingSince = -1.0;
    if (cfg.fisch.enabled) {
        failStart(st);
        return;
    }

    double t = now();
    std::vector<Option> opts;
    bool hasOpts = getOptions(opts);

    if (st.phase == "open") {
        if (hasOpts && !opts.empty()) {
            st.emptySince = -1.0;
            if (auto* o = findOpt(opts, "appraise this fish")) {
                if (clickOption(*o)) {
                    st.phase = "confirm";
                    st.confirmAt = now();
                    st.stuckSince = -1.0;
                    sleepMs(30);
                }
                return;
            }
            if (findOpt(opts, "appraise it again")) {
                st.stuckSince = -1.0;
                st.phase = "reappraise";
                st.reappAt = t;
                return;
            }
            if (findOpt(opts, "yes!")) {
                st.stuckSince = -1.0;
                st.phase = "confirm";
                st.confirmAt = t;
                return;
            }
            if (auto* never = findOpt(opts, "nevermind")) {
                if (st.stuckSince < 0)
                    st.stuckSince = t;
                if (t - st.stuckSince >= 0.8) {
                    clickOption(*never);
                    st.stuckSince = -1.0;
                    st.lastE = -10.0;
                    sleepMs(200);
                }
            }
            return;
        }
        st.stuckSince = -1.0;
        if (optionsOpen()) {
            if (st.emptySince < 0)
                st.emptySince = t;
            if (t - st.emptySince >= 3 && t - st.lastE >= 1.0) {
                goNearIfFar();
                tapE();
                st.lastE = t;
                st.emptySince = t;
            }
        } else {
            st.emptySince = -1.0;
            if (t - st.lastE >= 1.0) {
                goNearIfFar();
                tapE();
                st.lastE = t;
            }
        }
    } else if (st.phase == "confirm") {
        if (hasOpts) {
            if (auto* yes = findOpt(opts, "yes!")) {
                if (clickOption(*yes)) {
                    st.preWeight = fish.weightText;
                    st.preSub = plainText(fish.subText);
                    st.sawEmpty = false;
                    st.clickAt = now();
                    st.phase = "roll";
                }
                return;
            }
        }
        if (t - st.confirmAt > 3) {
            st.phase = "open";
            st.lastE = -10.0;
        }
    } else if (st.phase == "roll") {
        if (!hasOpts || opts.empty())
            st.sawEmpty = true;
        if (t - st.clickAt < 0.15)
            return;
        bool changed = fish.weightText != st.preWeight || plainText(fish.subText) != st.preSub;
        bool reapp = st.sawEmpty && hasOpts && findOpt(opts, "appraise it again");
        if (!changed && !reapp && t - st.clickAt < 4.5)
            return;

        st.rolls += 1;
        if (cfg.fisch.appraiseSwap && cfg.fisch.appraiseUntil != "Weight") {
            auto locked = hasLockedAttr(fish.subText);
            if (locked.locked) {
                closeDialogAfterRoll();
                double tr = now();
                Fish probe;
                while (!(probe = readFish()).valid && now() - tr < 3)
                    sleepMs(100);
                Fish newFish;
                if (swapClean(fish.name, newFish)) {
                    resetRun(st);
                    startRun(newFish, cfg, st);
                } else {
                    failStart(st);
                }
                return;
            }
        }
        if (currentMet(fish, cfg)) {
            finishSuccess(fish, cfg, st);
        } else {
            st.phase = "reappraise";
            st.reappAt = now();
        }
    } else if (st.phase == "reappraise") {
        if (hasOpts) {
            if (auto* reapp = findOpt(opts, "appraise it again")) {
                double cost = digitsValue(reapp->text);
                if (getCoins() < cost) {
                    failStart(st);
                    return;
                }
                if (clickOption(*reapp)) {
                    st.preWeight = fish.weightText;
                    st.preSub = plainText(fish.subText);
                    st.sawEmpty = false;
                    st.clickAt = now();
                    st.phase = "roll";
                }
                return;
            }
        }
        if (t - st.reappAt > 8) {
            st.phase = "open";
            st.lastE = -10.0;
        }
    } else {
        st.phase = "open";
        st.lastE = -10.0;
    }
}

} // namespace

int run(bool) {
    State state;
    while (!api::stopping()) {
        if (!api::ready() || !fisch::inPlace()) {
            fisch::hold(14, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        const config::Values& cfg = config::current();
        bool on = cfg.fisch.appraise;
        if (!on) {
            if (state.running) {
                resetRun(state);
                state.latch = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        step(state, cfg);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    fisch::hold(14, false);
    return 0;
}

} // namespace fisch::appraise
