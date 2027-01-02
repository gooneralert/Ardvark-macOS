#pragma once

#include <string>
#include <vector>

namespace config {

struct Range {
    bool enabled{};
    int min{};
    int max{};
};

struct Values {
    struct {
        bool aimbotUniversal{};
        bool espUniversal{};
        bool hitboxexpanderUniversal{};
        bool radarUniversal{};
        std::vector<std::string> players;
        std::vector<std::string> aimbot;
        std::vector<std::string> esp;
        std::vector<std::string> hitboxexpander;
    } whitelist;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        std::string style{};
        bool box = true;
        bool stabilizer{};
        bool smoothing{};
        bool friendcheck{};
        bool allowLocalplayer{};
        bool allowLocalplayerTeam{};
        bool humanoids{};
        bool playerName{};
        bool healthLabel{};
        bool healthBar{};
        bool offscreenArrows{};
        float distanceLimitMax{};
    } esp;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        std::vector<int> trigger;
        std::string activation{};
        std::string mode{};
        std::string part{};
        std::string closestTo{};
        bool lockOn{};
        bool silentHelpers{};
        bool teamcheck{};
        bool friendcheck{};
        bool alivecheck{};
        bool wallcheck{};
        bool forcefieldcheck{};
        bool humanoids{};
        float smoothness{};
    } aimbot;

    struct {
        bool enabled{};
        bool fill{};
        float fillTransparency{};
        float radius{};
        float thickness{};
        std::string color{};
    } fovcircle;

    struct {
        bool enabled{};
        bool buildings{};
        bool players{};
        bool playerGlow{};
        bool allowLocalplayerTeam{};
        bool setRoofOpacity{};
        bool humanoids{};
        float size{};
        float roofOpacity{};
    } radar;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        bool shareAimbotChecks{};
        bool teamcheck{};
        bool friendcheck{};
        bool alivecheck{};
        bool wallcheck{};
        bool forcefieldcheck{};
        int delay{};
        Range randomizedDelay{};
        Range randomizedReactionTime{};
        bool humanoids{};
    } triggerbot;

    struct {
        bool enabled{};
        std::string mode{};
        std::string sound{};
        float volume{};
    } hitsounds;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        float speed{};
        float hover{};
        std::vector<int> forward, left, back, right, up, down;
    } fly;

    struct {
        bool enabled{};
        float speed{};
    } walkspeed;

    struct {
        bool enabled{};
        float value{};
    } jumppower;

    struct {
        bool enabled{};
        float value{};
    } jumpheight;

    struct {
        bool enabled{};
        bool value{};
    } usejumppower;

    struct {
        bool enabled{};
        float speed{};
    } velocityspeed;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        float speed{};
    } freecam;

    struct {
        bool enabled{};
        std::vector<int> toggle;
    } infjump;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        std::vector<int> trigger;
        bool showPosition{};
    } desync;

    struct {
        bool enabled{};
        std::vector<int> toggle;
        std::vector<int> trigger;
    } clicktp;

    struct {
        bool enabled{};
        float rescueDistance{};
    } antivoid;

    struct {
        bool enabled{};
        float size{};
        bool friendcheck{};
        bool humanoids{};
        bool allowLocalplayer{};
        bool allowLocalplayerTeam{};
    } hitboxexpander;

    struct {
        bool enabled{};
        float value{};
    } gravity;

    struct {
        bool enabled{};
    } fullbright;

    struct {
        bool enabled{};
        float value{};
    } fov;

    struct {
        bool enabled{};
    } nofog;

    struct {
        bool enabled{};
    } unlockedcamerazoom;

    struct {
        bool enabled{};
        std::string username;
    } spectate;

    struct {
        bool enabled{};
        std::vector<int> toggle;
    } noclip;

    struct {
        bool enabled{};
        std::string style{};
        int colorIndex{};
        bool friendcheck{};
        bool humanoids{};
        bool allowLocalplayer{};
        bool allowLocalplayerTeam{};
    } chams;

    struct {
        bool enabled{};
    } fischinstantcatch;

    struct {
        bool enabled{};
    } unlockkills;

    struct {
        bool sway{};
        bool recoil{};
        bool instantReload{};
        bool aimWalkSpeed{};
        float aimWalkSpeedMult = 1.0f;
        std::string crosshair{};
    } pfmods;

    struct {
        bool enabled{};
        std::string style{"Rainbow"};
        float fadeTime = 3.0f;
        float thickness = 2.0f;
        int segments = 5;
        std::string primaryColor{"#ff0040"};
        std::string secondaryColor{"#70001a"};
    } pftracers;

    struct {
        bool enabled{};
        std::string tool;
    } btools;

    struct {
        bool enabled = true;
        std::vector<int> toggleKey;
        bool autoEquip = true;
        bool autoCast = true;
        bool autoShake = true;
        std::string shakeMethod = "Enter spam";
        float shakeDelay = 0.08f;
        bool autoReel = true;
        bool reelOnlyAuto = true;
        std::string reelMode = "Space (default)";
        int reelCps = 20;
        int tolerance = 40;
        int perfectPct = 80;
        std::string rodSlot = "1";
        bool breaks{};
        int breakEveryH = 2;
        int breakEveryM{};
        int breakEveryVar = 15;
        int breakDurH{};
        int breakDurM = 10;
        int breakDurVar = 3;
        int castPct = 100;
        int castVar{};
        int guiInsetY{};
        float castWait = 0.5f;
        float castWaitVar = 0.15f;
        bool adjust{};
        int adjustEvery = 50;
        int adjustSpread = 25;
        int clickX = 700;
        int clickY = 880;
        int clickW = 1100;
        int clickH = 90;
        bool pinionNoteMode{};
        std::string pinionStyle = "Perfect catch";
        int pinionRisk = 20;
        int pinionWindow = 450;
        bool tranqRhythm{};
        std::vector<int> tranqLane1;
        std::vector<int> tranqLane2;
        std::vector<int> tranqLane3;
        std::vector<int> tranqLane4;
        bool stellarAutoClick{};
        int stellarReady = 70;
        int stellarWait = 100;
        int stellarHold = 50;
        int stellarGap = 50;
        bool stellarInset{};
        int stellarOffX{};
        int stellarOffY{};
        bool appraise{};
        bool appraiseSwap{};
        std::string appraiseUntil = "Mutation";
        std::string appraiseMutation = "Any Mutation";
        std::string appraiseWeight;
        bool bigBar = true;
        int bigBarPct = 100;
        bool farmGlowworm{};
        std::vector<int> farmPauseKey;
        std::vector<int> farmStopKey;
        bool stabHelper{};
        bool harpoonHelper{};
        bool megalodonEsp{};
        bool isonadeEsp{};
        std::string tpIsland;
        std::string tpPoint;
        std::string tpSpot;
        std::string tpNpc;
        std::string tpGps;
        std::string customName;
    } fisch;
};

}
