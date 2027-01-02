#include "dm.hpp"
#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstdio>

extern "C" bool rbxWindow(pid_t pid, NSRect* out, CGWindowID* id);

namespace input {

static std::array<std::atomic<pid_t>, 160> presses{};
static std::atomic<uint64_t> change = 0;
static std::atomic<CFMachPortRef> activeTap{nullptr};
static std::atomic<int64_t> hwX{0};
static std::atomic<int64_t> hwY{0};

struct TraceEvent {
    int kind = 0;
    int posted = 0;
    long long t = 0;
    long long a = 0;
    long long b = 0;
    long long c = 0;
    long long d = 0;
    long long e = 0;
    float f[12]{};
    bool flag = false;
};

static std::mutex traceLock;
static std::array<TraceEvent, 2048> traceRing{};
static size_t traceNext = 0;
static size_t traceTotal = 0;
static uint64_t cLoopHeld = 0, cPickFail = 0, cStateFail = 0, cAimCalls = 0;
static uint64_t cEvents = 0, cCalClean = 0, cCalSkip = 0, cFailFocus = 0, cFailCam = 0;
static uint64_t cPickOk = 0;
static uint64_t cWorkerBuilds = 0;
static long long tWorkerLast = 0;
static uint64_t signalSeq = 0;
static std::mutex signalLock;
static std::condition_variable signalCv;
static float tLastQYaw = 0.0f, tLastQPitch = 0.0f;
static bool tLastClean = false;
static long long traceNow() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() % 1000000000LL;
}
void traceLoop(bool focused, bool held, bool mouse) {
    std::lock_guard hold(traceLock);
    ++cLoopHeld;
    TraceEvent e;
    e.kind = 1;
    e.t = traceNow();
    e.a = focused ? 1 : 0;
    e.b = mouse ? 1 : 0;
    e.flag = held;
    traceRing[traceNext] = e;
    traceNext = (traceNext + 1) % traceRing.size();
    ++traceTotal;
}

void tracePick(bool ok, int stage, uintptr_t target) {
    std::lock_guard hold(traceLock);
    if (stage == 0 && !ok) ++cStateFail;
    else if (stage == 1 && !ok) ++cPickFail;
    else if (stage == 2 && ok) ++cPickOk;
    TraceEvent e;
    e.kind = 2;
    e.t = traceNow();
    e.a = ok ? 1 : 0;
    e.b = stage;
    e.c = static_cast<long long>(target);
    traceRing[traceNext] = e;
    traceNext = (traceNext + 1) % traceRing.size();
    ++traceTotal;
}

uint64_t sequence() {
    std::lock_guard hold(signalLock);
    return signalSeq;
}

void wait(uint64_t seen, int ms) {
    std::unique_lock hold(signalLock);
    signalCv.wait_for(hold, std::chrono::milliseconds(ms), [&] { return signalSeq != seen; });
}

void traceWorker() {
    std::lock_guard hold(traceLock);
    ++cWorkerBuilds;
    tWorkerLast = traceNow();
}

std::string traceJson() {
    std::lock_guard hold(traceLock);
    std::string out;
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "{\"counters\":{\"loopHeld\":%llu,\"pickOk\":%llu,\"pickFail\":%llu,\"stateFail\":%llu,"
        "\"aimCalls\":%llu,\"events\":%llu,\"calClean\":%llu,\"calSkip\":%llu,\"failFocus\":%llu,\"failCam\":%llu,"
        "\"workerBuilds\":%llu,\"workerAgeMs\":%lld},"
        "\"events\":[",
        (unsigned long long)cLoopHeld, (unsigned long long)cPickOk, (unsigned long long)cPickFail,
        (unsigned long long)cStateFail, (unsigned long long)cAimCalls, (unsigned long long)cEvents,
        (unsigned long long)cCalClean, (unsigned long long)cCalSkip, (unsigned long long)cFailFocus,
        (unsigned long long)cFailCam, (unsigned long long)cWorkerBuilds,
        tWorkerLast ? traceNow() - tWorkerLast : -1LL);
    out += buf;
    size_t count = std::min(traceTotal, traceRing.size());
    for (size_t i = 0; i < count; ++i) {
        const auto& e = traceRing[(traceNext + traceRing.size() - count + i) % traceRing.size()];
        if (e.kind == 1) {
            std::snprintf(buf, sizeof(buf), "%s{\"k\":1,\"t\":%lld,\"foc\":%lld,\"mouse\":%lld,\"held\":%d}",
                i ? "," : "", e.t, e.a, e.b, e.flag ? 1 : 0);
        } else if (e.kind == 2) {
            std::snprintf(buf, sizeof(buf), "%s{\"k\":2,\"t\":%lld,\"ok\":%lld,\"stage\":%lld,\"tgt\":%lld}",
                i ? "," : "", e.t, e.a, e.b, e.c);
        } else {
            std::snprintf(buf, sizeof(buf),
                "%s{\"k\":3,\"t\":%lld,\"post\":%d,\"sx\":%lld,\"sy\":%lld,\"hwX\":%lld,\"hwY\":%lld,"
                "\"ey\":%.5f,\"ep\":%.5f,\"ky\":%.6f,\"kp\":%.6f,\"g\":%.4f,\"qy\":%.3f,\"qp\":%.3f,"
                "\"cy\":%.5f,\"cp\":%.5f,\"clean\":%d}",
                i ? "," : "", e.t, e.posted, e.a, e.b, e.c, e.d,
                e.f[0], e.f[1], e.f[2], e.f[3], e.f[4], e.f[5], e.f[6], e.f[7], e.f[8], e.flag ? 1 : 0);
        }
        out += buf;
    }
    out += "]}";
    return out;
}

static CGEventRef keyEvent(CGEventTapProxy, CGEventType type, CGEventRef event, void*) {
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        auto tap = activeTap.load();
        if (tap)
            CGEventTapEnable(tap, true);
        return event;
    }

    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == clickEvent)
        return event;

    if (type == kCGEventMouseMoved || type == kCGEventLeftMouseDragged ||
        type == kCGEventRightMouseDragged || type == kCGEventOtherMouseDragged) {
        // Track real mouse movement so aim calibration can ignore windows
        // where the player also moved the mouse by hand.
        hwX.fetch_add(CGEventGetIntegerValueField(event, kCGMouseEventDeltaX), std::memory_order_relaxed);
        hwY.fetch_add(CGEventGetIntegerValueField(event, kCGMouseEventDeltaY), std::memory_order_relaxed);
        return event;
    }

    if (type == kCGEventKeyDown) {
        if (CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat))
            return event;

        auto code = static_cast<size_t>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
        if (code < presses.size()) {
            @autoreleasepool {
                presses[code] = [NSWorkspace sharedWorkspace].frontmostApplication.processIdentifier;
            }
        }
    } else if (type == kCGEventFlagsChanged) {
        auto code = static_cast<CGKeyCode>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
        if (!CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, code))
            return event;
        if (code < presses.size()) {
            @autoreleasepool {
                presses[code] = [NSWorkspace sharedWorkspace].frontmostApplication.processIdentifier;
            }
        }
    } else if (type == kCGEventLeftMouseDown || type == kCGEventRightMouseDown || type == kCGEventOtherMouseDown) {
        auto code = CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber);
        if (code >= 0 && code < 32) {
            @autoreleasepool {
                presses[128 + code] = [NSWorkspace sharedWorkspace].frontmostApplication.processIdentifier;
            }
        }
    } else {
        return event;
    }

    ++change;
    {
        std::lock_guard hold(signalLock);
        ++signalSeq;
    }
    signalCv.notify_all();
    return event;
}

static void listen() {
    auto events = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventFlagsChanged) |
        CGEventMaskBit(kCGEventLeftMouseDown) | CGEventMaskBit(kCGEventRightMouseDown) | CGEventMaskBit(kCGEventOtherMouseDown) |
        CGEventMaskBit(kCGEventMouseMoved) | CGEventMaskBit(kCGEventLeftMouseDragged) |
        CGEventMaskBit(kCGEventRightMouseDragged) | CGEventMaskBit(kCGEventOtherMouseDragged);

    // Input Monitoring can be denied at launch or changed while we run.
    // Keep retrying the tap so enabling the permission works without a
    // restart, and re-enable the tap if macOS disables it.
    while (true) {
        auto tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly, events, keyEvent, nullptr);
        if (!tap) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            continue;
        }

        auto source = CFMachPortCreateRunLoopSource(nullptr, tap, 0);
        if (!source) {
            CFRelease(tap);
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            continue;
        }

        activeTap.store(tap);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
        CGEventTapEnable(tap, true);

        CFRunLoopTimerRef watchdog = CFRunLoopTimerCreateWithHandler(nullptr,
            CFAbsoluteTimeGetCurrent() + 1.0, 1.0, 0, 0, ^(CFRunLoopTimerRef) {
                auto current = activeTap.load();
                if (current && !CGEventTapIsEnabled(current))
                    CGEventTapEnable(current, true);
            });
        if (watchdog)
            CFRunLoopAddTimer(CFRunLoopGetCurrent(), watchdog, kCFRunLoopCommonModes);

        CFRunLoopRun();

        activeTap.store(nullptr);
        if (watchdog) {
            CFRunLoopTimerInvalidate(watchdog);
            CFRelease(watchdog);
        }
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
        CFRelease(source);
        CFRelease(tap);
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
}

static void start() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(listen).detach(); });
}

bool key(int code) {
    if (code < 0 || code >= 128)
        return false;

    return CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, static_cast<CGKeyCode>(code));
}

bool key(const std::vector<int>& codes) {
    if (codes.empty())
        return false;

    for (int code : codes) {
        if (!held(code))
            return false;
    }
    return true;
}

// https://eastmanreference.com/complete-list-of-applescript-key-codes
bool tap(int code) {
    auto pid = memory::machPid();
    if (pid <= 0)
        return false;

    auto down = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), true);
    auto up = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), false);
    if (!down || !up) {
        if (down) CFRelease(down);
        if (up) CFRelease(up);
        return false;
    }

    CGEventSetFlags(down, 0);
    CGEventSetFlags(up, 0);
    CGEventPostToPid(pid, down);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    CGEventPostToPid(pid, up);
    CFRelease(down);
    CFRelease(up);
    return true;
}

bool button(int code) {
    return CGEventSourceButtonState(kCGEventSourceStateHIDSystemState, static_cast<CGMouseButton>(code));
}

bool held(int code) {
    if (code >= 128 && code < 160)
        return button(code - 128);
    return key(code);
}

bool button(const std::vector<int>& codes) {
    return key(codes);
}

// Window bounds need Screen Recording on newer macOS, which is not required
// for aiming. Roblox is normally fullscreen, so fall back to the main display.
static bool window(NSRect& bounds) {
    if (rbxWindow(memory::machPid(), &bounds, nullptr))
        return true;

    NSScreen* primary = [NSScreen screens].firstObject;
    if (!primary)
        return false;

    bounds = primary.frame;
    return true;
}

bool position(const visual::State& state, visual::Vec2& point) {
    NSRect bounds{};
    if (state.width <= 0 || state.height <= 0 || !window(bounds) || bounds.size.width <= 0)
        return false;

    NSPoint mouse = [NSEvent mouseLocation];
    float scale = state.width / bounds.size.width;
    point.x = (mouse.x - bounds.origin.x) * scale;
    point.y = state.height - (mouse.y - bounds.origin.y) * scale;

    return point.x >= 0 && point.x <= state.width && point.y >= 0 && point.y <= state.height;
}

bool moveTo(float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;

    visual::State state{};
    if (!visual::state(memory::base(), state) || state.width <= 0 || state.height <= 0)
        return false;

    NSRect bounds{};
    if (!window(bounds) || bounds.size.width <= 0 || bounds.size.height <= 0)
        return false;

    NSScreen* primary = [NSScreen screens].firstObject;
    if (!primary)
        return false;

    x = std::clamp(x, 0.0f, state.width);
    y = std::clamp(y, 0.0f, state.height);
    CGFloat cgX = bounds.origin.x + x * (bounds.size.width / state.width);
    CGFloat cgY = (primary.frame.size.height - bounds.origin.y - bounds.size.height) + y * (bounds.size.height / state.height);

    auto event = CGEventCreateMouseEvent(nullptr, kCGEventMouseMoved, CGPointMake(cgX, cgY), kCGMouseButtonLeft);
    if (!event)
        return false;
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, clickEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    return true;
}

static bool mouseEvent(CGEventType type, CGMouseButton button) {
    auto probe = CGEventCreate(nullptr);
    if (!probe)
        return false;
    CGPoint point = CGEventGetLocation(probe);
    CFRelease(probe);

    auto event = CGEventCreateMouseEvent(nullptr, type, point, button);
    if (!event)
        return false;
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, clickEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    return true;
}

bool leftDown() {
    return mouseEvent(kCGEventLeftMouseDown, kCGMouseButtonLeft);
}

bool leftUp() {
    return mouseEvent(kCGEventLeftMouseUp, kCGMouseButtonLeft);
}

bool leftClick(int ms) {
    if (!leftDown())
        return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(ms, 0, 1000)));
    leftUp();
    return true;
}

bool rightClick(int ms) {
    if (!mouseEvent(kCGEventRightMouseDown, kCGMouseButtonRight))
        return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(ms, 0, 1000)));
    mouseEvent(kCGEventRightMouseUp, kCGMouseButtonRight);
    return true;
}

bool down(int code) {
    auto pid = memory::machPid();
    if (pid <= 0 || code < 0 || code > 127)
        return false;
    auto event = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), true);
    if (!event)
        return false;
    CGEventSetFlags(event, 0);
    CGEventPostToPid(pid, event);
    CFRelease(event);
    return true;
}

bool up(int code) {
    auto pid = memory::machPid();
    if (pid <= 0 || code < 0 || code > 127)
        return false;
    auto event = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(code), false);
    if (!event)
        return false;
    CGEventSetFlags(event, 0);
    CGEventPostToPid(pid, event);
    CFRelease(event);
    return true;
}

bool typing() {
    bool box = false;
    return localplayer::textboxIsFocused(box) && box;
}

static float wrapAngle(float value) {
    constexpr float pi = 3.14159265358979323846f;
    while (value > pi)
        value -= 2.0f * pi;
    while (value < -pi)
        value += 2.0f * pi;
    return value;
}

// One mouse step is capped in angle, not counts, so the limit works for every
// in-game sensitivity. 0.030 rad per aim tick is about 2 degrees per 60 Hz
// frame. This stops big flicks and target switches from whipping the camera.
static constexpr float maxStepAngle = 0.030f;
static constexpr float warmStepAngle = 0.008f;
static constexpr float deadzoneMin = 0.0006f;
static constexpr float pendingLimit = 0.10f;    // max camera turn in flight (about 5.7 degrees)
static constexpr float warmStepCounts = 6.0f;
static constexpr float flowStepCounts = 60.0f;
static constexpr int settleMs = 40;
static constexpr int pendingTimeoutMs = 80;

struct AimState {
    float k = 0.0030f;                          // radians of camera turn per mouse count (yaw and pitch match)
    float hwX = 0.0f;
    float hwY = 0.0f;
    float prevYaw = 0.0f;
    float prevPitch = 0.0f;
    float lastDYaw = 0.0f;
    float lastDPitch = 0.0f;
    float residualX = 0.0f;
    float residualY = 0.0f;
    float pendingYaw = 0.0f;                    // camera turn we requested that the camera has not shown yet
    float pendingPitch = 0.0f;
    bool awaiting = false;                      // one small scale-check step is waiting for its response
    float sentX = 0.0f;
    float sentY = 0.0f;
    float sendYaw = 0.0f;
    float sendPitch = 0.0f;
    std::chrono::steady_clock::time_point sentAt{};
    std::chrono::steady_clock::time_point responseMove{};
    bool flowing = false;                       // scale is known: send a small step every aim tick
    bool scaleKnown = false;                    // k passed a check while Roblox was focused
    int warmGood = 0;
    bool havePrev = false;
    std::chrono::steady_clock::time_point lastCall{};
    std::chrono::steady_clock::time_point gainLast{};
    std::chrono::steady_clock::time_point lastVerified{};
    std::chrono::steady_clock::time_point pendingAt{};
};

static thread_local AimState aimState;

static void resetAimState(AimState& st, bool dropScale) {
    st.hwX = st.hwY = 0.0f;
    st.residualX = st.residualY = 0.0f;
    st.pendingYaw = st.pendingPitch = 0.0f;
    st.awaiting = false;
    st.sentX = st.sentY = 0.0f;
    st.flowing = false;
    st.warmGood = 0;
    st.havePrev = false;
    st.gainLast = {};
    if (dropScale) {
        st.scaleKnown = false;
        st.lastVerified = {};
    }
}

// Drop all aim tracking when Roblox loses focus or its menu opens. The in-game
// mouse sensitivity can change in that menu, so the next aim press checks the
// scale again before it trusts it.
void aimReset() {
    resetAimState(aimState, true);
}

static float aimDeadzone(const AimState& st) {
    // One mouse count is the smallest turn the game can make. Stop just
    // inside one count so the camera does not hunt back and forth around the
    // target at very high in-game sensitivity.
    return std::max(deadzoneMin, 0.6f * st.k);
}

static float stepLimit(const AimState& st, float maxAngle, float maxCounts) {
    return std::clamp(maxAngle / st.k, 1.0f, maxCounts);
}

static bool postAimEvent(int64_t stepX, int64_t stepY) {
    CGEventRef probe = CGEventCreate(nullptr);
    if (!probe)
        return false;
    CGPoint location = CGEventGetLocation(probe);
    CFRelease(probe);
    CGEventRef event = CGEventCreateMouseEvent(nullptr, kCGEventMouseMoved, location, kCGMouseButtonLeft);
    if (!event)
        return false;
    CGEventSetIntegerValueField(event, kCGMouseEventDeltaX, stepX);
    CGEventSetIntegerValueField(event, kCGMouseEventDeltaY, stepY);
    CGEventSetIntegerValueField(event, kCGEventSourceUserData, clickEvent);
    CGEventPost(kCGHIDEventTap, event);
    CFRelease(event);
    return true;
}

static void recordAimStep(const AimState& st, float errorYaw, float errorPitch, float gain,
                          int64_t stepX, int64_t stepY, bool posted) {
    std::lock_guard hold(traceLock);
    ++cAimCalls;
    if (posted)
        ++cEvents;
    TraceEvent e;
    e.kind = 3;
    e.posted = posted ? 1 : 0;
    e.t = traceNow();
    e.a = stepX;
    e.b = stepY;
    e.c = static_cast<long long>(st.hwX);
    e.d = static_cast<long long>(st.hwY);
    e.f[0] = errorYaw; e.f[1] = errorPitch;
    e.f[2] = st.k; e.f[3] = st.k;
    e.f[4] = gain; e.f[5] = tLastQYaw; e.f[6] = tLastQPitch;
    e.f[7] = st.lastDYaw; e.f[8] = st.lastDPitch;
    e.flag = tLastClean;
    traceRing[traceNext] = e;
    traceNext = (traceNext + 1) % traceRing.size();
    ++traceTotal;
}

static float clampPending(float value) {
    return std::clamp(value, -pendingLimit, pendingLimit);
}

// Remove camera movement caused by our steps from the pending prediction. Only
// motion in the same direction counts, so recoil or a camera shake cannot
// erase a step that is still in flight.
static void consumePending(float& pending, float observed) {
    if (pending > 0.0f && observed > 0.0f)
        pending = std::max(0.0f, pending - observed);
    else if (pending < 0.0f && observed < 0.0f)
        pending = std::min(0.0f, pending - observed);
    if (std::fabs(pending) < 0.00025f)
        pending = 0.0f;
    pending = clampPending(pending);
}

static bool buildStep(AimState& st, float errorYaw, float errorPitch, float gain,
                      float maxAngle, float maxCounts, int64_t& stepX, int64_t& stepY) {
    stepX = 0;
    stepY = 0;
    float wantX = -errorYaw * gain / st.k;
    float wantY = -errorPitch * gain / st.k;
    float length = std::hypot(wantX, wantY);
    if (!std::isfinite(length))
        return false;
    float limit = stepLimit(st, maxAngle, maxCounts);
    if (length > limit) {
        wantX *= limit / length;
        wantY *= limit / length;
    }
    st.residualX += wantX;
    st.residualY += wantY;
    stepX = static_cast<int64_t>(std::llround(st.residualX));
    stepY = static_cast<int64_t>(std::llround(st.residualY));
    st.residualX -= static_cast<float>(stepX);
    st.residualY -= static_cast<float>(stepY);
    return stepX != 0 || stepY != 0;
}

// One small step while the scale is being checked. The next step waits for
// this step's camera response to settle (or a timeout), so a wrong starting
// scale can never stack several steps into one frame.
static bool sendWarmStep(AimState& st, float errorYaw, float errorPitch, float smoothness) {
    float gain = aimstep::gain(smoothness, st.gainLast);
    int64_t stepX = 0;
    int64_t stepY = 0;
    bool posted = false;
    if (std::hypot(errorYaw, errorPitch) < aimDeadzone(st)) {
        st.residualX = st.residualY = 0.0f;
    } else {
        posted = buildStep(st, errorYaw, errorPitch, gain, warmStepAngle, warmStepCounts, stepX, stepY);
    }
    recordAimStep(st, errorYaw, errorPitch, gain, stepX, stepY, posted);
    if (!posted)
        return true;
    if (!postAimEvent(stepX, stepY))
        return false;
    auto now = std::chrono::steady_clock::now();
    st.awaiting = true;
    st.sentX = static_cast<float>(stepX);
    st.sentY = static_cast<float>(stepY);
    st.sendYaw = st.prevYaw;
    st.sendPitch = st.prevPitch;
    st.hwX = st.hwY = 0.0f;
    st.sentAt = now;
    st.responseMove = now;
    return true;
}

// Smooth per-tick step. The error is reduced by the turn already requested
// (pending), so steps sent while an earlier one is still in flight never stack
// past the target.
static bool sendFlowStep(AimState& st, float errorYaw, float errorPitch, float smoothness,
                         std::chrono::steady_clock::time_point now) {
    float gain = aimstep::gain(smoothness, st.gainLast);
    if (std::hypot(errorYaw, errorPitch) < aimDeadzone(st)) {
        st.residualX = st.residualY = 0.0f;
        return true;
    }
    if (std::hypot(st.pendingYaw, st.pendingPitch) >= pendingLimit - 1e-4f)
        return true;                            // wait for the camera to take what we asked for
    float remYaw = errorYaw - st.pendingYaw;
    float remPitch = errorPitch - st.pendingPitch;
    if (remYaw * errorYaw + remPitch * errorPitch <= 0.0f)
        return true;                            // the turn already requested is enough
    int64_t stepX = 0;
    int64_t stepY = 0;
    if (!buildStep(st, remYaw, remPitch, gain, maxStepAngle, flowStepCounts, stepX, stepY))
        return true;
    bool hadPending = st.pendingYaw != 0.0f || st.pendingPitch != 0.0f;
    recordAimStep(st, errorYaw, errorPitch, gain, stepX, stepY, true);
    if (!postAimEvent(stepX, stepY))
        return false;
    st.pendingYaw = clampPending(st.pendingYaw - static_cast<float>(stepX) * st.k);
    st.pendingPitch = clampPending(st.pendingPitch - static_cast<float>(stepY) * st.k);
    if (!hadPending && (st.pendingYaw != 0.0f || st.pendingPitch != 0.0f))
        st.pendingAt = now;
    st.sentX = static_cast<float>(stepX);
    st.sentY = static_cast<float>(stepY);
    st.sendYaw = st.prevYaw;
    st.sendPitch = st.prevPitch;
    st.sentAt = now;
    return true;
}

// Smooth mouse aim in camera-angle space.
//
// The controller learns one radians-per-count scale k (yaw and pitch match in
// Roblox) from a short, settled probe. Once the scale is known it sends
// a small step every aim tick (about 240 Hz). Each step subtracts the camera
// turn already requested (pending) from the remaining error, so steps sent
// while an earlier one is still in flight never stack past the target.
bool aim(uintptr_t cam, const visual::Vec3& point, float smoothness) {
    AimState& st = aimState;
    int64_t hx = hwX.exchange(0, std::memory_order_relaxed);
    int64_t hy = hwY.exchange(0, std::memory_order_relaxed);

    auto resetTracking = [&](bool dropScale) {
        resetAimState(st, dropScale);
    };

    if (!focused() || !memory::valid(cam)) {
        resetTracking(true);
        { std::lock_guard hold(traceLock); ++cFailFocus; }
        return false;
    }

    float frame[12];
    if (!memory::read(cam + Offsets::Camera::CFrame, frame, sizeof(frame))) {
        resetTracking(false);
        { std::lock_guard hold(traceLock); ++cFailCam; }
        return false;
    }
    for (float value : frame) {
        if (!std::isfinite(value)) {
            resetTracking(false);
            std::lock_guard hold(traceLock); ++cFailCam;
            return false;
        }
    }

    visual::Vec3 pos{frame[9], frame[10], frame[11]};
    visual::Vec3 forward{-frame[2], -frame[5], -frame[8]};
    float flen = std::sqrt(forward.x * forward.x + forward.y * forward.y + forward.z * forward.z);
    visual::Vec3 to{point.x - pos.x, point.y - pos.y, point.z - pos.z};
    float tlen = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
    if (!(flen > 1e-6f) || !(tlen > 1e-6f) || !std::isfinite(flen) || !std::isfinite(tlen)) {
        resetTracking(false);
        return false;
    }
    forward.x /= flen; forward.y /= flen; forward.z /= flen;
    to.x /= tlen; to.y /= tlen; to.z /= tlen;

    float yaw = std::atan2(-forward.x, -forward.z);
    float pitch = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
    float targetYaw = std::atan2(-to.x, -to.z);
    float targetPitch = std::asin(std::clamp(to.y, -1.0f, 1.0f));
    float errorYaw = wrapAngle(targetYaw - yaw);
    float errorPitch = targetPitch - pitch;

    auto now = std::chrono::steady_clock::now();
    bool fresh = !st.havePrev || std::chrono::duration_cast<std::chrono::milliseconds>(now - st.lastCall).count() > 120;
    if (fresh) {
        resetTracking(false);
        st.prevYaw = yaw;
        st.prevPitch = pitch;
        st.lastDYaw = st.lastDPitch = 0.0f;
        st.havePrev = true;
        st.lastCall = now;
        st.pendingAt = now;
        // Discard mouse movement from before this aim press. Re-check the
        // scale on a new press only when the last check is more than 30 s old.
        bool verified = st.scaleKnown && st.lastVerified.time_since_epoch().count() != 0 &&
            now - st.lastVerified < std::chrono::seconds(30);
        if (verified) {
            st.flowing = true;
            return sendFlowStep(st, errorYaw, errorPitch, smoothness, now);
        }
        return sendWarmStep(st, errorYaw, errorPitch, smoothness);
    }

    st.lastCall = now;
    if (st.awaiting) {
        st.hwX += static_cast<float>(hx);
        st.hwY += static_cast<float>(hy);
    }

    float dyaw = wrapAngle(yaw - st.prevYaw);
    float dpitch = pitch - st.prevPitch;
    st.lastDYaw = dyaw;
    st.lastDPitch = dpitch;
    // Camera turn caused by our steps, with hand movement removed.
    float botDYaw = dyaw + static_cast<float>(hx) * st.k;
    float botDPitch = dpitch + static_cast<float>(hy) * st.k;
    st.prevYaw = yaw;
    st.prevPitch = pitch;

    if (st.flowing) {
        float wasYaw = st.pendingYaw;
        float wasPitch = st.pendingPitch;
        consumePending(st.pendingYaw, botDYaw);
        consumePending(st.pendingPitch, botDPitch);
        if (st.pendingYaw != wasYaw || st.pendingPitch != wasPitch)
            st.pendingAt = now;
        bool hasPending = st.pendingYaw != 0.0f || st.pendingPitch != 0.0f;
        if (hasPending && now - st.pendingAt > std::chrono::milliseconds(pendingTimeoutMs)) {
            float pendingMag = std::hypot(st.pendingYaw, st.pendingPitch);
            st.pendingYaw = st.pendingPitch = 0.0f;
            if (pendingMag > 0.01f && std::hypot(errorYaw, errorPitch) >= aimDeadzone(st)) {
                // The game stopped taking mouse input. Drop the claim and send
                // one gated small step until the camera answers again, so a
                // full event queue can never turn the camera far at once.
                st.flowing = false;
                st.awaiting = false;
                st.warmGood = 0;
                st.gainLast = {};
                return sendWarmStep(st, errorYaw, errorPitch, smoothness);
            }
        }
        return sendFlowStep(st, errorYaw, errorPitch, smoothness, now);
    }

    if (st.awaiting) {
        // The probe response is measured against all mouse counts during the
        // probe (our step plus hand movement), so it stays valid while the
        // player moves the mouse. Any hand counts are applied by the same game
        // input path and use the same radians-per-count scale.
        float totalX = st.sentX + st.hwX;
        float totalY = st.sentY + st.hwY;
        float expectedYaw = -totalX * st.k;
        float expectedPitch = -totalY * st.k;
        bool useYaw = std::fabs(expectedYaw) >= 0.00015f;
        bool usePitch = !useYaw && std::fabs(expectedPitch) >= 0.00015f;
        float sinceYaw = wrapAngle(yaw - st.sendYaw);
        float sincePitch = pitch - st.sendPitch;
        // Wait for the response to stop moving on the axis we will learn
        // from, so a camera that applies a move over two display frames is
        // measured in full and not as a partial turn.
        if (useYaw) {
            if (std::fabs(dyaw) > 0.0002f)
                st.responseMove = now;
        } else if (usePitch) {
            if (std::fabs(dpitch) > 0.0002f)
                st.responseMove = now;
        } else if (std::hypot(dyaw, dpitch) > 0.0002f) {
            st.responseMove = now;
        }
        float appliedYaw = sinceYaw;
        float appliedPitch = sincePitch;
        float expected = std::hypot(expectedYaw, expectedPitch);
        float projection = 0.0f;
        if (expected > 1e-6f)
            projection = (appliedYaw * expectedYaw + appliedPitch * expectedPitch) / expected;
        bool responded = expected > 1e-6f && projection >= 0.00008f;
        bool settled = responded && now - st.responseMove >= std::chrono::milliseconds(settleMs);
        bool timedOut = now - st.sentAt > std::chrono::milliseconds(120);
        if (settled || timedOut) {
            bool clean = std::fabs(st.hwX) < 0.5f && std::fabs(st.hwY) < 0.5f;
            // Learn pitch only from a settled response, so gun recoil that
            // keeps moving the camera during a timeout cannot corrupt it.
            bool learnable = settled || (timedOut && useYaw);
            if (expected > 1e-6f && learnable && (useYaw || usePitch)) {
                float applied = useYaw ? appliedYaw : appliedPitch;
                float axis = useYaw ? expectedYaw : expectedPitch;
                // A camera snap, recoil or missed event is ignored unless
                // it shows a clear turn along the expected axis.
                bool clear = std::fabs(applied) >= 0.00008f && applied * axis > 0.0f;
                if (clear) {
                    float q = applied / axis;
                    if (std::isfinite(q) && q >= 0.01f && q <= 100.0f) {
                        st.k = std::clamp(st.k * q, 0.0002f, 0.02f);
                        tLastQYaw = q;
                        tLastQPitch = q;
                        st.warmGood = (q >= 0.8f && q <= 1.25f) ? st.warmGood + 1 : 0;
                    }
                }
            }
            tLastClean = clean;
            { std::lock_guard hold(traceLock); if (clean) ++cCalClean; else ++cCalSkip; }
            st.awaiting = false;
            st.sentX = st.sentY = 0.0f;
            st.hwX = st.hwY = 0.0f;
            if (st.warmGood >= 1) {
                st.flowing = true;
                st.scaleKnown = true;
                st.lastVerified = now;
                st.pendingYaw = st.pendingPitch = 0.0f;
                st.gainLast = {};
                st.pendingAt = now;
                return sendFlowStep(st, errorYaw, errorPitch, smoothness, now);
            }
        }
    }

    if (st.awaiting)
        return true;
    return sendWarmStep(st, errorYaw, errorPitch, smoothness);
}

bool pressed(int code) {
    if (code < 0 || code >= 128)
        return false;

    auto* client = api::current();
    return client && client->keys[code].exchange(false);
}

pid_t take(int code) {
    start();
    return presses[code].exchange(0);
}

static bool front() {
    @autoreleasepool {
        NSRunningApplication* app = [NSWorkspace sharedWorkspace].frontmostApplication;
        if (!app)
            return false;

        NSString* id = app.bundleIdentifier;
        if (!id)
            return false;

        return std::string(id.UTF8String) == "com.roblox.RobloxPlayer" &&
            (!api::current() || app.processIdentifier == memory::machPid());
    }
}

void update() {
    auto* client = api::current();
    if (!client)
        return;

    if (!front()) {
        client->input = false;
        client->inputId = UINT64_MAX;
        return;
    }

    auto id = change.load();
    if (client->inputId == id)
        return;

    bool menu = false;
    bool textbox = false;
    client->input = localplayer::menuIsOpened(menu) && !menu &&
        localplayer::textboxIsFocused(textbox) && !textbox;
    client->inputId = id;
}

bool focused() {
    auto* client = api::current();
    if (!client)
        return front();

    auto id = change.load();
    if (client->inputId != id)
        update();

    return client->input.load(std::memory_order_relaxed) && client->inputId == id;
}

bool robloxFocused() {
    if (!front())
        return false;

    bool menu = false;
    if (!localplayer::menuIsOpened(menu))
        return true;
    return !menu;
}

bool flyFocused() {
    return focused();
}

}
