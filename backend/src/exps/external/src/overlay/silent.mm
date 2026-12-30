#import <Cocoa/Cocoa.h>
#include "dm.hpp"
#include <cmath>
#include <cstdlib>
#include <string>

static NSColor* silentColor(void) {
    auto color = config::current().fovcircle.color;
    if (color.size() != 7 || color[0] != '#')
        return [NSColor whiteColor];

    char* end = nullptr;
    auto rgb = std::strtoul(color.c_str() + 1, &end, 16);
    if (end != color.c_str() + 7)
        return [NSColor whiteColor];

    return [NSColor colorWithSRGBRed:((rgb >> 16) & 0xff) / 255.0f green:((rgb >> 8) & 0xff) / 255.0f blue:(rgb & 0xff) / 255.0f alpha:1.0f];
}

extern "C" void drawSilent(NSRect bounds, NSPoint mouse) {
    auto* client = api::current();
    if (!client || bounds.size.width <= 0 || bounds.size.height <= 0)
        return;

    const auto& cfg = config::current();
    if (!features::on(features::Name::Aimbot) || !aimbot::silent() || !cfg.aimbot.silentHelpers)
        return;

    visual::State state{};
    if (!visual::state(memory::base(), state) || state.width <= 0 || state.height <= 0)
        return;

    bool hasPoint = false;
    visual::Vec3 point{};
    std::string name;
    {
        std::lock_guard hold(client->silentLock);
        hasPoint = client->hasSilentPoint;
        point = client->silentPoint;
        name = client->silentName;
    }
    if (!hasPoint)
        return;

    CGFloat scaleX = bounds.size.width / state.width;
    CGFloat scaleY = bounds.size.height / state.height;
    NSColor* color = silentColor();

    visual::Vec2 screen{};
    if (!visual::project(state, point, screen))
        return;
    if (!std::isfinite(screen.x) || !std::isfinite(screen.y))
        return;
    if (screen.x < 0 || screen.x > state.width || screen.y < 0 || screen.y > state.height)
        return;

    NSPoint target = NSMakePoint(screen.x * scaleX, screen.y * scaleY);

    NSBezierPath* line = [NSBezierPath bezierPath];
    [line moveToPoint:mouse];
    [line lineToPoint:target];
    [[NSColor colorWithWhite:0 alpha:0.8] setStroke];
    line.lineWidth = 3.5f;
    [line stroke];
    [color setStroke];
    line.lineWidth = 1.5f;
    [line stroke];

    NSRect ring = NSMakeRect(target.x - 6.0f, target.y - 6.0f, 12.0f, 12.0f);
    NSBezierPath* oval = [NSBezierPath bezierPathWithOvalInRect:ring];
    [[NSColor colorWithWhite:0 alpha:0.8] setStroke];
    oval.lineWidth = 4.0f;
    [oval stroke];
    [color setStroke];
    oval.lineWidth = 2.0f;
    [oval stroke];

    if (name.empty())
        return;
    NSString* text = [NSString stringWithUTF8String:name.c_str()];
    if (!text)
        return;
    NSFont* font = [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium];
    NSDictionary* attrs = @{
        NSFontAttributeName: font,
        NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.949f green:0.933f blue:1.0f alpha:1.0f],
        NSStrokeColorAttributeName: [NSColor blackColor],
        NSStrokeWidthAttributeName: @(-3.0f)
    };
    NSSize size = [text sizeWithAttributes:attrs];
    [text drawAtPoint:NSMakePoint(target.x + 9.0f, target.y - size.height / 2.0f) withAttributes:attrs];
}
