#pragma once

#include "roblox.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>

namespace features {

enum class Name { Esp, Aimbot, Triggerbot, Fly, Freecam, Infjump, Noclip };

bool on(Name name);
void start();
void update();

}

namespace input {

inline constexpr int64_t clickEvent = 0x4e6f78;

bool key(int code);
bool key(const std::vector<int>& codes);
bool held(int code);
bool tap(int code);
bool button(int code);
bool button(const std::vector<int>& codes);
bool pressed(int code);
pid_t take(int code);
bool focused();
bool typing();
bool robloxFocused();
bool moveTo(float x, float y);
bool leftDown();
bool leftUp();
bool leftClick(int ms = 30);
bool rightClick(int ms = 30);
bool down(int code);
bool up(int code);
bool flyFocused();
void update();
bool position(const visual::State& state, visual::Vec2& point);
bool aim(uintptr_t cam, const visual::Vec3& point, float smoothness = 1.0f);
void aimReset();
void traceLoop(bool focused, bool held, bool mouse);
void tracePick(bool ok, int stage, uintptr_t target = 0);
void traceWorker();
uint64_t sequence();
void wait(uint64_t seen, int ms);
std::string traceJson();

}

namespace clicktp {

bool set();
void run();

}

namespace tptoplayer {

enum class Result { Done, Missing, Unavailable, Failed };

Result set(const std::string& username);

}

namespace position {

bool save();
bool teleport();
int run(bool background = false);

}

namespace hitboxexpander {

struct Saved {
    uintptr_t inst;
    visual::Vec3 base;
    visual::Vec3 applied;
};

int run(bool background = false);

}

namespace humanoid {

int run(bool background = false);

}

namespace hitsounds {

int run(bool background = false);

}

namespace walkspeed {

using uptr = uintptr_t;

float get(uptr inst);
bool set(uptr inst, float speed);
void run(uptr inst);

}

namespace jumppower {

float get(uintptr_t inst);
bool set(uintptr_t inst, float value);
void run(uintptr_t inst);

}

namespace jumpheight {

float get(uintptr_t inst);
bool set(uintptr_t inst, float value);
void run(uintptr_t inst);

}

namespace usejumppower {

bool get(uintptr_t inst);
bool set(uintptr_t inst, bool value);
void run(uintptr_t inst);

}

namespace velocityspeed {

using uptr = uintptr_t;

bool set(float x, float z, float speed);
int run(bool background = false);

}

namespace esp {

using uptr = uintptr_t;

struct Rect {
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
};

struct Frame {
    std::string name;
    Rect box;
    std::vector<std::pair<visual::Vec2, visual::Vec2>> bones;
    visual::Vec2 corners[8]{};
    bool box3d = false;
    visual::Vec2 tracer[2]{};
    bool hasTracer = false;
    float health = 0;
    float maxHealth = 0;
    float width = 0;
    float height = 0;
    float color[3] = {0.949f, 0.953f, 0.953f};
    bool healthKnown = true;
    bool visible = false;
    bool offscreen = false;
    float arrowX = 0;
    float arrowY = 0;
    float arrowDistance = 0;
};

bool partBox(const basepart::Data& part, const visual::State& state, Rect& out);
void addBox(Rect& out, const Rect& box, bool& first);
std::vector<Frame> frames(uptr base);

struct Frames {
    std::vector<Frame> frames;
    float width = 0;
    float height = 0;
    visual::Vec2 desyncPosition{};
    bool hasDesyncPosition = false;
};

namespace stabilizer {
struct Pose {
    uintptr_t character = 0;
    uintptr_t humanoid = 0;
    uintptr_t hrp = 0;
    std::vector<basepart::Data> parts;
    visual::Vec3 hrpPos;
    int idleTicks = 0;
    bool ready = false;
};
}

}

namespace radar {

struct Point {
    float x = 0;
    float y = 0;
};

struct Blip {
    Point at;
    float depth = 0;
    float height = 0;
    float color[3] = {1, 1, 1};
    bool local = false;
    bool onRadar = false;
};

struct Box {
    Point corners[8]{};
    float cornerDepth[8]{};
    bool cornerOk[8]{};
    float color[3] = {0.55f, 0.85f, 1.0f};
    float team[3] = {1, 1, 1};
    float depth = 0;
    bool onRadar = false;
    bool fill = false;
    bool roof = false;
    bool fade = false;
};

struct Snapshot {
    float width = 0;
    float height = 0;
    float zoom = 1;
    float yaw = 0;
    float pitch = 0;
    bool orbiting = false;
    std::vector<Blip> blips;
    std::vector<Box> boxes;
    std::vector<Box> players;
};

Snapshot update(uintptr_t base);
float zoom();
void setZoom(float value);
void pinch(float magnification);
bool orbit();
void setOrbit(bool on);
void drag(float dx, float dy);
bool isDragging();
void setDragging(bool on);

}

namespace overlay {

int run(bool background = false);

}

namespace aimstep {

// Time-based aim smoothing shared by mouse and camera aim (WeirdExt model).
// smoothness 0 means no smoothing: the aim turns the full error at once and
// stays locked. Higher values turn a smaller part of the error each step,
// with 2 the smoothest.
inline float gain(float smoothness, std::chrono::steady_clock::time_point& last, float* stepSeconds = nullptr) {
    auto now = std::chrono::steady_clock::now();
    float elapsed = last.time_since_epoch().count() ? std::chrono::duration<float>(now - last).count() : 0.004f;
    if (!(elapsed > 0.0f) || elapsed > 0.05f)
        elapsed = 0.004f;
    last = now;
    elapsed = std::clamp(elapsed, 0.001f, 0.05f);
    if (stepSeconds)
        *stepSeconds = elapsed;
    smoothness = std::clamp(smoothness, 0.0f, 2.0f);
    if (smoothness <= 0.0f)
        return 1.0f;
    // Rate falls with smoothness: 6/s at 1 (the old default speed) and 2/s
    // at 2 (the smoothest). Low values stay responsive while the top end
    // stays smooth across the whole slider.
    float rate = 12.0f / (smoothness * (1.0f + smoothness));
    return std::clamp(1.0f - std::exp(-rate * elapsed), 0.0f, 1.0f);
}

}

namespace camera {

using uptr = uintptr_t;

bool aim(uptr cam, const visual::Vec3& point, float smoothness = 1.0f);

}

namespace freecam {

void reset();
bool update(float x, float y, float z, float sec);
int run(bool background = false);

}

namespace infjump {

int run(bool background = false);

}

namespace noclip {

int run(bool background = false);

}

namespace desync {

struct Patch {
    uintptr_t addr = 0;
    int32_t original = 0;
    bool saved = false;
};

int run(bool background = false);
void mark();

}

namespace chams {

struct Layer {
    uint8_t fill{};
    uint32_t flags{};
    uint32_t param{};
    uint32_t flags2{};
    uint32_t color{};
};

int run(bool background = false);
void ghost(uintptr_t layer, uint32_t param);
void wire(uintptr_t layer, uint32_t param);

}

namespace workspace {

uintptr_t lighting();
int run(bool background = false);

}

namespace gravity {

float get();
bool set(float value);
void run();

}

namespace fullbright {

void run();

}

namespace fov {

void run();

}

namespace nofog {

void run();

}

namespace unlockedcamerazoom {

void run();

}

namespace btools {

void run();

}

namespace spectate {

struct Saved {
    uintptr_t game = 0;
    uintptr_t camera = 0;
    uintptr_t subject = 0;
    uintptr_t original = 0;
    bool humanoid = false;
    int32_t cameraType = 0;
    bool hasType = false;
    float minZoom = 0;
    float maxZoom = 0;
    int32_t cameraMode = 0;
    bool hasMinZoom = false;
    bool hasMaxZoom = false;
    bool hasCameraMode = false;
    std::string username;
};

void run();

}

namespace aimbot {

using uptr = uintptr_t;

bool pick(uptr& target, const visual::State& state, const visual::Vec2& center, visual::Vec3& point);
bool triggerActive();
void activationUpdate(bool focused, bool triggerHeld);
void activationReset();
float distance(const visual::Vec3& a, const visual::Vec3& b);
// playerDistance is squared studs.
float rank(float screenDistance, float playerDistance);
bool cameraMode(uptr base, uptr& target);
bool mouseMode(uptr base, uptr& target);
bool silentMode(uptr base, uptr& target);
bool silent();
void silentPause();
bool silentReset();
bool codeArm(std::vector<uint8_t>& code);
bool codeX86(std::vector<uint8_t>& code);

struct Ray {
    uptr fn = 0;
    uint64_t active = 0;
    uint32_t on = 0;
    uint32_t seq = 0;
    visual::Vec3 point{};
    float pad = 0;
    visual::Vec3 origin{};
    float radius = 256;
    uint64_t hits = 0;
};

struct Silent {
    memory::Hook hook;
    uint64_t epoch = 0;
    uint32_t seq = 0;
};

int run(bool background = false);

}

namespace wallcheck {

bool visible(const visual::Vec3& origin, const visual::Vec3& target);
// Nearest wall box hit along a normalized ray, as a distance in studs.
bool raycast(const visual::Vec3& origin, const visual::Vec3& direction, float maxDistance, float& distance);
// True once the current wall part list has been read at least once.
bool loaded();
int run(bool background = false);

}

namespace pftracers {

// One Phantom Forces shot line from the muzzle to the hit point.
struct Shot {
    visual::Vec3 start{};
    visual::Vec3 end{};
    std::chrono::steady_clock::time_point at{};
};

}

namespace checks {

enum class FriendStatus : uint32_t {
    LocalPlayer,
    NotFriends,
    Friends,
    PendingFriendRequest,
    IncomingFriendRequest
};

struct FriendNode {
    uintptr_t prev;
    uintptr_t next;
    int64_t userId;
    int64_t otherId;
    uint32_t status;
};

bool alive(uintptr_t humanoid);
bool sameTeam(uintptr_t player, uintptr_t local);
FriendStatus friendStatus(uintptr_t player, uintptr_t local);
bool friends(uintptr_t player, uintptr_t local);
bool whitelisted(uintptr_t player, const std::vector<std::string>& list);
bool skip(uintptr_t player, uintptr_t local, const std::vector<std::string>& list, bool friendcheck, bool universal);

}

namespace triggerbot {

uintptr_t target(uintptr_t base);
int delay();
int reactionTime();
int run(bool background = false);

}

namespace luagc {

struct Item {
    std::string key;
    bool isBool = false;
    double num = 0;
    bool flag = false;
    // For table values stored under key: zero the recoil impulse inside them
    // instead of writing a value to the key.
    bool deep = false;
    // With setgc(items, true): match this key but do not write it.
    bool matchOnly = false;
};

struct Constant {
    bool isString = true;
    std::string text;
    double number = 0;
};

// Lock-free progress of one setgc() pass for the UI loading bar, stored as a
// 0-100 percent. While a full rebuild scan runs, set() follows the scanned
// page count; finish() marks the pass complete. One atomic keeps the read
// consistent at 100%.
struct Progress {
    std::atomic<int> value{0};
    void reset() {
        value.store(0, std::memory_order_relaxed);
    }
    void finish() {
        value.store(100, std::memory_order_relaxed);
    }
    void set(int done, int total) {
        value.store(total > 0 ? std::clamp(done * 100 / total, 0, 99) : 0, std::memory_order_relaxed);
    }
    int percent() const {
        return value.load(std::memory_order_relaxed);
    }
};

// Writes each item to every table that has its key. With requireAll, a table
// is written only when every item key matched it (matchOnly keys only count
// for the match). Returns the number of values written. When progress is set,
// it is updated during the pass without taking the cache lock, so a status
// request can read it while a scan is still running.
int setgc(const std::vector<Item>& items, bool requireAll = false, Progress* progress = nullptr);

// Number of valid hits per item of the last setgc() call with the same list
// (0 for every item when no cache exists yet or a pass is running).
std::vector<int> hitCounts(const std::vector<Item>& items, bool requireAll = false);

// Write counters of the cache for this item list.
struct CacheStats {
    int hits = 0;             // valid hits in the cache
    int wroteLast = 0;        // slots written in the last pass
    int wroteTotal = 0;       // slots written since the cache was built
    int valueOkLast = 0;      // hits already at the target value (last pass)
    int deepZeroedLast = 0;   // deep impulse slots zeroed (last pass)
    int deepZeroedTotal = 0;  // deep impulse slots zeroed since the cache was built
};
CacheStats stats(const std::vector<Item>& items, bool requireAll = false);

// Replace one numeric constant in every Luau function prototype whose
// constant table contains pattern in order. Pattern[replaceIndex] must be a
// number; it matches either its original value or value. Returns how many
// prototype constants now equal value.
int patchProto(const std::vector<Constant>& pattern, size_t replaceIndex, double value);

}

namespace fischinstantcatch {

int run(bool background = false);
std::string diag();

}

namespace unlockkills {

int run(bool background = false);

// Progress of the unlock pass, for the Phantom Forces loading bar.
struct Status {
    bool applying = false;
    int percent = 0;
    int hits = 0;
};
Status status();

}

namespace pfmods {

int run(bool background = false);
// Live counters: setgc hits of the last pass, passes run, items in the list.
std::string state();

}

namespace fly {

using uptr = uintptr_t;

struct Saved {
    uptr humanoid = 0;
    uptr primitive = 0;
    uptr world = 0;
    uint64_t epoch = 0;
    float y = 0;
    float gravity = 0;
    bool platform = false;
    bool rotate = false;
    bool moving = false;
    bool lift = false;
};

void reset();
bool update();
int run(bool background = false);

}
