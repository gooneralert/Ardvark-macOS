#include "dm.hpp"
#import <Foundation/Foundation.h>
#include <charconv>
#include <cmath>
#include <limits>
#include <cctype>
#include <map>

namespace config {

static id object(const Data& data) {
    return (__bridge id)data.root.get();
}

static Data keep(id root) {
    Data data;
    data.root = std::shared_ptr<const void>(CFBridgingRetain(root), CFRelease);
    data.read();
    return data;
}

static id value(const Data& data, const char* group, const char* key) {
    @autoreleasepool {
        return object(data)[[NSString stringWithUTF8String:group]][[NSString stringWithUTF8String:key]];
    }
}

bool Data::boolean(const char* group, const char* key) const {
    return [value(*this, group, key) boolValue];
}

int Data::integer(const char* group, const char* key) const {
    return [value(*this, group, key) intValue];
}

float Data::number(const char* group, const char* key) const {
    return [value(*this, group, key) floatValue];
}

std::string Data::text(const char* group, const char* key) const {
    @autoreleasepool {
        return [value(*this, group, key) UTF8String] ?: "";
    }
}

std::vector<std::string> Data::strings(const char* group, const char* key) const {
    @autoreleasepool {
        std::vector<std::string> out;
        id list = value(*this, group, key);

        if (![list isKindOfClass:[NSArray class]])
            return out;

        for (id item in list) {
            if (![item isKindOfClass:[NSString class]])
                return {};

            out.emplace_back([item UTF8String]);
        }

        return out;
    }
}

static bool rangeValue(const std::string& text, Range& out) {
    auto dash = text.find('-');
    if (dash == std::string::npos) return false;
    auto a = std::from_chars(text.data(), text.data() + dash, out.min);
    auto b = std::from_chars(text.data() + dash + 1, text.data() + text.size(), out.max);
    return a.ec == std::errc{} && b.ec == std::errc{} && a.ptr == text.data() + dash &&
        b.ptr == text.data() + text.size() && out.min >= 0 && out.min <= out.max;
}

Range Data::range(const char* group, const char* field) const {
    Range out;
    rangeValue(text(group, field), out);
    return out;
}

static int lookup(std::string name) {
    for (char& c : name)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    static const std::map<std::string, int> names{
        {"a", 0},
        {"b", 11},
        {"c", 8},
        {"d", 2},
        {"e", 14},
        {"f", 3},
        {"g", 5},
        {"h", 4},
        {"i", 34},
        {"j", 38},
        {"k", 40},
        {"l", 37},
        {"m", 46},
        {"n", 45},
        {"o", 31},
        {"p", 35},
        {"q", 12},
        {"r", 15},
        {"s", 1},
        {"t", 17},
        {"u", 32},
        {"v", 9},
        {"w", 13},
        {"x", 7},
        {"y", 16},
        {"z", 6},
        {"0", 29},
        {"1", 18},
        {"2", 19},
        {"3", 20},
        {"4", 21},
        {"5", 23},
        {"6", 22},
        {"7", 26},
        {"8", 28},
        {"9", 25},
        {"f1", 122},
        {"f2", 120},
        {"f3", 99},
        {"f4", 118},
        {"f5", 96},
        {"f6", 97},
        {"f7", 98},
        {"f8", 100},
        {"f9", 101},
        {"f10", 109},
        {"f11", 103},
        {"f12", 111},
        {"f13", 105},
        {"f14", 107},
        {"f15", 113},
        {"f16", 106},
        {"f17", 64},
        {"f18", 79},
        {"f19", 80},
        {"f20", 90},
        {"shift", 56},
        {"control", 59},
        {"ctrl", 59},
        {"option", 58},
        {"alt", 58},
        {"command", 55},
        {"cmd", 55},
        {"space", 49},
        {"tab", 48},
        {"escape", 53},
        {"right shift", 60},
        {"right control", 62},
        {"right option", 61},
        {"right command", 54},
        {"caps lock", 57},
        {"fn", 63},
        {"enter", 36},
        {"return", 36},
        {"↵", 36},
        {"delete", 51},
        {"backspace", 51},
        {"-", 27},
        {"=", 24},
        {"[", 33},
        {"]", 30},
        {"\\", 42},
        {";", 41},
        {"'", 39},
        {",", 43},
        {".", 47},
        {"/", 44},
        {"`", 50},
        {"left", 123},
        {"right", 124},
        {"down", 125},
        {"up", 126},
        {"left mouse", 128},
        {"left click", 128},
        {"right mouse", 129},
        {"right click", 129},
        {"middle mouse", 130},
        {"middle click", 130},
        {"mouse 4", 131},
        {"mouse 5", 132},
        {"home", 115},
        {"end", 119},
        {"page up", 116},
        {"page down", 121},
        {"forward delete", 117},
        {"insert", 114},
        {"numpad 0", 82},
        {"numpad 1", 83},
        {"numpad 2", 84},
        {"numpad 3", 85},
        {"numpad 4", 86},
        {"numpad 5", 87},
        {"numpad 6", 88},
        {"numpad 7", 89},
        {"numpad 8", 91},
        {"numpad 9", 92},
        {"numpad period", 65},
        {"numpad .", 65},
        {"numpad asterisk", 67},
        {"numpad *", 67},
        {"numpad plus", 69},
        {"numpad +", 69},
        {"numpad clear", 71},
        {"num lock", 71},
        {"numpad slash", 75},
        {"numpad /", 75},
        {"numpad enter", 76},
        {"numpad ↵", 76},
        {"numpad minus", 78},
        {"numpad -", 78},
        {"numpad equals", 81},
        {"numpad =", 81},
    };

    auto it = names.find(name);
    return it == names.end() ? -1 : it->second;
}

static bool parse(id value, std::vector<int>& out, bool mouse) {
    if ([value isKindOfClass:[NSNumber class]]) {
        double n = [value doubleValue];
        if (!std::isfinite(n) || n != std::trunc(n) || n < -1 || n >= (mouse ? 32 : 128))
            return false;
        if (n >= 0)
            out.push_back(static_cast<int>(n) + (mouse ? 128 : 0));
        return true;
    }

    if (![value isKindOfClass:[NSString class]])
        return false;

    std::string text = [value UTF8String];
    if (text.empty())
        return true;
    size_t start = 0;
    while (start < text.size()) {
        auto end = text.find('+', start);
        auto part = text.substr(start, end == std::string::npos ? end : end - start);
        auto first = part.find_first_not_of(" \t\r\n");
        auto last = part.find_last_not_of(" \t\r\n");
        if (first == std::string::npos)
            return false;
        int code = lookup(part.substr(first, last - first + 1));
        if (code < 0)
            return false;
        out.push_back(code);
        if (end == std::string::npos)
            return true;
        start = end + 1;
    }
    return false;
}

static bool soundName(const std::string& name) {
    if (name.empty() || name.size() > 64)
        return false;

    for (unsigned char c : name) {
        if (c >= 128 || !(std::isalnum(c) || c == ' ' || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static bool bindable(const std::string& group, const std::string& field) {
    if (group == "fisch")
        return field == "toggle_key" || field == "tranq_lane1" || field == "tranq_lane2" || field == "tranq_lane3" || field == "tranq_lane4" || field == "farm_pause_key" || field == "farm_stop_key";
    return field == "toggle" || ((group == "aimbot" || group == "clicktp" || group == "desync") && field == "trigger") || (group == "fly" && (field == "forward" || field == "back" || field == "left" || field == "right" || field == "up" || field == "down"));
}

std::vector<int> Data::binding(const char* group, const char* field) const {
    std::vector<int> out;
    bool mouse = std::string(field) == "trigger";
    if (!parse(value(*this, group, field), out, mouse))
        out.clear();
    return out;
}

// The smoothness slider jumps from 0 (locked) to 0.2, so values in that gap
// snap to 0.2.
static double aimSmoothness(double value) {
    if (value <= 0.0)
        return 0.0;
    return std::clamp(value, 0.2, 2.0);
}

static bool hexColor(const std::string& value) {
    if (value.size() != 7 || value[0] != '#')
        return false;
    for (size_t i = 1; i < value.size(); ++i) {
        if (!std::isxdigit(static_cast<unsigned char>(value[i])))
            return false;
    }
    return true;
}

void Data::read() {
    whitelist.aimbotUniversal = boolean("whitelist", "aimbot_universal");
    whitelist.espUniversal = boolean("whitelist", "esp_universal");
    whitelist.hitboxexpanderUniversal = boolean("whitelist", "hitboxexpander_universal");
    whitelist.radarUniversal = boolean("whitelist", "radar_universal");
    whitelist.players = strings("whitelist", "players");
    whitelist.aimbot = strings("whitelist", "aimbot");
    whitelist.esp = strings("whitelist", "esp");
    whitelist.hitboxexpander = strings("whitelist", "hitboxexpander");

    for (auto* list : {&whitelist.players, &whitelist.aimbot, &whitelist.esp, &whitelist.hitboxexpander}) {
        for (auto& name : *list)
            for (auto& c : name)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    esp.enabled = boolean("esp", "enabled");
    esp.style = text("esp", "style");
    esp.box = boolean("esp", "box");
    esp.toggle = binding("esp", "toggle");
    esp.stabilizer = boolean("esp", "stabilizer");
    esp.smoothing = boolean("esp", "smoothing");
    esp.friendcheck = boolean("esp", "friendcheck");
    esp.allowLocalplayer = boolean("esp", "allow_localplayer");
    esp.allowLocalplayerTeam = boolean("esp", "allow_localplayer_team");
    esp.humanoids = boolean("esp", "humanoids");
    esp.playerName = boolean("esp", "player_name");
    esp.healthLabel = boolean("esp", "health_label");
    esp.healthBar = boolean("esp", "health_bar");
    esp.offscreenArrows = boolean("esp", "offscreen_arrows");
    esp.distanceLimitMax = number("esp", "distance_limit_max");

    aimbot.enabled = boolean("aimbot", "enabled");
    aimbot.toggle = binding("aimbot", "toggle");
    aimbot.trigger = binding("aimbot", "trigger");
    aimbot.activation = text("aimbot", "activation");
    if (aimbot.activation != "Hold" && aimbot.activation != "Toggle" && aimbot.activation != "Always")
        aimbot.activation = "Hold";
    aimbot.mode = text("aimbot", "mode");
    aimbot.part = text("aimbot", "part");
    aimbot.closestTo = text("aimbot", "closest_to");
    aimbot.lockOn = boolean("aimbot", "lock_on");
    aimbot.silentHelpers = boolean("aimbot", "silent_helpers");
    aimbot.teamcheck = boolean("aimbot", "teamcheck");
    aimbot.friendcheck = boolean("aimbot", "friendcheck");
    aimbot.alivecheck = boolean("aimbot", "alivecheck");
    aimbot.wallcheck = boolean("aimbot", "wallcheck");
    aimbot.forcefieldcheck = boolean("aimbot", "forcefieldcheck");
    aimbot.humanoids = boolean("aimbot", "humanoids");
    float smoothness = number("aimbot", "smoothness");
    aimbot.smoothness = static_cast<float>(aimSmoothness(smoothness));

    fovcircle.enabled = boolean("fovcircle", "enabled");
    fovcircle.fill = boolean("fovcircle", "fill");
    fovcircle.fillTransparency = number("fovcircle", "fill_transparency");
    fovcircle.radius = number("fovcircle", "radius");
    fovcircle.thickness = number("fovcircle", "thickness");
    fovcircle.color = text("fovcircle", "color");

    radar.enabled = boolean("radar", "enabled");
    radar.buildings = boolean("radar", "buildings");
    radar.players = boolean("radar", "players");
    radar.playerGlow = boolean("radar", "player_glow");
    radar.allowLocalplayerTeam = boolean("radar", "allow_localplayer_team");
    radar.setRoofOpacity = boolean("radar", "set_roof_opacity");
    radar.humanoids = boolean("radar", "humanoids");
    radar.size = number("radar", "size");
    radar.roofOpacity = std::clamp(number("radar", "roof_opacity"), 0.0f, 100.0f);

    triggerbot.enabled = boolean("triggerbot", "enabled");
    triggerbot.toggle = binding("triggerbot", "toggle");
    triggerbot.shareAimbotChecks = boolean("triggerbot", "share_aimbot_checks");
    triggerbot.teamcheck = boolean("triggerbot", "teamcheck");
    triggerbot.friendcheck = boolean("triggerbot", "friendcheck");
    triggerbot.alivecheck = boolean("triggerbot", "alivecheck");
    triggerbot.wallcheck = boolean("triggerbot", "wallcheck");
    triggerbot.forcefieldcheck = boolean("triggerbot", "forcefieldcheck");
    triggerbot.delay = integer("triggerbot", "delay");
    triggerbot.randomizedDelay = range("triggerbot", "randomized_delay_range");
    triggerbot.randomizedDelay.enabled = boolean("triggerbot", "randomized_delay");
    triggerbot.randomizedReactionTime = range("triggerbot", "randomized_reaction_time_range");
    triggerbot.randomizedReactionTime.enabled = boolean("triggerbot", "randomized_reaction_time");
    triggerbot.humanoids = boolean("triggerbot", "humanoids");

    hitsounds.enabled = boolean("hitsounds", "enabled");
    hitsounds.mode = text("hitsounds", "mode");
    if (hitsounds.mode != "Damage" && hitsounds.mode != "Shoot")
        hitsounds.mode = "Damage";
    hitsounds.sound = text("hitsounds", "sound");
    if (!soundName(hitsounds.sound))
        hitsounds.sound = "Ping";
    hitsounds.volume = std::clamp(number("hitsounds", "volume"), 0.0f, 100.0f);

    fly.enabled = boolean("fly", "enabled");
    fly.toggle = binding("fly", "toggle");
    fly.speed = number("fly", "speed");
    fly.hover = number("fly", "hover");
    fly.forward = binding("fly", "forward");
    fly.left = binding("fly", "left");
    fly.back = binding("fly", "back");
    fly.right = binding("fly", "right");
    fly.up = binding("fly", "up");
    fly.down = binding("fly", "down");

    walkspeed.enabled = boolean("walkspeed", "enabled");
    walkspeed.speed = number("walkspeed", "speed");

    jumppower.enabled = boolean("jumppower", "enabled");
    jumppower.value = number("jumppower", "value");

    jumpheight.enabled = boolean("jumpheight", "enabled");
    jumpheight.value = number("jumpheight", "value");

    usejumppower.enabled = boolean("usejumppower", "enabled");
    usejumppower.value = boolean("usejumppower", "value");

    velocityspeed.enabled = boolean("velocityspeed", "enabled");
    velocityspeed.speed = number("velocityspeed", "speed");

    freecam.enabled = boolean("freecam", "enabled");
    freecam.toggle = binding("freecam", "toggle");
    freecam.speed = number("freecam", "speed");

    infjump.enabled = boolean("infjump", "enabled");
    infjump.toggle = binding("infjump", "toggle");

    clicktp.enabled = boolean("clicktp", "enabled");
    clicktp.toggle = binding("clicktp", "toggle");
    clicktp.trigger = binding("clicktp", "trigger");

    antivoid.enabled = boolean("anti_void", "enabled");
    id distance = value(*this, "anti_void", "rescue_distance");
    antivoid.rescueDistance = distance ? std::clamp([distance floatValue], 0.0f, 10000.0f) : 100.0f;

    hitboxexpander.enabled = boolean("hitboxexpander", "enabled");
    hitboxexpander.size = number("hitboxexpander", "size");
    hitboxexpander.friendcheck = boolean("hitboxexpander", "friendcheck");
    hitboxexpander.humanoids = boolean("hitboxexpander", "humanoids");
    hitboxexpander.allowLocalplayer = boolean("hitboxexpander", "allow_localplayer");
    hitboxexpander.allowLocalplayerTeam = boolean("hitboxexpander", "allow_localplayer_team");

    gravity.enabled = boolean("gravity", "enabled");
    gravity.value = number("gravity", "value");

    fullbright.enabled = boolean("fullbright", "enabled");

    fov.enabled = boolean("fov", "enabled");
    fov.value = number("fov", "value");

    nofog.enabled = boolean("nofog", "enabled");
    unlockedcamerazoom.enabled = boolean("unlockedcamerazoom", "enabled");

    spectate.enabled = boolean("spectate", "enabled");
    spectate.username = text("spectate", "username");

    noclip.enabled = boolean("noclip", "enabled");
    noclip.toggle = binding("noclip", "toggle");

    desync.enabled = boolean("desync", "enabled");
    desync.toggle = binding("desync", "toggle");
    desync.trigger = binding("desync", "trigger");
    desync.showPosition = boolean("desync", "show_position");

    fischinstantcatch.enabled = boolean("fischinstantcatch", "enabled");
    unlockkills.enabled = boolean("unlockkills", "enabled");

    pfmods.sway = boolean("pfmods", "sway");
    pfmods.recoil = boolean("pfmods", "recoil");
    pfmods.instantReload = boolean("pfmods", "instant_reload");
    pfmods.aimWalkSpeed = boolean("pfmods", "aimwalkspeed");
    id aimWalkMult = value(*this, "pfmods", "aimwalkspeed_mult");
    pfmods.aimWalkSpeedMult = aimWalkMult ? std::clamp([aimWalkMult floatValue], 1.0f, 4.0f) : 1.0f;
    pfmods.crosshair = text("pfmods", "crosshair");
    if (pfmods.crosshair != "Small" && pfmods.crosshair != "No Crosshair")
        pfmods.crosshair = "Off";

    pftracers.enabled = boolean("pftracers", "enabled");
    pftracers.style = text("pftracers", "style");
    if (pftracers.style != "Solid" && pftracers.style != "Neon" && pftracers.style != "Pulse" &&
        pftracers.style != "Rainbow" && pftracers.style != "Flicker" && pftracers.style != "Rope")
        pftracers.style = "Rainbow";
    {
        id fade = value(*this, "pftracers", "fade_time");
        bool fadeNumber = [fade isKindOfClass:[NSNumber class]] && CFGetTypeID((__bridge CFTypeRef)fade) != CFBooleanGetTypeID();
        float fadeValue = fadeNumber ? [fade floatValue] : 3.0f;
        pftracers.fadeTime = std::isfinite(fadeValue) ? std::clamp(fadeValue, 0.1f, 10.0f) : 3.0f;
        id thick = value(*this, "pftracers", "thickness");
        bool thickNumber = [thick isKindOfClass:[NSNumber class]] && CFGetTypeID((__bridge CFTypeRef)thick) != CFBooleanGetTypeID();
        float thickValue = thickNumber ? [thick floatValue] : 2.0f;
        pftracers.thickness = std::isfinite(thickValue) ? std::clamp(thickValue, 0.5f, 10.0f) : 2.0f;
        id seg = value(*this, "pftracers", "segments");
        bool segNumber = [seg isKindOfClass:[NSNumber class]] && CFGetTypeID((__bridge CFTypeRef)seg) != CFBooleanGetTypeID();
        int segValue = segNumber ? [seg intValue] : 5;
        pftracers.segments = std::clamp(segValue, 1, 100);
    }
    pftracers.primaryColor = text("pftracers", "primary_color");
    if (!hexColor(pftracers.primaryColor))
        pftracers.primaryColor = "#ff0040";
    pftracers.secondaryColor = text("pftracers", "secondary_color");
    if (!hexColor(pftracers.secondaryColor))
        pftracers.secondaryColor = "#70001a";

    btools.enabled = boolean("btools", "enabled");
    btools.tool = text("btools", "tool");
    if (btools.tool != "Hammer" && btools.tool != "Grab" && btools.tool != "Clone")
        btools.tool = "Hammer";

    {
        auto fbool = [&](const char* key) { return boolean("fisch", key); };
        auto fint = [&](const char* key, int lo, int hi, int fallback) {
            id v = value(*this, "fisch", key);
            if (![v isKindOfClass:[NSNumber class]] || CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID())
                return fallback;
            double n = [v doubleValue];
            if (!std::isfinite(n))
                return fallback;
            return std::clamp(static_cast<int>(std::lround(n)), lo, hi);
        };
        auto ffloat = [&](const char* key, float lo, float hi, float fallback) {
            id v = value(*this, "fisch", key);
            if (![v isKindOfClass:[NSNumber class]] || CFGetTypeID((__bridge CFTypeRef)v) == CFBooleanGetTypeID())
                return fallback;
            float n = [v floatValue];
            return std::isfinite(n) ? std::clamp(n, lo, hi) : fallback;
        };
        auto fstr = [&](const char* key, std::initializer_list<const char*> allowed, const char* fallback) {
            auto v = text("fisch", key);
            for (auto item : allowed)
                if (v == item)
                    return v;
            return std::string(fallback);
        };

        fisch.enabled = fbool("enabled");
        fisch.toggleKey = binding("fisch", "toggle_key");
        fisch.autoEquip = fbool("auto_equip");
        fisch.autoCast = fbool("auto_cast");
        fisch.autoShake = fbool("auto_shake");
        fisch.shakeMethod = fstr("shake_method", {"Enter spam", "Click", "Both", "Value your client sends"}, "Enter spam");
        fisch.shakeDelay = ffloat("shake_delay", 0.02f, 1.0f, 0.08f);
        fisch.autoReel = fbool("auto_reel");
        fisch.reelOnlyAuto = fbool("reel_only_auto");
        fisch.reelMode = fstr("reel_mode", {"Space (default)", "Click box"}, "Space (default)");
        fisch.reelCps = fint("reel_cps", 1, 60, 20);
        fisch.tolerance = fint("tolerance", 0, 100, 40);
        fisch.perfectPct = fint("perfect_pct", 0, 100, 80);
        fisch.rodSlot = fstr("rod_slot", {"1", "2", "3", "4", "5", "6", "7", "8", "9"}, "1");
        fisch.breaks = fbool("breaks");
        fisch.breakEveryH = fint("break_every_h", 0, 24, 2);
        fisch.breakEveryM = fint("break_every_m", 0, 59, 0);
        fisch.breakEveryVar = fint("break_every_var", 0, 60, 15);
        fisch.breakDurH = fint("break_dur_h", 0, 12, 0);
        fisch.breakDurM = fint("break_dur_m", 0, 59, 10);
        fisch.breakDurVar = fint("break_dur_var", 0, 30, 3);
        fisch.castPct = fint("cast_pct", 1, 200, 100);
        fisch.castVar = fint("cast_var", 0, 50, 0);
        fisch.guiInsetY = fint("gui_inset_y", 0, 100, 0);
        fisch.castWait = ffloat("cast_wait", 0.0f, 10.0f, 0.5f);
        fisch.castWaitVar = ffloat("cast_wait_var", 0.0f, 5.0f, 0.15f);
        fisch.adjust = fbool("adjust");
        fisch.adjustEvery = fint("adjust_every", 20, 300, 50);
        fisch.adjustSpread = fint("adjust_spread", 0, 90, 25);
        fisch.clickX = fint("click_x", 0, 5120, 700);
        fisch.clickY = fint("click_y", 0, 2880, 880);
        fisch.clickW = fint("click_w", 20, 5120, 1100);
        fisch.clickH = fint("click_h", 20, 2880, 90);
        fisch.pinionNoteMode = fbool("pinion_note_mode");
        fisch.pinionStyle = fstr("pinion_style", {"Perfect catch", "Notes"}, "Perfect catch");
        fisch.pinionRisk = fint("pinion_risk", 0, 100, 20);
        fisch.pinionWindow = fint("pinion_window", 60, 600, 450);
        fisch.tranqRhythm = fbool("tranq_rhythm");
        fisch.tranqLane1 = binding("fisch", "tranq_lane1");
        fisch.tranqLane2 = binding("fisch", "tranq_lane2");
        fisch.tranqLane3 = binding("fisch", "tranq_lane3");
        fisch.tranqLane4 = binding("fisch", "tranq_lane4");
        fisch.stellarAutoClick = fbool("stellar_auto_click");
        fisch.stellarReady = fint("stellar_ready", 1, 100, 70);
        fisch.stellarWait = fint("stellar_wait", 0, 400, 100);
        fisch.stellarHold = fint("stellar_hold", 10, 200, 50);
        fisch.stellarGap = fint("stellar_gap", 0, 300, 50);
        fisch.stellarInset = fbool("stellar_inset");
        fisch.stellarOffX = fint("stellar_off_x", -200, 200, 0);
        fisch.stellarOffY = fint("stellar_off_y", -200, 200, 0);
        fisch.appraise = fbool("appraise");
        fisch.appraiseSwap = fbool("appraise_swap");
        fisch.appraiseUntil = fstr("appraise_until", {"Mutation", "Weight"}, "Mutation");
        fisch.appraiseMutation = text("fisch", "appraise_mutation");
        if (fisch.appraiseMutation.empty())
            fisch.appraiseMutation = "Any Mutation";
        fisch.appraiseWeight = text("fisch", "appraise_weight");
        fisch.bigBar = fbool("big_bar");
        fisch.bigBarPct = fint("big_bar_pct", 0, 100, 100);
        fisch.farmGlowworm = fbool("farm_glowworm");
        fisch.farmPauseKey = binding("fisch", "farm_pause_key");
        fisch.farmStopKey = binding("fisch", "farm_stop_key");
        fisch.stabHelper = fbool("stab_helper");
        fisch.harpoonHelper = fbool("harpoon_helper");
        fisch.megalodonEsp = fbool("megalodon_esp");
        fisch.isonadeEsp = fbool("isonade_esp");
        fisch.tpIsland = text("fisch", "tp_island");
        fisch.tpPoint = text("fisch", "tp_point");
        fisch.tpSpot = text("fisch", "tp_spot");
        fisch.tpNpc = text("fisch", "tp_npc");
        fisch.tpGps = text("fisch", "tp_gps");
        fisch.customName = text("fisch", "custom_name");
    }

    chams.enabled = esp.enabled && esp.style == "Engine_Chams";
    chams.style = text("chams", "style");
    auto color = text("chams", "color");
    const std::string colors[] = {"Red", "Green", "Yellow", "Blue", "Pink", "Cyan", "Normal"};
    chams.colorIndex = 1;
    for (int i = 0; i < 7; i++)
        if (color == colors[i]) chams.colorIndex = i;
}

static bool boolean(id value) {
    return [value isKindOfClass:[NSNumber class]] && CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID();
}

static void migrateWhitelist(NSMutableDictionary* root) {
    if (![root[@"whitelist"] isKindOfClass:[NSDictionary class]])
        return;

    NSMutableDictionary* whitelist = [root[@"whitelist"] mutableCopy];
    id legacy = whitelist[@"universal"];
    BOOL enabled = boolean(legacy) && [legacy boolValue];
    for (NSString* key in @[@"aimbot_universal", @"esp_universal", @"hitboxexpander_universal", @"radar_universal"])
        if (!whitelist[key]) whitelist[key] = @(enabled);
    [whitelist removeObjectForKey:@"universal"];
    root[@"whitelist"] = whitelist;
}

static void migrateDesync(NSMutableDictionary* root) {
    if (![root[@"desync"] isKindOfClass:[NSDictionary class]])
        return;

    NSMutableDictionary* desync = [root[@"desync"] mutableCopy];
    if (!desync[@"show_position"])
        desync[@"show_position"] = @NO;
    root[@"desync"] = desync;
}

static void migrateColor(NSMutableDictionary* chams) {
    id old = chams[@"color_index"];
    NSArray* colors = @[@"Red", @"Green", @"Yellow", @"Blue", @"Pink", @"Cyan", @"Normal"];
    if (!chams[@"color"] && [old isKindOfClass:[NSNumber class]] && !boolean(old)) {
        NSInteger index = [old integerValue];
        if (index >= 0 && index < (NSInteger)colors.count) chams[@"color"] = colors[index];
    }
    [chams removeObjectForKey:@"color_index"];
}

static BOOL migrateAimbot(NSMutableDictionary* aimbot) {
    BOOL changed = NO;
    id legacy = aimbot[@"sensitivity"];
    if (legacy) {
        double sensitivity = [legacy isKindOfClass:[NSNumber class]] && !boolean(legacy) ? [legacy doubleValue] : 1.0;
        double mapped = std::isfinite(sensitivity) && sensitivity > 0.0 ? std::pow(sensitivity, -0.25) : 1.0;
        mapped = std::round(aimSmoothness(mapped) * 100.0) / 100.0;
        if (!aimbot[@"smoothness"])
            aimbot[@"smoothness"] = @(mapped);
        [aimbot removeObjectForKey:@"sensitivity"];
        changed = YES;
    }
    id current = aimbot[@"smoothness"];
    BOOL valid = [current isKindOfClass:[NSNumber class]] && !boolean(current) && std::isfinite([current doubleValue]);
    if (!valid) {
        aimbot[@"smoothness"] = @1.0;
        changed = YES;
    } else {
        double n = [current doubleValue];
        double clamped = aimSmoothness(n);
        if (clamped != n) {
            aimbot[@"smoothness"] = @(clamped);
            changed = YES;
        }
    }
    if (aimbot[@"silent_fov"]) {
        [aimbot removeObjectForKey:@"silent_fov"];
        changed = YES;
    }
    return changed;
}

std::vector<std::pair<std::string, std::vector<int>>> Data::toggles() const {
    @autoreleasepool {
        std::vector<std::pair<std::string, std::vector<int>>> out;

        for (NSString* name in object(*this)) {
            id code = object(*this)[name][@"toggle"];
            std::vector<int> codes;
            if (code && parse(code, codes, false) && !codes.empty())
                out.emplace_back(name.UTF8String, std::move(codes));
        }

        return out;
    }
}

Data parse(const std::string& text) {
    @autoreleasepool {
        NSData* bytes = [NSData dataWithBytes:text.data() length:text.size()];
        id root = [NSJSONSerialization JSONObjectWithData:bytes options:NSJSONReadingJSON5Allowed error:nil];
        if (![root isKindOfClass:[NSDictionary class]])
            return {};
        NSMutableDictionary* whitelistRoot = [root mutableCopy];
        migrateWhitelist(whitelistRoot);
        migrateDesync(whitelistRoot);
        root = whitelistRoot;
        if ([root[@"chams"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* updated = [root mutableCopy];
            NSMutableDictionary* chams = [root[@"chams"] mutableCopy];
            migrateColor(chams);
            [chams removeObjectsForKeys:@[@"solid_fill", @"solid_opacity", @"solid_color", @"friendcheck", @"humanoids", @"allow_localplayer", @"allow_localplayer_team"]];
            [chams removeObjectForKey:@"mode"];
            BOOL oldOn = [chams[@"enabled"] boolValue];
            [chams removeObjectForKey:@"enabled"];
            updated[@"chams"] = chams;
            root = updated;
            if (![root[@"esp"] isKindOfClass:[NSDictionary class]]) oldOn = NO;
            if (oldOn) {
                NSMutableDictionary* esp = [root[@"esp"] mutableCopy];
                if (!esp[@"style"]) esp[@"style"] = @"Engine_Chams";
                NSMutableDictionary* next = [root mutableCopy];
                next[@"esp"] = esp;
                root = next;
            }
        }
        if ([root[@"esp"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* cleanRoot = [root mutableCopy];
            NSMutableDictionary* esp = [root[@"esp"] mutableCopy];
            if (!esp[@"box"]) esp[@"box"] = @YES;
            if (!esp[@"skeleton"]) esp[@"skeleton"] = @NO;
            if (!esp[@"tracers"]) esp[@"tracers"] = @NO;
            if (!esp[@"tracer_origin"]) esp[@"tracer_origin"] = @"Torso";
            id oldMode = esp[@"mode"];
            if (!esp[@"style"]) esp[@"style"] = [oldMode isEqualToString:@"Engine_Chams"] ? @"Engine_Chams" : @"2D_Box";
            if ([esp[@"style"] isKindOfClass:[NSString class]] && [esp[@"style"] isEqualToString:@"Camera"]) esp[@"style"] = @"2D_Camera";
            [esp removeObjectForKey:@"mode"];
            cleanRoot[@"esp"] = esp;
            root = cleanRoot;
        }
        if ([root[@"aimbot"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* aimbot = [root[@"aimbot"] mutableCopy];
            if (migrateAimbot(aimbot)) {
                NSMutableDictionary* updated = [root mutableCopy];
                updated[@"aimbot"] = aimbot;
                root = updated;
            }
        }
        id style = root[@"chams"][@"style"];
        if ([style isKindOfClass:[NSNumber class]] && !boolean(style)) {
            NSMutableDictionary* updated = [root mutableCopy];
            NSMutableDictionary* chams = [root[@"chams"] mutableCopy];
            chams[@"style"] = [style intValue] == 1 ? @"Wireframe" : @"Ghost";
            updated[@"chams"] = chams;
            root = updated;
        }
        if ([root[@"radar"] isKindOfClass:[NSDictionary class]] && !root[@"radar"][@"shape"]) {
            NSMutableDictionary* updated = [root mutableCopy];
            NSMutableDictionary* radar = [root[@"radar"] mutableCopy];
            radar[@"shape"] = @"Square";
            updated[@"radar"] = radar;
            root = updated;
        }
        if ([root[@"radar"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* updated = [root mutableCopy];
            NSMutableDictionary* radar = [root[@"radar"] mutableCopy];
            if (!radar[@"shape"]) radar[@"shape"] = @"Square";
            if (!radar[@"player_glow"]) radar[@"player_glow"] = @YES;
            if (!radar[@"allow_localplayer_team"]) radar[@"allow_localplayer_team"] = @NO;
            if (!radar[@"set_roof_opacity"]) radar[@"set_roof_opacity"] = @YES;
            if (!radar[@"roof_opacity"]) radar[@"roof_opacity"] = @20;
            if (!radar[@"humanoids"]) radar[@"humanoids"] = @NO;
            if (!radar[@"target_display"]) radar[@"target_display"] = @"3D_Parts";
            else if ([radar[@"target_display"] isEqualToString:@"2D Dot"]) radar[@"target_display"] = @"2D_Dot";
            else if ([radar[@"target_display"] isEqualToString:@"3D Parts"]) radar[@"target_display"] = @"3D_Parts";
            [radar removeObjectForKey:@"outlines"];
            [radar removeObjectForKey:@"fill_transparency"];
            [radar removeObjectForKey:@"color"];
            updated[@"radar"] = radar;
            root = updated;
        }
        if ([root[@"whitelist"] isKindOfClass:[NSDictionary class]] && root[@"whitelist"][@"radar"]) {
            NSMutableDictionary* updated = [root mutableCopy];
            NSMutableDictionary* whitelist = [root[@"whitelist"] mutableCopy];
            [whitelist removeObjectForKey:@"radar"];
            updated[@"whitelist"] = whitelist;
            root = updated;
        }
        for (id group in root) {
            id section = root[group];
            if (![section isKindOfClass:[NSDictionary class]])
                return {};
            for (id key in section) {
                id item = section[key];
                if ([item isKindOfClass:[NSArray class]]) {
                    for (id entry in item)
                        if (![entry isKindOfClass:[NSString class]])
                            return {};
                    continue;
                }
                if (![item isKindOfClass:[NSString class]] && ![item isKindOfClass:[NSNumber class]])
                    return {};
                if ([item isKindOfClass:[NSNumber class]] && !std::isfinite([item doubleValue]))
                    return {};
            }
        }
        return keep(root);
    }
}

bool readSettings(const Data& data, const std::string& group, std::string& json) {
    @autoreleasepool {
        id section = object(data)[[NSString stringWithUTF8String:group.c_str()]];
        if (!section) return false;
        NSData* bytes = [NSJSONSerialization dataWithJSONObject:section options:0 error:nil];
        if (!bytes) return false;
        json.assign(static_cast<const char*>(bytes.bytes), bytes.length);
        return true;
    }
}

bool readSettings(const Data& data, std::string& json) {
    @autoreleasepool {
        NSData* bytes = [NSJSONSerialization dataWithJSONObject:object(data)
            options:NSJSONWritingPrettyPrinted | NSJSONWritingSortedKeys error:nil];
        if (!bytes)
            return false;
        json.assign(static_cast<const char*>(bytes.bytes), bytes.length);
        return true;
    }
}

bool updateSettings(Data& data, const std::string& group, const std::string& json) {
    @autoreleasepool {
        NSString* name = [NSString stringWithUTF8String:group.c_str()];
        NSDictionary* old = object(data)[name];
        if (!old)
            return false;

        NSData* bytes = [NSData dataWithBytes:json.data() length:json.size()];
        id patch = [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil];
        if (![patch isKindOfClass:[NSDictionary class]])
            return false;

        NSMutableDictionary* section = [old mutableCopy];
        for (NSString* key in patch) {
            id before = old[key], after = patch[key];
            if (!before)
                return false;
            bool valid = false;
            if (group == "chams" && [key isEqualToString:@"style"] && [before isKindOfClass:[NSString class]] && [after isKindOfClass:[NSNumber class]] && !boolean(after)) {
                double n = [after doubleValue];
                valid = n == 0 || n == 1;
                if (valid) after = n == 1 ? @"Wireframe" : @"Ghost";
            } else if (bindable(group, [key UTF8String])) {
                std::vector<int> codes;
                valid = !boolean(after) && parse(after, codes, [key isEqualToString:@"trigger"]);
            } else if (group == "aimbot" && [key isEqualToString:@"smoothness"]) {
                valid = [after isKindOfClass:[NSNumber class]] && !boolean(after);
                double n = valid ? [after doubleValue] : 0;
                valid = valid && std::isfinite(n) && aimSmoothness(n) == n;
                after = @(n);
            } else if (boolean(before)) {
                valid = boolean(after);
            } else if ([before isKindOfClass:[NSNumber class]]) {
                // These tracer fields stay floats even when a saved whole number
                // (like 3) was loaded as an integer NSNumber.
                bool tracerFloat = group == "pftracers" && ([key isEqualToString:@"fade_time"] || [key isEqualToString:@"thickness"]);
                valid = [after isKindOfClass:[NSNumber class]] && !boolean(after);
                double n = valid ? [after doubleValue] : 0;
                valid = valid && std::isfinite(n);
                if (tracerFloat || CFNumberIsFloatType((__bridge CFNumberRef)before)) {
                    valid = valid && std::abs(n) <= std::numeric_limits<float>::max();
                    if (group == "radar" && [key isEqualToString:@"roof_opacity"])
                        valid = valid && n >= 0 && n <= 100;
                    if (group == "hitsounds" && [key isEqualToString:@"volume"])
                        valid = valid && n >= 0 && n <= 100;
                    if (group == "pfmods" && [key isEqualToString:@"aimwalkspeed_mult"])
                        valid = valid && n >= 1.0 && n <= 4.0;
                    if (group == "pftracers" && [key isEqualToString:@"fade_time"])
                        valid = valid && n >= 0.1 && n <= 10.0;
                    if (group == "pftracers" && [key isEqualToString:@"thickness"])
                        valid = valid && n >= 0.5 && n <= 10.0;
                    after = @(n);
                } else {
                    valid = valid && n == std::trunc(n) &&
                        n >= std::numeric_limits<int>::min() &&
                        n <= std::numeric_limits<int>::max();
                    if (group == "hitsounds" && [key isEqualToString:@"volume"])
                        valid = valid && n >= 0 && n <= 100;
                    if (group == "pftracers" && [key isEqualToString:@"segments"])
                        valid = valid && n >= 1 && n <= 100;
                    if (valid) after = @(static_cast<int>(n));
                }
            } else if ([before isKindOfClass:[NSString class]]) {
                valid = [after isKindOfClass:[NSString class]];
                if (valid && group == "aimbot" && [key isEqualToString:@"mode"])
                    valid = [after isEqualToString:@"Camera"] ||
                        [after isEqualToString:@"Mouse"] ||
                        [after isEqualToString:@"Silent"] ||
                        [after isEqualToString:@"SilentGrab"] ||
                        [after isEqualToString:@"PhantomSilent"];
                if (valid && group == "aimbot" && [key isEqualToString:@"closest_to"])
                    valid = [after isEqualToString:@"Player"] || [after isEqualToString:@"Mouse"] ||
                        [after isEqualToString:@"Hybrid"];
                if (valid && group == "aimbot" && [key isEqualToString:@"activation"])
                    valid = [after isEqualToString:@"Hold"] || [after isEqualToString:@"Toggle"] ||
                        [after isEqualToString:@"Always"];
                if (valid && group == "esp" && [key isEqualToString:@"style"])
                    valid = [after isEqualToString:@"2D_Box"] || [after isEqualToString:@"3D_Box"] || [after isEqualToString:@"2D_Camera"] || [after isEqualToString:@"Engine_Chams"];
                if (valid && group == "esp" && [key isEqualToString:@"tracer_origin"])
                    valid = [@[@"Torso", @"Camera", @"Mouse"] containsObject:after];
                if (valid && group == "radar" && [key isEqualToString:@"shape"])
                    valid = [after isEqualToString:@"Square"] || [after isEqualToString:@"Circle"];
                if (valid && group == "radar" && [key isEqualToString:@"target_display"])
                    valid = [after isEqualToString:@"2D_Dot"] || [after isEqualToString:@"3D_Parts"];
                if (valid && group == "chams" && [key isEqualToString:@"style"])
                    valid = [after isEqualToString:@"Wireframe"] || [after isEqualToString:@"Ghost"];
                if (valid && group == "chams" && [key isEqualToString:@"color"])
                    valid = [@[@"Red", @"Green", @"Yellow", @"Blue", @"Pink", @"Cyan", @"Normal"] containsObject:after];
                if (valid && group == "btools" && [key isEqualToString:@"tool"])
                    valid = [after isEqualToString:@"Hammer"] || [after isEqualToString:@"Grab"] || [after isEqualToString:@"Clone"];
                if (valid && group == "hitsounds" && [key isEqualToString:@"mode"])
                    valid = [after isEqualToString:@"Damage"] || [after isEqualToString:@"Shoot"];
                if (valid && group == "pfmods" && [key isEqualToString:@"crosshair"])
                    valid = [@[@"Off", @"Small", @"No Crosshair"] containsObject:after];
                if (valid && group == "pftracers" && [key isEqualToString:@"style"])
                    valid = [@[@"Solid", @"Neon", @"Pulse", @"Rainbow", @"Flicker", @"Rope"] containsObject:after];
                if (valid && group == "pftracers" && ([key isEqualToString:@"primary_color"] || [key isEqualToString:@"secondary_color"])) {
                    const char* hex = [after UTF8String];
                    valid = hex && hexColor(hex);
                }
                if (valid && group == "fisch" && [key isEqualToString:@"shake_method"])
                    valid = [@[@"Enter spam", @"Click", @"Both", @"Value your client sends"] containsObject:after];
                if (valid && group == "fisch" && [key isEqualToString:@"reel_mode"])
                    valid = [@[@"Space (default)", @"Click box"] containsObject:after];
                if (valid && group == "fisch" && [key isEqualToString:@"pinion_style"])
                    valid = [@[@"Perfect catch", @"Notes"] containsObject:after];
                if (valid && group == "fisch" && [key isEqualToString:@"appraise_until"])
                    valid = [@[@"Mutation", @"Weight"] containsObject:after];
                if (valid && group == "fisch" && [key isEqualToString:@"rod_slot"])
                    valid = [@[@"1", @"2", @"3", @"4", @"5", @"6", @"7", @"8", @"9"] containsObject:after];
                if (valid && group == "fisch" && ([key isEqualToString:@"appraise_mutation"] || [key isEqualToString:@"tp_island"] || [key isEqualToString:@"tp_point"] || [key isEqualToString:@"tp_spot"] || [key isEqualToString:@"tp_npc"] || [key isEqualToString:@"appraise_weight"] || [key isEqualToString:@"tp_gps"] || [key isEqualToString:@"custom_name"]))
                    valid = [after length] <= 96;
                if (valid && group == "hitsounds" && [key isEqualToString:@"sound"])
                    valid = soundName([after UTF8String]);
                Range bounds;
                if (valid && rangeValue([before UTF8String], bounds))
                    valid = rangeValue([after UTF8String], bounds);
            } else if ([before isKindOfClass:[NSArray class]]) {
                valid = [after isKindOfClass:[NSArray class]];
                if (valid) {
                    for (id item in after) {
                        if (![item isKindOfClass:[NSString class]]) {
                            valid = false;
                            break;
                        }
                    }
                }
            }
            if (!valid)
                return false;

            section[key] = after;
        }
        NSMutableDictionary* root = [object(data) mutableCopy];
        root[name] = [section copy];
        data = keep([root copy]);
        return true;
    }
}

State::State(const Data& defaults) : initial(defaults), values(defaults) {}

Data State::current() const {
    std::lock_guard hold(lock);
    return values;
}

Data State::defaults() const {
    return initial;
}

bool State::update(const std::string& group, const std::string& json) {
    std::lock_guard hold(lock);
    if (!updateSettings(values, group, json))
        return false;
    if (group != "whitelist")
        return true;

    NSData* bytes = [NSData dataWithBytes:json.data() length:json.size()];
    NSDictionary* patch = [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil];
    NSMutableDictionary* shared = [NSMutableDictionary dictionary];
    for (NSString* name in @[@"aimbot", @"esp", @"hitboxexpander"]) {
        NSString* toggle = [name stringByAppendingString:@"_universal"];
        if (patch[name] && [object(values)[@"whitelist"][toggle] boolValue])
            shared[@"players"] = patch[name];
    }
    if (shared.count) {
        NSData* update = [NSJSONSerialization dataWithJSONObject:shared options:0 error:nil];
        std::string body(static_cast<const char*>(update.bytes), update.length);
        return updateSettings(values, group, body);
    }
    return true;
}

bool State::load(const std::string& json) {
    @autoreleasepool {
        NSData* bytes = [NSData dataWithBytes:json.data() length:json.size()];
        id root = [NSJSONSerialization JSONObjectWithData:bytes options:NSJSONReadingJSON5Allowed error:nil];
        if (![root isKindOfClass:[NSDictionary class]])
            return false;

        std::lock_guard hold(lock);
        Data next = values;

        NSMutableDictionary* normalized = [root mutableCopy];
        migrateWhitelist(normalized);
        migrateDesync(normalized);
        NSMutableDictionary* chams = [root[@"chams"] isKindOfClass:[NSDictionary class]] ? [root[@"chams"] mutableCopy] : nil;
        BOOL oldChamsOn = [chams[@"enabled"] boolValue];
        if (chams) {
            migrateColor(chams);
            [chams removeObjectsForKeys:@[@"enabled", @"mode", @"solid_fill", @"solid_opacity", @"solid_color"]];
            normalized[@"chams"] = chams;
        }
        if ([root[@"esp"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* esp = [root[@"esp"] mutableCopy];
            if (!esp[@"box"]) esp[@"box"] = @YES;
            id oldMode = esp[@"mode"];
            if (!esp[@"style"]) esp[@"style"] = oldChamsOn || [oldMode isEqualToString:@"Engine_Chams"] ? @"Engine_Chams" : @"2D_Box";
            if ([esp[@"style"] isKindOfClass:[NSString class]] && [esp[@"style"] isEqualToString:@"Camera"]) esp[@"style"] = @"2D_Camera";
            [esp removeObjectForKey:@"mode"];
            normalized[@"esp"] = esp;
        }
        if ([root[@"aimbot"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* aimbot = [root[@"aimbot"] mutableCopy];
            if (migrateAimbot(aimbot))
                normalized[@"aimbot"] = aimbot;
        }
        if ([root[@"whitelist"] isKindOfClass:[NSDictionary class]]) {
            NSMutableDictionary* whitelist = [root[@"whitelist"] mutableCopy];
            [whitelist removeObjectForKey:@"radar"];
            normalized[@"whitelist"] = whitelist;
        }
        root = normalized;

        for (NSString* name in root) {
            id section = root[name];
            if (![name isKindOfClass:[NSString class]] || ![section isKindOfClass:[NSDictionary class]])
                return false;
            NSData* data = [NSJSONSerialization dataWithJSONObject:section options:0 error:nil];
            if (!data)
                return false;
            std::string text(static_cast<const char*>(data.bytes), data.length);
            if (!updateSettings(next, name.UTF8String, text))
                return false;
        }

        values = std::move(next);
        return true;
    }
}

bool State::toggle(const std::string& group) {
    std::lock_guard hold(lock);
    bool enabled = values.boolean(group.c_str(), "enabled");
    auto json = enabled ? R"({"enabled":false})" : R"({"enabled":true})";

    return updateSettings(values, group, json);
}

}
