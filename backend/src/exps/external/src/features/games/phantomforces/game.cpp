#include "dm.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <atomic>
#include <cctype>
#include <mutex>
#include <thread>
#include <pthread.h>
#include <pthread/qos.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Phantom Forces (place 292439477)
// Characters are custom rigs under Workspace.Players/<team folder>/Model.
// They have no Humanoid: Head = Part with a BillboardGui child, Torso = Part
// with a SpotLight child, other Parts are limbs split into arms/legs by their
// offset from the torso. Part sizes are often ~0, so R6 sizes are used then.

namespace games::phantomforces {

namespace {

constexpr uint64_t place = 292439477;
constexpr auto activeTtl = std::chrono::milliseconds(500);

struct Snapshot {
    uptr game = 0;
    bool active = false;
    uptr wsPlayers = 0;
    uptr localModel = 0;
    uptr localPlayer = 0;
    uptr localTeam = 0;
    uptr localTorso = 0;
    std::vector<Entry> entries;
};

struct Sticky {
    uptr game = 0;
    uptr wsPlayers = 0;
    uptr team = 0;
    uptr t0 = 0;
    uptr t1 = 0;
    int side = -1;
    uptr pending = 0;
    int pendingCount = 0;
};

std::mutex gLock;        // protects gSnap (short copies only)
std::mutex gBuildLock;   // serializes snapshot builds; protects gSticky/gSkeletons
std::mutex gActiveLock;  // protects the active-game cache
uptr gActiveGame = 0;
std::chrono::steady_clock::time_point gActiveNext{};
bool gActiveResult = false;
Snapshot gSnap;
Sticky gSticky;

struct Skeleton {
    uptr head = 0;
    uptr torso = 0;
    uptr armL = 0;
    uptr armR = 0;
    uptr legL = 0;
    uptr legR = 0;
    uptr label = 0; // BillboardGui TextLabel on the head part (PF nametag)
};

std::unordered_map<uptr, Skeleton> gSkeletons;

bool finite3(float x, float y, float z) {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

bool finitePart(const basepart::Data& part) {
    if (!finite3(part.pos.x, part.pos.y, part.pos.z))
        return false;
    for (float value : part.rotation) {
        if (!std::isfinite(value))
            return false;
    }
    return true;
}

bool raw(uptr inst, basepart::Data& out) {
    if (!memory::valid(inst))
        return false;

    auto primitive = memory::read<uptr>(inst + Offsets::BasePart::Primitive);
    if (!memory::valid(primitive))
        return false;

    if (!memory::read(primitive + Offsets::Primitive::Position, &out.pos, sizeof(out.pos)) ||
        !memory::read(primitive + Offsets::Primitive::Rotation, out.rotation, sizeof(out.rotation)))
        return false;

    return finitePart(out);
}

// Picks the nametag TextLabel: NameTagGui/PlayerTag when present (PF
// hierarchy: head Part -> BillboardGui "NameTagGui" -> TextLabel "PlayerTag"),
// otherwise the first TextLabel of the first BillboardGui on a part.
uptr findNameLabel(const std::vector<std::vector<uptr>>& parts) {
    uptr firstLabel = 0;
    uptr nameTagLabel = 0;
    for (const auto& nodes : parts) {
        for (auto node : nodes) {
            if (instance::className(node) != "BillboardGui")
                continue;
            for (auto label : instance::children(node)) {
                if (instance::className(label) != "TextLabel")
                    continue;
                if (instance::name(node) == "NameTagGui" && instance::name(label) == "PlayerTag")
                    nameTagLabel = label;
                if (!firstLabel)
                    firstLabel = label;
            }
        }
    }
    return nameTagLabel ? nameTagLabel : firstLabel;
}

Skeleton readSkeleton(uptr model) {
    Skeleton sk{};
    std::vector<uptr> limbs;
    std::vector<std::vector<uptr>> guiParts;
    for (auto child : instance::children(model)) {
        if (instance::className(child) != "Part")
            continue;
        auto nodes = instance::children(child);
        bool head = false, torso = false;
        for (auto node : nodes) {
            auto cls = instance::className(node);
            if (cls == "BillboardGui")
                head = true;
            else if (cls == "SpotLight")
                torso = true;
        }
        if (head) {
            if (!sk.head)
                sk.head = child;
            guiParts.push_back(std::move(nodes));
        } else if (torso) {
            if (!sk.torso)
                sk.torso = child;
        } else {
            limbs.push_back(child);
        }
    }
    sk.label = findNameLabel(guiParts);
    if (sk.torso && !limbs.empty()) {
        basepart::Data trunk{};
        if (raw(sk.torso, trunk)) {
            float rx = trunk.rotation[0], ry = trunk.rotation[3], rz = trunk.rotation[6];
            float ux = trunk.rotation[1], uy = trunk.rotation[4], uz = trunk.rotation[7];
            std::vector<std::pair<float, uptr>> arms, legs;
            for (auto limb : limbs) {
                basepart::Data data{};
                if (!raw(limb, data))
                    continue;
                float ox = data.pos.x - trunk.pos.x;
                float oy = data.pos.y - trunk.pos.y;
                float oz = data.pos.z - trunk.pos.z;
                float localY = ox * ux + oy * uy + oz * uz;
                float localX = ox * rx + oy * ry + oz * rz;
                if (localY > -0.5f)
                    arms.emplace_back(localX, limb);
                else
                    legs.emplace_back(localX, limb);
            }
            auto byX = [](const auto& a, const auto& b) { return a.first < b.first; };
            std::sort(arms.begin(), arms.end(), byX);
            std::sort(legs.begin(), legs.end(), byX);
            if (arms.size() >= 2) {
                sk.armL = arms[0].second;
                sk.armR = arms[1].second;
            } else if (arms.size() == 1) {
                sk.armR = arms[0].second;
            }
            if (legs.size() >= 2) {
                sk.legL = legs[0].second;
                sk.legR = legs[1].second;
            } else if (legs.size() == 1) {
                sk.legR = legs[0].second;
            }
        }
    }
    return sk;
}

Skeleton skeletonFor(uptr model) {
    auto it = gSkeletons.find(model);
    if (it != gSkeletons.end()) {
        Skeleton& sk = it->second;
        uptr anchor = sk.head ? sk.head : sk.torso;
        bool valid = memory::valid(anchor) && instance::className(anchor) == "Part" &&
            instance::parent(anchor) == model;
        if (valid && (sk.label || !sk.head))
            return sk;
        // Cached parts are stale (the model address was reused) or the
        // nametag was not streamed yet: read the model again.
    }
    Skeleton sk = readSkeleton(model);
    if (sk.head || sk.torso)
        gSkeletons[model] = sk;
    else
        gSkeletons.erase(model);
    return sk;
}

// Phantom Forces team check.
//
// PF does not use Player.Team, and the team folders under Workspace.Players
// have random names. Checked live in PF on this Roblox build:
//  - Player.TeamColor holds the team BrickColor: 23 (Bright blue, Phantoms)
//    or 106 (Bright orange, Ghosts). Every player, including the local player,
//    has their own value. A different value is an enemy.
//  - Every model has a head BillboardGui "NameTagGui" with a TextLabel
//    "PlayerTag" that holds the player's username. The Text field is a pointer
//    to a string object (0x878 on this build). The offset is found live by
//    matching a known player name on two labels, so a Roblox update does not
//    break it.
//  - PlayerTag.TextColor3 shows enemy red, but that color can also change
//    with spectate or dead state. The team therefore comes from Player.TeamColor,
//    not from the label color.
//  - Player.Team and Player.ModelInstance read 0 in PF, so the local model
//    cannot be used to find the local folder.
//
// Each build counts, per team folder, how many models belong to players with
// the local TeamColor. The folder with the most matches is the local folder.
// Each entry also gets its own teammate flag from its own player's TeamColor,
// so one bad read cannot flip the whole team. A fallback answer must repeat
// before it replaces the last known folder.

constexpr int brickBlue = 23;
constexpr int brickOrange = 106;

int sideFromBrick(int brick) {
    if (brick == brickBlue)
        return 0;
    if (brick == brickOrange)
        return 1;
    return -1;
}

// Reads a player's team BrickColor. Only the two PF team colors are valid.
int teamBrick(uptr player) {
    if (!memory::valid(player))
        return 0;
    int32_t brick = 0;
    if (!memory::read(player + Offsets::Player::TeamColor, &brick, sizeof(brick)))
        return 0;
    return sideFromBrick(brick) != -1 ? brick : 0;
}

struct PlayerInfo {
    uptr address = 0;
    int brick = 0;
};

using PlayerMap = std::unordered_map<std::string, PlayerInfo>;

struct LabelCache {
    bool textChecked = false;
    uptr textOff = 0;
    int textTries = 0;
};

LabelCache gLabel;

bool printableName(const std::string& text) {
    if (text.size() < 3 || text.size() > 24)
        return false;
    for (unsigned char c : text) {
        if (c < 0x20 || c > 0x7e)
            return false;
    }
    return true;
}

// The nametag Text field is a pointer to a string object. Follow it.
std::string labelNameAt(uptr label, uptr off) {
    if (!memory::valid(label) || !off)
        return {};
    uptr value = memory::read<uptr>(label + off);
    if (!memory::valid(value))
        return {};
    std::string text = memory::readString(value, 24);
    if (!printableName(text))
        return {};
    return text;
}

uptr scanLabelTextOffset(uptr label, const PlayerMap& players) {
    for (uptr off = 0x100; off < 0x2000; off += 8) {
        std::string text = labelNameAt(label, off);
        if (!text.empty() && players.find(text) != players.end())
            return off;
    }
    return 0;
}

// Finds the Text pointer offset once. A hit must be confirmed on a second
// label (when there is one) before it is trusted.
void resolveLabelText(const std::vector<uptr>& labels, const PlayerMap& players) {
    if (gLabel.textChecked || labels.empty() || players.empty())
        return;
    // Scan only a few labels per try, so a failed discovery cannot make a
    // long memory-read burst on the snapshot thread.
    size_t limit = std::min<size_t>(labels.size(), 4);
    if (gLabel.textTries >= 3) {
        if (++gLabel.textTries % 60 != 0)
            return;
        limit = std::min<size_t>(labels.size(), 2);
    } else {
        ++gLabel.textTries;
    }
    for (size_t i = 0; i < limit; ++i) {
        uptr off = scanLabelTextOffset(labels[i], players);
        if (!off)
            continue;
        if (labels.size() > 1) {
            bool confirmed = false;
            for (size_t k = 0; k < labels.size() && !confirmed; ++k) {
                if (k == i)
                    continue;
                std::string text = labelNameAt(labels[k], off);
                confirmed = !text.empty() && players.find(text) != players.end();
            }
            if (!confirmed)
                continue;
        }
        gLabel.textOff = off;
        gLabel.textChecked = true;
        return;
    }
}

bool readLabelText(uptr label, const PlayerMap& players, std::string& out) {
    out.clear();
    if (!gLabel.textChecked)
        return false;
    std::string text = labelNameAt(label, gLabel.textOff);
    if (text.empty() || players.find(text) == players.end())
        return false;
    out = std::move(text);
    return true;
}

uptr childByName(uptr parent, const char* name) {
    if (!memory::valid(parent))
        return 0;
    for (auto child : instance::children(parent)) {
        if (instance::name(child) == name)
            return child;
    }
    return 0;
}

struct Leaderboard {
    std::vector<std::string> phantoms;
    std::vector<std::string> ghosts;
    int localSide = -1;
};

void collectBoardNames(uptr board, const PlayerMap& players, std::vector<std::string>& out) {
    auto container = childByName(board, "Container");
    if (!memory::valid(container))
        return;
    for (auto row : instance::children(container)) {
        if (instance::name(row) != "DisplayPlayerScore")
            continue;
        auto label = childByName(row, "TextPlayer");
        std::string name;
        if (!readLabelText(label, players, name) || name == "Player")
            continue;
        out.push_back(std::move(name));
    }
}

Leaderboard readLeaderboard(uptr localPlayer, const std::string& localName, const PlayerMap& players) {
    Leaderboard snap;
    if (!memory::valid(localPlayer))
        return snap;
    uptr gui = 0;
    for (auto child : instance::children(localPlayer)) {
        if (instance::className(child) == "PlayerGui") {
            gui = child;
            break;
        }
    }
    auto lb = childByName(gui, "LeaderboardScreenGui");
    auto score = childByName(lb, "DisplayScoreFrame");
    auto container = childByName(score, "Container");
    if (!memory::valid(container))
        return snap;
    collectBoardNames(childByName(container, "DisplayPhantomBoard"), players, snap.phantoms);
    collectBoardNames(childByName(container, "DisplayGhostBoard"), players, snap.ghosts);
    if (!localName.empty()) {
        if (std::find(snap.phantoms.begin(), snap.phantoms.end(), localName) != snap.phantoms.end())
            snap.localSide = 0;
        else if (std::find(snap.ghosts.begin(), snap.ghosts.end(), localName) != snap.ghosts.end())
            snap.localSide = 1;
    }
    return snap;
}

uptr resolveFolderByBoardNames(const std::vector<uptr>& folders, const Leaderboard& lb, const PlayerMap& players) {
    if (lb.localSide == -1)
        return 0;
    const auto& mine = lb.localSide == 0 ? lb.phantoms : lb.ghosts;
    const auto& theirs = lb.localSide == 0 ? lb.ghosts : lb.phantoms;
    auto listed = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    uptr bestFolder = 0;
    int bestScore = 0;
    int ties = 0;
    for (auto folder : folders) {
        int score = 0;
        for (auto model : instance::children(folder)) {
            if (instance::className(model) != "Model")
                continue;
            auto sk = skeletonFor(model);
            if (!sk.label)
                continue;
            std::string name;
            if (!readLabelText(sk.label, players, name))
                continue;
            if (listed(mine, name))
                ++score;
            else if (listed(theirs, name))
                --score;
        }
        if (score > bestScore) {
            bestScore = score;
            bestFolder = folder;
            ties = 0;
        } else if (score == bestScore && score > 0) {
            ++ties;
        }
    }
    if (bestScore <= 0 || ties > 0)
        return 0;
    return bestFolder;
}

// Team folder with a known side (0 = Phantoms blue, 1 = Ghosts orange). With
// two folders and one known opposite side, the other folder is the answer.
uptr folderForSide(const std::vector<uptr>& folders, const std::vector<int>& sides, int side) {
    if (side == -1)
        return 0;
    uptr match = 0;
    int matches = 0;
    for (size_t i = 0; i < folders.size() && i < sides.size(); ++i) {
        if (sides[i] == side) {
            match = folders[i];
            ++matches;
        }
    }
    if (matches == 1)
        return match;
    if (matches > 1)
        return 0;
    if (folders.size() == 2 && sides.size() == 2) {
        for (size_t i = 0; i < 2; ++i) {
            if (sides[i] != -1 && sides[i] != side)
                return folders[1 - i];
        }
    }
    return 0;
}

uptr findPlayersFolder() {
    auto workspace = services::WorkspaceService();
    if (!memory::valid(workspace))
        return 0;

    for (auto child : instance::children(workspace)) {
        if (instance::className(child) == "Folder" && instance::name(child) == "Players")
            return child;
    }
    return 0;
}

std::vector<uptr> teamFolders(uptr wsPlayers) {
    std::vector<uptr> out;
    if (!memory::valid(wsPlayers))
        return out;
    for (auto child : instance::children(wsPlayers)) {
        if (instance::className(child) == "Folder")
            out.push_back(child);
    }
    return out;
}

// Caller holds gBuildLock.
bool computeActive(api::Client* client) {
    if (!client)
        return false;

    auto game = client->game.load();
    if (!memory::valid(game))
        return false;

    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard hold(gActiveLock);
        if (game == gActiveGame && now < gActiveNext)
            return gActiveResult;
    }

    bool on = false;
    if (datamodel::placeId(game) == place) {
        auto folder = findPlayersFolder();
        if (memory::valid(folder))
            on = !teamFolders(folder).empty();
    }

    if (!on) {
        gSticky = {};
        gSkeletons.clear();
    }

    {
        std::lock_guard hold(gActiveLock);
        gActiveGame = game;
        gActiveNext = now + activeTtl;
        gActiveResult = on;
    }
    return on;
}

bool underPlayers(uptr model, uptr wsPlayers) {
    if (!memory::valid(model) || !memory::valid(wsPlayers))
        return false;
    auto parent = instance::parent(model);
    if (!memory::valid(parent) || instance::className(parent) != "Folder")
        return false;
    return instance::parent(parent) == wsPlayers;
}

bool cameraPos(visual::Vec3& out) {
    auto cam = localplayer::camera();
    return memory::valid(cam) &&
        memory::read(cam + Offsets::Camera::CFrame + 9 * sizeof(float), &out, sizeof(out)) &&
        finite3(out.x, out.y, out.z);
}

uptr nearestModel(const std::vector<uptr>& folders) {
    visual::Vec3 cam{};
    if (!cameraPos(cam))
        return 0;

    float best = 4.0f * 4.0f;
    uptr found = 0;
    for (auto folder : folders) {
        for (auto model : instance::children(folder)) {
            if (instance::className(model) != "Model")
                continue;
            Skeleton sk = skeletonFor(model);
            visual::Vec3 sum{};
            int count = 0;
            for (uptr partInst : {sk.head, sk.torso}) {
                if (!partInst)
                    continue;
                basepart::Data data{};
                if (!raw(partInst, data))
                    continue;
                if (std::fabs(data.pos.x) + std::fabs(data.pos.y) + std::fabs(data.pos.z) <= 0.01f)
                    continue;
                sum.x += data.pos.x;
                sum.y += data.pos.y;
                sum.z += data.pos.z;
                ++count;
            }
            if (!count)
                continue;
            float inv = 1.0f / count;
            float dx = sum.x * inv - cam.x;
            float dy = sum.y * inv - cam.y;
            float dz = sum.z * inv - cam.z;
            float dist = dx * dx + dy * dy + dz * dz;
            if (dist < best) {
                best = dist;
                found = model;
            }
        }
    }
    return found;
}

void buildLocked(Snapshot& out) {
    out.wsPlayers = findPlayersFolder();
    auto folders = teamFolders(out.wsPlayers);
    if (folders.empty())
        return;

    uptr t0 = folders[0];
    uptr t1 = folders.size() > 1 ? folders[1] : 0;
    if (gSticky.game != out.game || gSticky.wsPlayers != out.wsPlayers ||
        gSticky.t0 != t0 || gSticky.t1 != t1) {
        gSticky = {};
        gSkeletons.clear();
        gLabel = {};
        gSticky.game = out.game;
        gSticky.wsPlayers = out.wsPlayers;
        gSticky.t0 = t0;
        gSticky.t1 = t1;
    }

    // Player list: name -> address + team BrickColor, and model -> player.
    // Read fresh each build.
    PlayerMap players;
    std::unordered_map<uptr, uptr> modelPlayer;
    for (auto player : gov::players()) {
        auto name = instance::name(player);
        if (!name.empty() && players.find(name) == players.end())
            players.emplace(name, PlayerInfo{player, teamBrick(player)});
        auto model = gov::character(player);
        if (underPlayers(model, out.wsPlayers))
            modelPlayer[model] = player;
    }

    uptr playerService = services::PlayerService();
    uptr localPlayerAddr = memory::valid(playerService)
        ? memory::read<uptr>(playerService + Offsets::Player::LocalPlayer) : 0;
    if (!memory::valid(localPlayerAddr))
        localPlayerAddr = localplayer::get().player;
    out.localPlayer = localPlayerAddr;
    std::string localName = memory::valid(localPlayerAddr) ? instance::name(localPlayerAddr) : std::string{};
    int localBrick = teamBrick(localPlayerAddr);
    int localSide = sideFromBrick(localBrick);

    // Local model, used to hide self. The nearest-model fallback runs only
    // while nametag names are not known yet. When names work, self is matched
    // by name, so a nearby enemy is never dropped.
    uptr localModelAddr = gov::character(localPlayerAddr);
    uptr realLocal = underPlayers(localModelAddr, out.wsPlayers) ? localModelAddr : 0;
    out.localModel = realLocal ? realLocal : (gLabel.textChecked ? 0 : nearestModel(folders));

    auto inFolders = [&](uptr folder) {
        return folder && std::find(folders.begin(), folders.end(), folder) != folders.end();
    };

    // Find the nametag text offset (once) using the labels of all models.
    std::unordered_set<uptr> liveModels;
    {
        std::vector<uptr> labels;
        for (auto folder : folders) {
            for (auto model : instance::children(folder)) {
                if (instance::className(model) != "Model")
                    continue;
                liveModels.insert(model);
                Skeleton sk = skeletonFor(model);
                if (sk.label)
                    labels.push_back(sk.label);
            }
        }
        resolveLabelText(labels, players);
    }
    // Drop skeleton cache entries of models that left the folders.
    for (auto it = gSkeletons.begin(); it != gSkeletons.end();) {
        if (liveModels.find(it->first) == liveModels.end())
            it = gSkeletons.erase(it);
        else
            ++it;
    }

    struct Found {
        size_t folderIndex = 0;
        Entry entry;
        int brick = 0;
    };
    std::vector<Found> found;
    std::vector<int> blue(folders.size(), 0);
    std::vector<int> orange(folders.size(), 0);

    for (size_t fi = 0; fi < folders.size(); ++fi) {
        auto folder = folders[fi];
        for (auto model : instance::children(folder)) {
            if (instance::className(model) != "Model" || model == out.localModel)
                continue;

            Skeleton sk = skeletonFor(model);
            if (!sk.head && !sk.torso)
                continue;

            auto playerIt = modelPlayer.find(model);
            uptr playerAddr = playerIt != modelPlayer.end() ? playerIt->second : 0;
            std::string name = playerAddr ? instance::name(playerAddr) : std::string{};
            std::string labelText;
            if (readLabelText(sk.label, players, labelText))
                name = std::move(labelText);

            int brick = 0;
            if (!name.empty()) {
                auto info = players.find(name);
                if (info != players.end()) {
                    playerAddr = info->second.address;
                    brick = info->second.brick;
                }
            }
            if (name.empty())
                name = instance::name(model);
            if (name.empty())
                continue;
            if (!localName.empty() && name == localName) {
                if (!out.localModel)
                    out.localModel = model;
                continue;
            }

            Entry entry{};
            entry.model = model;
            entry.folder = folder;
            entry.head = sk.head;
            entry.torso = sk.torso;
            entry.armL = sk.armL;
            entry.armR = sk.armR;
            entry.legL = sk.legL;
            entry.legR = sk.legR;
            entry.player = playerAddr;
            entry.name = std::move(name);

            if (brick == brickBlue)
                ++blue[fi];
            else if (brick == brickOrange)
                ++orange[fi];
            found.push_back(Found{fi, std::move(entry), brick});
        }
    }

    // Folder side from the BrickColor of the players inside it.
    std::vector<int> sides(folders.size(), -1);
    for (size_t fi = 0; fi < folders.size(); ++fi) {
        if (blue[fi] > orange[fi])
            sides[fi] = 0;
        else if (orange[fi] > blue[fi])
            sides[fi] = 1;
    }

    // Local folder: the folder with the most models whose player has the
    // local player's TeamColor. A tie or no data stays unknown.
    uptr candidate = 0;
    if (localBrick != 0) {
        int best = 0;
        int ties = 0;
        for (size_t fi = 0; fi < folders.size(); ++fi) {
            int matches = localBrick == brickBlue ? blue[fi] : orange[fi];
            if (matches > best) {
                best = matches;
                candidate = folders[fi];
                ties = 0;
            } else if (matches == best && matches > 0) {
                ++ties;
            }
        }
        if (ties > 0)
            candidate = 0;
    }

    // Fallback when the local TeamColor is unreadable: leaderboard side
    // matched to nametags, then to folder BrickColor votes.
    int boardSide = -1;
    if (!candidate && localBrick == 0) {
        auto lb = readLeaderboard(localPlayerAddr, localName, players);
        boardSide = lb.localSide;
        if (boardSide != -1) {
            candidate = resolveFolderByBoardNames(folders, lb, players);
            if (!candidate)
                candidate = folderForSide(folders, sides, boardSide);
        }
    }

    // Decide the local folder. A weak answer must repeat for a few builds
    // before it replaces the last known folder (sticky); ticks with no answer
    // keep the count. Unknown stays unknown, not a guess.
    uptr localTeam = 0;
    bool stickyValid = inFolders(gSticky.team);
    if (candidate && candidate == gSticky.team) {
        localTeam = candidate;
        gSticky.pending = 0;
        gSticky.pendingCount = 0;
    } else if (candidate) {
        if (gSticky.pending == candidate) {
            ++gSticky.pendingCount;
        } else {
            gSticky.pending = candidate;
            gSticky.pendingCount = 1;
        }
        if (gSticky.pendingCount >= 3) {
            localTeam = candidate;
            gSticky.pending = 0;
            gSticky.pendingCount = 0;
        } else if (stickyValid) {
            localTeam = gSticky.team;
        }
    } else if (stickyValid) {
        localTeam = gSticky.team;
    }

    out.localTeam = localTeam;
    int localSideFinal = localSide != -1 ? localSide : (boardSide != -1 ? boardSide : gSticky.side);
    if (out.localTeam) {
        gSticky.team = out.localTeam;
        auto it = std::find(folders.begin(), folders.end(), out.localTeam);
        if (it != folders.end()) {
            auto i = static_cast<size_t>(it - folders.begin());
            if (sides[i] != -1)
                gSticky.side = sides[i];
            else if (localSideFinal != -1)
                gSticky.side = localSideFinal;
        }
    }
    // local torso part, used as tracer origin
    if (out.localModel) {
        for (auto child : instance::children(out.localModel)) {
            if (instance::className(child) != "Part")
                continue;
            for (auto node : instance::children(child)) {
                if (instance::className(node) == "SpotLight") {
                    out.localTorso = child;
                    break;
                }
            }
            if (out.localTorso)
                break;
        }
    }

    static constexpr float palette[3][3] = {
        {0.36f, 0.66f, 0.98f},
        {1.00f, 0.62f, 0.24f},
        {0.949f, 0.953f, 0.953f}
    };

    for (auto& m : found) {
        auto folder = folders[m.folderIndex];
        int side = sideFromBrick(m.brick);
        if (side == -1)
            side = sides[m.folderIndex];
        if (side == -1 && localSideFinal != -1) {
            if (folder == out.localTeam)
                side = localSideFinal;
            else if (folders.size() == 2)
                side = localSideFinal == 0 ? 1 : 0;
        }
        bool folderLocal = out.localTeam && folder == out.localTeam;
        m.entry.teammate = (localBrick != 0 && m.brick != 0) ? (m.brick == localBrick) : folderLocal;
        const float* color = palette[side >= 0 && side <= 1 ? side : 2];
        m.entry.color[0] = color[0];
        m.entry.color[1] = color[1];
        m.entry.color[2] = color[2];
        out.entries.push_back(std::move(m.entry));
    }
}

std::atomic<api::Client*> gWorkerClient{nullptr};

// Builds Phantom Forces snapshots on its own thread so the 240 Hz aim loop and
// the ESP never wait on memory reads.
void workerLoop(api::Client* client) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    api::bind(client);
    while (!api::stopping() && gWorkerClient.load() == client) {
        // Pick up a new Roblox process or a new game handle before reading.
        api::refresh();
        {
            std::lock_guard buildHold(gBuildLock);
            uptr game = client->game.load();
            Snapshot fresh;
            fresh.game = game;
            fresh.active = computeActive(client);
            if (fresh.active)
                buildLocked(fresh);
            if (!fresh.active) {
                gSticky = {};
                gSkeletons.clear();
                gLabel = {};
            }
            std::lock_guard hold(gLock);
            gSnap = std::move(fresh);
        }
        input::traceWorker();
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
}

Snapshot getSnapshot() {
    auto client = api::current();
    if (client) {
        api::Client* expected = nullptr;
        if (gWorkerClient.compare_exchange_strong(expected, client))
            std::thread(workerLoop, client).detach();
    }

    uptr game = 0;
    if (client)
        game = client->game.load();
    std::lock_guard hold(gLock);
    if (gSnap.game == game)
        return gSnap;

    Snapshot fresh;
    fresh.game = game;
    fresh.active = false;
    return fresh;
}

} // namespace

bool inPlace() {
    auto client = api::current();
    if (!client)
        return false;
    auto game = client->game.load();
    return memory::valid(game) && datamodel::placeId(game) == place;
}

bool active() {
    auto client = api::current();
    if (!client)
        return false;
    auto game = client->game.load();
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard hold(gActiveLock);
        if (game == gActiveGame && now < gActiveNext)
            return gActiveResult;
    }

    std::unique_lock buildHold(gBuildLock, std::try_to_lock);
    if (!buildHold.owns_lock()) {
        std::lock_guard hold(gActiveLock);
        return game == gActiveGame ? gActiveResult : false;
    }
    return computeActive(client);
}

bool silent() {
    return config::current().aimbot.mode == "PhantomSilent" && active();
}

bool part(uptr inst, basepart::Data& out, Body body) {
    if (!memory::valid(inst))
        return false;

    auto primitive = memory::read<uptr>(inst + Offsets::BasePart::Primitive);
    if (!memory::valid(primitive))
        return false;

    basepart::Data data{};
    if (!memory::read(primitive + Offsets::Primitive::Position, &data.pos, sizeof(data.pos)) ||
        !memory::read(primitive + Offsets::Primitive::Size, &data.size, sizeof(data.size)) ||
        !memory::read(primitive + Offsets::Primitive::Rotation, data.rotation, sizeof(data.rotation)))
        return false;

    if (!finitePart(data))
        return false;

    auto bad = [](float value) {
        return !std::isfinite(value) || value <= 0.0f || value > 1000.0f;
    };
    bool zero = data.size.x < 0.01f && data.size.y < 0.01f && data.size.z < 0.01f;
    if (zero || bad(data.size.x) || bad(data.size.y) || bad(data.size.z)) {
        if (body == Body::Head)
            data.size = {1.0f, 1.0f, 1.0f};
        else if (body == Body::Torso)
            data.size = {2.0f, 2.0f, 1.0f};
        else
            data.size = {1.0f, 2.0f, 1.0f};
    }

    out = data;
    return true;
}

std::vector<Entry> players() {
    auto snap = getSnapshot();
    return snap.active ? std::move(snap.entries) : std::vector<Entry>{};
}

bool localPosition(visual::Vec3& out) {
    // Use the camera position. It is stable and does not depend on guessing
    // which model near the camera belongs to the local player.
    return cameraPos(out);
}

bool localTracer(visual::Vec3& out) {
    auto snap = getSnapshot();
    basepart::Data data{};
    if (!snap.active || !snap.localTorso || !part(snap.localTorso, data, Body::Torso))
        return false;
    out = data.pos;
    return true;
}

// Shot tracers: one fading line from the muzzle to where each bullet lands.
// A shot is detected the same way as the Lua script: the HUD ammo label
// (PlayerGui.HudScreenGui.Main.DisplayStatus.TextMagCount) drops. The muzzle is
// the first non-arm part with a SpecialMesh under a Model child of the camera,
// with the local head as the fallback. The end point comes from the wall box
// raycast plus the Phantom Forces player parts, or 1000 studs when it hits
// nothing.
namespace tracers {

namespace {

constexpr float maxRange = 1000.0f;
constexpr size_t maxShots = 20;
constexpr auto maxFade = std::chrono::seconds(10);

// Live values for /pftracers/state, so a live run can show which step is
// missing if no tracer appears.
struct Status {
    std::atomic<bool> enabled{false};
    std::atomic<bool> attached{false};
    std::atomic<bool> round{false};
    std::atomic<bool> focused{false};
    std::atomic<bool> label{false};
    std::atomic<uint64_t> textOffset{0};
    std::atomic<int> ammo{-1};
    std::atomic<bool> weapon{false};
    std::atomic<uint64_t> shotsTotal{0};
    std::atomic<uint64_t> lastShotMs{0};
};

Status gStatus;

uint64_t traceNowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Placement {
    bool active = false;
    uptr player = 0;
    uptr model = 0;
};

Placement placement() {
    auto snap = getSnapshot();
    return {snap.active, snap.localPlayer, snap.localModel};
}

bool parseAmmo(const std::string& text, int& out) {
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return false;
    size_t last = text.find_last_not_of(" \t\r\n");
    if (last - first + 1 > 3)
        return false;
    int value = 0;
    for (size_t i = first; i <= last; ++i) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        value = value * 10 + (text[i] - '0');
    }
    out = value;
    return true;
}

bool ammoText(uptr label, uptr off, int& out) {
    if (!memory::valid(label) || !off)
        return false;
    uptr value = memory::read<uptr>(label + off);
    if (!memory::valid(value))
        return false;
    return parseAmmo(memory::readString(value, 16), out);
}

// Finds the Text field of the ammo label: a pointer to a short digit string.
uptr scanAmmoOffset(uptr label, int& out) {
    if (!memory::valid(label))
        return 0;
    int value = 0;
    for (uptr off = 0x100; off < 0x2000; off += 8) {
        if (ammoText(label, off, value)) {
            out = value;
            return off;
        }
    }
    return 0;
}

uptr ammoLabel(uptr player) {
    if (!memory::valid(player))
        return 0;
    uptr gui = 0;
    for (auto child : instance::children(player)) {
        if (instance::className(child) == "PlayerGui") {
            gui = child;
            break;
        }
    }
    uptr hud = childByName(gui, "HudScreenGui");
    uptr main = childByName(hud, "Main");
    uptr status = childByName(main, "DisplayStatus");
    return childByName(status, "TextMagCount");
}

uptr cameraObject() {
    auto workspace = services::WorkspaceService();
    if (memory::valid(workspace)) {
        for (auto child : instance::children(workspace)) {
            if (instance::className(child) == "Camera")
                return child;
        }
    }
    auto camera = localplayer::camera();
    return memory::valid(camera) ? camera : 0;
}

bool armName(uptr inst) {
    std::string name = instance::name(inst);
    for (char& c : name)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name.find("arm") != std::string::npos || name.find("sleeve") != std::string::npos ||
        name.find("skintone") != std::string::npos || name.find("hand") != std::string::npos;
}

bool armPart(uptr inst, uptr camera) {
    uptr current = inst;
    for (int depth = 0; depth < 16 && memory::valid(current) && current != camera; ++depth) {
        if (armName(current))
            return true;
        current = instance::parent(current);
    }
    return false;
}

// Same order as Roblox GetDescendants: depth first, children in tree order.
uptr scanMuzzleNode(uptr node, uptr camera, int depth, int& visited) {
    if (!memory::valid(node) || depth > 32 || visited >= 512)
        return 0;
    ++visited;
    if (basepart::isaBasePart(instance::className(node)) && !armPart(node, camera)) {
        for (auto child : instance::children(node)) {
            if (instance::className(child) == "SpecialMesh")
                return node;
        }
    }
    for (auto child : instance::children(node)) {
        uptr found = scanMuzzleNode(child, camera, depth + 1, visited);
        if (found)
            return found;
    }
    return 0;
}

uptr scanMuzzle(uptr camera) {
    if (!memory::valid(camera))
        return 0;
    for (auto model : instance::children(camera)) {
        if (instance::className(model) != "Model")
            continue;
        int visited = 0;
        for (auto child : instance::children(model)) {
            uptr found = scanMuzzleNode(child, camera, 0, visited);
            if (found)
                return found;
        }
    }
    return 0;
}

uptr localHead(uptr model) {
    if (!memory::valid(model))
        return 0;
    uptr named = 0;
    for (auto child : instance::children(model)) {
        if (instance::className(child) != "Part")
            continue;
        if (!named && instance::name(child) == "Head")
            named = child;
        for (auto node : instance::children(child)) {
            if (instance::className(node) == "BillboardGui")
                return child;
        }
    }
    return named;
}

bool boxHit(const basepart::Data& part, const visual::Vec3& origin, const visual::Vec3& direction, float limit, float& distance) {
    auto pos = basepart::local(part, origin);
    auto ray = basepart::localVector(part, direction);
    float p[] = {pos.x, pos.y, pos.z};
    float d[] = {ray.x, ray.y, ray.z};
    float half[] = {part.size.x * 0.5f, part.size.y * 0.5f, part.size.z * 0.5f};
    float near = 0.0f;
    float far = limit;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) < 0.00001f) {
            if (p[i] < -half[i] || p[i] > half[i])
                return false;
            continue;
        }
        float first = (-half[i] - p[i]) / d[i];
        float second = (half[i] - p[i]) / d[i];
        if (first > second)
            std::swap(first, second);
        near = std::max(near, first);
        far = std::min(far, second);
        if (near > far)
            return false;
    }
    if (near <= 0.01f || near >= limit)
        return false;
    distance = near;
    return true;
}

visual::Vec3 shotEnd(const visual::Vec3& start, const visual::Vec3& direction) {
    float limit = maxRange;
    float distance = 0.0f;
    if (wallcheck::raycast(start, direction, limit, distance))
        limit = distance;
    struct Slot {
        uptr inst;
        Body body;
    };
    for (const auto& entry : players()) {
        const Slot slots[] = {
            {entry.head, Body::Head}, {entry.torso, Body::Torso},
            {entry.armL, Body::Limb}, {entry.armR, Body::Limb},
            {entry.legL, Body::Limb}, {entry.legR, Body::Limb}
        };
        for (const auto& slot : slots) {
            basepart::Data data{};
            if (slot.inst && part(slot.inst, data, slot.body) && boxHit(data, start, direction, limit, distance))
                limit = distance;
        }
    }
    return {start.x + direction.x * limit, start.y + direction.y * limit, start.z + direction.z * limit};
}

bool traceShot(api::Client* client, uptr weapon) {
    basepart::Data data{};
    if (!client || !weapon || !memory::valid(weapon) || !part(weapon, data, Body::Limb))
        return false;
    // Wait for the first wall scan: a ray with no wall list would run 1000
    // studs through the map.
    if (!wallcheck::loaded())
        return false;
    visual::Vec3 start = data.pos;
    visual::Vec3 direction{-data.rotation[2], -data.rotation[5], -data.rotation[8]};
    if (!std::isfinite(start.x) || !std::isfinite(start.y) || !std::isfinite(start.z) || !visual::unit(direction))
        return false;
    visual::Vec3 end = shotEnd(start, direction);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard hold(client->pfTracerLock);
    auto& shots = client->pfTracers;
    shots.erase(std::remove_if(shots.begin(), shots.end(), [&](const pftracers::Shot& shot) {
        return now - shot.at > maxFade;
    }), shots.end());
    while (shots.size() >= maxShots)
        shots.erase(shots.begin());
    shots.push_back(pftracers::Shot{start, end, now});
    gStatus.shotsTotal.fetch_add(1);
    gStatus.lastShotMs.store(traceNowMs());
    return true;
}

void clearShots(api::Client* client) {
    if (!client)
        return;
    std::lock_guard hold(client->pfTracerLock);
    client->pfTracers.clear();
}

void pruneShots(api::Client* client, std::chrono::steady_clock::time_point now) {
    if (!client)
        return;
    std::lock_guard hold(client->pfTracerLock);
    auto& shots = client->pfTracers;
    shots.erase(std::remove_if(shots.begin(), shots.end(), [&](const pftracers::Shot& shot) {
        return now - shot.at > maxFade;
    }), shots.end());
}

} // namespace

int run(bool) {
    auto* client = api::current();
    if (!client)
        return 0;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    bool active = false;
    bool lastValid = false;
    bool wasEnabled = false;
    bool weaponFresh = false;
    int lastAmmo = 0;
    int fails = 0;
    int pendingCount = 0;
    uptr localPlayer = 0;
    uptr localModel = 0;
    uptr label = 0;
    uptr textOff = 0;
    uptr pendingOff = 0;
    uptr camera = 0;
    uptr weapon = 0;
    auto now = std::chrono::steady_clock::now();
    auto nextLocal = now;
    auto nextLabel = now;
    auto nextScan = now;
    auto nextWeapon = now;

    auto resolveWeapon = [&]() -> uptr {
        camera = cameraObject();
        uptr found = scanMuzzle(camera);
        if (!found)
            found = localHead(localModel);
        return found;
    };

    while (!api::stopping()) {
        now = std::chrono::steady_clock::now();
        bool configured = config::current().pftracers.enabled;
        gStatus.enabled.store(configured);
        if (!api::ready() || !games::phantomforces::inPlace() || !configured) {
            if (wasEnabled) {
                clearShots(client);
                wasEnabled = false;
            }
            active = false;
            lastValid = false;
            weaponFresh = false;
            label = 0;
            pendingOff = 0;
            pendingCount = 0;
            weapon = 0;
            camera = 0;
            gStatus.attached.store(false);
            gStatus.round.store(false);
            gStatus.focused.store(false);
            gStatus.label.store(false);
            gStatus.textOffset.store(0);
            gStatus.ammo.store(-1);
            gStatus.weapon.store(false);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }
        wasEnabled = true;
        gStatus.attached.store(true);

        if (!input::robloxFocused()) {
            lastValid = false;
            gStatus.focused.store(false);
            gStatus.ammo.store(-1);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        gStatus.focused.store(true);

        if (now >= nextLocal) {
            nextLocal = now + std::chrono::milliseconds(250);
            auto place = placement();
            active = place.active && place.player != 0;
            gStatus.round.store(active);
            if (place.player != localPlayer)
                nextLabel = now;
            localPlayer = place.player;
            localModel = place.model;
            if (!active) {
                clearShots(client);
                lastValid = false;
                weaponFresh = false;
                label = 0;
                pendingOff = 0;
                pendingCount = 0;
                weapon = 0;
                gStatus.label.store(false);
                gStatus.ammo.store(-1);
                gStatus.weapon.store(false);
            }
        }
        if (!active) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        if (now >= nextLabel || (label && !memory::valid(label))) {
            nextLabel = now + std::chrono::milliseconds(500);
            label = ammoLabel(localPlayer);
        }
        gStatus.label.store(label != 0);
        if (!label) {
            lastValid = false;
            gStatus.ammo.store(-1);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            continue;
        }

        int ammo = 0;
        bool parsed = false;
        if (textOff) {
            parsed = ammoText(label, textOff, ammo);
            if (parsed) {
                fails = 0;
            } else if (++fails >= 40) {
                textOff = 0;
                pendingOff = 0;
                pendingCount = 0;
                fails = 0;
            }
        } else if (pendingOff) {
            int value = 0;
            if (ammoText(label, pendingOff, value)) {
                // Three matching reads in a row before the Text field is trusted.
                if (++pendingCount >= 3) {
                    textOff = pendingOff;
                    pendingOff = 0;
                    pendingCount = 0;
                    ammo = value;
                    parsed = true;
                }
            } else {
                pendingOff = 0;
                pendingCount = 0;
            }
        } else if (now >= nextScan) {
            nextScan = now + std::chrono::milliseconds(150);
            int value = 0;
            uptr found = scanAmmoOffset(label, value);
            if (found) {
                pendingOff = found;
                pendingCount = 0;
            }
        }
        gStatus.textOffset.store(textOff);
        gStatus.ammo.store(parsed ? ammo : -1);

        if (parsed) {
            if (lastValid && ammo < lastAmmo) {
                // Rescan the viewmodel now: a weapon switch also changes the
                // ammo number and must not draw a tracer.
                uptr found = resolveWeapon();
                if (found && found != weapon) {
                    if (weapon)
                        weaponFresh = true;
                    weapon = found;
                }
                if (found && found == weapon && !weaponFresh)
                    traceShot(client, weapon);
                nextWeapon = now + std::chrono::milliseconds(500);
            }
            lastAmmo = ammo;
            lastValid = true;
            weaponFresh = false;
        } else {
            lastValid = false;
        }
        gStatus.weapon.store(weapon != 0);

        if (now >= nextWeapon) {
            nextWeapon = now + std::chrono::milliseconds(500);
            uptr found = resolveWeapon();
            if (found && found != weapon) {
                // A changed viewmodel part means a weapon switch or fresh
                // spawn; the first ammo sample that follows is not a shot.
                if (weapon)
                    weaponFresh = true;
                weapon = found;
                gStatus.weapon.store(true);
            }
            pruneShots(client, now);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(6));
    }
    return 0;
}

std::string state() {
    int shots = 0;
    if (auto* client = api::current()) {
        std::lock_guard hold(client->pfTracerLock);
        shots = static_cast<int>(client->pfTracers.size());
    }
    uint64_t last = gStatus.lastShotMs.load();
    uint64_t ago = last ? traceNowMs() - last : 0;
    bool attached = api::ready();
    std::string out = "{";
    out += "\"enabled\":" + std::string(gStatus.enabled.load() ? "true" : "false");
    out += ",\"attached\":" + std::string(attached ? "true" : "false");
    out += ",\"worker\":" + std::string(gStatus.attached.load() ? "true" : "false");
    out += ",\"round\":" + std::string(gStatus.round.load() ? "true" : "false");
    out += ",\"focused\":" + std::string(gStatus.focused.load() ? "true" : "false");
    out += ",\"label\":" + std::string(gStatus.label.load() ? "true" : "false");
    out += ",\"textOffset\":" + std::to_string(gStatus.textOffset.load());
    out += ",\"ammo\":" + std::to_string(gStatus.ammo.load());
    out += ",\"weapon\":" + std::string(gStatus.weapon.load() ? "true" : "false");
    out += ",\"walls\":" + std::string(wallcheck::loaded() ? "true" : "false");
    out += ",\"shots\":" + std::to_string(shots);
    out += ",\"shotsTotal\":" + std::to_string(gStatus.shotsTotal.load());
    out += ",\"lastShotAgoMs\":" + std::to_string(ago);
    out += "}";
    return out;
}

}

}
