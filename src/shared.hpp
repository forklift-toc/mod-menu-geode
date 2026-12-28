
#pragma once
// shared by main.cpp, menu.cpp, macro.cpp and trajectory.cpp
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/RingObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/EnhancedGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include "bot.hpp"
#include <cstring>
#include <array>
#include <algorithm>
#include <sstream>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <deque>
#include <map>
#include <set>
#include <tuple>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <filesystem>
#include <unordered_map>
#ifdef GEODE_IS_ANDROID64
#include <dlfcn.h>
#endif

using namespace geode::prelude;


using namespace geode::prelude;

inline std::string triggerName(int id) {
    switch (id) {
        case 901: return "Move";
        case 1346: return "Rotate";
        case 2067: return "Scale";
        case 1007: return "Alpha";
        case 1006: return "Pulse";
        case 1049: return "Toggle";
        case 1268: return "Spawn";
        case 1347: return "Follow";
        case 1585: return "Animate";
        case 1616: return "Stop";
        default: return fmt::format("Trigger {}", id);
    }
}

// things that can target a group but aren't real triggers
inline bool isNotTrigger(int id) {
    switch (id) {
        // jump pads
        case 35: case 67: case 140: case 1332:
        // jump orbs
        case 36: case 84: case 141: case 1022: case 1330: case 1333:
        case 1594: case 1704: case 1751:
        // portals
        case 10: case 11: case 12: case 13: case 45: case 46: case 47:
        case 99: case 101: case 111: case 286: case 287: case 660:
        case 745: case 747: case 749: case 1331: case 1933:
        // coins and collision blocks
        case 142: case 1329: case 1816:
            return true;
        default:
            return false;
    }
}

// calls fn(groupID) for each group the object is really in
template <class F>
inline void forEachGroup(GameObject* obj, F&& fn) {
    if (!obj || !obj->m_groups) return;
    int n = std::min<int>(obj->m_groupCount, 10);
    for (int i = 0; i < n; i++) {
        int g = (*obj->m_groups)[i];
        if (g > 0) fn(g);
    }
}

inline bool inGroup(GameObject* obj, int id) {
    bool found = false;
    forEachGroup(obj, [&](int g) { found = found || g == id; });
    return found;
}

// group a trigger targets (a Pulse on a color channel is not a group)
inline int targetOf(EffectGameObject* e) {
    if (e->m_objectID == 1006 && e->m_pulseTargetType != 1) return 0;
    return e->m_targetGroupID;
}

// second group some triggers use (move-to target, follow, rotate center)
inline int secondOf(EffectGameObject* e) {
    return e->m_centerGroupID;
}

struct GroupInfo {
    int objs = 0;
    std::map<int, int> triggers; // trigger object id -> how many
};

inline bool isRealTrigger(GameObject* obj) {
    if (!obj || !obj->m_isTrigger) return false;
    if (isNotTrigger(obj->m_objectID)) return false;
    return typeinfo_cast<EffectGameObject*>(obj) != nullptr;
}

inline bool targetsGroup(GameObject* obj, int id) {
    if (id <= 0 || !isRealTrigger(obj)) return false;
    auto eff = static_cast<EffectGameObject*>(obj);
    return targetOf(eff) == id || secondOf(eff) == id;
}

// same group id = same colour, like a colour channel swatch
inline ccColor3B groupColor(int id) {
    float h = std::fmod(id * 47.f, 360.f) / 60.f;
    float x = 1.f - std::fabs(std::fmod(h, 2.f) - 1.f);
    float r = 0.f, g = 0.f, b = 0.f;
    switch (static_cast<int>(h)) {
        case 0: r = 1.f; g = x; break;
        case 1: r = x; g = 1.f; break;
        case 2: g = 1.f; b = x; break;
        case 3: g = x; b = 1.f; break;
        case 4: r = x; b = 1.f; break;
        default: r = 1.f; b = x; break;
    }
    return ccc3(
        static_cast<GLubyte>(70 + r * 160),
        static_cast<GLubyte>(70 + g * 160),
        static_cast<GLubyte>(70 + b * 160)
    );
}

// the editor only exists sometimes, so always look it up fresh
inline EditorUI* currentEditorUI() {
    auto lel = LevelEditorLayer::get();
    return lel ? lel->m_editorUI : nullptr;
}

void restoreCopyPasswords(); // Copy Level switched off (basics.cpp)

// Edit Level (editmode.cpp)
namespace editmode {
    bool on();
    void toggle(GJGameLevel* current); // current may be null
    void togglePermanent();
}

// trajectory settings, shared by the menu and the PlayLayer hook
inline bool g_trajOn = false;
inline int g_trajLen = 90;

// hitbox tab settings
inline bool hbGet(char const* key) { return Mod::get()->getSavedValue<bool>(key, false); }
// noclip has its own switch per player: 1 = player 1, 2 = player 2, 3 = both
inline int noclipMode() { return (hbGet("noclip-p1") ? 1 : 0) | (hbGet("noclip-p2") ? 2 : 0); }
inline int hbTrailLen() { return std::clamp(Mod::get()->getSavedValue<int>("hb-len", 120), 30, 480); }
// the first four keep their old order, the two new ones are added at the end
inline char const* HB_KEYS[] = {"hb-player", "hb-inner", "hb-trail", "hb-objects", "hb-inf", "hb-opt", "hb-paths"};
inline char const* HB_NAMES[] = {"Player Box", "Inner Box", "Trail", "Blocks/Spikes", "Infinite Trail", "Optimize", "Object Paths"};
inline constexpr int HB_COUNT = 7;

// how many extra boxes may overlap each other when Optimize is on (0 = none)
inline int hbOverlap() { return std::clamp(Mod::get()->getSavedValue<int>("hb-overlap", 0), 0, 20); }

// "Infinite Trail" on = the trail is never trimmed, the length setting is ignored
inline std::string hbLenText() {
    return std::string(hbGet("hb-inf") ? "Trail: infinite" : "Trail frames");
}

// one saved trail box and which player it belongs to (0 = player 1, 1 = player 2)
struct TrailBox { CCRect r; int who; };

// "Optimize": a box is only kept when it has moved far enough from the last
// kept one. With overlap 0 that is a full box (nothing overlaps); with overlap
// N it is 1/(N+1) of a box, so up to N+1 boxes can cover the same spot
inline bool movedEnough(CCRect const& a, CCRect const& b) {
    float dx = std::abs(a.getMidX() - b.getMidX());
    float dy = std::abs(a.getMidY() - b.getMidY());
    float k = static_cast<float>(hbOverlap() + 1);
    return dx >= a.size.width / k || dy >= a.size.height / k;
}

inline std::string lenText() {
    return fmt::format("Max: {} ({:.1f}s)", g_trajLen, g_trajLen / 240.f);
}

// speedhack and frame stepper
inline float g_speed = 1.f;
inline bool g_stepper = false;    // toggle in the Macro tab
inline bool g_frozen = false;     // stepper is holding the level still
inline int g_stepsLeft = 0;       // ticks still to run after "Step"
inline int g_stepCount = 1;       // ticks per tap
inline int g_holdRate = 10;       // taps per second while "Step" is held


inline std::vector<TrailBox> g_steps; // one box per physics step, drawn each frame
inline bool g_editorTest = false;     // an editor playtest is running

// defined in trajectory.cpp
std::string learnedText();
inline std::string g_treeLessons;    // what Tree Search learned this session
std::string driftTest(PlayLayer* pl);
void refreshTrajectory(PlayLayer* pl);
void drawBox(CCDrawNode* d, CCRect const& r, ccColor4F col, float width = 0.4f);

// ---------- macros ----------
namespace macro {
    struct Click { double t; bool down; bool p2; }; // p2: only used in 2-player levels
    inline std::vector<Click> run, playing; // run = this attempt so far (respawns cut off)
    inline size_t next = 0;
    inline bool recording = false, replaying = false;
    inline bool sending = false; // true while playback itself is clicking
    inline std::string name = "Macro 1";
    inline double lastTime = 0.0;
    inline int tps = 240, wantedTps = 0; // measured now, and the TPS the macro was saved at

    inline void say(std::string const& text) {
        geode::Notification::create(text, geode::NotificationIcon::Info, 1.5f)->show();
    }
    inline std::filesystem::path folder() { return std::filesystem::path(geode::Mod::get()->getSaveDir().string()) / "macros"; } 

    inline std::vector<std::string> list() {
        std::vector<std::string> out;
        std::error_code ec;
        for (auto const& f : std::filesystem::directory_iterator(folder(), ec))
            if (f.path().extension() == ".txt") out.push_back(f.path().stem().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    // the old default name becomes the first slot
    inline void migrate() {
        std::error_code ec;
        auto const old = folder() / "macro1.txt", now = folder() / "Macro 1.txt";
        if (std::filesystem::exists(old, ec) && !std::filesystem::exists(now, ec))
            std::filesystem::rename(old, now, ec);
    }

    inline bool exists(std::string const& n) {
        std::error_code ec;
        return std::filesystem::exists(folder() / (n + ".txt"), ec);
    }

    // saved macros, plus the selected one if it's still empty
    inline std::vector<std::string> slots() {
        auto out = list();
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
        // shorter first, so Macro 2 comes before Macro 10
        std::sort(out.begin(), out.end(), [](std::string const& a, std::string const& b) {
            return a.size() != b.size() ? a.size() < b.size() : a < b;
        });
        return out;
    }

    // the lowest "Macro N" that has nothing saved in it
    inline std::string freeName() {
        int i = 1;
        while (exists(fmt::format("Macro {}", i))) i++;
        return fmt::format("Macro {}", i);
    }

    inline void save() {
        // only releases = a restart cleared the run: don't overwrite a good macro
        if (std::none_of(run.begin(), run.end(), [](auto const& c) { return c.down; })) return say("No clicks to save");
        std::string out = fmt::format("tps {}\n", tps);
        for (auto const& c : run) out += fmt::format("{:.6f} {}\n", c.t, (c.down ? 1 : 0) + (c.p2 ? 2 : 0));
        (void)geode::utils::file::createDirectoryAll(folder().string());
        bool ok = geode::utils::file::writeString((folder() / (name + ".txt")).string(), out).isOk();
        say(ok ? "Saved " + name : std::string("Save failed"));
    }

    inline void record() {
        recording = !recording;
        if (!recording) return save();
        replaying = false;
        if (exists(name)) say("Warning: saving will overwrite " + name);
        else say("Recording. Tap again to save");
    }

    inline void play() {
        auto pl = PlayLayer::get();
        if (replaying) {
            replaying = false;
            if (pl) jumpinput::setHold(pl, false);
            if (pl && pl->m_levelSettings->m_twoPlayerMode) pl->handleButton(false, jumpinput::jump(), false);
            return say("Playback stopped");
        }
        if (!pl) return say("Open a level first");
        auto data = geode::utils::file::readString((folder() / (name + ".txt")).string());
        if (!data) return say("No macro called " + name);
        std::istringstream in(data.unwrap());
        playing.clear();
        wantedTps = 0;
        if (in.peek() == 't') {
            std::string word;
            in >> word >> wantedTps;
        }
        double t;
        int down;
        while (in >> t >> down) playing.push_back({t, (down & 1) != 0, (down & 2) != 0});
        if (bot::isOn()) bot::toggle();
        if (tree::isOn()) tree::toggle();
        recording = false;
        // start from where the level is now: skip the older clicks, but keep
        // holding if the macro is holding at this moment
        double const now = pl->m_gameState.m_levelTime + 0.25 / tps;
        bool held[2] = {false, false};
        for (next = 0; next < playing.size() && playing[next].t <= now; next++)
            held[playing[next].p2] = playing[next].down;
        replaying = true;
        sending = true;
        if (pl->m_levelSettings->m_twoPlayerMode) {
            pl->handleButton(held[0], jumpinput::jump(), true);
            pl->handleButton(held[1], jumpinput::jump(), false);
        }
        else jumpinput::setHold(pl, held[0]);
        sending = false;
        if (next >= playing.size()) say(name + " has no clicks after this spot");
        else say("Playing " + name + " from here. Close the menu");
    }

    inline void remove() {
        std::error_code ec;
        bool ok = std::filesystem::remove(folder() / (name + ".txt"), ec);
        say(ok ? "Deleted " + name : "No macro called " + name);
    }
}

// ---------- TPS control ----------
namespace tpsctl {
    inline int target = 0;      // 0 until loaded
    inline float ticks = 0.f;   // read by the patched game code
    inline geode::Patch* patch = nullptr;
    inline bool searched = false, active = false;

    // switches the patch on or off, false if this game version isn't supported
    inline bool apply(bool on) {
#ifdef GEODE_IS_ANDROID64
        if (on && !searched) {
            searched = true;
            auto func = static_cast<uint8_t*>(dlsym(RTLD_DEFAULT, "_ZN15GJBaseGameLayer6updateEf"));
            // GD 2.2091: works out dt / timewarp * 4 and rounds it to the step count
                uint8_t const sig[] = {0x0E, 0x19, 0x60, 0x1E, 0x0D, 0x10, 0x62, 0x1E, 0x00, 0x10, 0x2E, 0x1E,
                    0xCD, 0x09, 0x6D, 0x1E, 0xAC, 0x41, 0x62, 0x1E, 0x8A, 0x41, 0x26, 0x1E};
            for (size_t i = 0; func && i < 0x1000; i += 4) {
                if (std::memcmp(func + i, sig, sizeof(sig))) continue;
                auto ptr = reinterpret_cast<uint64_t>(&ticks);
                std::vector<uint32_t> code;
                for (uint32_t hw = 0; hw < 4; ++hw) // mov x9, &ticks
                    code.push_back((hw ? 0xF2800000u : 0xD2800000u) | (hw << 21)
                        | (static_cast<uint32_t>((ptr >> (16 * hw)) & 0xFFFF) << 5) | 9);
                code.push_back(0xBD40012A); // ldr s10, [x9]
                code.push_back(0x1E2E1000); // fmov s0, #1.0, then the game's own "more than 1 step?" check
                auto raw = reinterpret_cast<uint8_t const*>(code.data());
                auto res = geode::Mod::get()->patch(func + i, geode::ByteVector(raw, raw + code.size() * 4));
                if (res) patch = res.unwrap();
                break;
            }
        }
#endif
        if (!patch) return false;
        if (on != patch->isEnabled() && !patch->toggle(on)) return false;
        active = on;
        return true;
    }
    inline int get() {
        if (!target) target = std::clamp(geode::Mod::get()->getSavedValue<int>("tps", 240), 1, 1000000);
        return target;
    }
    inline void set(int value) {
        target = std::clamp(value, 1, 1000000);
        geode::Mod::get()->setSavedValue<int>("tps", target);
    }
}
