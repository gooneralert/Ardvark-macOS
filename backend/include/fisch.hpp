#pragma once

#include "roblox.hpp"
#include "features.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Fisch macro (place 16732694052), recreated from FischMego.luau.
namespace fisch {

bool inPlace();
uintptr_t game();
uintptr_t player();
uintptr_t character();
uintptr_t playerGui();
uintptr_t rootPart();
bool rootPos(visual::Vec3& out);
uintptr_t findChild(uintptr_t parent, const std::string& name);
uintptr_t findChildOfClass(uintptr_t parent, const std::string& className);
uintptr_t findGui(const std::string& name);
std::string toolName();
bool toolExists();
bool typing();
bool focused();
// True when inst is under PlayerGui and every ScreenGui/GuiObject above it is
// enabled and visible. Hidden or disabled game GUIs must not count as live.
bool guiShown(uintptr_t inst);
void hold(int code, bool on);
bool heldByUs(int code);
void mouse(bool down, bool force = false);
bool mouseHeld();
void releaseAll();
std::string inputDiag();
std::pair<int, std::string> request(const std::string& method, const std::string& path);
std::pair<int, std::string> request(const std::string& method, const std::string& path, const std::string& body);

namespace prop {

// Runtime GUI property reads, resolved from the Roblox binary's property
// getters (the external has no fixed GUI offsets).
bool pos(uintptr_t inst, visual::Vec2& out);          // GuiBase2D.AbsolutePosition
bool size(uintptr_t inst, visual::Vec2& out);         // GuiBase2D.AbsoluteSize
bool visible(uintptr_t inst, bool& out);              // GuiObject.Visible (true when unknown)
bool enabled(uintptr_t inst, bool& out);              // ScreenGui.Enabled (true when unknown)
bool text(uintptr_t inst, std::string& out);          // TextLabel/TextButton/TextBox.Text
bool number(uintptr_t inst, double& out);             // NumberValue/IntValue.Value
bool stringValue(uintptr_t inst, std::string& out);   // StringValue.Value
bool boolean(uintptr_t inst, bool& out);              // BoolValue.Value
bool scale(uintptr_t inst, float& x, float& y);       // GuiObject.Size UDim2 scale
bool positionScale(uintptr_t inst, float& x, float& y); // GuiObject.Position UDim2 scale
bool soundSpeed(uintptr_t inst, float& out);          // Sound.PlaybackSpeed
bool guiState(uintptr_t inst, int& out);              // GuiObject.GuiState raw enum
void clear();

}

namespace reel {

int run(bool background = false);
void setHold(bool on, bool force = false);
bool holding();
bool active();
void reset();
// True while the reel minigame is shown and active (shared by auto reel and
// auto fish, includes the hidden/stale GUI checks).
bool guiOpen();
// Forced normal catch: while slipBarSize() > 0, extras shrinks the big
// fishbar to that width and parks it at slipBarPos(), away from the fish.
double slipBarSize();
double slipBarPos();
// One roll against the perfect catch chance: true means this catch must be a
// normal catch (perfectPct 0 = never perfect, 100 = always perfect).
bool rollNormalCatch(int perfectPct);
// True while the reel bar is shown, enabled, and the catch progress is below
// half. Motion is ignored, so an instant reel (still, then one update) counts.
bool barShown();
std::string diag();

}

namespace rodmodes {

int run(bool background = false);
bool rhythmActive();
bool zodiacOpen();
bool tranquilityRod();

}

namespace autofish {

int run(bool background = false);
void resetStats();
std::string diag();

}

namespace appraise {

int run(bool background = false);

}

namespace extras {

int run(bool background = false);
bool espOn();
std::vector<esp::Frame> frames(uintptr_t base);
void invalidate();

}

namespace teleport {

bool go(float x, float y, float z);
bool goTo(const std::string& category, const std::string& name);
void saveCurrent(const std::string& name);
bool goCustom(const std::string& name);
bool deleteCustom(const std::string& name);

}

}
