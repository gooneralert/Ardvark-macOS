// yes this file was partly vibecoded because i have NO idea how to use objc, ty to falrux for fixing a lot of things in this tho
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <ApplicationServices/ApplicationServices.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <libproc.h>
#include <string.h>
#include <math.h>

typedef int (*DefaultConnectionFn)(void);
typedef CGError (*SetConnectionPropertyFn)(int, int, CFStringRef, CFTypeRef);

static BOOL textInputActive;
static pid_t textInputReturnPid;
static id<NSObject> keepActiveActivity;

// Runs before NSApplication is created. When the system starts an accessory app
// that is not frontmost, it delays thread wakeups to ~100 ms; an activity
// request made after NSApplication started does not remove that delay.
__attribute__((constructor))
static void preventAppNapEarly(void) {
    @autoreleasepool {
        keepActiveActivity = [[NSProcessInfo processInfo]
            beginActivityWithOptions:(NSActivityUserInitiated | NSActivityLatencyCritical)
            reason:@"Ardvark overlay"];
    }
}

static void keepWebViewActive(NSWindow* window);

static void setPreventsActivation(NSWindow* window, BOOL prevents) {
    SEL selector = NSSelectorFromString(@"_setPreventsActivation:");
    if ([window respondsToSelector:selector])
        ((void (*)(id, SEL, BOOL))objc_msgSend)(window, selector, prevents);
}

@interface NoxPanel : NSPanel
@end

@implementation NoxPanel
- (BOOL)canBecomeKeyWindow { return textInputActive; }
- (BOOL)canBecomeMainWindow { return NO; }
// Never report the panel as occluded: WebKit and AppKit must keep drawing it
// while Roblox is fullscreen on another app's Space.
- (NSWindowOcclusionState)occlusionState { return NSWindowOcclusionStateVisible; }
@end

void makeOverlay(void* nsWindow) {
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    if (![window isKindOfClass:[NSWindow class]])
        return;

    object_setClass(window, [NoxPanel class]);
    if (![window isKindOfClass:[NSPanel class]])
        return;

    NSPanel* panel = (NSPanel*)window;
    panel.styleMask |= NSWindowStyleMaskNonactivatingPanel;
    panel.level = NSNormalWindowLevel;
    setPreventsActivation(panel, YES);
    panel.becomesKeyOnlyIfNeeded = YES;
    panel.hidesOnDeactivate = NO;
    panel.acceptsMouseMovedEvents = YES;
    panel.hasShadow = NO;
    panel.ignoresMouseEvents = YES;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;

    DefaultConnectionFn defaultConnection = (DefaultConnectionFn)dlsym(RTLD_DEFAULT, "_CGSDefaultConnection");
    SetConnectionPropertyFn setProperty = (SetConnectionPropertyFn)dlsym(RTLD_DEFAULT, "CGSSetConnectionProperty");
    if (defaultConnection && setProperty) {
        int connection = defaultConnection();
        setProperty(connection, connection, CFSTR("SetsCursorInBackground"), kCFBooleanTrue);
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        keepWebViewActive(window);
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        keepWebViewActive(window);
    });
}

static NSView* findWebView(NSView* view) {
    if ([view isKindOfClass:[WKWebView class]])
        return view;
    for (NSView* subview in view.subviews) {
        NSView* found = findWebView(subview);
        if (found)
            return found;
    }
    return nil;
}

// Keep the overlay GUI responsive while Roblox is fullscreen (or covers the
// window): WebKit must not throttle the page, and App Nap must not slow the
// process down when Ardvark is not the frontmost app.
static void keepWebViewActive(NSWindow* window) {
    NSView* webView = findWebView(window.contentView);
    if (webView) {
        SEL selector = NSSelectorFromString(@"_setWindowOcclusionDetectionEnabled:");
        if ([webView respondsToSelector:selector])
            ((void (*)(id, SEL, BOOL))objc_msgSend)(webView, selector, NO);

        WKPreferences* preferences = ((WKWebView*)webView).configuration.preferences;
        SEL setPolicy = NSSelectorFromString(@"setInactiveSchedulingPolicy:");
        if ([preferences respondsToSelector:setPolicy]) {
            // WKInactiveSchedulingPolicyNone: never throttle the page when the
            // app is inactive or Roblox is fullscreen.
            ((void (*)(id, SEL, NSInteger))objc_msgSend)(preferences, setPolicy, 2);
        }
    }

}

void setTextInput(void* nsWindow, bool active) {
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    if (textInputActive == active) {
        if (!active && window.isKeyWindow)
            [window resignKeyWindow];
        return;
    }

    textInputActive = active;
    NSPanel* panel = (NSPanel*)window;

    if (active) {
        NSRunningApplication* frontmost = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (frontmost && frontmost.processIdentifier != getpid())
            textInputReturnPid = frontmost.processIdentifier;

        panel.styleMask &= ~NSWindowStyleMaskNonactivatingPanel;
        setPreventsActivation(panel, NO);
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyWindow];
        NSView* webView = findWebView(window.contentView);
        if (webView)
            [window makeFirstResponder:webView];
        return;
    }

    [window makeFirstResponder:nil];
    if (window.isKeyWindow)
        [window resignKeyWindow];
    panel.styleMask |= NSWindowStyleMaskNonactivatingPanel;
    setPreventsActivation(panel, YES);

    NSRunningApplication* frontmost = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (frontmost.processIdentifier == getpid() && textInputReturnPid > 0) {
        NSRunningApplication* previous = [NSRunningApplication runningApplicationWithProcessIdentifier:textInputReturnPid];
        if (previous && !previous.terminated)
            [previous activateWithOptions:NSApplicationActivateIgnoringOtherApps];
    }
    textInputReturnPid = 0;
}

static NSMutableDictionary<NSNumber*, NSString*>* processNames;
static CFAbsoluteTime processNamesCleared;
static pid_t lastRobloxPid;

static NSString* processName(pid_t pid) {
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!processNames || now - processNamesCleared > 5.0) {
        processNames = [NSMutableDictionary dictionary];
        processNamesCleared = now;
    }
    NSString* cached = processNames[@(pid)];
    if (cached)
        return cached;

    char name[64] = {0};
    if (proc_name(pid, name, sizeof(name)) <= 0)
        return @"";
    NSString* result = [NSString stringWithUTF8String:name] ?: @"";
    processNames[@(pid)] = result;
    return result;
}

double rbxRefreshRate(void) {
    __block double rate = 60.0;
    void (^read)(void) = ^{
        double value = NSScreen.mainScreen.maximumFramesPerSecond;
        if (value > 0)
            rate = value;
    };
    if ([NSThread isMainThread])
        read();
    else
        dispatch_sync(dispatch_get_main_queue(), read);
    return rate;
}

bool rbxContentRect(double* out, uint32_t* id, bool* needsOrder, bool* below, bool* focused) {
    NSArray* windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    CGRect best = CGRectZero;
    uint32_t bestId = 0;
    NSUInteger bestIndex = 0;
    pid_t self = getpid();
    NSUInteger ownIndex = NSNotFound;
    pid_t frontmost = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    pid_t target = frontmost == self || ![processName(frontmost) isEqualToString:@"RobloxPlayer"] ? lastRobloxPid : frontmost;

    if (target <= 0 || ![processName(target) isEqualToString:@"RobloxPlayer"]) {
        target = 0;
        for (NSDictionary* info in windows) {
            pid_t pid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
            if ([processName(pid) isEqualToString:@"RobloxPlayer"]) {
                target = pid;
                break;
            }
        }
    }

    if (target <= 0 || ![processName(target) isEqualToString:@"RobloxPlayer"])
        return false;

    for (NSUInteger index = 0; index < windows.count; index++) {
        NSDictionary* info = windows[index];
        pid_t pid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
        if (pid == self) {
            if (ownIndex == NSNotFound)
                ownIndex = index;
            continue;
        }
        if (pid != target)
            continue;

        CGRect rect = CGRectZero;
        if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds], &rect))
            continue;
        if (rect.size.width * rect.size.height > best.size.width * best.size.height) {
            best = rect;
            bestId = [info[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
            bestIndex = index;
        }
    }

    if (best.size.width < 100 || best.size.height < 100)
        return false;

    lastRobloxPid = target;

    uint32_t above = bestId;
    NSUInteger aboveIndex = bestIndex;
    uint32_t cover = 0;
    NSUInteger coverIndex = NSNotFound;
    for (NSUInteger index = 0; index < bestIndex; index++) {
        NSDictionary* info = windows[index];
        if ([info[(__bridge NSString*)kCGWindowLayer] intValue] != 0 ||
            [info[(__bridge NSString*)kCGWindowOwnerPID] intValue] == self)
            continue;

        CGRect rect = CGRectZero;
        if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds], &rect) ||
            !CGRectIntersectsRect(rect, best))
            continue;

        if ([processName([info[(__bridge NSString*)kCGWindowOwnerPID] intValue]) isEqualToString:@"backend"]) {
            if (above == bestId && fabs(rect.origin.x - best.origin.x) < 2 && fabs(rect.size.width - best.size.width) < 2) {
                above = [info[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
                aboveIndex = index;
            }
            continue;
        }

        CGRect overlap = CGRectIntersection(rect, best);
        if (overlap.size.width * overlap.size.height <= 64)
            continue;

        cover = [info[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
        coverIndex = index;
        break;
    }

    NSScreen* primary = [NSScreen screens].firstObject;
    CGFloat bar = [NSWindow frameRectForContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskTitled].size.height - 100;
    if (primary && best.size.height >= primary.frame.size.height)
        bar = 0;

    out[0] = best.origin.x;
    out[1] = best.origin.y + bar;
    out[2] = best.size.width;
    out[3] = best.size.height - bar;
    *id = coverIndex == NSNotFound ? above : cover;
    *below = coverIndex != NSNotFound;
    *focused = frontmost == target || frontmost == self;
    *needsOrder = ownIndex == NSNotFound || ownIndex > aboveIndex ||
        (coverIndex != NSNotFound && ownIndex < coverIndex);
    return true;
}

void orderWindow(void* nsWindow, uint32_t id, bool below, bool focused) {
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    NSWindowLevel level = focused ? NSFloatingWindowLevel : NSNormalWindowLevel;
    if (window.level != level)
        window.level = level;
    if (focused)
        [window orderFrontRegardless];
    else
        [window orderWindow:below ? NSWindowBelow : NSWindowAbove relativeTo:(NSInteger)id];
}

void orderOut(void* nsWindow) {
    [(__bridge NSWindow*)nsWindow orderOut:nil];
}

bool mouseLocation(void* nsWindow, double* x, double* y) {
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    NSView* view = findWebView(window.contentView);
    if (!view)
        return false;

    NSPoint point = [view convertPoint:[window mouseLocationOutsideOfEventStream] fromView:nil];
    *x = point.x;
    *y = [view isFlipped] ? point.y : NSHeight(view.bounds) - point.y;
    return true;
}

void setMouseEvents(void* nsWindow, bool enabled) {
    NSWindow* window = (__bridge NSWindow*)nsWindow;
    window.ignoresMouseEvents = !enabled;
}

typedef void (*AltPress)(void);
static CFMachPortRef altTap;
static AltPress altPress;

static CGEventRef onAlt(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void* info) {
    (void)proxy;
    (void)info;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (altTap)
            CGEventTapEnable(altTap, true);
        return event;
    }

    if (type == kCGEventFlagsChanged &&
        CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode) == 58 &&
        (CGEventGetFlags(event) & kCGEventFlagMaskAlternate) && altPress)
        altPress();
    return event;
}

void startAltTap(AltPress callback) {
    altPress = callback;
    [NSThread detachNewThreadWithBlock:^{
        CGEventMask mask = CGEventMaskBit(kCGEventFlagsChanged);
        altTap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly, mask, onAlt, NULL);
        if (!altTap)
            return;

        CFRunLoopSourceRef source = CFMachPortCreateRunLoopSource(NULL, altTap, 0);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopCommonModes);
        CGEventTapEnable(altTap, true);
        CFRunLoopRun();
    }];
}

int mouseButtons(void) {
    return (int)[NSEvent pressedMouseButtons];
}

bool shiftHeld(void) {
    return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskShift) != 0;
}

bool commandHeld(void) {
    return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskCommand) != 0;
}

int requestPermissions(void) {
    @autoreleasepool {
        NSDictionary* options = @{(__bridge id)kAXTrustedCheckOptionPrompt: @YES};
        bool accessibility = AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)options);
        bool listen = false;
        bool post = false;
        if (@available(macOS 10.15, *)) {
            listen = CGRequestListenEventAccess();
            post = CGRequestPostEventAccess();
        }

        return (accessibility ? 1 : 0) | (listen ? 2 : 0) | (post ? 4 : 0);
    }
}

// Non-prompting permission check, used by Ardvark Launcher. Same bit layout:
// 1 = Accessibility, 2 = Input Monitoring (listen), 4 = post events.
int checkPermissions(void) {
    @autoreleasepool {
        bool accessibility = AXIsProcessTrusted();
        bool listen = false;
        bool post = false;
        if (@available(macOS 10.15, *)) {
            listen = CGPreflightListenEventAccess();
            post = CGPreflightPostEventAccess();
        }

        return (accessibility ? 1 : 0) | (listen ? 2 : 0) | (post ? 4 : 0);
    }
}

void setPointerCursor(int mode) {
    NSCursor* cursor = [NSCursor arrowCursor];
    if (mode == 1)
        cursor = [NSCursor pointingHandCursor];
    else if (mode == 4)
        cursor = [NSCursor openHandCursor];
    else if (mode == 5)
        cursor = [NSCursor closedHandCursor];
    else if (mode == 3)
        cursor = [NSCursor operationNotAllowedCursor];
    else if (mode == 6)
        cursor = [NSCursor resizeLeftRightCursor];
    else if (mode == 2) {
        cursor = [NSCursor resizeUpDownCursor];
        SEL frameResize = NSSelectorFromString(@"frameResizeCursorFromPosition:inDirections:");
        if ([NSCursor respondsToSelector:frameResize]) {
            cursor = ((NSCursor* (*)(id, SEL, NSUInteger, NSUInteger))objc_msgSend)(
                [NSCursor class], frameResize, (NSUInteger)12, (NSUInteger)3
            );
        } else {
            SEL diagonal = NSSelectorFromString(@"_windowResizeNorthWestSouthEastCursor");
            if ([NSCursor respondsToSelector:diagonal])
                cursor = ((NSCursor* (*)(id, SEL))objc_msgSend)([NSCursor class], diagonal);
        }
    }
    [cursor set];
}
