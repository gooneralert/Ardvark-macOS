#include "dm.hpp"
#include "fisch.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

// Auto reel for Fisch: normal rods (Space or click box), physics predictor
// and Pinion's Aria notes. Port of FischMego.luau.
namespace fisch::reel {

namespace {

constexpr double kBarElastic = 0.5;
constexpr int kSpace = 49;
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

// ---- shared hold state -----------------------------------------------------

std::mutex holdLock;
std::atomic<bool> holdingFlag{false};
bool clickHoldArmed = false;
double lastHoldAt = -1e9;
std::atomic<bool> activeFlag{false};
double lastSawReel = 0;

// Live diagnostics (read by GET fisch/state).
std::atomic<long long> dBeat{0};
std::atomic<int> dFound{0};
std::atomic<double> dLastSaw{0};
std::atomic<double> suppressUntil{0.0};
std::atomic<uintptr_t> dGui{0}, dBar{0};
std::atomic<int> dFrozenMs{0};
std::atomic<bool> frozenPress{false};
std::atomic<int> dSlipState{0}, dSlipArmed{0}, dSlipOutsideMs{0}, dProgressPct{-1};
std::atomic<unsigned long long> dSlips{0}, dSlipAborts{0};

long long monoMs() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch()).count();
}

// ---- rod name cache --------------------------------------------------------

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

bool pinionRod() {
    return rodName().find("pinion") != std::string::npos;
}

// ---- viewport helpers ------------------------------------------------------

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

void warpToScreen(visual::Vec2 aim) {
    aim = clampAim(aim);
    input::moveTo(aim.x, aim.y);
    sleepMs(20);
}

float rand01() {
    static thread_local std::mt19937 rng([] {
        std::random_device rd;
        return rd();
    }());
    static thread_local std::uniform_real_distribution<float> dist(0.0f, 1.0f);
    return dist(rng);
}

visual::Vec2 clickBoxPoint(int x, int y, int w, int h) {
    float pad = 6.0f;
    float bw = std::max(1.0f, static_cast<float>(w) - pad * 2.0f);
    float bh = std::max(1.0f, static_cast<float>(h) - pad * 2.0f);
    visual::Vec2 point{};
    point.x = static_cast<float>(x) + pad + rand01() * bw;
    point.y = static_cast<float>(y) + pad + rand01() * bh;
    return clampAim(point);
}

void mouseInClickBox(int x, int y, int w, int h) {
    warpToScreen(clickBoxPoint(x, y, w, h));
}

// ---- GUI math helpers ------------------------------------------------------

bool scaleXVal(uintptr_t obj, double& out) {
    float x = 0, y = 0;
    if (!prop::positionScale(obj, x, y) || !std::isfinite(x))
        return false;
    out = x;
    return true;
}

bool scaleWVal(uintptr_t obj, double& out) {
    float x = 0, y = 0;
    if (!prop::scale(obj, x, y) || !std::isfinite(x))
        return false;
    out = x;
    return true;
}

double relX(uintptr_t obj, uintptr_t bar) {
    visual::Vec2 op{}, osz{}, bp{}, bsz{};
    if (prop::pos(obj, op) && prop::size(obj, osz) && prop::pos(bar, bp) && prop::size(bar, bsz) && bsz.x > 0)
        return (op.x + osz.x * 0.5 - bp.x) / bsz.x;
    return 0.5;
}

void smoothDamp(double current, double target, double& vel, double smoothTime, double dt, double& out) {
    smoothTime = std::max(1e-4, smoothTime);
    double omega = 2.0 / smoothTime;
    double x = omega * dt;
    double ex = 1.0 / (1.0 + x + 0.48 * x * x + 0.235 * x * x * x);
    double change = current - target;
    double orig = target;
    double temp = (vel + omega * change) * dt;
    vel = (vel - omega * temp) * ex;
    out = target + (change + temp) * ex;
    if ((orig - current > 0) == (out > orig)) {
        out = orig;
        vel = (out - orig) / std::max(dt, 1e-6);
    }
}

void collectChildren(uintptr_t parent, std::vector<uintptr_t>& out, size_t limit = 512) {
    out.clear();
    if (!parent || !memory::valid(parent))
        return;
    for (size_t offset = 0; offset < 4096 && out.size() < limit; offset += 128) {
        bool more = false;
        auto list = instance::children(parent, offset, 128, &more);
        for (auto child : list) {
            out.push_back(child);
            if (out.size() >= limit)
                break;
        }
        if (!more)
            break;
    }
}

void descendants(uintptr_t root, std::vector<uintptr_t>& out, size_t budget = 800) {
    out.clear();
    if (!root || !memory::valid(root))
        return;
    std::vector<uintptr_t> stack{root};
    size_t popped = 0;
    while (!stack.empty() && out.size() < budget && popped < budget) {
        auto inst = stack.back();
        stack.pop_back();
        ++popped;
        for (size_t offset = 0; offset < 1024 && out.size() < budget; offset += 128) {
            bool more = false;
            auto list = instance::children(inst, offset, 128, &more);
            for (auto child : list) {
                out.push_back(child);
                stack.push_back(child);
                if (out.size() >= budget)
                    break;
            }
            if (!more)
                break;
        }
    }
}

// ---- fish meta -------------------------------------------------------------

struct Meta {
    uintptr_t gui = 0;
    double r = 0.4;
    double control = 0;
    double accel = 1;
    double move = 1;
    double elastic = kBarElastic;
    bool hasSeed = false;
    double seed = 0;
    std::string fishName = "?";
};

Meta metaCache;
bool metaValid = false;

bool jsonNumber(const std::string& text, const char* key, double& out) {
    std::string needle = std::string("\"") + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos)
        return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos)
        return false;
    const char* start = text.c_str() + pos + 1;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        ++start;
    char* end = nullptr;
    double value = std::strtod(start, &end);
    if (end == start || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

const Meta& readMeta(uintptr_t gui) {
    if (metaValid && metaCache.gui == gui)
        return metaCache;

    Meta meta{};
    meta.gui = gui;
    metaValid = true;

    if (!gui || !memory::valid(gui)) {
        metaCache = meta;
        return metaCache;
    }

    std::vector<uintptr_t> nodes;
    descendants(gui, nodes, 1200);
    for (auto inst : nodes) {
        auto nm = instance::name(inst);
        if (nm == "stats") {
            std::string raw;
            if (!prop::stringValue(inst, raw))
                prop::text(inst, raw);
            if (!raw.empty() && raw.front() == '{') {
                double v = 0;
                if (jsonNumber(raw, "Resilience", v))
                    meta.r = std::max(v, 20.0) / 100.0;
                if (jsonNumber(raw, "Control", v))
                    meta.control = v;
                if (jsonNumber(raw, "Acceleration", v))
                    meta.accel = 1.0 + v / 100.0;
                if (jsonNumber(raw, "Agility", v))
                    meta.move = 1.0 + v / 100.0;
                if (jsonNumber(raw, "Elasticity", v))
                    meta.elastic = std::max(0.5 + v * 0.005, 0.0);
            }
        } else if (nm == "fish" && instance::className(inst) == "StringValue") {
            std::string v;
            if (prop::stringValue(inst, v))
                meta.fishName = v;
        } else if (nm == "seed") {
            double sv = 0;
            if (prop::number(inst, sv)) {
                meta.hasSeed = true;
                meta.seed = std::floor(sv);
            } else {
                std::string s;
                if (prop::stringValue(inst, s)) {
                    char* end = nullptr;
                    double d = std::strtod(s.c_str(), &end);
                    if (end != s.c_str() && std::isfinite(d)) {
                        meta.hasSeed = true;
                        meta.seed = std::floor(d);
                    }
                }
            }
        }
    }

    metaCache = meta;
    return metaCache;
}

// ---- reel GUI lookup -------------------------------------------------------

struct ReelTarget {
    uintptr_t gui = 0;
    uintptr_t bar = 0;
    uintptr_t fish = 0;
    uintptr_t player = 0;
    uintptr_t progressBox = 0;
    uintptr_t progress = 0;
};

ReelTarget reelCache;
double nextReelScan = 0;
std::mutex reelLookupLock;

// The minigame animates the fish icon, the hold bar and the catch progress
// every frame. When all of them stop moving the minigame is over (catch
// splash) or the GUI was left enabled while hidden. frozenPress blocks new
// Space presses fast (Space becomes jump once the minigame closes); a longer
// freeze drops the stale reel entirely.
constexpr double kFrozenPressSec = 0.05;
constexpr double kFrozenStaleSec = 1.0;

struct ReelSig {
    uintptr_t fish = 0, player = 0, progress = 0;
    double fishVals[6] = {};
    double playerVals[6] = {};
    double progressVals[6] = {};
    double progressRatio = 0;
    bool hasProgress = false;
    double lastMove = 0;
    bool valid = false;
};
ReelSig reelSig;
// A frozen reel that was already dropped. It stays rejected until it hides,
// closes, or starts moving again (same ScreenGui reused for a new reel).
ReelTarget staleReel;
ReelSig staleSig;
bool hasStale = false;

bool trackLive(uintptr_t track, uintptr_t fish, uintptr_t player) {
    if (!track || !fish || !player)
        return false;
    if (!memory::valid(track) || !memory::valid(fish) || !memory::valid(player))
        return false;
    if (instance::parent(fish) != track || instance::parent(player) != track)
        return false;
    if (!instance::parent(track))
        return false;
    // The game hides the reel ScreenGui when the minigame is not running.
    // Only a shown, enabled GUI counts as live.
    if (!fisch::guiShown(track) || !fisch::guiShown(fish) || !fisch::guiShown(player))
        return false;
    visual::Vec2 sz{};
    if (!prop::size(track, sz) || !std::isfinite(sz.x))
        return false;
    return sz.x > 50.0f;
}

// [0..1] absolute x,y  [2..3] absolute w,h  [4..5] UDim2 scale x,y
void readInst(uintptr_t inst, double* out) {
    for (int i = 0; i < 6; ++i)
        out[i] = 0;
    if (!inst || !memory::valid(inst))
        return;
    visual::Vec2 p{}, s{};
    float sx = 0, sy = 0;
    if (prop::pos(inst, p)) {
        out[0] = p.x;
        out[1] = p.y;
    }
    if (prop::size(inst, s)) {
        out[2] = s.x;
        out[3] = s.y;
    }
    if (prop::scale(inst, sx, sy)) {
        out[4] = sx;
        out[5] = sy;
    }
}

void readSigValues(const ReelTarget& t, ReelSig& out) {
    readInst(t.fish, out.fishVals);
    readInst(t.player, out.playerVals);
    out.hasProgress = t.progress && memory::valid(t.progress);
    if (out.hasProgress) {
        readInst(t.progress, out.progressVals);
        visual::Vec2 box{};
        double boxW = (t.progressBox && prop::size(t.progressBox, box)) ? box.x : 0.0;
        out.progressRatio = boxW > 4 ? (out.progressVals[2] / boxW) : out.progressVals[4];
    } else {
        for (int i = 0; i < 6; ++i)
            out.progressVals[i] = 0;
        out.progressRatio = 0;
    }
}

// Catch progress 0..1. The game fills the progress bar through Size.X.Scale,
// so read its width against the progress box, like readSigValues does.
// Returns -1 when the progress bar cannot be read.
double progressValue(const ReelTarget& t) {
    if (!t.progress || !memory::valid(t.progress))
        return -1.0;
    visual::Vec2 size{}, box{};
    double value = 0.0;
    if (t.progressBox && prop::size(t.progress, size) && prop::size(t.progressBox, box) && box.x > 4.0f &&
        std::isfinite(size.x))
        value = static_cast<double>(size.x) / box.x;
    else if (!scaleWVal(t.progress, value) || !std::isfinite(value))
        return -1.0;
    return std::clamp(value, 0.0, 1.0);
}

bool valsMoved(const ReelSig& a, const ReelSig& b) {
    auto moved = [](double x, double y, double eps) {
        return std::isfinite(x) && std::isfinite(y) && std::fabs(x - y) > eps;
    };
    for (int i = 0; i < 6; ++i) {
        double eps = i < 4 ? 0.05 : 0.0004;
        if (moved(a.fishVals[i], b.fishVals[i], eps) || moved(a.playerVals[i], b.playerVals[i], eps))
            return true;
        if (a.hasProgress && b.hasProgress && moved(a.progressVals[i], b.progressVals[i], eps))
            return true;
    }
    return false;
}

bool progressFull(const ReelSig& s) {
    return s.hasProgress && (s.progressRatio >= 0.98 || s.progressVals[4] >= 0.98);
}

ReelSig freshSig(const ReelTarget& t, double now) {
    ReelSig s{};
    s.fish = t.fish;
    s.player = t.player;
    s.progress = t.progress;
    readSigValues(t, s);
    s.lastMove = now;
    s.valid = true;
    return s;
}

// Returns true when the reel has been completely still for kFrozenStaleSec.
bool sampleMotion(const ReelTarget& t, double now) {
    bool same = reelSig.valid && reelSig.fish == t.fish && reelSig.player == t.player && reelSig.progress == t.progress;
    ReelSig next = reelSig;
    next.fish = t.fish;
    next.player = t.player;
    next.progress = t.progress;
    readSigValues(t, next);
    bool motion = !same || valsMoved(reelSig, next);
    if (motion || !next.valid)
        next.lastMove = now;
    next.valid = true;
    reelSig = next;

    double still = std::max(0.0, now - reelSig.lastMove);
    // A full catch bar means the catch is done: never press Space again.
    dFrozenMs.store(static_cast<int>(still * 1000.0));
    frozenPress.store(still > kFrozenPressSec || progressFull(next));
    return still > kFrozenStaleSec;
}

bool takeReel(uintptr_t gui, ReelTarget& out) {
    if (!gui || !memory::valid(gui))
        return false;
    auto bar = findChild(gui, "bar");
    if (!bar)
        return false;
    auto fish = findChild(bar, "fish");
    auto player = findChild(bar, "playerbar");
    if (!trackLive(bar, fish, player))
        return false;
    auto progressBox = findChild(bar, "progress");
    ReelTarget t{gui, bar, fish, player, progressBox, progressBox ? findChild(progressBox, "bar") : 0};
    if (hasStale && staleReel.gui == gui) {
        ReelSig cur = staleSig;
        cur.fish = t.fish;
        cur.player = t.player;
        cur.progress = t.progress;
        readSigValues(t, cur);
        if (!valsMoved(staleSig, cur))
            return false; // same frozen GUI: keep rejecting it
        hasStale = false;
        staleSig = {};
    } else if (hasStale) {
        // Another GUI is live now; the old stale one no longer matters.
        hasStale = false;
        staleSig = {};
    }
    reelCache = t;
    out = reelCache;
    return true;
}

bool findReelImpl(ReelTarget& out) {
    double now = nowSec();
    if (hasStale) {
        if (!trackLive(staleReel.bar, staleReel.fish, staleReel.player)) {
            // The stale GUI hid or closed: let a new reel through.
            hasStale = false;
            staleSig = {};
            frozenPress.store(false);
            dFrozenMs.store(0);
        } else {
            ReelSig cur = staleSig;
            cur.fish = staleReel.fish;
            cur.player = staleReel.player;
            cur.progress = staleReel.progress;
            readSigValues(staleReel, cur);
            if (valsMoved(staleSig, cur)) {
                // Motion came back: accept the GUI again.
                hasStale = false;
                staleSig = {};
                reelCache = staleReel;
                reelSig = freshSig(staleReel, now);
                dFrozenMs.store(0);
                frozenPress.store(progressFull(reelSig));
                out = reelCache;
                return true;
            }
            double still = std::max(0.0, now - staleSig.lastMove);
            dFrozenMs.store(static_cast<int>(still * 1000.0));
            frozenPress.store(true);
        }
    }
    if (trackLive(reelCache.bar, reelCache.fish, reelCache.player)) {
        if (!sampleMotion(reelCache, now)) {
            out = reelCache;
            return true;
        }
        // Frozen while shown: the minigame is over. Drop it and remember it.
        staleReel = reelCache;
        staleSig = reelSig;
        hasStale = true;
        reelCache = {};
        reelSig = {};
        frozenPress.store(true);
        return false;
    }
    reelCache = {};
    reelSig = {};
    if (!hasStale) {
        frozenPress.store(false);
        dFrozenMs.store(0);
    }

    if (now < nextReelScan)
        return false;
    nextReelScan = now + 0.05;

    auto pg = playerGui();
    if (!pg)
        return false;
    if (takeReel(findChild(pg, "reel"), out)) {
        sampleMotion(out, now);
        return true;
    }

    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(pg, offset, 64, &more);
        for (auto g : list) {
            if (!memory::valid(g))
                continue;
            if (instance::className(g) != "ScreenGui")
                continue;
            if (instance::name(g) == "hud")
                continue;
            if (takeReel(g, out)) {
                sampleMotion(out, now);
                return true;
            }
        }
        if (!more)
            break;
    }
    return false;
}

bool findReel(ReelTarget& out) {
    std::lock_guard lock(reelLookupLock);
    return findReelImpl(out);
}

// ---- physics state ---------------------------------------------------------

struct Phys {
    double t = 0;
    bool primed = false;
    double barP = 0.5;
    double barV = 0;
    double barA = 0;
    double fishP = 0.5;
    double fishV = 0;
    double fishA = 0;
    double vmax = 0.7;
    double rHat = 0.4;
    double top = 0;
    bool hasInstV = false;
    double instV = 0;
    bool haveSim = false;
    double simA = 0;
    int simDir = -1;
    double prevBarV = 0;
    int noteStreak = 0;
    bool perfectDead = false;
    bool hasProg = false;
    double prog = 0;
    double inRate = 8;
    double outRate = 6;
    bool hasOutRate = false;
    int pinionWall = 0;
    std::unordered_map<uintptr_t, double> extras;
    std::unordered_map<uintptr_t, double> noteY;
} phys;

// ---- forced non-perfect catches -------------------------------------------

// The game counts a Perfect Catch! only when the fish never leaves the bar.
// For a chosen share of reels, briefly move the bar off the fish so the catch
// is normal. With big fishbar on, extras shrinks and parks the bar through
// slipBarSize()/slipBarPos(); with it off, the reel steering moves the bar.
constexpr double kSlipBarSize = 0.30;
constexpr double kSlipMaxSec = 0.80;
constexpr double kSlipOutsideSec = 0.12;
constexpr double kSlipStartProgress = 0.50;
constexpr double kSlipEndProgress = 0.90;
constexpr double kSlipAbortProgress = 0.25;

enum class SlipPhase { Idle, Active, Done };

struct SlipState {
    SlipPhase phase = SlipPhase::Idle;
    bool allow = false;
    double activeSec = 0;
    double outsideSec = 0;
};
SlipState slip;
std::atomic<double> slipSizeStore{0.0};
std::atomic<double> slipPosStore{0.5};

// Publish the big fishbar override: shrink the bar and park it on the far
// side of the fish. Size goes last because extras reads size > 0 as valid.
void publishSlip(double fishP, bool bigBar, int bigBarPct) {
    double slipSize = std::min(kSlipBarSize, std::max(0.15, bigBarPct / 100.0));
    slipPosStore.store(fishP < 0.5 ? 1.0 - slipSize * 0.5 : slipSize * 0.5);
    slipSizeStore.store(bigBar ? slipSize : 0.0);
}

void endSlip(bool missed) {
    if (slip.phase == SlipPhase::Active) {
        slip.phase = SlipPhase::Done;
        if (missed)
            ++dSlips;
        else
            ++dSlipAborts;
    }
    slipSizeStore.store(0.0);
    dSlipOutsideMs.store(0);
}

// Fish icon fully clear of the player's bar, from the shown GUI rectangles.
// The game's IsInBar lets the fish center sit half a fish width past the bar
// edge, so the whole icon must clear the bar before the game counts it out.
bool fishOutsideBar(uintptr_t fish, uintptr_t player, uintptr_t track) {
    visual::Vec2 fp{}, fs{}, pp{}, ps{}, bp{}, bs{};
    if (!prop::pos(fish, fp) || !prop::size(fish, fs) || !prop::pos(player, pp) || !prop::size(player, ps) ||
        !prop::pos(track, bp) || !prop::size(track, bs) || bs.x <= 0 || ps.x <= 0)
        return false;
    double fishLeft = (fp.x - bp.x) / bs.x;
    double fishRight = (fp.x + fs.x - bp.x) / bs.x;
    double left = (pp.x - bp.x) / bs.x;
    double right = (pp.x + ps.x - bp.x) / bs.x;
    return fishRight < left - 0.005 || fishLeft > right + 0.005;
}

void resetPhys() {
    phys.t = 0;
    phys.primed = false;
    phys.barV = 0;
    phys.barA = 0;
    phys.fishV = 0;
    phys.fishA = 0;
    phys.vmax = 0.7;
    phys.top = 0;
    phys.hasInstV = false;
    phys.instV = 0;
    phys.haveSim = false;
    phys.simA = 0;
    phys.simDir = -1;
    phys.prevBarV = 0;
    phys.noteStreak = 0;
    phys.perfectDead = false;
    phys.hasProg = false;
    phys.prog = 0;
    phys.inRate = 8;
    phys.outRate = 6;
    phys.hasOutRate = false;
    phys.pinionWall = 0;
    phys.extras.clear();
    phys.noteY.clear();
    metaValid = false;
    slip = {};
    slipSizeStore.store(0.0);
    dSlipState.store(0);
    dSlipArmed.store(0);
    dSlipOutsideMs.store(0);
    dProgressPct.store(-1);
}

bool predictReel(double barP, double barV, double barA, int curDir, double fishP, double fishV, double fishA,
    const std::vector<std::pair<double, double>>& extras, double half, double lo, double hi,
    double targetSpeed, double smoothT, double elastic, double tol) {
    auto bodyAt = [](double p0, double v0, double a0, int i) {
        double t = i / 60.0;
        double fp;
        if (a0 * v0 < 0 && std::fabs(a0) > 0.8 && std::fabs(v0) > 0.02) {
            double tStop = std::clamp(-v0 / a0, 0.0, 0.35);
            if (t > tStop)
                t = tStop;
            fp = p0 + v0 * t + 0.5 * a0 * t * t;
        } else {
            double coast = std::min(t, 0.16);
            double rest = t - coast;
            fp = p0 + v0 * coast;
            if (rest > 0)
                fp += v0 * 0.12 * (1 - std::exp(-rest / 0.12));
        }
        return std::clamp(fp, 0.0, 1.0);
    };

    std::vector<std::array<double, 18>> paths;
    auto addPath = [&](double p0, double v0, double a0) {
        std::array<double, 18> path{};
        for (int i = 1; i <= 18; ++i)
            path[static_cast<size_t>(i - 1)] = bodyAt(p0, v0, a0, i);
        paths.push_back(path);
    };
    addPath(fishP, fishV, fishA);
    for (const auto& e : extras)
        addPath(e.first, e.second, 0.0);

    bool narrow = half < 0.11;
    auto loss = [&](int dir) {
        double p = barP, v = barV, a = barA;
        if (dir != curDir)
            a = 0;
        double lost = (dir == curDir) ? -0.02 : 0;
        for (int i = 1; i <= 18; ++i) {
            double tv = dir * targetSpeed;
            if (p <= lo && tv < 0)
                tv = 0;
            else if (p >= hi && tv > 0)
                tv = 0;
            double nv = v;
            smoothDamp(v, tv, a, smoothT, 1.0 / 60.0, nv);
            v = nv;
            p += v / 60.0;
            if (p <= lo) {
                p = lo;
                if (v < 0)
                    v *= -elastic;
            } else if (p >= hi) {
                p = hi;
                if (v > 0)
                    v *= -elastic;
            }
            double weight = narrow ? (1.0 / (1.0 + (i - 1) * 0.35)) : (i <= 8 ? 1.4 : 0.6);
            for (const auto& path : paths) {
                double pos = path[static_cast<size_t>(i - 1)];
                double miss = std::fabs(pos - p) - (half + 0.01);
                if (miss > 0)
                    lost += weight * (2.5 + miss * 40);
                else
                    lost += weight * (std::fabs(pos - p) / std::max(half, 0.04)) * 0.08;
            }
            double room = std::max((hi - lo) * 0.5, 0.02);
            double stray = std::max(0.0, std::fabs(p - 0.5) - room * tol);
            if (stray > 0)
                lost += weight * stray * (8 + stray * 24);
        }
        return lost;
    };
    return loss(1) < loss(-1);
}

// ---- hold control ----------------------------------------------------------

void holdReel(bool on, bool force) {
    const auto& cfg = config::current().fisch;
    bool stellar = stellarRod();
    bool zodiac = stellar && rodmodes::zodiacOpen();
    if (zodiac && !force)
        on = false;
    bool click = stellar ? !zodiac : (cfg.reelMode == "Click box");
    double now = nowSec();
    // Space is jump when the reel minigame is not up. After a reel ends, keep
    // it released for a short moment so no stray press makes the player jump.
    if (on && !force && (now < suppressUntil.load() || frozenPress.load()))
        on = false;

    std::lock_guard lock(holdLock);
    if (!force && on == holdingFlag.load())
        return;

    if (!force) {
        int cps = std::clamp(cfg.reelCps, 1, 60);
        if (now - lastHoldAt < 1.0 / cps)
            return;
    }

    if (on) {
        if (click) {
            fisch::hold(kSpace, false);
            if (!clickHoldArmed)
                mouseInClickBox(cfg.clickX, cfg.clickY, cfg.clickW, cfg.clickH);
            fisch::mouse(true);
            clickHoldArmed = true;
        } else {
            if (clickHoldArmed) {
                fisch::mouse(false, true);
                clickHoldArmed = false;
            }
            fisch::hold(kSpace, true);
        }
        holdingFlag = true;
    } else {
        fisch::hold(kSpace, false);
        if (clickHoldArmed) {
            fisch::mouse(false, true);
            clickHoldArmed = false;
        }
        holdingFlag = false;
    }
    lastHoldAt = now;
}

} // namespace

// ---- public API ------------------------------------------------------------

double slipBarSize() {
    return slipSizeStore.load();
}

double slipBarPos() {
    return slipPosStore.load();
}

void setHold(bool on, bool force) {
    holdReel(on, force);
}

bool holding() {
    return holdingFlag.load();
}

bool active() {
    return activeFlag.load();
}

void reset() {
    holdReel(false, true);
    resetPhys();
    {
        std::lock_guard lock(reelLookupLock);
        reelCache = {};
        reelSig = {};
        staleReel = {};
        staleSig = {};
        hasStale = false;
    }
    frozenPress.store(false);
    dFrozenMs.store(0);
    activeFlag = false;
    lastSawReel = 0;
    nextReelScan = 0;
}

bool guiOpen() {
    ReelTarget t{};
    return findReel(t);
}

bool rollNormalCatch(int perfectPct) {
    int chance = std::clamp(perfectPct, 0, 100);
    return chance < 100 && static_cast<int>(rand01() * 100.0f) < 100 - chance;
}

// True while the reel bar is shown and enabled and the catch progress is below
// half. The instant catch feature rolls one catch per shown reel and clears
// the reel's perfect flag while it is up. Motion is ignored here: an instant
// reel sits still for about a second and then fills on its only update, so the
// motion checks in findReelImpl would drop it.
bool barShown() {
    static std::mutex lock;
    static ReelTarget cached{};
    static double nextScan = 0;
    std::lock_guard hold(lock);

    auto usable = [](const ReelTarget& t) {
        if (!trackLive(t.bar, t.fish, t.player))
            return false;
        double progress = progressValue(t);
        return progress >= 0.0 && progress < 0.5;
    };
    if (cached.bar && usable(cached))
        return true;
    cached = {};

    double now = nowSec();
    if (now < nextScan)
        return false;
    nextScan = now + 0.05;

    auto tryGui = [&](uintptr_t gui) {
        if (!gui || instance::className(gui) != "ScreenGui")
            return false;
        auto bar = findChild(gui, "bar");
        if (!bar)
            return false;
        auto fish = findChild(bar, "fish");
        auto player = findChild(bar, "playerbar");
        if (!trackLive(bar, fish, player))
            return false;
        auto progressBox = findChild(bar, "progress");
        ReelTarget t{gui, bar, fish, player, progressBox, progressBox ? findChild(progressBox, "bar") : 0};
        double progress = progressValue(t);
        if (progress < 0.0 || progress >= 0.5)
            return false;
        cached = t;
        return true;
    };

    auto pg = playerGui();
    if (!pg)
        return false;
    if (tryGui(findChild(pg, "reel")))
        return true;
    for (size_t offset = 0; offset < 512; offset += 64) {
        bool more = false;
        auto list = instance::children(pg, offset, 64, &more);
        for (auto g : list) {
            if (!memory::valid(g) || instance::name(g) == "hud")
                continue;
            if (tryGui(g))
                return true;
        }
        if (!more)
            break;
    }
    return false;
}

int run(bool) {
    while (!api::stopping()) {
        dBeat.store(monoMs());
        if (!api::ready() || !fisch::inPlace()) {
            dFound.store(0);
            reset();
            sleepMs(50);
            continue;
        }
        const auto& cfg = config::current().fisch;
        if (!cfg.autoReel || (cfg.reelOnlyAuto && !cfg.enabled)) {
            dFound.store(0);
            holdReel(false, true);
            resetPhys();
            activeFlag = false;
            frozenPress.store(false);
            dFrozenMs.store(0);
            sleepMs(16);
            continue;
        }

        ReelTarget t{};
        if (!findReel(t)) {
            dFound.store(0);
            activeFlag = false;
            if (lastSawReel > 0) {
                double now = nowSec();
                suppressUntil.store(now + 0.35);
                holdReel(false, true);
                if (now - lastSawReel > 0.3) {
                    resetPhys();
                    lastSawReel = 0;
                }
            }
            sleepMs(16);
            continue;
        }
        lastSawReel = nowSec();
        dFound.store(1);
        dLastSaw.store(lastSawReel);
        dGui.store(t.gui);
        dBar.store(t.bar);

        if (stellarRod() && rodmodes::zodiacOpen()) {
            activeFlag = false;
            holdReel(false, true);
            sleepMs(16);
            continue;
        }
        if (rodmodes::tranquilityRod() || rodmodes::rhythmActive()) {
            activeFlag = false;
            holdReel(false, true);
            resetPhys();
            sleepMs(16);
            continue;
        }
        if (!fisch::focused()) {
            activeFlag = false;
            holdReel(false, true);
            sleepMs(16);
            continue;
        }
        activeFlag = true;

        double now = nowSec();
        double dt = phys.t > 0 ? std::clamp(now - phys.t, 1.0 / 240.0, 0.08) : (1.0 / 60.0);

        // Mid-catch attach: snapshot the pose instead of inventing velocity.
        if (!phys.primed) {
            double barP0 = 0.5, fishP0 = 0.5;
            if (!scaleXVal(t.player, barP0))
                barP0 = relX(t.player, t.bar);
            if (!scaleXVal(t.fish, fishP0))
                fishP0 = relX(t.fish, t.bar);
            phys.barP = barP0;
            phys.fishP = fishP0;
            phys.barV = 0;
            phys.fishV = 0;
            phys.barA = 0;
            phys.t = now;
            phys.primed = true;
            // Pick whether this catch may lose its Perfect Catch! status.
            // Instant catch ends the reel before the bar slip can run, so its
            // own thread rolls and clears the reel's perfect flag instead.
            slip.allow = !config::current().fischinstantcatch.enabled && rollNormalCatch(cfg.perfectPct);
            dSlipArmed.store(slip.allow ? 1 : 0);
            sleepMs(16);
            continue;
        }
        phys.t = now;

        double barP = 0.5, fishP = 0.5;
        if (!scaleXVal(t.player, barP))
            barP = relX(t.player, t.bar);
        if (!scaleXVal(t.fish, fishP))
            fishP = relX(t.fish, t.bar);

        double barSize = 0;
        if (!scaleWVal(t.player, barSize) || barSize <= 0) {
            barSize = 0.3;
            visual::Vec2 bw{}, pw{};
            if (prop::size(t.bar, bw) && prop::size(t.player, pw) && bw.x > 0)
                barSize = pw.x / bw.x;
        }
        double half = barSize * 0.5;
        double lo = half, hi = 1.0 - half;

        const Meta& meta = readMeta(t.gui);
        phys.rHat = phys.rHat * 0.7 + meta.r * 0.3;

        double barV = (barP - phys.barP) / dt;
        double fishV = (fishP - phys.fishP) / dt;
        phys.barV += (barV - phys.barV) * 0.7;
        phys.fishV += (fishV - phys.fishV) * 0.7;
        phys.barP = barP;
        phys.fishP = fishP;
        phys.vmax = std::max({phys.vmax * 0.995, std::fabs(barV) * 1.05, 0.28});

        double rel = fishP - barP;
        double accelStat = meta.accel;
        double moveStat = meta.move;
        double elastic = meta.elastic;
        double multi = 1.0;
        double targetSpeed = moveStat * std::clamp(accelStat, -1.0, 1.0) * 1.5 * multi;
        phys.top *= 0.998;
        if (barP > lo + 0.02 && barP < hi - 0.02)
            phys.top = std::max(phys.top, std::fabs(phys.barV));
        if (targetSpeed >= 0)
            targetSpeed = std::max(targetSpeed, phys.top);
        else
            targetSpeed = std::min(targetSpeed, -phys.top);
        double smoothT = std::clamp(0.85 / std::sqrt(std::max(std::fabs(accelStat), 1e-3)) / std::max(multi, 0.05), 0.05, 4.0);
        double reelA = phys.hasInstV ? (fishV - phys.instV) / std::max(dt, 1e-4) : 0;
        phys.instV = fishV;
        phys.hasInstV = true;

        int curDir = holding() ? 1 : -1;
        double accNow = (phys.haveSim && curDir == phys.simDir) ? phys.simA : 0;
        double tvNow = curDir * targetSpeed;
        if (barP <= lo && tvNow < 0)
            tvNow = 0;
        else if (barP >= hi && tvNow > 0)
            tvNow = 0;
        double seenV = phys.barV;
        if (phys.haveSim) {
            double predV = seenV;
            double acc = accNow;
            smoothDamp(phys.prevBarV, tvNow, acc, smoothT, dt, predV);
            if (std::fabs(predV - seenV) > 0.45)
                accNow = 0;
            else
                accNow = acc;
        }
        phys.haveSim = true;
        phys.simA = accNow;
        phys.simDir = curDir;
        phys.prevBarV = seenV;

        // Extra fish icons in the track.
        std::vector<std::pair<double, double>> extras;
        {
            std::vector<uintptr_t> kids;
            collectChildren(t.bar, kids, 64);
            std::unordered_map<uintptr_t, double> nextExtras;
            for (auto d : kids) {
                if (d == t.fish || d == t.player)
                    continue;
                if (instance::className(d) != "Frame")
                    continue;
                bool vis = true;
                if (prop::visible(d, vis) && !vis)
                    continue;
                if (!findChild(d, "icon"))
                    continue;
                double x = 0;
                if (!scaleXVal(d, x))
                    continue;
                double ev = 0;
                auto it = phys.extras.find(d);
                if (it != phys.extras.end())
                    ev = (x - it->second) / std::max(dt, 1e-4);
                nextExtras[d] = x;
                if (extras.size() < 4)
                    extras.emplace_back(x, ev);
            }
            phys.extras = std::move(nextExtras);
        }

        // Catch progress, 0..1. If it cannot be read, never slip.
        double catchProgress = progressValue(t);
        if (catchProgress < 0.0) {
            catchProgress = 1.0;
            dProgressPct.store(-1);
        } else {
            dProgressPct.store(static_cast<int>(catchProgress * 100.0));
        }

        // Forced normal catch: keep the bar off the fish once, then resume.
        if (slip.phase == SlipPhase::Active) {
            slip.activeSec += dt;
            if (catchProgress < kSlipAbortProgress || catchProgress >= kSlipEndProgress ||
                slip.activeSec >= kSlipMaxSec) {
                endSlip(false);
            } else {
                publishSlip(fishP, cfg.bigBar, cfg.bigBarPct);
                if (fishOutsideBar(t.fish, t.player, t.bar))
                    slip.outsideSec += dt;
                if (slip.outsideSec >= kSlipOutsideSec)
                    endSlip(true);
                else
                    dSlipOutsideMs.store(static_cast<int>(slip.outsideSec * 1000.0));
            }
        } else if (slip.phase == SlipPhase::Idle && slip.allow && catchProgress >= kSlipStartProgress &&
            catchProgress < kSlipEndProgress) {
            slip.phase = SlipPhase::Active;
            slip.activeSec = 0;
            slip.outsideSec = 0;
            dSlipOutsideMs.store(0);
            publishSlip(fishP, cfg.bigBar, cfg.bigBarPct);
        }
        dSlipState.store(static_cast<int>(slip.phase));

        bool want = false;
        if (slip.phase == SlipPhase::Active) {
            // Steer the bar away from the fish (used when big fishbar is off).
            want = relX(t.fish, t.bar) < relX(t.player, t.bar);
        } else if (barSize < 0.98) {
            double tol = std::clamp(cfg.tolerance / 100.0, 0.0, 1.0);
            want = predictReel(barP, seenV, accNow, curDir, fishP, fishV, reelA, extras, half, lo, hi,
                targetSpeed, smoothT, elastic, tol);
        }

        // Pinion's Aria: falling notes and edge catches.
        if (slip.phase != SlipPhase::Active && (pinionRod() || cfg.pinionNoteMode) && t.player && t.bar) {
            bool hasCatch = false;
            double catchX = 0, catchD = 0, catchFall = 0;
            visual::Vec2 ppos{}, psz{}, bpos{}, bsz{};
            bool okP = prop::pos(t.player, ppos) && prop::size(t.player, psz) && psz.y > 0;
            bool okB = prop::pos(t.bar, bpos) && prop::size(t.bar, bsz) && bsz.x > 0;
            if (okP && okB) {
                double edgeY = ppos.y + psz.y * 0.5;
                uintptr_t root = t.gui ? t.gui : t.bar;
                std::vector<uintptr_t> nodes;
                descendants(root, nodes, 700);
                std::unordered_map<uintptr_t, double> nextY;
                for (auto d : nodes) {
                    if (d == t.fish || d == t.player || d == t.bar)
                        continue;
                    bool vis = true;
                    if (prop::visible(d, vis) && !vis)
                        continue;
                    visual::Vec2 osz{}, op{};
                    if (!prop::size(d, osz) || !std::isfinite(osz.x) || !std::isfinite(osz.y))
                        continue;
                    if (!(osz.x > 4 && osz.y > 4 && osz.x < bsz.x * 0.55))
                        continue;
                    if (!prop::pos(d, op))
                        continue;
                    double cy = op.y + osz.y * 0.5;
                    auto it = phys.noteY.find(d);
                    bool hasPrev = it != phys.noteY.end();
                    double prevY = hasPrev ? it->second : 0;
                    nextY[d] = cy;
                    double dist = edgeY - cy;
                    if (hasPrev && cy - prevY > 0.2 && dist > -psz.y && dist < 520) {
                        double x = (op.x + osz.x * 0.5 - bpos.x) / bsz.x;
                        double fall = (cy - prevY) / std::max(dt, 1.0 / 240.0);
                        double prevDist = edgeY - prevY;
                        if (prevDist > 6 && dist <= 6) {
                            if (std::fabs(x - barP) <= half + 0.03)
                                phys.noteStreak = std::min(phys.noteStreak + 1, 12);
                            else
                                phys.noteStreak = 0;
                        }
                        if (x > 0.02 && x < 0.98 && (!hasCatch || dist < catchD)) {
                            hasCatch = true;
                            catchX = x;
                            catchD = dist;
                            catchFall = fall;
                        }
                    }
                }
                phys.noteY = std::move(nextY);
            }

            if (std::fabs(fishP - barP) > half + 0.02)
                phys.perfectDead = true;

            double progVal = progressValue(t);
            bool gotProg = progVal >= 0.0;
            if (gotProg && phys.hasProg) {
                double rate = (progVal - phys.prog) * 100.0 / std::max(dt, 1.0 / 240.0);
                if (std::fabs(fishP - barP) <= half)
                    phys.inRate = phys.inRate * 0.85 + std::clamp(rate, 0.0, 40.0) * 0.15;
                else if (rate < 0) {
                    phys.outRate = phys.outRate * 0.85 + std::clamp(-rate, 0.0, 40.0) * 0.15;
                    phys.hasOutRate = true;
                }
                if (rate > 4)
                    phys.noteStreak = std::min(phys.noteStreak + 1, 8);
                else if (rate < -4)
                    phys.noteStreak = 0;
            }
            if (gotProg) {
                phys.prog = progVal;
                phys.hasProg = true;
            }

            if (!hasCatch) {
                phys.pinionWall = 0;
            } else {
                double risk = std::clamp(cfg.pinionRisk, 0, 100) / 100.0;
                double speed = std::max({std::fabs(targetSpeed), std::fabs(phys.barV), 0.22});
                double timeLeft = catchD / std::max(catchFall, 8.0);
                phys.pinionWall = 0;
                double fishAt = fishP + fishV * std::clamp(timeLeft, 0.0, 0.4);
                double reach = (half - 0.012) * risk;
                double edge = half - 0.008;
                double edgeGap = std::max(0.0, std::fabs(catchX - barP) - edge);
                double timeToTouch = edgeGap / speed;
                double safeLo = fishAt - reach, safeHi = fishAt + reach;
                double noteLo = catchX - edge, noteHi = catchX + edge;
                double overlapLo = std::max(safeLo, noteLo), overlapHi = std::min(safeHi, noteHi);
                bool canTouchSafe = overlapLo <= overlapHi && timeToTouch <= timeLeft;
                double aim = canTouchSafe ? std::clamp(barP, overlapLo, overlapHi) : barP;
                bool notesFirst = cfg.pinionStyle == "Notes";

                if (notesFirst) {
                    int streak = phys.noteStreak;
                    double cover = half * (streak >= 7 ? 0.3 : 0.5);
                    double gap = std::max(0.0, std::fabs(catchX - barP) - cover);
                    double timeTo = gap / speed;
                    bool commit = streak >= 6 || timeTo + 0.08 >= timeLeft || timeLeft <= 0.28;
                    if (commit && gap > 0.008)
                        want = catchX >= barP;
                } else if (!phys.perfectDead) {
                    if (canTouchSafe && std::fabs(aim - barP) > 0.012)
                        want = aim >= barP;
                } else if (edgeGap > 0.012) {
                    double leave = std::max(0.0, std::fabs(catchX - fishAt) - edge);
                    double outside = leave / speed;
                    double inR = phys.inRate;
                    double outR = phys.hasOutRate ? phys.outRate : std::max(4.0, inR * 0.75);
                    int streak = phys.noteStreak;
                    double hitValue = 7.0 + streak * 3.5;
                    if (streak >= 2)
                        hitValue += 10.0 + (100.0 - (phys.hasProg ? phys.prog : 0.5) * 100.0) * 0.08;
                    double loss = outside * outR;
                    bool rush = timeToTouch <= timeLeft && (canTouchSafe || hitValue > loss);
                    if (!rush && timeToTouch > timeLeft) {
                        int dir = catchX >= barP ? 1 : -1;
                        double wall = dir > 0 ? hi : lo;
                        double bounceTrip = (std::fabs(wall - barP) + std::max(0.0, std::fabs(catchX - wall) - edge)) / speed;
                        if (bounceTrip <= timeLeft && hitValue > bounceTrip * outR) {
                            rush = true;
                            phys.pinionWall = dir;
                        }
                    }
                    if (rush) {
                        int dir = phys.pinionWall != 0 ? phys.pinionWall
                            : ((aim != barP) ? (aim >= barP ? 1 : -1) : (catchX >= barP ? 1 : -1));
                        bool atWall = phys.pinionWall != 0 &&
                            ((dir > 0 && barP >= hi - 0.04) || (dir < 0 && barP <= lo + 0.04));
                        if (atWall || (phys.pinionWall != 0 && phys.barV * dir < -0.04)) {
                            phys.pinionWall = 0;
                            want = dir < 0;
                        } else {
                            want = dir > 0;
                        }
                    }
                }
            }
        }

        holdReel(want, false);
        (void)rel;
        sleepMs(16);
    }

    reset();
    return 0;
}

std::string diag() {
    long long beat = dBeat.load();
    long long age = beat > 0 ? monoMs() - beat : -1;
    double last = dLastSaw.load();
    double now = nowSec();
    double seenAge = last > 0 ? now - last : -1.0;
    char buf[768];
    std::snprintf(buf, sizeof(buf),
        "{\"found\":%d,\"active\":%s,\"holding\":%s,\"heartbeatAgeMs\":%lld,\"lastSeenAgeSec\":%.2f,\"stillMs\":%d,\"frozenPress\":%s,\"gui\":\"0x%llx\",\"bar\":\"0x%llx\","
        "\"slip\":{\"state\":%d,\"armed\":%s,\"outsideMs\":%d,\"progressPct\":%d,\"slips\":%llu,\"aborts\":%llu,\"overrideSize\":%.2f,\"overridePos\":%.2f}}",
        dFound.load(), activeFlag.load() ? "true" : "false", holdingFlag.load() ? "true" : "false",
        age, seenAge < 0 ? -1.0 : seenAge, dFrozenMs.load(), frozenPress.load() ? "true" : "false",
        static_cast<unsigned long long>(dGui.load()), static_cast<unsigned long long>(dBar.load()),
        dSlipState.load(), dSlipArmed.load() ? "true" : "false", dSlipOutsideMs.load(), dProgressPct.load(),
        dSlips.load(), dSlipAborts.load(), slipSizeStore.load(), slipPosStore.load());
    return buf;
}

} // namespace fisch::reel
