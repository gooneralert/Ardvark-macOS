#include "dm.hpp"
#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <libproc.h>
#include <unordered_map>
#include <unistd.h>

// thank you @limnixz for the concept designs <3

#ifndef FONTS
#define FONTS ""
#endif

static CGFontRef glyphs(const char* file) {
    std::array<char, PROC_PIDPATHINFO_MAXSIZE> binary{};
    auto length = proc_pidpath(getpid(), binary.data(), static_cast<uint32_t>(binary.size()));
    NSString* path = nil;
    if (length > 0 && static_cast<size_t>(length) < binary.size()) {
        NSString* exe = [NSString stringWithUTF8String:binary.data()];
        NSString* contents = [[exe stringByDeletingLastPathComponent] stringByDeletingLastPathComponent];
        NSString* folder = [contents stringByAppendingPathComponent:@"Resources/fonts"];
        path = [folder stringByAppendingPathComponent:[NSString stringWithUTF8String:file]];
    }
    if (!path || ![[NSFileManager defaultManager] fileExistsAtPath:path])
        path = [NSString stringWithFormat:@"%s/%s", FONTS, file];

    NSData* data = [NSData dataWithContentsOfFile:path];
    if (!data)
        return NULL;

    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
    if (!provider)
        return NULL;

    CGFontRef font = CGFontCreateWithDataProvider(provider);
    CGDataProviderRelease(provider);
    return font;
}

static NSFont* cera(CGFloat size, NSFontWeight weight) {
    static CGFontRef regular = NULL;
    static CGFontRef medium = NULL;
    static bool loaded = false;
    static NSMutableDictionary* cache = nil;

    if (!loaded) {
        regular = glyphs("Cera Pro Regular.otf");
        medium = glyphs("Cera Pro Medium.otf");
        loaded = true;
    }
    if (!cache)
        cache = [NSMutableDictionary dictionary];

    NSNumber* key = @((int)lroundf((float)size * 2.0f) * 8 + (weight == NSFontWeightMedium ? 1 : 0));
    NSFont* font = cache[key];
    if (font)
        return font;

    NSFont* system = [NSFont systemFontOfSize:size weight:weight];
    CGFontRef file = weight == NSFontWeightMedium ? medium : regular;
    CTFontRef ref = file ? CTFontCreateWithGraphicsFont(file, size, NULL, NULL) : NULL;
    font = ref ? (__bridge_transfer NSFont*)ref : system;

    cache[key] = font;
    return font;
}

static NSColor* barTrack(void) {
    static NSColor* color = nil;
    if (!color)
        color = [NSColor colorWithSRGBRed:0.055f green:0.055f blue:0.062f alpha:0.90f];
    return color;
}

static NSColor* frameColor(const esp::Frame& frame) {
    return [NSColor colorWithSRGBRed:frame.color[0] green:frame.color[1] blue:frame.color[2] alpha:1.0f];
}

static NSColor* strokeColor(NSColor* team) {
    CGFloat hue = 0;
    CGFloat saturation = 0;
    CGFloat brightness = 0;
    [team getHue:&hue saturation:&saturation brightness:&brightness alpha:NULL];
    hue = fmodf(hue + 3.0f / 360.0f, 1.0f);
    saturation = fmaxf(saturation - 0.08f, 0.0f);
    return [NSColor colorWithCalibratedHue:hue saturation:saturation brightness:brightness alpha:1.0f];
}

static NSGradient* nameGradient(NSColor* team) {
    CGFloat red = 0;
    CGFloat green = 0;
    CGFloat blue = 0;
    [team getRed:&red green:&green blue:&blue alpha:NULL];

    int r = (int)lroundf(red * 255.0f);
    int g = (int)lroundf(green * 255.0f);
    int b = (int)lroundf(blue * 255.0f);
    uint32_t key = (r << 16) | (g << 8) | b;
    static NSCache* cache = nil;
    if (!cache)
        cache = [NSCache new];

    NSNumber* cacheKey = @(key);
    NSGradient* old = [cache objectForKey:cacheKey];
    if (old)
        return old;

    NSGradient* gradient = [[NSGradient alloc] initWithColorsAndLocations:
        [team colorWithAlphaComponent:0.01f], 0.0f,
        [team colorWithAlphaComponent:0.20f], 0.75f,
        [team colorWithAlphaComponent:0.35f], 1.0f,
        nil];
    [cache setObject:gradient forKey:cacheKey];
    return gradient;
}

static NSDictionary* textAttrs(NSFont* font, NSColor* stroke, NSColor* color) {
    return @{
        NSFontAttributeName: font,
        NSForegroundColorAttributeName: color,
        NSStrokeColorAttributeName: stroke,
        NSStrokeWidthAttributeName: @(-3.0f)
    };
}

static void drawNameplate(const esp::Frame& frame, const NSRect& box, CGFloat gap, CGFloat line, NSColor* team, NSColor* stroke, bool nameOn, bool healthOn) {
    CGFloat h = NSHeight(box);
    CGFloat size = fmaxf(h * 0.055f, 11.0f);
    CGFloat pad = size * 0.7f;
    CGFloat space = size * 0.9f;
    NSString* name = nameOn ? [NSString stringWithUTF8String:frame.name.c_str()] : @"";
    NSString* value = healthOn ? [NSString stringWithFormat:@"%.0f / %.0f HP", frame.health, frame.maxHealth] : @"";
    CGFloat height = size * 2.0f;
    NSFont* font = cera(size, NSFontWeightMedium);
    NSDictionary* attrs = @{NSFontAttributeName: font};
    NSSize nsize = nameOn ? [name sizeWithAttributes:attrs] : NSZeroSize;
    NSSize vsize = healthOn ? [value sizeWithAttributes:attrs] : NSZeroSize;

    CGFloat text = nsize.width + vsize.width + (nameOn && healthOn ? space : 0.0f);
    CGFloat width = fmaxf(text + pad * 2, box.size.width);
    NSRect tag = NSMakeRect(NSMidX(box) - width / 2, NSMinY(box) - height - gap - line, width, height);
    if (NSMinY(tag) < 0)
        tag.origin.y = 0;

    NSBezierPath* path = [NSBezierPath bezierPathWithRect:tag];
    [NSGraphicsContext saveGraphicsState];
    [path addClip];
    [nameGradient(team) drawFromPoint:NSMakePoint(NSMidX(tag), NSMinY(tag)) toPoint:NSMakePoint(NSMidX(tag), NSMaxY(tag)) options:0];
    [NSGraphicsContext restoreGraphicsState];

    [stroke setStroke];
    NSBezierPath* outline = [NSBezierPath bezierPathWithRect:NSInsetRect(tag, -line * 0.5f, -line * 0.5f)];
    outline.lineWidth = line;
    [outline stroke];

    bool white = frame.color[0] > 0.94f && frame.color[1] > 0.94f && frame.color[2] > 0.94f;
    NSColor* textStroke = white ? [NSColor blackColor] : team;
    NSDictionary* nameAttrs = textAttrs(font, textStroke, [NSColor colorWithSRGBRed:0.949f green:0.933f blue:1.0f alpha:1.0f]);
    NSDictionary* hpAttrs = textAttrs(font, textStroke, [NSColor colorWithSRGBRed:0.902f green:0.882f blue:0.980f alpha:1.0f]);
    CGFloat row = NSMidY(tag);
    if (nameOn && healthOn) {
        [name drawAtPoint:NSMakePoint(NSMinX(tag) + pad, row - nsize.height / 2) withAttributes:nameAttrs];
        [value drawAtPoint:NSMakePoint(NSMaxX(tag) - pad - vsize.width, row - vsize.height / 2) withAttributes:hpAttrs];
    } else if (nameOn) {
        [name drawAtPoint:NSMakePoint(NSMidX(tag) - nsize.width / 2, row - nsize.height / 2) withAttributes:nameAttrs];
    } else if (healthOn) {
        [value drawAtPoint:NSMakePoint(NSMidX(tag) - vsize.width / 2, row - vsize.height / 2) withAttributes:hpAttrs];
    }

}

static void drawHealthBar(const NSRect& box, CGFloat health, CGFloat gap, CGFloat line, NSColor* team, NSColor* stroke) {
    CGFloat w = fminf(fmaxf(NSHeight(box) * 0.045f, 4.5f), 12.0f);
    CGFloat edge = fminf(line, fmaxf(1.0f, w * 0.12f));
    NSRect back = NSMakeRect(NSMinX(box) - gap - w, NSMinY(box), w, NSHeight(box));
    [barTrack() setFill];
    NSRectFill(back);

    if (health > 0) {
        NSRect fill = NSMakeRect(NSMinX(back), NSMaxY(back) - NSHeight(back) * health, w, NSHeight(back) * health);
        [team setFill];
        NSRectFill(fill);
    }

    [stroke setStroke];
    NSBezierPath* outline = [NSBezierPath bezierPathWithRect:NSInsetRect(back, edge * 0.5f, edge * 0.5f)];
    outline.lineWidth = edge;
    [outline stroke];
}

static void drawPlayer(const esp::Frame& frame, CGFloat health, NSRect box) {
    if (box.size.width <= 0 || box.size.height <= 0)
        return;

    const auto& cfg = config::current().esp;
    bool espOn = cfg.enabled && !config::current().chams.enabled;
    bool nameOn = espOn && cfg.playerName;
    bool hpOn = espOn && cfg.healthLabel && frame.healthKnown;
    bool barOn = espOn && cfg.healthBar && frame.healthKnown;
    CGFloat line = fmaxf(2.0f, NSHeight(box) * 0.008f);
    CGFloat gap = fminf(fmaxf(NSHeight(box) * 0.030f, 3.0f), 8.0f);
    NSColor* team = frameColor(frame);
    NSColor* stroke = strokeColor(team);

    if (espOn && cfg.box && cfg.style != "3D_Box") {
        NSBezierPath* outline = [NSBezierPath bezierPath];
        if (cfg.style == "2D_Camera") {
            CGFloat x = NSMinX(box), y = NSMinY(box), r = NSMaxX(box), b = NSMaxY(box);
            CGFloat w = NSWidth(box) * 0.25f, h = NSHeight(box) * 0.20f;
            [outline moveToPoint:NSMakePoint(x, y + h)]; [outline lineToPoint:NSMakePoint(x, y)]; [outline lineToPoint:NSMakePoint(x + w, y)];
            [outline moveToPoint:NSMakePoint(r - w, y)]; [outline lineToPoint:NSMakePoint(r, y)]; [outline lineToPoint:NSMakePoint(r, y + h)];
            [outline moveToPoint:NSMakePoint(x, b - h)]; [outline lineToPoint:NSMakePoint(x, b)]; [outline lineToPoint:NSMakePoint(x + w, b)];
            [outline moveToPoint:NSMakePoint(r - w, b)]; [outline lineToPoint:NSMakePoint(r, b)]; [outline lineToPoint:NSMakePoint(r, b - h)];
        } else {
            [outline appendBezierPathWithRect:box];
        }
        [stroke setStroke];
        outline.lineWidth = line;
        [outline stroke];
    }

    if (nameOn || hpOn)
        drawNameplate(frame, box, gap, line, team, stroke, nameOn, hpOn);
    if (barOn)
        drawHealthBar(box, health, gap, line, team, stroke);
}

extern "C" void drawFrames(NSRect bounds, NSPoint mouse) {
    static std::unordered_map<std::string, CGFloat> healths;
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    CGFloat dt = fminf(std::chrono::duration<CGFloat>(now - last).count(), 0.1f);
    CGFloat healthMix = 1.0f - expf(-18.0f * dt);
    last = now;

    auto* client = api::current();
    if (!client)
        return;
    const auto& frames = client->frames.frames;

    if (config::current().desync.enabled && config::current().desync.showPosition && client->frames.hasDesyncPosition) {
        auto local = localplayer::get();
        float team[3] = {0.949f, 0.953f, 0.953f};
        if (memory::valid(local.player)) teams::color(local.player, team);
        NSColor* teamColor = [NSColor colorWithSRGBRed:team[0] green:team[1] blue:team[2] alpha:1.0f];
        CGFloat sx = bounds.size.width / fmaxf(client->frames.width, 1.0f);
        CGFloat sy = bounds.size.height / fmaxf(client->frames.height, 1.0f);
        NSPoint point = NSMakePoint(client->frames.desyncPosition.x * sx, client->frames.desyncPosition.y * sy);
        NSBezierPath* marker = [NSBezierPath bezierPath];
        for (int i = 0; i < 10; ++i) {
            CGFloat angle = (CGFloat)(-M_PI_2 + i * M_PI / 5.0);
            CGFloat radius = i % 2 == 0 ? 10.0f : 4.0f;
            NSPoint vertex = NSMakePoint(point.x + cos(angle) * radius, point.y + sin(angle) * radius);
            if (i == 0)
                [marker moveToPoint:vertex];
            else
                [marker lineToPoint:vertex];
        }
        [marker closePath];
        [[NSColor colorWithSRGBRed:team[0] * 0.42f green:team[1] * 0.42f blue:team[2] * 0.42f alpha:0.9f] setFill];
        marker.lineWidth = 2.0f;
        [teamColor setStroke];
        [marker fill];
        [marker stroke];
    }

    for (const auto& frame : client->fischFrames) {
        if (frame.width <= 0 || frame.height <= 0 || bounds.size.width <= 0 || bounds.size.height <= 0 || !frame.visible)
            continue;
        CGFloat sx = bounds.size.width / frame.width;
        CGFloat sy = bounds.size.height / frame.height;
        NSRect box = NSMakeRect(frame.box.x * sx, frame.box.y * sy, frame.box.width * sx, frame.box.height * sy);
        NSColor* color = [NSColor colorWithSRGBRed:frame.color[0] green:frame.color[1] blue:frame.color[2] alpha:1.0f];
        [color setStroke];
        NSBezierPath* path = [NSBezierPath bezierPathWithRect:box];
        path.lineWidth = 2.0f;
        [path stroke];
        if (!frame.name.empty()) {
            NSDictionary* attrs = @{ NSFontAttributeName: [NSFont systemFontOfSize:12.0f weight:NSFontWeightSemibold], NSForegroundColorAttributeName: color };
            NSString* label = [NSString stringWithUTF8String:frame.name.c_str()];
            if (label) {
                NSSize size = [label sizeWithAttributes:attrs];
                [label drawAtPoint:NSMakePoint(NSMidX(box) - size.width / 2.0f, NSMinY(box) - size.height - 2.0f) withAttributes:attrs];
            }
        }
    }

    for (const auto& frame : frames) {
        if (frame.width <= 0 || frame.height <= 0 || bounds.size.width <= 0 || bounds.size.height <= 0)
            continue;
        if (frame.offscreen)
            continue;

        CGFloat sx = bounds.size.width / frame.width;
        CGFloat sy = bounds.size.height / frame.height;
        NSRect box = NSMakeRect(frame.box.x * sx, frame.box.y * sy, frame.box.width * sx, frame.box.height * sy);

        const auto& cfg = config::current().esp;
        bool espOn = cfg.enabled && !config::current().chams.enabled;
        NSColor* stroke = strokeColor(frameColor(frame));
        [stroke setStroke];
        NSBezierPath* lines = [NSBezierPath bezierPath];
        NSBezierPath* tracer = [NSBezierPath bezierPath];
        lines.lineWidth = std::clamp(NSHeight(box) * 0.006, 1.5, 3.0);
        tracer.lineWidth = 1.5f;
        if (espOn && cfg.box && cfg.style == "3D_Box" && frame.box3d) {
            for (int i = 0; i < 8; i++) for (int bit = 1; bit <= 4; bit *= 2) {
                if (i & bit) continue;
                auto a = frame.corners[i], b = frame.corners[i | bit];
                if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(b.x) || !std::isfinite(b.y)) continue;
                [lines moveToPoint:NSMakePoint(a.x * sx, a.y * sy)];
                [lines lineToPoint:NSMakePoint(b.x * sx, b.y * sy)];
            }
        }
        if (espOn && config::current().boolean("esp", "skeleton")) for (const auto& bone : frame.bones) {
            [lines moveToPoint:NSMakePoint(bone.first.x * sx, bone.first.y * sy)];
            [lines lineToPoint:NSMakePoint(bone.second.x * sx, bone.second.y * sy)];
        }
        if (espOn && config::current().boolean("esp", "tracers") && frame.hasTracer) {
            NSPoint start = NSMakePoint(frame.tracer[0].x * sx, frame.tracer[0].y * sy);
            if (config::current().text("esp", "tracer_origin") == "Mouse") start = mouse;
            [tracer moveToPoint:start];
            [tracer lineToPoint:NSMakePoint(frame.tracer[1].x * sx, frame.tracer[1].y * sy)];
        }
        [lines stroke];
        [tracer stroke];

        if (!frame.visible)
            continue;

        CGFloat health = 0.0f;
        if (std::isfinite(frame.health) && std::isfinite(frame.maxHealth) && frame.maxHealth > 0.0f)
            health = fminf(fmaxf(frame.health / frame.maxHealth, 0.0f), 1.0f);

        auto [it, added] = healths.try_emplace(frame.name, health);
        if (!added)
            it->second += (health - it->second) * healthMix;

        drawPlayer(frame, it->second, box);
    }

    const auto& arrowCfg = config::current().esp;
    if (arrowCfg.enabled && arrowCfg.offscreenArrows && !config::current().chams.enabled &&
        bounds.size.width > 0 && bounds.size.height > 0) {
        NSPoint center = NSMakePoint(NSMidX(bounds), NSMidY(bounds));
        CGFloat radius = 0.42f * fminf(bounds.size.width, bounds.size.height);
        for (const auto& frame : frames) {
            if (!frame.offscreen)
                continue;

            CGFloat dx = frame.arrowX, dy = frame.arrowY;
            CGFloat length = std::hypot((double)dx, (double)dy);
            if (!std::isfinite(length) || length < 0.0001f)
                continue;
            dx /= length;
            dy /= length;

            NSPoint normal = NSMakePoint(-dy, dx);
            NSPoint tip = NSMakePoint(center.x + dx * radius, center.y + dy * radius);
            NSPoint base = NSMakePoint(tip.x - dx * 14.0f, tip.y - dy * 14.0f);
            NSColor* color = frameColor(frame);

            NSBezierPath* shadow = [NSBezierPath bezierPath];
            [shadow moveToPoint:NSMakePoint(tip.x + dx, tip.y + dy)];
            [shadow lineToPoint:NSMakePoint(base.x + normal.x * 8.0f, base.y + normal.y * 8.0f)];
            [shadow lineToPoint:NSMakePoint(base.x - normal.x * 8.0f, base.y - normal.y * 8.0f)];
            [shadow closePath];
            [[NSColor colorWithWhite:0 alpha:0.78f] setFill];
            [shadow fill];

            NSBezierPath* head = [NSBezierPath bezierPath];
            [head moveToPoint:tip];
            [head lineToPoint:NSMakePoint(base.x + normal.x * 7.0f, base.y + normal.y * 7.0f)];
            [head lineToPoint:NSMakePoint(base.x - normal.x * 7.0f, base.y - normal.y * 7.0f)];
            [head closePath];
            [color setFill];
            [head fill];

            if (!std::isfinite(frame.arrowDistance) || frame.arrowDistance < 0)
                continue;
            NSString* label = [NSString stringWithFormat:@"%.0f studs", frame.arrowDistance];
            NSFont* font = cera(12.0f, NSFontWeightMedium);
            NSDictionary* attrs = textAttrs(font, [NSColor blackColor], [NSColor colorWithSRGBRed:0.949f green:0.953f blue:0.953f alpha:1.0f]);
            NSSize size = [label sizeWithAttributes:attrs];
            NSPoint anchor = NSMakePoint(base.x - dx * 10.0f, base.y - dy * 10.0f);
            [label drawAtPoint:NSMakePoint(anchor.x - size.width / 2.0f, anchor.y + 2.0f) withAttributes:attrs];
        }
    }

    if (frames.empty())
        healths.clear();
}

namespace {

struct TracerColor {
    CGFloat r;
    CGFloat g;
    CGFloat b;
};

static TracerColor tracerColor(const std::string& hex) {
    if (hex.size() != 7 || hex[0] != '#')
        return {1.0f, 1.0f, 1.0f};
    char* end = nullptr;
    unsigned long rgb = std::strtoul(hex.c_str() + 1, &end, 16);
    if (!end || *end != '\0')
        return {1.0f, 1.0f, 1.0f};
    return {
        static_cast<CGFloat>((rgb >> 16) & 0xff) / 255.0f,
        static_cast<CGFloat>((rgb >> 8) & 0xff) / 255.0f,
        static_cast<CGFloat>(rgb & 0xff) / 255.0f
    };
}

static TracerColor tracerMix(const TracerColor& a, const TracerColor& b, CGFloat t) {
    t = std::clamp<CGFloat>(t, 0.0, 1.0);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

static TracerColor tracerHsv(CGFloat h, CGFloat s, CGFloat v) {
    h = std::fmod(h, 1.0f);
    if (h < 0.0f)
        h += 1.0f;
    CGFloat i = std::floor(h * 6.0f);
    CGFloat f = h * 6.0f - i;
    CGFloat p = v * (1.0f - s);
    CGFloat q = v * (1.0f - f * s);
    CGFloat t = v * (1.0f - (1.0f - f) * s);
    switch (static_cast<int>(i) % 6) {
    case 0: return {v, t, p};
    case 1: return {q, v, p};
    case 2: return {p, v, t};
    case 3: return {p, q, v};
    case 4: return {t, p, v};
    default: return {v, p, q};
    }
}

static visual::Vec3 tracerMix(const visual::Vec3& a, const visual::Vec3& b, CGFloat t) {
    return {
        static_cast<float>(a.x + (b.x - a.x) * t),
        static_cast<float>(a.y + (b.y - a.y) * t),
        static_cast<float>(a.z + (b.z - a.z) * t)
    };
}

static visual::Vec3 tracerCross(const visual::Vec3& a, const visual::Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

static bool tracerOnScreen(const visual::State& state, const visual::Vec3& world, NSPoint& out) {
    visual::Vec2 point{};
    if (!visual::project(state, world, point))
        return false;
    if (!std::isfinite(point.x) || !std::isfinite(point.y))
        return false;
    if (point.x < 0.0f || point.x > state.width || point.y < 0.0f || point.y > state.height)
        return false;
    out = NSMakePoint(point.x, point.y);
    return true;
}

static bool tracerClip(const visual::State& state, const visual::Vec3& from, const visual::Vec3& to, NSPoint& out) {
    CGFloat low = 0.0f;
    CGFloat high = 1.0f;
    visual::Vec3 best = from;
    NSPoint bestPoint{};
    bool found = false;
    for (int i = 0; i < 10; ++i) {
        CGFloat mid = (low + high) * 0.5f;
        NSPoint point{};
        if (tracerOnScreen(state, tracerMix(from, to, mid), point)) {
            low = mid;
            bestPoint = point;
            found = true;
        } else {
            high = mid;
        }
    }
    if (found) {
        out = bestPoint;
        return true;
    }
    return tracerOnScreen(state, best, out);
}

static void tracerLine(NSPoint a, NSPoint b, const TracerColor& color, CGFloat alpha, CGFloat width) {
    if (alpha <= 0.004f || width <= 0.05f)
        return;
    NSBezierPath* path = [NSBezierPath bezierPath];
    path.lineWidth = width;
    path.lineCapStyle = NSLineCapStyleRound;
    [[NSColor colorWithSRGBRed:color.r green:color.g blue:color.b alpha:std::clamp<CGFloat>(alpha, 0.0, 1.0)] setStroke];
    [path moveToPoint:a];
    [path lineToPoint:b];
    [path stroke];
}

} // namespace

// Phantom Forces shot tracers, drawn like the Lua script: each shot fades over
// its fade time and uses the selected trail style.
extern "C" void drawPFTracers(NSRect bounds) {
    const auto& cfg = config::current().pftracers;
    if (!cfg.enabled || bounds.size.width <= 0 || bounds.size.height <= 0)
        return;
    auto* client = api::current();
    if (!client)
        return;
    std::vector<pftracers::Shot> shots;
    {
        std::lock_guard hold(client->pfTracerLock);
        shots = client->pfTracers;
    }
    if (shots.empty())
        return;

    visual::State state{};
    if (!visual::state(memory::base(), state) || state.width <= 0 || state.height <= 0)
        return;

    const TracerColor primary = tracerColor(cfg.primaryColor);
    const TracerColor secondary = tracerColor(cfg.secondaryColor);
    const CGFloat sx = bounds.size.width / state.width;
    const CGFloat sy = bounds.size.height / state.height;
    const auto now = std::chrono::steady_clock::now();
    const double tick = std::chrono::duration<double>(now.time_since_epoch()).count();
    const CGFloat fadeTime = std::max(cfg.fadeTime, 0.1f);
    int index = 0;

    for (const auto& shot : shots) {
        ++index;
        CGFloat age = std::chrono::duration<CGFloat>(now - shot.at).count();
        if (!std::isfinite(age) || age < 0.0f || age >= fadeTime)
            continue;
        CGFloat alpha = std::max<CGFloat>(0.0f, 1.0f - age / fadeTime);
        if (alpha <= 0.01f)
            continue;

        visual::Vec3 delta{shot.end.x - shot.start.x, shot.end.y - shot.start.y, shot.end.z - shot.start.z};
        float distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (!std::isfinite(distance) || distance < 0.0001f)
            continue;
        visual::Vec3 dir{delta.x / distance, delta.y / distance, delta.z / distance};

        visual::Vec3 up = std::fabs(dir.y) > 0.99f ? visual::Vec3{1.0f, 0.0f, 0.0f} : visual::Vec3{0.0f, 1.0f, 0.0f};
        visual::Vec3 right = tracerCross(dir, up);
        if (!visual::unit(right))
            continue;
        visual::Vec3 trueUp = tracerCross(right, dir);
        if (!visual::unit(trueUp))
            continue;

        CGFloat lengthFactor = std::clamp(distance / 150.0f, 0.05f, 0.75f);
        CGFloat freqRatio = std::clamp(distance / 250.0f, 0.15f, 1.6f);

        const std::string& style = cfg.style;
        int segments = std::clamp(cfg.segments, 1, 100);
        if (style == "Solid")
            segments = 1;
        else if (style == "Rope")
            segments = std::clamp(static_cast<int>(std::floor(12.0f * freqRatio)), 8, 24);

        auto wobble = [&](CGFloat t) -> visual::Vec3 {
            if (t <= 0.0f || t >= 1.0f)
                return {0.0f, 0.0f, 0.0f};
            CGFloat env = std::sin(t * M_PI);
            CGFloat stretch = 1.0f - t * t * 0.65f;
            CGFloat ax = t * (5.0f * freqRatio) * stretch - tick * 10.0 + index;
            CGFloat ay = t * (11.0f * freqRatio) * stretch + tick * 12.0 - index;
            CGFloat wx = std::sin(ax) * 1.5f + std::cos(ax * 2.2f) * 0.4f;
            CGFloat wy = std::cos(ay) * 1.5f + std::sin(ay * 2.2f) * 0.4f;
            CGFloat scale = (1.5f + cfg.thickness * 0.5f) * env * lengthFactor;
            return {
                static_cast<float>(right.x * wx * scale + trueUp.x * wy * scale),
                static_cast<float>(right.y * wx * scale + trueUp.y * wy * scale),
                static_cast<float>(right.z * wx * scale + trueUp.z * wy * scale)
            };
        };

        for (int segment = 1; segment <= segments; ++segment) {
            CGFloat t1 = static_cast<CGFloat>(segment - 1) / segments;
            CGFloat t2 = static_cast<CGFloat>(segment) / segments;
            visual::Vec3 p1 = tracerMix(shot.start, shot.end, t1);
            visual::Vec3 p2 = tracerMix(shot.start, shot.end, t2);
            if (style == "Rope") {
                visual::Vec3 o1 = wobble(t1);
                visual::Vec3 o2 = wobble(t2);
                p1 = {p1.x + o1.x, p1.y + o1.y, p1.z + o1.z};
                p2 = {p2.x + o2.x, p2.y + o2.y, p2.z + o2.z};
            }

            NSPoint sp1{}, sp2{};
            bool on1 = tracerOnScreen(state, p1, sp1);
            bool on2 = tracerOnScreen(state, p2, sp2);
            bool draw = false;
            NSPoint a{}, b{};
            if (on1 && on2) {
                a = sp1;
                b = sp2;
                draw = true;
            } else if (on1) {
                if (tracerClip(state, p1, p2, b)) {
                    a = sp1;
                    draw = true;
                }
            } else if (on2) {
                if (tracerClip(state, p2, p1, a)) {
                    b = sp2;
                    draw = true;
                }
            } else {
                visual::Vec3 mid = tracerMix(p1, p2, 0.5f);
                NSPoint sm{};
                if (tracerOnScreen(state, mid, sm) && tracerClip(state, mid, p1, a) && tracerClip(state, mid, p2, b))
                    draw = true;
            }
            if (!draw)
                continue;

            a.x *= sx;
            a.y *= sy;
            b.x *= sx;
            b.y *= sy;

            TracerColor color = tracerMix(primary, secondary, t1);
            CGFloat thickness = cfg.thickness;
            if (style == "Pulse") {
                thickness = cfg.thickness * (1.0f + 0.4f * std::sin(tick * 12.0 + index + segment * 0.2f));
            } else if (style == "Rainbow") {
                color = tracerHsv(tick * 0.5 + t1 * 0.5, 0.85, 1.0);
            } else if (style == "Flicker") {
                color = tracerMix(primary, secondary, std::sin(tick * 15.0 + t1 * M_PI) * 0.5f + 0.5f);
            }

            if (style == "Neon") {
                CGFloat neon = alpha * (0.85f + 0.15f * std::sin(tick * 8.0 + index * 0.5f));
                tracerLine(a, b, color, neon * 0.2f, thickness * 4.5f);
                tracerLine(a, b, color, neon * 0.7f, thickness * 1.8f);
                tracerLine(a, b, color, neon, thickness * 0.7f);
            } else if (style == "Rope") {
                CGFloat fade = (1.0f - t1) * 0.9f + 0.1f;
                CGFloat ropeAlpha = alpha * fade * (0.8f + 0.2f * std::sin(tick * 25.0 + index * 10.0 + segment));
                CGFloat ropeThickness = cfg.thickness * fade;
                tracerLine(a, b, color, ropeAlpha * 0.2f, ropeThickness * 4.5f);
                tracerLine(a, b, color, ropeAlpha * 0.6f, ropeThickness * 1.8f);
                tracerLine(a, b, color, ropeAlpha, ropeThickness * 0.7f);
            } else {
                tracerLine(a, b, color, alpha, thickness);
            }
        }
    }
}
