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
#include <Geode/modify/CCDirector.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include "bot.hpp"
#include <cstring>
#include <array>
#ifdef GEODE_IS_ANDROID64
#include <dlfcn.h>
#endif
#include <algorithm>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <deque>
#include <map>
#include <set>
#include <tuple>

#include <sstream>

using namespace geode::prelude;

static std::string triggerName(int id) {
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
static bool isNotTrigger(int id) {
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
static void forEachGroup(GameObject* obj, F&& fn) {
    if (!obj || !obj->m_groups) return;
    int n = std::min<int>(obj->m_groupCount, 10);
    for (int i = 0; i < n; i++) {
        int g = (*obj->m_groups)[i];
        if (g > 0) fn(g);
    }
}

static bool inGroup(GameObject* obj, int id) {
    bool found = false;
    forEachGroup(obj, [&](int g) { found = found || g == id; });
    return found;
}

// group a trigger targets (a Pulse on a color channel is not a group)
static int targetOf(EffectGameObject* e) {
    if (e->m_objectID == 1006 && e->m_pulseTargetType != 1) return 0;
    return e->m_targetGroupID;
}

// second group some triggers use (move-to target, follow, rotate center)
static int secondOf(EffectGameObject* e) {
    return e->m_centerGroupID;
}

struct GroupInfo {
    int objs = 0;
    std::map<int, int> triggers; // trigger object id -> how many
};

static bool isRealTrigger(GameObject* obj) {
    if (!obj || !obj->m_isTrigger) return false;
    if (isNotTrigger(obj->m_objectID)) return false;
    return typeinfo_cast<EffectGameObject*>(obj) != nullptr;
}

static bool targetsGroup(GameObject* obj, int id) {
    if (id <= 0 || !isRealTrigger(obj)) return false;
    auto eff = static_cast<EffectGameObject*>(obj);
    return targetOf(eff) == id || secondOf(eff) == id;
}

// same group id = same colour, like a colour channel swatch
static ccColor3B groupColor(int id) {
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
static EditorUI* currentEditorUI() {
    auto lel = LevelEditorLayer::get();
    return lel ? lel->m_editorUI : nullptr;
}

// trajectory settings, shared by the menu and the PlayLayer hook
static bool g_trajOn = false;
static int g_trajLen = 90;
static PlayerObject* g_fakePlayer = nullptr;
static int g_splitAt = -1; // drift test: move to a saved copy at this tick
// tree search: saved states a prediction can resume from and write to (-1 = none)
static constexpr int SIM_SLOTS = 96;
static int g_resumeSlot = -1, g_saveSlot = -1, g_startedAt = 0;
static bool g_saved = false;
void predictResume(int from, int save) { g_resumeSlot = from; g_saveSlot = save; }
int predictResumeTick() { return g_startedAt; }
bool predictSaved() { return g_saved; }
static bool g_fakeDead = false;
static bool g_fakeStop = false;  // prediction ends at things we must not activate
static bool g_simulating = false;
static bool g_fakeHold = false;          // is this path holding jump?
static std::set<GameObject*> g_used;     // pads/orbs already used by this path
static char const* g_stopWhy = "";
static PlayerObject* g_src = nullptr; // real player the hidden one is copying
char const* predictWhy() { return g_stopWhy; } // why the last prediction stopped ("" = died or finished)
// ticks at which the simulated player first touched each orb
static int g_simTick = 0;
static bool g_predicting = false; // the bot is predicting, not the preview line
static std::set<GameObject*> g_ringsMet;
static std::vector<int> g_ringTicks;
// first tick at which the path flew past a portal it should take (-1 = none)
static int g_missTick = -1;
int predictMissed() { return g_missTick; }
// per tick: where the player was, and whether a press could do anything there
static std::vector<float> g_xs;
static std::vector<float> g_ys;
static std::vector<float> g_vys;
static std::vector<int> g_states; // 1 = on ground, 2 = flipped
std::vector<float> const& predictVys() { return g_vys; }
std::vector<int> const& predictStates() { return g_states; }
std::vector<float> const& predictYs() { return g_ys; }
static std::vector<float> g_ys2; // player 2 heights of the last prediction
std::vector<float> const& predictYs2() { return g_ys2; }
static std::vector<char> g_live;
static bool g_onRing = false;
static int g_ringClickTick = -1; // tick on which a click last fired an orb
std::vector<float> const& predictXs() { return g_xs; }
std::vector<char> const& predictLive() { return g_live; }
static GameObject* g_missObj = nullptr;
static std::set<GameObject*> g_ignored; // portals the bot gave up on this attempt
GameObject* predictMissedPortal() { return g_missTick < 0 ? nullptr : g_missObj; }
void predictIgnore(GameObject* portal) { g_ignored.insert(portal); }
static CCPoint g_other{0.f, 0.f}; // dual: player 2 end height and speed
CCPoint predictOther() { return g_other; }
std::vector<int> const& predictRings() { return g_ringTicks; }       // shown in the on-screen readout
static float g_realDt = 0.25f; // step the game last used for the real player

// hitbox tab settings
static bool hbGet(char const* key) { return Mod::get()->getSavedValue<bool>(key, false); }
static int hbTrailLen() { return std::clamp(Mod::get()->getSavedValue<int>("hb-len", 120), 30, 480); }
// the first four keep their old order, the two new ones are added at the end
static char const* HB_KEYS[] = {"hb-player", "hb-inner", "hb-trail", "hb-objects", "hb-inf", "hb-opt", "hb-paths"};
static char const* HB_NAMES[] = {"Player Box", "Inner Box", "Trail", "Blocks/Spikes", "Infinite Trail", "Optimize", "Object Paths"};
static constexpr int HB_COUNT = 7;

// how many extra boxes may overlap each other when Optimize is on (0 = none)
static int hbOverlap() { return std::clamp(Mod::get()->getSavedValue<int>("hb-overlap", 0), 0, 20); }

// "Infinite Trail" on = the trail is never trimmed, the length setting is ignored
static std::string hbLenText() {
    return std::string(hbGet("hb-inf") ? "Trail: infinite" : "Trail frames");
}

// one saved trail box and which player it belongs to (0 = player 1, 1 = player 2)
struct TrailBox { CCRect r; int who; };

// "Optimize": a box is only kept when it has moved far enough from the last
// kept one. With overlap 0 that is a full box (nothing overlaps); with overlap
// N it is 1/(N+1) of a box, so up to N+1 boxes can cover the same spot
static bool movedEnough(CCRect const& a, CCRect const& b) {
    float dx = std::abs(a.getMidX() - b.getMidX());
    float dy = std::abs(a.getMidY() - b.getMidY());
    float k = static_cast<float>(hbOverlap() + 1);
    return dx >= a.size.width / k || dy >= a.size.height / k;
}

static std::string lenText() {
    return fmt::format("Max: {} ({:.1f}s)", g_trajLen, g_trajLen / 240.f);
}

// speedhack and frame stepper
static float g_speed = 1.f;
static bool g_stepper = false;    // toggle in the Macro tab
static bool g_frozen = false;     // stepper is holding the level still
static int g_stepsLeft = 0;       // ticks still to run after "Step"
static int g_stepCount = 1;       // ticks per tap

// pathfinder tab: tracking only for now, no searching yet
struct ClickInfo {
    double down;          // level time of the press
    double held = -1.0;   // seconds held, -1 while still held
    float x, y, speed;
};
static std::deque<ClickInfo> g_clicks; // last few player 1 clicks
static int g_swifts = 0;

// swift = pressed and released on the same frame (240 TPS tick), so 0 ticks held
static constexpr int SWIFT_TICKS = 0;

static char const* speedName(float s) {
    return s < 0.8f ? "0.5x" : s < 1.0f ? "1x" : s < 1.2f ? "2x" : s < 1.45f ? "3x" : "4x";
}

$on_mod(Loaded) {
    g_stepCount = std::max(1, Mod::get()->getSavedValue<int>("step-count", 1));
    g_speed = static_cast<float>(Mod::get()->getSavedValue<double>("speedhack", 1.0));
    if (!(g_speed > 0.f)) g_speed = 1.f;
    g_trajOn = Mod::get()->getSavedValue<bool>("traj-on", false);
    g_trajLen = std::clamp(Mod::get()->getSavedValue<int>("traj-len", 600), 30, 1200);
}

static std::string learnedText(); // defined with the boost table below

// ---------------------------------------------------------------
// The mod menu window: tabs on the left, content on the right.
// Drag it by the title bar. It does NOT block anything behind it.
// m_ui is only set when the menu is opened inside the editor;
// the Groups / Channels tabs need it, Trajectory does not.
// ---------------------------------------------------------------
// ---------- macros: save and replay the clicks of a run ----------
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <filesystem>

namespace macro {
    struct Click { double t; bool down; bool p2; }; // p2: only used in 2-player levels
    std::vector<Click> run, playing; // run = this attempt so far (respawns cut off)
    size_t next = 0;
    bool recording = false, replaying = false;
    bool sending = false; // true while playback itself is clicking
    std::string name = "Macro 1";
    double lastTime = 0.0;
    int tps = 240, wantedTps = 0; // measured now, and the TPS the macro was saved at

    void say(std::string const& text) {
        geode::Notification::create(text, geode::NotificationIcon::Info, 1.5f)->show();
    }
        std::filesystem::path folder() { return std::filesystem::path(geode::Mod::get()->getSaveDir().string()) / "macros"; } 

    std::vector<std::string> list() {
        std::vector<std::string> out;
        std::error_code ec;
        for (auto const& f : std::filesystem::directory_iterator(folder(), ec))
            if (f.path().extension() == ".txt") out.push_back(f.path().stem().string());
        std::sort(out.begin(), out.end());
        return out;
    }

    // the old default name becomes the first slot
    void migrate() {
        std::error_code ec;
        auto const old = folder() / "macro1.txt", now = folder() / "Macro 1.txt";
        if (std::filesystem::exists(old, ec) && !std::filesystem::exists(now, ec))
            std::filesystem::rename(old, now, ec);
    }

    bool exists(std::string const& n) {
        std::error_code ec;
        return std::filesystem::exists(folder() / (n + ".txt"), ec);
    }

    // saved macros, plus the selected one if it's still empty
    std::vector<std::string> slots() {
        auto out = list();
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
        // shorter first, so Macro 2 comes before Macro 10
        std::sort(out.begin(), out.end(), [](std::string const& a, std::string const& b) {
            return a.size() != b.size() ? a.size() < b.size() : a < b;
        });
        return out;
    }

    // the lowest "Macro N" that has nothing saved in it
    std::string freeName() {
        int i = 1;
        while (exists(fmt::format("Macro {}", i))) i++;
        return fmt::format("Macro {}", i);
    }

    void save() {
        if (run.empty()) return say("No clicks to save");
        std::string out = fmt::format("tps {}\n", tps);
        for (auto const& c : run) out += fmt::format("{:.6f} {}\n", c.t, (c.down ? 1 : 0) + (c.p2 ? 2 : 0));
        (void)geode::utils::file::createDirectoryAll(folder().string());
        bool ok = geode::utils::file::writeString((folder() / (name + ".txt")).string(), out).isOk();
        say(ok ? "Saved " + name : std::string("Save failed"));
    }

    void record() {
        recording = !recording;
        if (!recording) return save();
        replaying = false;
        say("Recording. Tap again to save");
    }

    void play() {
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
        pl->resetLevelFromStart();
        next = 0;
        replaying = true;
        say("Playing " + name + ". Close the menu");
    }

    void remove() {
        std::error_code ec;
        bool ok = std::filesystem::remove(folder() / (name + ".txt"), ec);
        say(ok ? "Deleted " + name : "No macro called " + name);
    }
}

// ---------- TPS control ----------
// GD works out the number of physics steps per frame with a fixed 240 inside
// GJBaseGameLayer::update, so that calculation has to be patched (same spot as
// Eclipse Menu's TPS bypass). If the code isn't found, the game stays at 240.
namespace tpsctl {
    int target = 0;      // 0 until loaded
    float ticks = 0.f;   // read by the patched game code
    geode::Patch* patch = nullptr;
    bool searched = false, active = false;

    // switches the patch on or off, false if this game version isn't supported
    bool apply(bool on) {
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
    int get() {
        if (!target) target = std::clamp(geode::Mod::get()->getSavedValue<int>("tps", 240), 1, 1000000);
        return target;
    }
    void set(int value) {
        target = std::clamp(value, 1, 1000000);
        geode::Mod::get()->setSavedValue<int>("tps", target);
    }
}

class $modify(TpsLayer, GJBaseGameLayer) {
    struct Fields { double left = 0.0; double extra = 0.0; };

    int wantedTps() {
        auto pl = PlayLayer::get();
        return pl && static_cast<GJBaseGameLayer*>(pl) == this ? tpsctl::get() : 240;
    }

    double getModifiedDelta(float dt) {
        if (!tpsctl::active) return GJBaseGameLayer::getModifiedDelta(dt);
        if (m_resumeTimer > 0) {
            --m_resumeTimer;
            dt = 0.f;
        }
        double const step = std::min(1.f, m_gameState.m_timeWarp) / static_cast<double>(this->wantedTps());
        double const total = dt + m_fields->extra;
        double const used = std::round(total / step) * step;
        m_fields->extra = total - used;
        return used;
    }

    void update(float dt) {
        if (tpsctl::get() != 240) tpsctl::apply(true);
        else if (tpsctl::active) tpsctl::apply(false);
        if (!tpsctl::active) {
            GJBaseGameLayer::update(dt);
            return;
        }
        double const step = std::min(1.f, m_gameState.m_timeWarp) / static_cast<double>(this->wantedTps());
        double& left = m_fields->left;
        left = std::min(left + dt, std::max(std::max(1.f, g_speed) / 30.0, step * 2)); // step can be long at low TPS // after a lag spike, slow down rather than spiral
        auto const count = std::round(left / step);
        left -= count * step;
        if (count < 1) return; // below the frame rate, some frames have no physics step
        tpsctl::ticks = static_cast<float>(count);
        GJBaseGameLayer::update(static_cast<float>(count * step));
    }
};

class $modify(MacroInput, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto pl = PlayLayer::get();
        bool const ours = pl && static_cast<GJBaseGameLayer*>(pl) == this;
        // while a macro plays, nothing else may press or release jump
        if (ours && macro::replaying && macro::next < macro::playing.size() && !macro::sending &&
            button == jumpinput::jump()) return;
        if (ours && button == jumpinput::jump() && (isPlayer1 || m_levelSettings->m_twoPlayerMode))
            macro::run.push_back({m_gameState.m_levelTime, down, !isPlayer1});
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

static std::vector<TrailBox> g_steps; // one box per physics step, drawn each frame
static bool g_editorTest = false;     // an editor playtest is running

class $modify(MacroPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        GJBaseGameLayer* game = pl;
        if (!game && g_editorTest) game = LevelEditorLayer::get();
        if (game && dt > 0.f && !m_isDead && g_steps.size() < 4000 && (game->m_player1 == this || game->m_player2 == this))
            g_steps.push_back({this->getObjectRect(), game->m_player2 == this ? 1 : 0});
        if (pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            // level time advances once per physics step, whatever mod sets the TPS
            double const time = pl->m_gameState.m_levelTime;
            double const step = time - macro::lastTime;
            macro::lastTime = time;
            if (step > 0.0 && step < 1.01) macro::tps = static_cast<int>(1.0 / step + 0.5);
            if (macro::replaying) {
                if (macro::wantedTps && step > 0.0 && step < 0.05 &&
                    std::abs(macro::tps - macro::wantedTps) > macro::wantedTps / 50) {
                    macro::say(fmt::format("Macro needs {} TPS, you're at {}", macro::wantedTps, macro::tps));
                    macro::wantedTps = 0; // warn once
                }
                double const now = time + 0.25 / macro::tps;
                while (macro::next < macro::playing.size() && macro::playing[macro::next].t <= now)
                {
                    macro::sending = true;
                    auto const c = macro::playing[macro::next++];
                    // 2-player levels: each side gets only its own presses
                    if (pl->m_levelSettings->m_twoPlayerMode) pl->handleButton(c.down, jumpinput::jump(), !c.p2);
                    else jumpinput::setHold(pl, c.down);
                    macro::sending = false;
                }
            }
        }
        PlayerObject::update(dt);
    }
};

class $modify(MacroLevel, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();
        double const cut = m_gameState.m_levelTime - 0.5 / 240.0;
        auto& run = macro::run;
        while (!run.empty() && run.back().t >= cut) run.pop_back();
        for (bool p2 : {false, true}) { // respawn lets go, for each player
            auto last = std::find_if(run.rbegin(), run.rend(), [p2](auto const& c) { return c.p2 == p2; });
            if (last != run.rend() && last->down) run.push_back({cut, false, p2});
        }
        macro::next = 0;
        while (macro::next < macro::playing.size() && macro::playing[macro::next].t < cut) macro::next++;
    }
    void onQuit() {
        if (macro::recording) macro::save();
        macro::recording = macro::replaying = false;
        macro::run.clear();
        PlayLayer::onQuit();
    }
};

// Practice Music: the level's own song in practice mode (the game's "Practice
// Music Sync"), switched on from the Macro tab
class $modify(PracticeMusic, PlayLayer) {
    struct Fields { bool forced = false; bool before = false; };

    void applyMusic() {
        if (hbGet("practice-music")) {
            if (!m_fields->forced) m_fields->before = m_practiceMusicSync;
            m_fields->forced = true;
            m_practiceMusicSync = true;
        } else if (m_fields->forced) { // put the game's own choice back
            m_practiceMusicSync = m_fields->before;
            m_fields->forced = false;
        }
    }
    void togglePracticeMode(bool practice) {
        this->applyMusic();
        PlayLayer::togglePracticeMode(practice);
    }
    void resetLevel() {
        this->applyMusic();
        PlayLayer::resetLevel();
    }
};

std::string driftTest(PlayLayer* pl); // defined near predictPlan

class ModMenuWindow : public Popup {
public:
    static inline ModMenuWindow* s_instance = nullptr;

protected:
    static constexpr float W = 440.f;
    static constexpr float H = 260.f;
    static constexpr float TAB_W = 96.f;

    struct Tab {
        std::string name;
        std::vector<CCNode*> nodes;
        ButtonSprite* btn;
    };

    struct Scan {
        std::vector<GameObject*> members;
        std::vector<GameObject*> triggers;
        std::map<int, int> triggerTypes;
    };

    EditorUI* m_ui = nullptr;
    TextInput* m_input = nullptr;
    TextInput* m_trajIn = nullptr;
    TextInput* m_hbLenIn = nullptr;
    TextInput* m_hbOvIn = nullptr;
    CCLabelBMFont* m_info = nullptr;
    std::vector<Tab> m_tabs;
    std::vector<CCNode*> m_rows;
    std::vector<std::pair<int, GroupInfo>> m_groupList;
    CCLabelBMFont* m_pageLabel = nullptr;
    int m_listTab = -1;
    int m_page = 0;
    ButtonSprite* m_trajSpr = nullptr;
    CCLabelBMFont* m_trajLenLbl = nullptr;
    bool m_dragging = false;
    CCPoint m_last = {0.f, 0.f};

    bool init(EditorUI* ui) {
        if (!Popup::init(W, H)) return false;
        m_ui = ui;
        s_instance = this;
        this->setTitle("Mod Menu v6");

        // no dark overlay behind the window
        this->setOpacity(0);
        this->scheduleUpdate();

        float panelH = H - 48.f;
        float panelY = -H / 2 + 10.f + panelH / 2;
        float left = -W / 2 + 8.f;
        float contentW = W - 16.f - TAB_W - 6.f;
        this->addPanel({left + TAB_W / 2, panelY}, {TAB_W, panelH});
        this->addPanel({left + TAB_W + 6.f + contentW / 2, panelY}, {contentW, panelH});

        this->buildGroupsTab();
        this->buildListTab();
        this->buildTrajTab();
        this->buildHitboxTab();
        this->buildPathTab();
        this->buildMacroTab();
        this->selectTab(std::clamp(Mod::get()->getSavedValue<int>("last-tab", 0), 0, static_cast<int>(m_tabs.size()) - 1));
        return true;
    }

    // a closed window can outlive the tap (the popup holds a Ref), so forget it now
    void onClose(CCObject* sender) override {
        if (s_instance == this) s_instance = nullptr;
        Popup::onClose(sender);
    }

    void update(float) override {
        this->setOpacity(0);
    }

    ~ModMenuWindow() {
        if (s_instance == this) s_instance = nullptr;
    }

    // ---------- layout helpers ----------
    void addPanel(CCPoint center, CCSize size) {
        auto p = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        p->setContentSize(size);
        p->setColor({0, 0, 0});
        p->setOpacity(90);
        m_buttonMenu->addChildAtPosition(p, Anchor::Center, center);
        p->setZOrder(-5);
    }

    CCMenuItemSpriteExtra* addBtn(char const* text, CCPoint off, SEL_MenuHandler cb, float scale = 0.65f) {
        auto spr = ButtonSprite::create(text);
        spr->setScale(scale);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, cb);
        m_buttonMenu->addChildAtPosition(btn, Anchor::Center, off);
        return btn;
    }

    int addTab(char const* name) {
        int i = static_cast<int>(m_tabs.size());
        auto spr = ButtonSprite::create(name);
        spr->setScale(0.65f);
        spr->setCascadeColorEnabled(true);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(ModMenuWindow::onTab));
        btn->setTag(i);
        m_buttonMenu->addChildAtPosition(
            btn, Anchor::Center, {-W / 2 + 8.f + TAB_W / 2, 70.f - i * 34.f}
        );
        m_tabs.push_back({name, {}, spr});
        return i;
    }

    void selectTab(int index) {
        Mod::get()->setSavedValue<int>("last-tab", index);
        for (int t = 0; t < static_cast<int>(m_tabs.size()); t++) {
            bool on = (t == index);
            for (auto n : m_tabs[t].nodes) n->setVisible(on);
            m_tabs[t].btn->setColor(on ? ccc3(255, 255, 255) : ccc3(120, 120, 120));
        }
        for (auto r : m_rows) r->setVisible(false);
        if (index == m_listTab) this->rebuildList(true);
    }

    void onTab(CCObject* sender) {
        this->selectTab(static_cast<CCNode*>(sender)->getTag());
    }

    // true when the editor is open, otherwise tells the user why not
    bool needEditor() {
        if (m_ui) return true;
        m_info->setString("Open the level editor\nto use group tools.");
        return false;
    }

    // label, "-", typeable value, "+" on one row
    TextInput* numberRow(int tab, float y, CCLabelBMFont* label, int value,
                         SEL_MenuHandler cb, int step, std::function<void(int)> onType) {
        float cx = 51.f;
        auto minus = this->makeBtn("-", cb, 0.6f);
        auto plus = this->makeBtn("+", cb, 0.6f);
        minus->setTag(-step);
        plus->setTag(step);

        auto in = TextInput::create(70.f, "0");
        in->setScale(0.65f);
        in->setCommonFilter(CommonFilter::Uint);
        in->setMaxCharCount(4);
        in->setString(std::to_string(value));
        in->setCallback([onType](std::string const& s) {
            if (!s.empty()) onType(std::atoi(s.c_str()));
        });

        label->setScale(0.6f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, {cx - 90.f, y});
        m_buttonMenu->addChildAtPosition(minus, Anchor::Center, {cx - 10.f, y});
        m_mainLayer->addChildAtPosition(in, Anchor::Center, {cx + 40.f, y});
        m_buttonMenu->addChildAtPosition(plus, Anchor::Center, {cx + 90.f, y});
        for (CCNode* n : {static_cast<CCNode*>(label), static_cast<CCNode*>(minus),
                          static_cast<CCNode*>(in), static_cast<CCNode*>(plus)})
            m_tabs[tab].nodes.push_back(n);
        return in;
    }

    // ---------- the "Groups" tab ----------
    // x centres for a row of items, gap apart, centred on cx
    static std::vector<float> rowX(std::vector<float> const& w, float gap, float cx) {
        float total = gap * (w.size() - 1);
        for (auto x : w) total += x;
        std::vector<float> out;
        float cur = cx - total / 2;
        for (auto x : w) { out.push_back(cur + x / 2); cur += x + gap; }
        return out;
    }

    CCMenuItemSpriteExtra* makeBtn(char const* text, SEL_MenuHandler cb, float scale) {
        auto spr = ButtonSprite::create(text);
        spr->setScale(scale);
        return CCMenuItemSpriteExtra::create(spr, this, cb);
    }

    void buildGroupsTab() {
        int g = this->addTab("Groups");
        auto reg = [&](CCNode* n) { m_tabs[g].nodes.push_back(n); };
        float cx = 51.f; // centre of the content panel

        // row 1: input + View + Selected
        m_input = TextInput::create(90.f, "Group ID");
        m_input->setCommonFilter(CommonFilter::Uint);
        m_input->setMaxCharCount(5);
        if (int last = Mod::get()->getSavedValue<int>("last-group", 0); last > 0)
            m_input->setString(std::to_string(last));
        auto view = this->makeBtn("View", menu_selector(ModMenuWindow::onView), 0.5f);
        auto used = this->makeBtn("Selected", menu_selector(ModMenuWindow::onUseSelected), 0.5f);
        auto xs = rowX({90.f, view->getScaledContentSize().width, used->getScaledContentSize().width}, 8.f, cx);
        m_mainLayer->addChildAtPosition(m_input, Anchor::Center, {xs[0], 62.f});
        m_buttonMenu->addChildAtPosition(view, Anchor::Center, {xs[1], 62.f});
        m_buttonMenu->addChildAtPosition(used, Anchor::Center, {xs[2], 62.f});
        reg(m_input); reg(view); reg(used);

        m_info = CCLabelBMFont::create(
            m_ui ? "Type a group ID and tap View.\nLeave it empty for the whole level."
                 : "Open the level editor\nto use group tools.",
            "chatFont.fnt"
        );
        m_info->setScale(0.75f);
        m_mainLayer->addChildAtPosition(m_info, Anchor::Center, {cx, 0.f});
        reg(m_info);

        // bottom row: Select Objects / Select Triggers / Go To
        auto bo = this->makeBtn("Select Objects", menu_selector(ModMenuWindow::onSelectObjects), 0.5f);
        auto bt = this->makeBtn("Select Triggers", menu_selector(ModMenuWindow::onSelectTriggers), 0.5f);
        auto bg = this->makeBtn("Go To", menu_selector(ModMenuWindow::onGoTo), 0.5f);
        auto bx = rowX({
            bo->getScaledContentSize().width,
            bt->getScaledContentSize().width,
            bg->getScaledContentSize().width
        }, 10.f, cx);
        m_buttonMenu->addChildAtPosition(bo, Anchor::Center, {bx[0], -75.f});
        m_buttonMenu->addChildAtPosition(bt, Anchor::Center, {bx[1], -75.f});
        m_buttonMenu->addChildAtPosition(bg, Anchor::Center, {bx[2], -75.f});
        reg(bo); reg(bt); reg(bg);
    }

    int getId() {
        std::string s(m_input->getString());
        int id = s.empty() ? 0 : std::atoi(s.c_str());
        Mod::get()->setSavedValue<int>("last-group", id);
        return id;
    }

    // id > 0: that group only. id <= 0 (empty box): the whole level.
    Scan scan(int id) {
        Scan s;
        if (!m_ui) return s;
        bool all = id <= 0;
        for (auto obj : CCArrayExt<GameObject*>(m_ui->m_editorLayer->m_objects)) {
            if (!obj) continue;
            if (all || inGroup(obj, id)) s.members.push_back(obj);
            if (all ? isRealTrigger(obj) : targetsGroup(obj, id)) {
                s.triggers.push_back(obj);
                s.triggerTypes[obj->m_objectID]++;
            }
        }
        return s;
    }

    void refresh() {
        if (!this->needEditor()) return;
        int id = this->getId();
        auto s = this->scan(id);
        std::string t = (id > 0)
            ? fmt::format("Group {}\nObjects in group: {}\nTriggers targeting it: {}",
                id, s.members.size(), s.triggers.size())
            : fmt::format("Whole level\nObjects: {}\nTriggers: {}",
                s.members.size(), s.triggers.size());
        int k = 0;
        for (auto& [oid, count] : s.triggerTypes) {
            t += (k == 0 ? "\n" : (k % 3 == 0 ? ",\n" : ", "));
            t += fmt::format("{} x{}", triggerName(oid), count);
            k++;
        }
        m_info->setString(t.c_str());
    }

    // ---------- the "Channels" tab: every group in the level ----------
    static constexpr int ROWS = 5;

    void buildListTab() {
        m_listTab = this->addTab("Channels");
        int t = m_listTab;
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;

        auto prev = this->makeBtn("<", menu_selector(ModMenuWindow::onPrevPage), 0.5f);
        auto next = this->makeBtn(">", menu_selector(ModMenuWindow::onNextPage), 0.5f);
        m_pageLabel = CCLabelBMFont::create("", "bigFont.fnt");
        m_pageLabel->setScale(0.4f);
        m_buttonMenu->addChildAtPosition(prev, Anchor::Center, {cx - 95.f, -92.f});
        m_buttonMenu->addChildAtPosition(next, Anchor::Center, {cx + 95.f, -92.f});
        m_mainLayer->addChildAtPosition(m_pageLabel, Anchor::Center, {cx, -92.f});
        reg(prev); reg(next); reg(m_pageLabel);

        auto free = this->makeBtn("Next Free Group", menu_selector(ModMenuWindow::onNextFree), 0.45f);
        m_buttonMenu->addChildAtPosition(free, Anchor::Center, {cx, -73.f});
        reg(free);
    }

    void dropRows() {
        for (auto r : m_rows) r->removeFromParent();
        m_rows.clear();
    }

    void collectGroups() {
        m_groupList.clear();
        if (!m_ui) return;
        std::map<int, GroupInfo> all;
        for (auto obj : CCArrayExt<GameObject*>(m_ui->m_editorLayer->m_objects)) {
            if (!obj) continue;
            forEachGroup(obj, [&](int g) { all[g].objs++; });
            if (isRealTrigger(obj)) {
                auto eff = typeinfo_cast<EffectGameObject*>(obj);
                int g = targetOf(eff);
                int c = secondOf(eff);
                if (g > 0) all[g].triggers[obj->m_objectID]++;
                if (c > 0 && c != g) all[c].triggers[obj->m_objectID]++;
            }
        }
        m_groupList.assign(all.begin(), all.end());
    }

    void rebuildList(bool reload) {
        this->dropRows();
        if (reload) { this->collectGroups(); }
        int total = static_cast<int>(m_groupList.size());
        int pages = std::max(1, (total + ROWS - 1) / ROWS);
        m_page = std::clamp(m_page, 0, pages - 1);
        std::string label = !m_ui
            ? std::string("Open the level editor")
            : (total == 0
                ? std::string("No groups used")
                : fmt::format("Page {}/{}  ({} groups)", m_page + 1, pages, total));
        m_pageLabel->setString(label.c_str());

        float cx = 51.f, rowW = 300.f, rowH = 24.f;
        for (int i = 0; i < ROWS; i++) {
            int idx = m_page * ROWS + i;
            if (idx >= total) break;
            int gid = m_groupList[idx].first;
            auto const& info = m_groupList[idx].second;

            auto node = CCNode::create();
            node->setContentSize({rowW, rowH});
            node->setAnchorPoint({0.5f, 0.5f});

            auto bg = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
            bg->setContentSize({rowW, rowH});
            bg->setColor({0, 0, 0});
            bg->setOpacity(110);
            bg->setPosition({rowW / 2, rowH / 2});
            node->addChild(bg);

            // colour swatch with the group number, like a colour channel
            auto sw = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
            sw->setContentSize({46.f, rowH - 4.f});
            sw->setColor(groupColor(gid));
            sw->setPosition({27.f, rowH / 2});
            node->addChild(sw);

            auto num = CCLabelBMFont::create(std::to_string(gid).c_str(), "bigFont.fnt");
            num->limitLabelWidth(40.f, 0.45f, 0.2f);
            num->setPosition({27.f, rowH / 2});
            node->addChild(num);

            auto cnt = CCLabelBMFont::create(fmt::format("{} obj", info.objs).c_str(), "chatFont.fnt");
            cnt->setAnchorPoint({0.f, 0.5f});
            cnt->limitLabelWidth(40.f, 0.6f, 0.3f);
            cnt->setPosition({56.f, rowH / 2});
            node->addChild(cnt);

            std::string tr;
            int k = 0;
            for (auto const& [oid, count] : info.triggers) {
                if (k++) tr += ", ";
                tr += fmt::format("{} x{}", triggerName(oid), count);
            }
            if (tr.empty()) tr = "no triggers";
            auto trl = CCLabelBMFont::create(tr.c_str(), "chatFont.fnt");
            trl->setAnchorPoint({0.f, 0.5f});
            trl->limitLabelWidth(190.f, 0.6f, 0.3f);
            trl->setPosition({102.f, rowH / 2});
            node->addChild(trl);

            auto btn = CCMenuItemSpriteExtra::create(node, this, menu_selector(ModMenuWindow::onRow));
            btn->setTag(gid);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, 62.f - i * 28.f});
            m_rows.push_back(btn);
        }
    }

    // lowest group ID that no object uses or targets
    void onNextFree(CCObject*) {
        if (!this->needEditor()) return;
        this->collectGroups();
        int id = 1;
        for (auto const& entry : m_groupList) { // sorted by ID
            if (entry.first > id) break;
            if (entry.first == id) id++;
        }
        m_input->setString(std::to_string(id));
        this->selectTab(0);
        m_info->setString(fmt::format("Group {} is free.", id).c_str());
    }

    void onPrevPage(CCObject*) { m_page--; this->rebuildList(false); }
    void onNextPage(CCObject*) { m_page++; this->rebuildList(false); }

    // tap a row: jump to the Groups tab with that group loaded
    void onRow(CCObject* sender) {
        int gid = static_cast<CCNode*>(sender)->getTag();
        m_input->setString(std::to_string(gid));
        this->selectTab(0);
        this->refresh();
    }

    // ---------- the "Trajectory" tab ----------
    void buildTrajTab() {
        int t = this->addTab("Trajectory");
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;

        m_trajSpr = ButtonSprite::create(g_trajOn ? "Trajectory: ON" : "Trajectory: OFF");
        m_trajSpr->setScale(0.6f);
        auto tog = CCMenuItemSpriteExtra::create(m_trajSpr, this, menu_selector(ModMenuWindow::onTrajToggle));
        m_buttonMenu->addChildAtPosition(tog, Anchor::Center, {cx, 66.f});
        reg(tog);


        auto note = CCLabelBMFont::create(
            "Green: keep holding  Red: let go\nLine stops at the screen edge.\nFollows the game's step size.", "chatFont.fnt"
        );
        note->setScale(0.6f);
        m_mainLayer->addChildAtPosition(note, Anchor::Center, {cx, 6.f});
        reg(note);

        m_trajLenLbl = CCLabelBMFont::create(lenText().c_str(), "chatFont.fnt");
        m_trajIn = this->numberRow(t, -38.f, m_trajLenLbl, g_trajLen,
            menu_selector(ModMenuWindow::onTrajLen), 30, [this](int v) {
                g_trajLen = std::clamp(v, 30, 1200);
                Mod::get()->setSavedValue<int>("traj-len", g_trajLen);
                m_trajLenLbl->setString(lenText().c_str());
            });

    }

    // ---------- the "Hitbox" tab ----------
    CCLabelBMFont* m_hbLenLbl = nullptr;
    CCLabelBMFont* m_hbOvLbl = nullptr;

    static std::string hbText(int i) {
        return fmt::format("{}: {}", HB_NAMES[i], hbGet(HB_KEYS[i]) ? "ON" : "OFF");
    }

    void buildHitboxTab() {
        int t = this->addTab("Hitbox");
        auto reg = [&](CCNode* n) { m_tabs[t].nodes.push_back(n); };
        float cx = 51.f;
        // 6 toggles: Player, Inner, Trail, Blocks, Infinite Trail, Optimize
        for (int i = 0; i < HB_COUNT; i++) {
            auto btn = this->makeBtn(hbText(i).c_str(), menu_selector(ModMenuWindow::onHbToggle), 0.5f);
            btn->setTag(i);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {cx, 82.f - i * 20.f});
            reg(btn);
        }
        m_hbLenLbl = CCLabelBMFont::create(hbLenText().c_str(), "chatFont.fnt");
        m_hbLenIn = this->numberRow(t, -68.f, m_hbLenLbl, hbTrailLen(),
            menu_selector(ModMenuWindow::onHbLen), 30, [](int v) {
                Mod::get()->setSavedValue<int>("hb-len", std::clamp(v, 30, 480));
            });

        // how many boxes may overlap (used by Optimize)
        m_hbOvLbl = CCLabelBMFont::create("Overlap (0-20)", "chatFont.fnt");
        m_hbOvIn = this->numberRow(t, -92.f, m_hbOvLbl, hbOverlap(),
            menu_selector(ModMenuWindow::onHbOverlap), 1, [](int v) {
                Mod::get()->setSavedValue<int>("hb-overlap", std::clamp(v, 0, 20));
            });
    }

    void onHbOverlap(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        Mod::get()->setSavedValue<int>("hb-overlap", std::clamp(hbOverlap() + d, 0, 20));
        m_hbOvIn->setString(std::to_string(hbOverlap()));
    }

    void onHbToggle(CCObject* sender) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        int i = btn->getTag();
        Mod::get()->setSavedValue<bool>(HB_KEYS[i], !hbGet(HB_KEYS[i]));
        static_cast<ButtonSprite*>(btn->getNormalImage())->setString(hbText(i).c_str());
        // Infinite Trail changes what the length label says
        m_hbLenLbl->setString(hbLenText().c_str());
    }

    void onHbLen(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        Mod::get()->setSavedValue<int>("hb-len", std::clamp(hbTrailLen() + d, 30, 480));
        m_hbLenLbl->setString(hbLenText().c_str());
        m_hbLenIn->setString(std::to_string(hbTrailLen()));
    }

    void onTrajToggle(CCObject*) {
        g_trajOn = !g_trajOn;
        Mod::get()->setSavedValue<bool>("traj-on", g_trajOn);
        m_trajSpr->setString(g_trajOn ? "Trajectory: ON" : "Trajectory: OFF");
    }

    void onTrajLen(CCObject* sender) {
        int d = static_cast<CCNode*>(sender)->getTag();
        g_trajLen = std::clamp(g_trajLen + d, 30, 1200);
        Mod::get()->setSavedValue<int>("traj-len", g_trajLen);
        m_trajLenLbl->setString(lenText().c_str());
        m_trajIn->setString(std::to_string(g_trajLen));
    }

    // ---------- the "Macro" tab ----------
    TextInput* m_macroName = nullptr;
    TextInput* m_tpsIn = nullptr;

    void checkTps() {
        if (tpsctl::get() != 240 && !tpsctl::apply(true)) {
            tpsctl::set(240);
            m_tpsIn->setString("240");
            macro::say("TPS failed: turn off other TPS mods and restart");
        }
    }
    void onTps(CCObject* sender) {
        tpsctl::set(tpsctl::get() + sender->getTag());
        m_tpsIn->setString(std::to_string(tpsctl::get()));
        this->checkTps();
    }
    bool m_confirmDelete = false;

    static char const* recordText() { return macro::recording ? "Stop and Save" : "Record"; }
    static char const* playText() { return macro::replaying ? "Stop Playing" : "Play"; }

    void buildMacroTab() {
        int t = this->addTab("Macro");
        float cx = 51.f;
        macro::migrate();
        m_tpsIn = this->numberRow(t, 64.f, CCLabelBMFont::create(fmt::format("Real TPS\n{}", macro::tps).c_str(), "bigFont.fnt"), tpsctl::get(),
            menu_selector(ModMenuWindow::onTps), 60, [this](int v) {
                tpsctl::set(v);
                this->checkTps();
            });
        m_tpsIn->setMaxCharCount(7);
        m_macroName = TextInput::create(170.f, "name");
        // the "Name" preset drops typed numbers, so list what is allowed
        m_macroName->setFilter("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-");
        m_macroName->setMaxCharCount(20);
        m_macroName->setString(macro::name);
        m_macroName->setCallback([this](std::string const& s) {
            m_confirmDelete = false; // a different name needs its own confirmation
            if (!s.empty()) macro::name = s;
        });
        m_mainLayer->addChildAtPosition(m_macroName, Anchor::Center, {cx, 32.f});
        m_tabs[t].nodes.push_back(m_macroName);
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.6f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, y});
            m_tabs[t].nodes.push_back(btn);
        };
        add("<", menu_selector(ModMenuWindow::onMacroPrev), cx - 110.f, 32.f);
        add(">", menu_selector(ModMenuWindow::onMacroNext), cx + 110.f, 32.f);
        add(recordText(), menu_selector(ModMenuWindow::onMacroRecord), cx - 60.f, 4.f);
        add(playText(), menu_selector(ModMenuWindow::onMacroPlay), cx + 60.f, 4.f);
        add("New", menu_selector(ModMenuWindow::onMacroNew), cx - 55.f, -22.f);
        add("Delete", menu_selector(ModMenuWindow::onMacroDelete), cx + 55.f, -22.f);

        auto speedLbl = CCLabelBMFont::create("Speedhack", "bigFont.fnt");
        speedLbl->setScale(0.35f);
        m_mainLayer->addChildAtPosition(speedLbl, Anchor::Center, {cx - 55.f, -48.f});
        m_tabs[t].nodes.push_back(speedLbl);
        auto speedIn = TextInput::create(80.f, "1.0");
        speedIn->setScale(0.65f);
        speedIn->setFilter("0123456789.");
        speedIn->setMaxCharCount(20);
        speedIn->setString(fmt::format("{}", g_speed));
        speedIn->setCallback([](std::string const& s) {
            float const v = std::strtof(s.c_str(), nullptr);
            if (v <= 0.f) return; // still typing, e.g. "0."
            g_speed = v;
            Mod::get()->setSavedValue<double>("speedhack", g_speed);
        });
        m_mainLayer->addChildAtPosition(speedIn, Anchor::Center, {cx + 35.f, -48.f});
        m_tabs[t].nodes.push_back(speedIn);
        auto pair = [&](char const* text, SEL_MenuHandler cb, float x) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, -74.f});
            m_tabs[t].nodes.push_back(btn);
        };
        pair(stepperText(), menu_selector(ModMenuWindow::onStepper), cx - 75.f);
        pair(musicText(), menu_selector(ModMenuWindow::onMusic), cx + 75.f);

        auto stepsLbl = CCLabelBMFont::create("Steps per click", "bigFont.fnt");
        stepsLbl->setScale(0.35f);
        m_mainLayer->addChildAtPosition(stepsLbl, Anchor::Center, {cx - 55.f, -100.f});
        m_tabs[t].nodes.push_back(stepsLbl);
        auto stepsIn = TextInput::create(80.f, "1");
        stepsIn->setScale(0.65f);
        stepsIn->setCommonFilter(CommonFilter::Uint);
        stepsIn->setMaxCharCount(9);
        stepsIn->setString(std::to_string(g_stepCount));
        stepsIn->setCallback([](std::string const& s) {
            int const v = std::atoi(s.c_str());
            if (v <= 0) return;
            g_stepCount = v;
            Mod::get()->setSavedValue<int>("step-count", v);
        });
        m_mainLayer->addChildAtPosition(stepsIn, Anchor::Center, {cx + 55.f, -100.f});
        m_tabs[t].nodes.push_back(stepsIn);
    }

    static char const* stepperText() { return g_stepper ? "Frame Stepper: ON" : "Frame Stepper: OFF"; }
    static char const* musicText() { return hbGet("practice-music") ? "Practice Music: ON" : "Practice Music: OFF"; }
    void onMusic(CCObject* sender) {
        Mod::get()->setSavedValue<bool>("practice-music", !hbGet("practice-music"));
        relabel(sender, musicText());
        if (PlayLayer::get()) macro::say("Restart the level to hear the change");
    }
    void onStepper(CCObject* sender) {
        g_stepper = !g_stepper;
        g_frozen = g_stepper;
        g_stepsLeft = 0;
        relabel(sender, stepperText());
    }

    void stepMacro(int by) {
        auto all = macro::slots();
        int const n = static_cast<int>(all.size());
        auto it = std::find(all.begin(), all.end(), macro::name);
        int i = it == all.end() ? 0 : (static_cast<int>(it - all.begin()) + by + n) % n;
        macro::name = all[i];
        m_macroName->setString(macro::name);
        m_confirmDelete = false;
        macro::say(macro::name + (macro::exists(macro::name) ? " (saved)" : " (empty)"));
    }
    void onMacroNew(CCObject*) {
        if (macro::recording) return macro::say("Stop recording first");
        macro::name = macro::freeName();
        m_macroName->setString(macro::name);
        m_confirmDelete = false;
        macro::say(macro::name + " is ready. Tap Record");
    }
    void onMacroPrev(CCObject*) { this->stepMacro(-1); }
    void onMacroNext(CCObject*) { this->stepMacro(1); }
    void onMacroRecord(CCObject* sender) {
        macro::record();
        relabel(sender, recordText());
    }
    void onMacroPlay(CCObject* sender) {
        macro::play();
        relabel(sender, playText());
    }
    void onMacroDelete(CCObject*) {
        m_confirmDelete = !m_confirmDelete;
        if (m_confirmDelete) return macro::say("Tap Delete again to delete " + macro::name);
        macro::remove();
    }

    // ---------- the "Pathfinder" tab ----------
    TextInput* m_speedIn = nullptr;

    static char const* trackText() {
        return hbGet("pf-on") ? "Tracker: ON" : "Tracker: OFF";
    }

    static void relabel(CCObject* sender, char const* text) {
        auto btn = static_cast<CCMenuItemSpriteExtra*>(sender);
        static_cast<ButtonSprite*>(btn->getNormalImage())->setString(text);
    }

    CCMenuItemSpriteExtra* m_botBtn = nullptr;
    CCMenuItemSpriteExtra* m_treeBtn = nullptr;

    // turning one bot on turns the other off, so update both labels
    void refreshBots() {
        relabel(m_botBtn, bot::text());
        relabel(m_treeBtn, tree::text());
    }

    void buildPathTab() {
        int t = this->addTab("Pathfinder");
        float cx = 51.f, left = cx - 75.f, right = cx + 75.f;
        auto add = [&](char const* text, SEL_MenuHandler cb, float x, float y) {
            auto btn = this->makeBtn(text, cb, 0.5f);
            m_buttonMenu->addChildAtPosition(btn, Anchor::Center, {x, y});
            m_tabs[t].nodes.push_back(btn);
            return btn;
        };
        m_botBtn = add(bot::text(), menu_selector(ModMenuWindow::onBot), left, 72.f);
        m_treeBtn = add(tree::text(), menu_selector(ModMenuWindow::onTree), right, 72.f);
        auto label = CCLabelBMFont::create("Speed (1-20)", "chatFont.fnt");
        m_speedIn = this->numberRow(t, 42.f, label, bot::speed(),
            menu_selector(ModMenuWindow::onSpeed), 1, [](int v) {
                bot::setSpeed(v);
            });
        add(bot::methodText(), menu_selector(ModMenuWindow::onMethod), left, 12.f);
        add(bot::boostText(), menu_selector(ModMenuWindow::onBoost), right, 12.f);
        add(bot::spreadText(), menu_selector(ModMenuWindow::onSpread), left, -16.f);
        add(bot::swarmText(), menu_selector(ModMenuWindow::onSwarm), right, -16.f);
        add(trackText(), menu_selector(ModMenuWindow::onTracker), left, -44.f);
        add("Drift Test", menu_selector(ModMenuWindow::onDriftTest), right, -44.f);
        add("Copy Learned", menu_selector(ModMenuWindow::onCopyLearned), cx, -72.f);
    }

    void onTree(CCObject*) {
        tree::toggle();
        this->refreshBots();
    }

    void onDriftTest(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_player1 || pl->m_player1->m_isDead || bot::isOn() ||
            pl->m_gameState.m_isDualMode) {
            Notification::create("Play a level, bot off, not in dual", NotificationIcon::Info, 2.f)->show();
            return;
        }
        auto text = driftTest(pl);
        utils::clipboard::write(text);
        FLAlertLayer::create("Drift Test", text, "OK")->show();
    }

    void onCopyLearned(CCObject*) {
        auto text = learnedText();
        if (text.empty()) {
            Notification::create("Nothing learned yet", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        utils::clipboard::write(text);
        Notification::create("Learned data copied", NotificationIcon::Success, 1.5f)->show();
    }

    void onTracker(CCObject* sender) {
        Mod::get()->setSavedValue<bool>("pf-on", !hbGet("pf-on"));
        relabel(sender, trackText());
    }

    void onBot(CCObject*) {
        bot::toggle();
        this->refreshBots();
    }

    void onSpeed(CCObject* sender) {
        bot::setSpeed(bot::speed() + static_cast<CCNode*>(sender)->getTag());
        m_speedIn->setString(std::to_string(bot::speed()));
    }

    void onMethod(CCObject* sender) {
        bot::toggleMethod();
        relabel(sender, bot::methodText());
    }

    void onSwarm(CCObject* sender) {
        bot::toggleSwarm();
        relabel(sender, bot::swarmText());
    }

    void onSpread(CCObject* sender) {
        bot::toggleSpread();
        relabel(sender, bot::spreadText());
    }

    void onBoost(CCObject* sender) {
        bot::toggleBoost();
        relabel(sender, bot::boostText());
    }

    void selectList(std::vector<GameObject*> const& list, char const* what) {
        if (list.empty()) {
            m_info->setString("Nothing to select.");
            return;
        }
        auto arr = CCArray::create();
        for (auto o : list) arr->addObject(o);
        m_ui->deselectAll();
        m_ui->selectObjects(arr, true);
        int got = 0;
        if (auto sel = m_ui->getSelectedObjects()) got = sel->count();
        m_info->setString(fmt::format("Found {} {}\nSelected {}", list.size(), what, got).c_str());
    }

    // View = select the group, jump to it and close the menu
    void onView(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        if (id > 0) {
            this->viewGroup(id);
            return;
        }
        // empty box: ask before selecting everything
        Ref<ModMenuWindow> self = this;
        geode::createQuickPopup(
            "Select All?", "No group ID entered.\nSelect the <cy>whole level</c>?",
            "Cancel", "Select All",
            [self](auto, bool yes) {
                // skip if the menu was closed in the meantime
                if (yes && s_instance == self.data()) self->viewGroup(0);
            }
        );
    }

    void viewGroup(int id) {
        auto s = this->scan(id);
        auto& list = s.members.empty() ? s.triggers : s.members;
        if (list.empty()) {
            m_info->setString("Nothing in that group.");
            return;
        }
        auto arr = CCArray::create();
        for (auto o : list) arr->addObject(o);
        m_ui->deselectAll();
        m_ui->selectObjects(arr, true);
        this->focusOn(list);
        std::string msg = (id > 0)
            ? fmt::format("Group {}: {} objects, {} triggers", id, s.members.size(), s.triggers.size())
            : fmt::format("Whole level: {} objects, {} triggers", s.members.size(), s.triggers.size());
        Notification::create(msg, NotificationIcon::Success, 1.5f)->show();
        this->closeWindow();
    }

    void onSelectObjects(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        this->selectList(this->scan(id).members, "objects");
    }

    void onSelectTriggers(CCObject*) {
        if (!this->needEditor()) return;
        int id = this->getId();
        this->selectList(this->scan(id).triggers, "triggers");
    }

    // fills the box with the lowest group id of whatever is selected
    void onUseSelected(CCObject*) {
        if (!this->needEditor()) return;
        std::vector<GameObject*> picked;
        if (auto sel = m_ui->getSelectedObjects()) {
            for (auto obj : CCArrayExt<GameObject*>(sel)) picked.push_back(obj);
        }
        if (picked.empty() && m_ui->m_selectedObject) picked.push_back(m_ui->m_selectedObject);

        // a selected trigger gives the group it targets (lowest one),
        // anything else gives the lowest group it is in
        int trigId = 0, groupId = 0;
        for (auto obj : picked) {
            if (!obj) continue;
            if (isRealTrigger(obj)) {
                auto eff = typeinfo_cast<EffectGameObject*>(obj);
                int g = targetOf(eff);
                if (g > 0 && (trigId == 0 || g < trigId)) trigId = g;
            }
            forEachGroup(obj, [&](int g) {
                if (groupId == 0 || g < groupId) groupId = g;
            });
        }
        int startId = trigId > 0 ? trigId : groupId;
        if (startId <= 0) {
            m_info->setString("Select an object or trigger\nthat has a group first.");
            return;
        }
        m_input->setString(std::to_string(startId));
        this->refresh();
    }

    // zoom + scroll the editor so everything in the list is on screen
    void focusOn(std::vector<GameObject*> const& list) {
        if (!m_ui) return;
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (auto o : list) {
            auto p = o->getPosition();
            minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
            minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        }
        auto win = CCDirector::get()->getWinSize();
        float w = (maxX - minX) + 120.f;
        float h = (maxY - minY) + 120.f;
        float zoom = std::clamp(std::min(win.width / w, win.height / h), 0.2f, 1.5f);
        auto layer = m_ui->m_editorLayer->m_objectLayer;
        layer->setScale(zoom);
        layer->setPosition({
            win.width / 2 - (minX + maxX) / 2 * zoom,
            win.height / 2 - (minY + maxY) / 2 * zoom
        });
    }

    void onGoTo(CCObject*) {
        if (!this->needEditor()) return;
        auto s = this->scan(this->getId());
        auto& list = s.members.empty() ? s.triggers : s.members;
        if (list.empty()) {
            m_info->setString("Nothing in that group.");
            return;
        }
        this->focusOn(list);
    }

    // ---------- dragging the window ----------
    CCRect windowRect() {
        CCNode* bg = m_bgSprite;
        auto size = bg->getContentSize();
        auto a = bg->convertToWorldSpace({0.f, 0.f});
        auto b = bg->convertToWorldSpace({size.width, size.height});
        return CCRect(a.x, a.y, b.x - a.x, b.y - a.y);
    }

    void clampToScreen() {
        auto win = CCDirector::get()->getWinSize();
        auto r = this->windowRect();
        float minX = r.origin.x, maxX = r.origin.x + r.size.width;
        float minY = r.origin.y, maxY = r.origin.y + r.size.height;
        float dx = 0.f, dy = 0.f;
        if (minX < 0.f) dx = -minX;
        if (maxX > win.width) dx = win.width - maxX;
        if (minY < 0.f) dy = -minY;
        if (maxY > win.height) dy = win.height - maxY;
        auto pos = m_mainLayer->getPosition();
        m_mainLayer->setPosition({pos.x + dx, pos.y + dy});
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        auto p = touch->getLocation();
        auto r = this->windowRect();
        // touches outside the window go through
        if (!r.containsPoint(p)) return false;
        float top = r.origin.y + r.size.height;
        m_dragging = p.y > top - 36.f;
        m_last = p;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_dragging) return;
        auto p = touch->getLocation();
        auto pos = m_mainLayer->getPosition();
        m_mainLayer->setPosition({pos.x + (p.x - m_last.x), pos.y + (p.y - m_last.y)});
        m_last = p;
        this->clampToScreen();
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override { m_dragging = false; }
    void ccTouchCancelled(CCTouch*, CCEvent*) override { m_dragging = false; }

public:
    void closeWindow() { this->onClose(nullptr); }

    static ModMenuWindow* create(EditorUI* ui) {
        auto ret = new ModMenuWindow();
        if (ret->init(ui)) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

static void toggleMenu() {
    if (ModMenuWindow::s_instance) {
        ModMenuWindow::s_instance->closeWindow();
        return;
    }
    if (auto w = ModMenuWindow::create(currentEditorUI())) w->show();
}

// ---------------------------------------------------------------
// The floating icon: drag it anywhere, tap it to open/close the menu.
// Its position is remembered.
// ---------------------------------------------------------------
class FloatingIcon : public CCLayer {
protected:
    CCPoint m_start = {0.f, 0.f};
    CCPoint m_last = {0.f, 0.f};
    bool m_down = false;
    bool m_dragged = false;
    std::function<void()> m_onTap;

    bool init(std::function<void()> onTap) {
        if (!CCLayer::init()) return false;
        m_onTap = std::move(onTap);

        auto spr = CCScale9Sprite::create("square02b_001.png", {0.f, 0.f, 80.f, 80.f});
        spr->setContentSize({40.f, 28.f});
        spr->setColor({60, 200, 60});
        auto size = spr->getContentSize();
        this->setContentSize(size);
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({0.5f, 0.5f});
        spr->setPosition({size.width / 2, size.height / 2});
        this->addChild(spr);

        auto lbl = CCLabelBMFont::create("Mod", "bigFont.fnt");
        lbl->setScale(0.45f);
        lbl->setPosition({size.width / 2, size.height / 2});
        this->addChild(lbl);

        auto win = CCDirector::get()->getWinSize();
        float x = Mod::get()->getSavedValue<float>("icon-x", win.width - 30.f);
        float y = Mod::get()->getSavedValue<float>("icon-y", win.height - 120.f);
        this->setPosition({x, y});
        this->clampToScreen();

        this->setTouchEnabled(true);
        return true;
    }

    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, -505, true);
    }

    void clampToScreen() {
        auto win = CCDirector::get()->getWinSize();
        auto size = this->getContentSize();
        float hx = size.width / 2 + 4.f;
        float hy = size.height / 2 + 4.f;
        auto pos = this->getPosition();
        this->setPosition({
            std::clamp(pos.x, hx, win.width - hx),
            std::clamp(pos.y, hy, win.height - hy)
        });
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->isVisible()) return false;
        auto local = this->convertToNodeSpace(touch->getLocation());
        auto size = this->getContentSize();
        CCRect hit(-6.f, -6.f, size.width + 12.f, size.height + 12.f);
        if (!hit.containsPoint(local)) return false;
        m_down = true;
        m_dragged = false;
        m_start = touch->getLocation();
        m_last = m_start;
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        if (!m_down) return;
        auto p = touch->getLocation();
        if (!m_dragged) {
            float dx = p.x - m_start.x;
            float dy = p.y - m_start.y;
            if (dx * dx + dy * dy < 64.f) return; // small wiggles still count as a tap
            m_dragged = true;
            m_last = p;
        }
        auto pos = this->getPosition();
        this->setPosition({pos.x + (p.x - m_last.x), pos.y + (p.y - m_last.y)});
        m_last = p;
        this->clampToScreen();
    }

    void ccTouchEnded(CCTouch*, CCEvent*) override {
        if (!m_down) return;
        m_down = false;
        if (m_dragged) {
            auto pos = this->getPosition();
            Mod::get()->setSavedValue<float>("icon-x", pos.x);
            Mod::get()->setSavedValue<float>("icon-y", pos.y);
        } else if (m_onTap) {
            m_onTap();
        }
    }

    void ccTouchCancelled(CCTouch*, CCEvent*) override {
        m_down = false;
    }

public:
    static FloatingIcon* create(std::function<void()> onTap) {
        auto ret = new FloatingIcon();
        if (ret->init(std::move(onTap))) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

// ---------------------------------------------------------------
// One icon for the whole game. We own it (retain) and move it into
// every scene that opens: main menu, levels, editor, pause, etc.
// ---------------------------------------------------------------
static FloatingIcon* s_icon = nullptr;

// defaults to ON if the setting doesn't exist, so the icon always shows
// The setting only hides it in the editor: it is the only way to open the menu
static bool iconWanted(CCNode* scene) {
    auto mod = Mod::get();
    if (!mod->hasSetting("show-group-button") || mod->getSettingValue<bool>("show-group-button")) return true;
    return !scene || !scene->getChildByType<LevelEditorLayer>(0);
}

static void attachIcon(CCScene* scene) {
    if (!s_icon || !scene) return;
    if (s_icon->getParent() == scene) return;
    s_icon->removeFromParentAndCleanup(false);
    scene->addChild(s_icon, 10000);
}

static void ensureIcon(CCScene* scene) {
    if (!s_icon) {
        s_icon = FloatingIcon::create([]() { toggleMenu(); });
        if (!s_icon) return;
        s_icon->retain();
        s_icon->setID("floating-icon"_spr);

        if (Mod::get()->hasSetting("show-group-button")) {
            listenForSettingChanges<bool>("show-group-button", [](bool) {
                if (s_icon) s_icon->setVisible(iconWanted(s_icon->getParent()));
            });
        }
    }
    s_icon->setVisible(iconWanted(scene));
    attachIcon(scene);
}

// every scene change carries the icon along
class $modify(IconDirector, CCDirector) {
    void willSwitchToScene(CCScene* scene) {
        CCDirector::willSwitchToScene(scene);
        ensureIcon(scene);
    }
};

// make sure it exists as soon as the main menu shows
class $modify(IconMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        ensureIcon(CCDirector::get()->getRunningScene());
        return true;
    }
};

// ---------------------------------------------------------------
// Trajectory: copy the real player into a hidden "fake" player, run
// the game's own movement + collision code forward on the copy, and
// draw where it ends up. Two paths: holding and not holding.
// ---------------------------------------------------------------
// what each orb / pad did to the real player, so predictions can copy it
struct Boost { double yVel; bool flips; };
static std::map<int, Boost> g_learned;
// values shipped with the mod: paste lines from "Copy Learned" in here
static std::map<int, Boost> const BAKED = {
    {3500, {16, false}},
    {3501, {12.8, false}},
    {3502, {16, false}},
    {3504, {16, false}},
    {3506, {9.6, false}},
    {3507, {7.680000305175781, false}},
    {3510, {16, false}},
    {3512, {9.600000381469727, false}},
    {3600, {11.23, false}},
    {3601, {8.944, false}},
    {3602, {11.23, false}},
    {3603, {8.984, false}},
    {3604, {11.23, false}},
    {3606, {7.860999866127968, false}},
    {3607, {6.2888, false}},
    {3610, {10.107, false}},
    {3611, {8.05, false}},
    {3612, {7.860999866127968, false}},
    {3613, {6.288799892902374, false}},
    {3614, {6.738000267744065, false}},
    {8400, {-4.492, true}},
    {8401, {-3.5935, true}},
    {8402, {-4.492, true}},
    {8403, {-3.5935, true}},
    {8404, {-4.492, true}},
    {8405, {-3.5775, true}},
    {8406, {-3.144399946451187, true}},
    {8407, {-2.37895, true}},
    {8410, {-4.492, true}},
    {8411, {-3.5775, true}},
    {8412, {-3.197599945545196, true}},
    {8413, {-2.515449957162142, true}},
    {8414, {-2.6952001070976257, true}},
    {8415, {-2.1561000856757166, true}},
    {14000, {10.4, false}},
    {14001, {8.32, false}},
    {14002, {5.6, false}},
    {14004, {6.4, false}},
    {14006, {6.72, false}},
    {14007, {5.376000213623048, false}},
    {14008, {10.4, false}},
    {14010, {10.4, false}},
    {14012, {6.720000267028809, false}},
    {14013, {5.376, false}},
    {14100, {8.086, false}},
    {14101, {6.468, false}},
    {14102, {4.155, false}},
    {14103, {3.324, false}},
    {14104, {4.717, false}},
    {14105, {3.8369999999999997, false}},
    {14106, {6.052899896919728, false}},
    {14107, {4.842599917531014, false}},
    {14110, {8.086, false}},
    {14111, {6.468, false}},
    {14112, {5.660199903607369, false}},
    {14114, {4.851600192785264, false}},
    {102200, {11.23, true}},
    {102201, {8.984, true}},
    {102202, {7.826, true}},
    {102203, {6.261, true}},
    {102204, {11.23, true}},
    {102205, {8.984, true}},
    {102206, {7.860999866127968, true}},
    {102207, {6.288799892902374, true}},
    {102208, {11.23, true}},
    {102210, {11.23, true}},
    {102211, {8.944, true}},
    {102212, {7.860999866127968, true}},
    {102214, {6.738000267744065, true}},
    {102215, {5.390400214195251, true}},
    {133000, {-15, false}},
    {133001, {-15, false}},
    {133002, {-14, false}},
    {133004, {-11.2, false}},
    {133005, {-11.2, false}},
    {133006, {-15, false}},
    {133007, {-15, false}},
    {133010, {-15, false}},
    {133011, {-15, false}},
    {133012, {-16.5, false}},
    {133013, {-16.5, false}},
    {133014, {-14, false}},
    {133015, {-14, false}},
    {133200, {20, false}},
    {133201, {16, false}},
    {133202, {10.08, false}},
    {133204, {9.6, false}},
    {133205, {12.544, false}},
    {133207, {9.6, false}},
    {133210, {20, false}},
    {133211, {16, false}},
    {133212, {12.000000476837158, false}},
    {133213, {9.600000381469727, false}},
    {133300, {15.497, false}},
    {133301, {12.343, false}},
    {133302, {11.23, false}},
    {133304, {11.455, false}},
    {133305, {12.218, false}},
    {133306, {10.4867, false}},
    {133307, {8.5694, false}},
    {133310, {13.594, false}},
    {175100, {-0, true}},
    {175101, {-2.98, true}},
    {175102, {0.1955, true}},
    {175103, {-2.481, true}},
    {175104, {-0, true}},
    {175105, {0.202, true}},
    {175106, {0.258, true}},
    {175107, {3.8215, true}},
    {175110, {0.341, true}},
    {175111, {-0.0035, true}},
    {175112, {0.097, true}},
    {175114, {0.2925, true}},
    {175115, {0.535, true}},
    {300400, {-1, false}},
    {300401, {-1, false}},
    {300402, {-1, true}},
    {300405, {-1, false}},
    {300406, {-1, false}},
    {300407, {-1, false}},
    {300410, {-1, true}},
    {300412, {-1, true}},
    {300413, {-1, true}},
    {300414, {-1, false}},
    {300500, {-1, true}},
    {300501, {-1, true}},
    {300510, {-1, false}},
    {300512, {-1, true}},
    {300513, {-1, true}},
    {300514, {-1, true}},
    {302700, {-0.539, true}},
};

// spider orb and pad teleport, which a speed change can't copy
static bool teleports(int id) { return id == 3004 || id == 3005; }

static void loadBoosts();
static std::string learnedText() {
    loadBoosts();
    // orbs and pads: only what isn't already shipped in BAKED
    std::string orbs;
    for (auto const& [key, b] : g_learned) {
        auto it = BAKED.find(key);
        if (it != BAKED.end() && it->second.yVel == b.yVel && it->second.flips == b.flips) continue;
        orbs += fmt::format("    {{{}, {{{}, {}}}}},\n", key, b.yVel, b.flips);
    }
    // the route: every input of this attempt, with the parts that died cut off
    std::string route, perfect;
    bool held[2] = {false, false};
    for (auto const& c : macro::run) {
        int const who = c.p2 ? 1 : 0;
        if (held[who] == c.down) continue; // nothing changed
        held[who] = c.down;
        route += fmt::format("{:.6f} {}\n", c.t, (c.down ? 1 : 0) + (c.p2 ? 2 : 0));
        if (c.down && bot::framePerfect(c.t, c.p2))
            perfect += fmt::format("P{} at {:.4f}s\n", who + 1, c.t);
    }
    if (route.empty() && orbs.empty()) return "";
    auto pl = PlayLayer::get();
    std::string out = fmt::format("=== LEARNED{} ===\n",
        pl && pl->m_level ? fmt::format(": {}", std::string(pl->m_level->m_levelName)) : std::string());
    out += "\n--- route (macro format) ---\n";
    out += route.empty() ? std::string("none\n") : fmt::format("tps {}\n{}", macro::tps, route);
    out += "\n--- frame perfects ---\n" + (perfect.empty() ? std::string("none found\n") : perfect);
    out += "\n--- new orbs and pads ---\n" + (orbs.empty() ? std::string("none\n") : orbs);
    return out;
}

static void loadBoosts() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    g_learned = BAKED; // what the phone has learned itself wins
    std::istringstream in(utils::file::readString((Mod::get()->getSaveDir() / "boosts.txt").string()).unwrapOr(""));
    int key; double vel; bool flips;
    while (in >> key >> vel >> flips) g_learned[key] = {vel, flips};
}

static void saveBoosts() {
    std::ostringstream out;
    for (auto const& [key, b] : g_learned) out << key << ' ' << b.yVel << ' ' << b.flips << '\n';
    (void)utils::file::writeString((Mod::get()->getSaveDir() / "boosts.txt").string(), out.str());
}

static int boostKey(PlayerObject* p, GameObject* obj) {
    int mode = p->m_isShip ? 1 : p->m_isBird ? 2 : p->m_isBall ? 3 : p->m_isDart ? 4
        : p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0;
    return obj->m_objectID * 100 + mode * 2 + (p->m_vehicleSize < 1.f ? 1 : 0);
}

static void learnBoost(PlayerObject* p, GameObject* obj, double oldY, bool oldFlip) {
    bool flips = p->m_isUpsideDown != oldFlip;
    if (!flips && p->m_yVelocity == oldY) return; // nothing happened
    loadBoosts();
    // stored as if gravity were normal
    Boost b{p->m_isUpsideDown ? -p->m_yVelocity : p->m_yVelocity, flips};
    int key = boostKey(p, obj);
    auto it = g_learned.find(key);
    if (it != g_learned.end() && it->second.yVel == b.yVel && it->second.flips == b.flips) return;
    bool isNew = it == g_learned.end();
    g_learned[key] = b;
    saveBoosts();
    if (isNew) {
        log::info("learned boost: object {} (key {}) yVel {} flips {}", obj->m_objectID, key, b.yVel, b.flips);
        Notification::create(fmt::format("Bot learned object {}", obj->m_objectID),
            NotificationIcon::Success, 0.8f)->show();
    }
}

// only changes the hidden player's movement, never touches the object
static bool applyBoost(PlayerObject* p, GameObject* obj) {
    loadBoosts();
    auto it = g_learned.find(boostKey(p, obj));
    if (teleports(obj->m_objectID) || it == g_learned.end()) return false;
    if (it->second.flips) p->flipGravity(!p->m_isUpsideDown, true);
    p->m_yVelocity = p->m_isUpsideDown ? -it->second.yVel : it->second.yVel;
    p->m_isOnGround = false;
    return true;
}

// record the real step, so TPS mods and time warp are followed
class $modify(TrajectoryPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (pl && pl->m_player1 == this && dt > 0.f) {
            g_realDt = dt;
        }
        PlayerObject::update(dt);
    }

    // no effects from the simulated player
    void playBumpEffect(int type, GameObject* obj) {
        if (!g_simulating) PlayerObject::playBumpEffect(type, obj);
    }

    void spawnCircle() {
        if (!g_simulating) PlayerObject::spawnCircle();
    }

    void ringJump(RingObject* object, bool skipCheck) {
        auto pl = PlayLayer::get();
        bool real = object && pl && (pl->m_player1 == this || pl->m_player2 == this);
        double oldY = m_yVelocity;
        bool oldFlip = m_isUpsideDown;
        PlayerObject::ringJump(object, skipCheck);
        if (real) learnBoost(this, object, oldY, oldFlip);
    }

    void incrementJumps() {
        if (!g_simulating) PlayerObject::incrementJumps();
    }
};

// floor and ceiling a mode portal creates (0 height = none)
static float g_corrFloor = 0.f, g_corrHeight = 0.f;
static int g_srcMode = 0; // mode portal id matching the real player

static void keepInCorridor(PlayerObject* p) {
    if (g_corrHeight <= 0.f) return;
    float half = p->m_vehicleSize < 1.f ? 9.f : 15.f;
    float y = p->getPositionY();
    float low = g_corrFloor + half, high = g_corrFloor + g_corrHeight - half;
    // far outside in one tick means the limits are wrong: drop them
    if (y > high + 20.f || y < low - 20.f) { g_corrHeight = 0.f; return; }
    if (y >= low && y <= high) return;
    bool bottom = y < low;
    float to = bottom ? low : high;
    p->setPosition({p->getPositionX(), to});
    p->m_position.y = to;
    p->m_yVelocity = 0;
    p->m_isOnGround = bottom != p->m_isUpsideDown;
}

// The game's floor and ceiling belong to the real player's mode. After the hidden
// player goes through a portal, give the collision code that portal's limits instead
class $modify(TrajectoryLimits, GJBaseGameLayer) {
    float getMinPortalY() {
        if (g_simulating && g_corrHeight > 0.f) return g_corrFloor;
        return GJBaseGameLayer::getMinPortalY();
    }
    float getMaxPortalY() {
        if (g_simulating && g_corrHeight > 0.f) return g_corrFloor + g_corrHeight;
        return GJBaseGameLayer::getMaxPortalY();
    }
};

// collisions for the hidden player. Backup for builds where the hooks above are
// inlined away: undo a jump from inside the new portal's limits to far outside them
static void collideFake(GJBaseGameLayer* layer, PlayerObject* p, float dt) {
    float const before = p->getPositionY();
    p->m_stateDartSlide = 0; // set again each tick while inside a D block
    layer->checkCollisions(p, dt, false);
    if (g_corrHeight <= 0.f) return;
    float const low = g_corrFloor - 20.f, high = g_corrFloor + g_corrHeight + 20.f;
    float const after = p->getPositionY();
    if (before >= low && before <= high && (after < low || after > high)) {
        p->setPosition({p->getPositionX(), before});
        p->m_position.y = before;
    }
}

// apply a mode portal to the simulated player only
static void switchFake(PlayerObject* p, GameObject* portal) {
    if (!portal) return;
    int id = portal->m_objectID;
    if (id != 12 && id != 13 && id != 47 && id != 111 && id != 660 &&
        id != 745 && id != 1331 && id != 1933) return;
    // already in this mode (still overlapping the portal just used): leave the player alone
    bool const cube = !(p->m_isShip || p->m_isBall || p->m_isBird || p->m_isDart
        || p->m_isRobot || p->m_isSpider || p->m_isSwing);
    if ((id == 12 && cube) || (id == 13 && p->m_isShip) || (id == 47 && p->m_isBall) || (id == 111 && p->m_isBird)
        || (id == 660 && p->m_isDart) || (id == 745 && p->m_isRobot) || (id == 1331 && p->m_isSpider)
        || (id == 1933 && p->m_isSwing)) return;
    p->toggleFlyMode(id == 13, true);
    p->toggleRollMode(id == 47, true);
    p->toggleBirdMode(id == 111, true);
    p->toggleDartMode(id == 660, true);
    p->toggleRobotMode(id == 745, true);
    p->toggleSpiderMode(id == 1331, true);
    p->toggleSwingMode(id == 1933, true);
    // ball: 8 blocks, spider: 9, flying modes: 10, cube and robot: none
    g_corrHeight = id == 12 || id == 745 ? 0.f : id == 47 ? 240.f : id == 1331 ? 270.f : 300.f;
    // already this mode for real: the game's own limits are right
    if (id == g_srcMode) g_corrHeight = 0.f;
    float bottom = portal->getPositionY() - g_corrHeight / 2.f;
    g_corrFloor = std::max(90.f, std::floor(bottom / 30.f) * 30.f);
}

static void usePortal(PlayerObject* p, GameObject* portal) {
    switch (portal->m_objectID) {
        case 10: p->flipGravity(false, true); break;
        case 11: p->flipGravity(true, true); break;
        case 2926: p->flipGravity(!p->m_isUpsideDown, true); break;
        case 99: p->togglePlayerScale(false, true); break;
        case 101: p->togglePlayerScale(true, true); break;
        case 200: p->m_playerSpeed = 0.7f; break;
        case 201: p->m_playerSpeed = 0.9f; break;
        case 202: p->m_playerSpeed = 1.1f; break;
        case 203: p->m_playerSpeed = 1.3f; break;
        case 1334: p->m_playerSpeed = 1.6f; break;
        case 45: case 46: break; // mirror: no effect on physics
        // classic teleport: move to the height of the linked exit
        case 747:
            if (auto out = static_cast<TeleportPortalObject*>(portal)->m_orangePortal) {
                p->setPosition({p->getPositionX(), out->getPositionY()});
                p->m_position.y = out->getPositionY();
                p->m_isOnGround = false;
            } else { g_stopWhy = "teleport"; g_fakeStop = true; }
            break;
        case 749: break; // exit portal: does nothing by itself
        case 2902: g_stopWhy = "teleport"; g_fakeStop = true; break;
        default: switchFake(p, portal);
    }
}

// moving platform contact. All heights are "gravity up" (negate y when flipped).
// 0 = no contact, 1 = land on it, 2 = crash into its side or underside
static int platformContact(float foot, float head, float top, float bottom, bool xOverlap, double fall) {
    if (!xOverlap || foot > top || head < bottom) return 0;
    if (fall <= 0.0 && top - foot <= 10.f) return 1;
    float mid = (foot + head) / 2.f; // only the small inner box dies
    return mid - 4.5f < top && mid + 4.5f > bottom ? 2 : 0;
}

// solids the simulation handles itself, at their predicted position
static bool ghosted(PlayerObject* p, GameObject* obj) {
    if (!g_predicting) return false;
    auto type = obj->m_objectType;
    if (type != GameObjectType::Solid && type != GameObjectType::Hazard &&
        type != GameObjectType::AnimatedHazard) return false;
    return bot::isMover(obj);
}

static bool g_nativeCall = false; // lets our own bumpPlayer call through the hook

// ask the game's own orb/pad code to move the hidden player.
// Returns false if nothing changed, so the path stays "unknown" there.
static bool nativeBoost(GJBaseGameLayer* layer, PlayerObject* p, EffectGameObject* obj, bool ring) {
    if (!Mod::get()->getSettingValue<bool>("native-orbs") || teleports(obj->m_objectID)) return false;
    double oldY = p->m_yVelocity;
    bool oldFlip = p->m_isUpsideDown, oldDash = p->m_isDashing;
    if (ring) p->ringJump(static_cast<RingObject*>(obj), false);
    else {
        g_nativeCall = true;
        layer->GJBaseGameLayer::bumpPlayer(p, obj);
        g_nativeCall = false;
    }
    return p->m_yVelocity != oldY || p->m_isUpsideDown != oldFlip || p->m_isDashing != oldDash;
}

// keep the simulated player from changing the level
class $modify(TrajectoryGuard, GJBaseGameLayer) {
    void playerTouchedRing(PlayerObject* player, RingObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) {
            g_onRing = true;
            // remember where orbs are, clicked or not
            if (object && g_ringsMet.insert(object).second) g_ringTicks.push_back(g_simTick);
            // orbs touched on the same tick share one click
            bool shared = g_ringClickTick == g_simTick;
            if (!g_fakeHold || !object || (!player->m_stateRingJump && !shared)) return; // no unused click: pass through
            if (g_used.count(object)) return;
            // the real player already used this one, so it will not fire again
            if (!object->m_isMultiActivate && g_src && object->hasBeenActivatedByPlayer(g_src)) return;
            if (shared) player->m_stateRingJump = true;
            int id = object->m_objectID;
            // dash, trigger and teleport orbs can't be predicted safely
            if (id == 1594 || id == 3027) { // dash orbs are no longer refused
                g_stopWhy = "special orb"; g_fakeStop = true; return;
            }
            if (!g_used.insert(object).second) return;
            bool dash = id == 1704 || id == 1751; // a speed copy can't dash
            if (nativeBoost(this, player, object, true) || (!dash && applyBoost(player, object))) {
                player->m_stateRingJump = false; // click used up
                g_ringClickTick = g_simTick;
            }
            else { g_stopWhy = "new orb (hit it once)"; g_fakeStop = true; }
            return;
        }
        GJBaseGameLayer::playerTouchedRing(player, object);
    }
    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) { g_stopWhy = "trigger"; g_fakeStop = true; return; }
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    void bumpPlayer(PlayerObject* player, EffectGameObject* object) {
        if (g_nativeCall) { GJBaseGameLayer::bumpPlayer(player, object); return; }
        if (g_fakePlayer && player == g_fakePlayer) {
            if (!object || !g_used.insert(object).second) return;
            if (!object->m_isMultiActivate && g_src && object->hasBeenActivatedByPlayer(g_src)) return;
            if (!applyBoost(player, object) && !nativeBoost(this, player, object, false)) { g_stopWhy = "new pad (hit it once)"; g_fakeStop = true; }
            return;
        }
        if (!player || !object) { GJBaseGameLayer::bumpPlayer(player, object); return; }
        double oldY = player->m_yVelocity;
        bool oldFlip = player->m_isUpsideDown;
        GJBaseGameLayer::bumpPlayer(player, object);
        learnBoost(player, object, oldY, oldFlip);
    }
    void playerWillSwitchMode(PlayerObject* player, GameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) { switchFake(player, object); return; }
        GJBaseGameLayer::playerWillSwitchMode(player, object);
    }
    void switchToFlyMode(PlayerObject* player, GameObject* object, bool noPortal, int type) {
        if (g_fakePlayer && player == g_fakePlayer) { switchFake(player, object); return; }
        GJBaseGameLayer::switchToFlyMode(player, object, noPortal, type);
    }
    void flipGravity(PlayerObject* player, bool flip, bool noEffects) {
        if (g_fakePlayer && player == g_fakePlayer) { player->flipGravity(flip, true); return; }
        GJBaseGameLayer::flipGravity(player, flip, noEffects);
    }
    void toggleDualMode(GameObject* object, bool dual, PlayerObject* player, bool noEffects) {
        if (g_simulating) {
            if (dual != m_gameState.m_isDualMode) { g_stopWhy = "dual portal"; g_fakeStop = true; }
            return;
        }
        GJBaseGameLayer::toggleDualMode(object, dual, player, noEffects);
    }
    void teleportPlayer(TeleportPortalObject* object, PlayerObject* player) {
        if (g_fakePlayer && player == g_fakePlayer) { g_stopWhy = "teleport"; g_fakeStop = true; return; }
        GJBaseGameLayer::teleportPlayer(object, player);
    }
    void pickupItem(EffectGameObject* object) {
        if (g_simulating) { g_stopWhy = "pickup"; g_fakeStop = true; return; }
        GJBaseGameLayer::pickupItem(object);
    }
    void destroyObject(GameObject* object) {
        if (g_simulating) { g_stopWhy = "breakable"; g_fakeStop = true; return; }
        GJBaseGameLayer::destroyObject(object);
    }
};

static bool touches(CCRect const& r, GameObject* obj);

class $modify(TrajectoryMirror, GJBaseGameLayer) {
    // the hidden player never sees coins, collectibles or dual portals
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        if (!g_fakePlayer || player != g_fakePlayer || !objects) {
            GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
            return;
        }
        static std::vector<GameObject*> safe; // reused: this runs every simulated tick
        safe.clear();
        for (int i = 0; i < count; i++) {
            auto obj = (*objects)[i];
            if (!obj) continue;
            auto type = obj->m_objectType;
            if (type == GameObjectType::SecretCoin || type == GameObjectType::UserCoin ||
                type == GameObjectType::Collectible ||
                obj->m_objectID == 286 || obj->m_objectID == 287) continue;
            // portals are applied to the hidden player by hand, the game never sees them
            static std::set<int> const portals = {10, 11, 12, 13, 45, 46, 47, 99, 101, 111,
                200, 201, 202, 203, 660, 745, 747, 749, 1331, 1334, 1933, 2902, 2926};
            int id = obj->m_objectID;
            if (portals.count(id)) {
                if (touches(player->getObjectRect(), obj) &&
                    g_used.insert(obj).second) usePortal(player, obj);
                continue;
            }
            // D block: the wave may slide here instead of dying
            if (id == 1755 && touches(player->getObjectRect(), obj)) player->m_stateDartSlide = 1;
            if (ghosted(player, obj)) continue;
            safe.push_back(obj);
        }
        GJBaseGameLayer::collisionCheckObjects(player, &safe, static_cast<int>(safe.size()), dt);
    }

    // speed portals hit by the hidden player must not change the real game speed
    void updateTimeMod(float speed, bool players, bool noEffects) {
        if (g_simulating) {
            if (g_fakePlayer) g_fakePlayer->m_playerSpeed = speed;
            return;
        }
        GJBaseGameLayer::updateTimeMod(speed, players, noEffects);
    }

    void toggleFlipped(bool flip, bool noEffects) {
        if (!g_simulating) GJBaseGameLayer::toggleFlipped(flip, noEffects);
    }
};

class $modify(TrajectoryObject, EnhancedGameObject) {
    void activatedByPlayer(PlayerObject* player) {
        if (g_fakePlayer && player == g_fakePlayer) return;
        EnhancedGameObject::activatedByPlayer(player);
    }
};

// no portal or pad glow while simulating
class $modify(TrajectoryShine, GameObject) {
    void playShineEffect() {
        if (!g_simulating) GameObject::playShineEffect();
    }
};

class $modify(TrajectoryRing, RingObject) {
    void spawnCircle() {
        if (!g_simulating) RingObject::spawnCircle();
    }
};

static void drawBox(CCDrawNode* d, CCRect const& r, ccColor4F col, float width = 0.4f) {
    CCPoint a = {r.getMinX(), r.getMinY()}, b = {r.getMaxX(), r.getMinY()};
    CCPoint c = {r.getMaxX(), r.getMaxY()}, e = {r.getMinX(), r.getMaxY()};
    d->drawSegment(a, b, width, col);
    d->drawSegment(b, c, width, col);
    d->drawSegment(c, e, width, col);
    d->drawSegment(e, a, width, col);
}

static float roundRadius(GameObject* obj) {
    return obj->m_objectRadius * std::max(std::abs(obj->getScaleX()), std::abs(obj->getScaleY()));
}

static OBB2D* tiltedBox(GameObject* obj) {
    float turn = std::fmod(std::abs(obj->getRotation()), 90.f);
    if (turn <= 0.1f || turn >= 89.9f) return nullptr;
    obj->updateOrientedBox(); // it can be stale until the game collides with the object
    return obj->getOrientedBox();
}

// does this upright box touch the object's real shape (circle, tilted or flat)?
static bool touches(CCRect const& r, GameObject* obj) {
    auto flat = obj->getObjectRect();
    if (float rad = roundRadius(obj); rad > 0.f) {
        float cx = flat.getMidX(), cy = flat.getMidY();
        float dx = cx - std::clamp(cx, r.getMinX(), r.getMaxX());
        float dy = cy - std::clamp(cy, r.getMinY(), r.getMaxY());
        return dx * dx + dy * dy <= rad * rad;
    }
    auto obb = tiltedBox(obj);
    if (!obb) return r.intersectsRect(flat);
    CCPoint mine[4] = {{r.getMinX(), r.getMinY()}, {r.getMaxX(), r.getMinY()},
                       {r.getMaxX(), r.getMaxY()}, {r.getMinX(), r.getMaxY()}};
    // separating axis test: the two box axes of each shape
    CCPoint axes[4] = {{1.f, 0.f}, {0.f, 1.f},
        obb->m_corners[1] - obb->m_corners[0], obb->m_corners[3] - obb->m_corners[0]};
    for (auto const& axis : axes) {
        float a0 = 1e9f, a1 = -1e9f, b0 = 1e9f, b1 = -1e9f;
        for (int k = 0; k < 4; k++) {
            float a = mine[k].x * axis.x + mine[k].y * axis.y;
            float b = obb->m_corners[k].x * axis.x + obb->m_corners[k].y * axis.y;
            a0 = std::min(a0, a); a1 = std::max(a1, a);
            b0 = std::min(b0, b); b1 = std::max(b1, b);
        }
        if (a1 < b0 || b1 < a0) return false;
    }
    return true;
}

// The preview builds a line over several frames and the bot can simulate in
// between, so the preview keeps its own copy of the run state
struct SimRun {
    PlayerObject *player = nullptr, *src = nullptr;
    bool dead = false, stop = false, hold = false;
    std::set<GameObject*> used;
    int ringClickTick = -1, srcMode = 0;
    char const* why = "";
    float corrFloor = 0.f, corrHeight = 0.f;
    void save() {
        player = g_fakePlayer; src = g_src;
        dead = g_fakeDead; stop = g_fakeStop; hold = g_fakeHold;
        used = g_used;
        ringClickTick = g_ringClickTick; srcMode = g_srcMode;
        why = g_stopWhy;
        corrFloor = g_corrFloor; corrHeight = g_corrHeight;
    }
    void load() const {
        g_fakePlayer = player; g_src = src;
        g_fakeDead = dead; g_fakeStop = stop; g_fakeHold = hold;
        g_used = used;
        g_ringClickTick = ringClickTick; g_srcMode = srcMode;
        g_stopWhy = why;
        g_corrFloor = corrFloor; g_corrHeight = corrHeight;
    }
};

struct SimSlot {
    Ref<PlayerObject> player;
    SimRun run;
    bool held = false;
    int tick = 0;
    size_t edge = 0;
    char live = 1; // could a press do something on the last tick
};

class $modify(TrajectoryPlayLayer, PlayLayer) {
    struct Fields {
        Ref<PlayerObject> fake;    // preview lines
        Ref<PlayerObject> botFake; // bot and logger predictions
        Ref<PlayerObject> snapFake; // drift test: resumes from a saved state
        SimRun run;                // the preview's state between frames
        std::vector<SimSlot> slots; // tree search saved states
        Ref<PlayerCheckpoint> cp;
        Ref<CCDrawNode> lines[4]; // hold/release for each player
        int turn = 0;
        // path being built, a few steps per frame
        std::vector<CCPoint> pts;
        int job = 0;
        int left = 0;
        float startX = 0.f;
        // cache: finished paths stay on screen until something changes
        std::vector<CCPoint> drawn[4];
        int dirty = 15;       // one bit per line that needs recalculating
        int state[2] = {-1, -1};
        int age = 0;
        std::vector<GameObject*> duals; // dual portals in this level
        std::vector<GameObject*> portals; // mode, gravity and size portals
        bool dualsFound = false;
        int scanned = 0; // how far the level read has got
        Ref<CCDrawNode> boxes;
        std::deque<TrailBox> trail;   // finite trail: one box per physics step
        // Infinite Trail: boxes are drawn once into their own node and never
        // redrawn, so the cost per frame stays small however long it gets
        Ref<CCDrawNode> trailNode;
        int trailCount = 0;
        CCRect lastKept[2];
        bool hasLast[2] = {false, false};
        CCLabelBMFont* info = nullptr;
        std::vector<GameObject*> nearby; // hitbox candidates
        int nearbyAge = 0;
        bool linesClear = false;
        ~Fields() {
            if (g_fakePlayer == fake.data() || g_fakePlayer == botFake.data()
                || g_fakePlayer == snapFake.data()) g_fakePlayer = nullptr;
        }
    };

    // the fake player must never really die
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PlayLayer::destroyPlayer", Priority::First);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        if (g_fakePlayer && player == g_fakePlayer) {
            // GD's anti-cheat spike at level start is not a real hazard
            if (obj && obj == m_anticheatSpike) return;
            g_fakeDead = true;
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_ignored.clear();
        m_fields->trail.clear();
        m_fields->nearby.clear();
        m_fields->nearbyAge = 0;
        if (m_fields->boxes) m_fields->boxes->clear();
        this->clearTrailNode();
        m_fields->left = 0;
        this->clearLines();
    }

    // wipes the Infinite Trail drawing and its bookkeeping
    void clearTrailNode() {
        if (m_fields->trailCount > 0 && m_fields->trailNode) m_fields->trailNode->clear();
        m_fields->trailCount = 0;
        m_fields->hasLast[0] = false;
        m_fields->hasLast[1] = false;
    }

    void clearLines() {
        for (auto& line : m_fields->lines) {
            if (line) line->clear();
        }
        for (auto& path : m_fields->drawn) path.clear();
        if (m_fields->info) m_fields->info->setString("");
        m_fields->dirty = 15;
        m_fields->left = 0;
    }

    // read the whole level for portals, a chunk at a time
    void scanLevel(int chunk) {
        if (m_fields->dualsFound || !m_objects) return;
        static std::set<int> const wantedIds = {10, 11, 12, 13, 47, 99, 101, 111, 200, 201, 202, 203,
            286, 287, 660, 745, 747, 1331, 1334, 1933, 2902};
        int total = static_cast<int>(m_objects->count());
        for (; m_fields->scanned < total && chunk > 0; m_fields->scanned++, chunk--) {
            auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(m_fields->scanned));
            if (!obj) continue;
            if (obj->m_objectID == 286 || obj->m_objectID == 287) m_fields->duals.push_back(obj);
            if (wantedIds.count(obj->m_objectID)) m_fields->portals.push_back(obj);
        }
        m_fields->dualsFound = m_fields->scanned >= total;
    }

    bool trajReady() {
        if (!m_player1 || !m_objectLayer) return false;
        for (auto& line : m_fields->lines) {
            if (line) continue;
            auto d = CCDrawNode::create();
            m_objectLayer->addChild(d, 1000);
            line = d;
        }
        for (auto ref : {&m_fields->fake, &m_fields->botFake, &m_fields->snapFake}) {
            if (*ref) continue;
            auto p = PlayerObject::create(1, 1, this, m_objectLayer, true);
            if (!p) return false;
            p->setVisible(false);
            m_objectLayer->addChild(p);
            *ref = p;
        }
        if (!m_fields->cp) m_fields->cp = PlayerCheckpoint::create();
        return m_fields->fake && m_fields->botFake && m_fields->snapFake && m_fields->cp;
    }

    void trajStart(PlayerObject* fake, PlayerObject* src, bool hold) {
        g_fakePlayer = fake;
        auto cp = m_fields->cp.data();
        g_fakeDead = false;
        g_fakeStop = false;
        g_fakeHold = hold;
        g_used.clear();
        g_ringClickTick = -1;
        g_stopWhy = "";
        g_corrHeight = 0.f;
        g_srcMode = src->m_isShip ? 13 : src->m_isBall ? 47 : src->m_isBird ? 111 : src->m_isDart ? 660
            : src->m_isRobot ? 745 : src->m_isSpider ? 1331 : src->m_isSwing ? 1933 : 12;
        this->scanLevel(1 << 30); // finish the read if it is still going
        g_simulating = true;
        g_src = src;

        src->saveToCheckpoint(cp);
        fake->loadFromCheckpoint(cp);
        // undo portals from the last simulation
        fake->toggleFlyMode(src->m_isShip, true);
        fake->toggleRollMode(src->m_isBall, true);
        fake->toggleBirdMode(src->m_isBird, true);
        fake->toggleDartMode(src->m_isDart, true);
        fake->toggleRobotMode(src->m_isRobot, true);
        fake->toggleSpiderMode(src->m_isSpider, true);
        fake->toggleSwingMode(src->m_isSwing, true);
        fake->togglePlayerScale(src->m_vehicleSize < 1.f, true);
        // force the same mode and physics as the real player
        fake->m_isShip = src->m_isShip;
        fake->m_isBird = src->m_isBird;
        fake->m_isBall = src->m_isBall;
        fake->m_isDart = src->m_isDart;
        fake->m_isRobot = src->m_isRobot;
        fake->m_isSpider = src->m_isSpider;
        fake->m_isSwing = src->m_isSwing;
        fake->m_isUpsideDown = src->m_isUpsideDown;
        fake->m_isSideways = src->m_isSideways;
        fake->m_isOnGround = src->m_isOnGround;
        fake->m_yVelocity = src->m_yVelocity;
        fake->m_vehicleSize = src->m_vehicleSize;
        fake->m_playerSpeed = src->m_playerSpeed;
        fake->m_gravityMod = src->m_gravityMod;
        fake->m_isDashing = src->m_isDashing;
        fake->m_dashX = src->m_dashX;
        fake->m_dashY = src->m_dashY;
        fake->m_dashAngle = src->m_dashAngle;
        fake->m_dashStartTime = src->m_dashStartTime;
        fake->m_dashRing = src->m_dashRing;
        fake->m_jumpBuffered = src->m_jumpBuffered;
        fake->m_stateRingJump = src->m_stateRingJump;
        fake->m_isOnSlope = src->m_isOnSlope;
        fake->m_wasOnSlope = src->m_wasOnSlope;
        fake->m_yVelocityBeforeSlope = src->m_yVelocityBeforeSlope;
        fake->m_touchingGround = src->m_touchingGround;
        fake->m_accelerationOrSpeed = src->m_accelerationOrSpeed;
        fake->m_isAccelerating = src->m_isAccelerating;
        fake->m_platformerXVelocity = src->m_platformerXVelocity;
        fake->m_isGoingLeft = src->m_isGoingLeft;
        fake->m_gravity = src->m_gravity;
        fake->setPosition(src->getPosition());
        fake->m_isDead = false;
        fake->m_position = src->m_position;
        fake->m_currentSlope = src->m_currentSlope;
        fake->m_lastGroundObject = src->m_lastGroundObject;
        fake->m_preLastGroundObject = src->m_preLastGroundObject;
        fake->m_collidedTopMinY = src->m_collidedTopMinY;
        fake->m_collidedBottomMaxY = src->m_collidedBottomMaxY;
        // forget what the last simulation was touching
        for (auto log : {fake->m_collisionLogTop, fake->m_collisionLogBottom,
                         fake->m_collisionLogLeft, fake->m_collisionLogRight}) {
            if (log) log->removeAllObjects();
        }
        fake->setVisible(false);
        if (fake->m_touchingRings) fake->m_touchingRings->removeAllObjects();
        fake->m_touchedRings.clear();
        // set the input state directly, so click counters see nothing
        fake->m_holdingButtons[static_cast<int>(PlayerButton::Jump)] = hold;
        // if already holding, keep the real buffer state (no free new click)
        bool held = src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        fake->m_jumpBuffered = hold && (!held || src->m_jumpBuffered);
        fake->m_stateRingJump = hold && (!held || src->m_stateRingJump);
        // the Hold preview line never calls pushButton, so start the spider teleport here
        // (the search passes the real input state, so this does not run for it)
        if (hold && !held && src->m_isSpider && src->m_isOnGround) fake->spiderTestJump(false);

        g_simulating = false;
    }

    // run a small slice of the path; true when the path is finished
    bool trajStep(bool& died) {
        auto fake = m_fields->fake.data();
        float step = g_realDt;
        float scale = std::max(0.2f, m_objectLayer->getScale());
        float reach = CCDirector::get()->getWinSize().width / scale;
        auto inRange = [&] { return std::abs(fake->getPositionX() - m_fields->startX) < reach; };
        g_simulating = true;
        // at most about 1 ms of work per frame, however heavy the level is
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; m_fields->left > 0 && !g_fakeDead && !g_fakeStop && inRange(); i++) {
            if (i % 4 == 0 && i > 0 && std::chrono::steady_clock::now() - start > std::chrono::microseconds(1000)) break;
            // same order as the game's own physics step
            fake->resetTouchedRings(false);
            fake->resetCollisionLog(false);
            fake->updateInternalActions(step);
            fake->update(step);
            // never let the hidden player touch a dual portal
            auto box = fake->getObjectRect();
            box = CCRect(box.origin.x - 8.f, box.origin.y - 8.f, box.size.width + 16.f, box.size.height + 16.f);
            for (auto portal : m_fields->duals) {
                bool const used = portal->m_objectID == (m_gameState.m_isDualMode ? 286 : 287);
                if (!used && box.intersectsRect(portal->getObjectRect())) {
                    g_stopWhy = "dual portal"; g_fakeStop = true; break;
                }
            }
            if (g_fakeStop) break;
            collideFake(this, fake, step);
            fake->updateSpecial(step);
            fake->updateRotation(step);
            keepInCorridor(fake);
            m_fields->pts.push_back(fake->getPosition());
            m_fields->left--;
        }
        g_simulating = false;
        died = g_fakeDead;
        return m_fields->left <= 0 || g_fakeDead || g_fakeStop || !inRange();
    }

    void trajDraw(CCDrawNode* d, std::vector<CCPoint> const& pts, bool died, ccColor4F col) {
        if (pts.size() < 2) return;
        // draw at most ~220 segments, long lines don't need every point
        size_t stride = std::max<size_t>(1, pts.size() / 220);
        size_t prev = 0;
        for (size_t i = stride; i < pts.size(); i += stride) {
            d->drawSegment(pts[prev], pts[i], 0.8f, col);
            prev = i;
        }
        if (prev + 1 < pts.size()) d->drawSegment(pts[prev], pts.back(), 0.8f, col);
        if (died) {
            // player hitbox where the path dies
            auto r = m_fields->fake->getObjectRect();
            drawBox(d, r, ccc4f(1.f, 0.f, 0.f, 1.f), 0.5f);
        }
    }

    // mark lines as outdated only when the player does something new
    void checkChanges(PlayerObject* p, int i) {
        bool hold = p->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        int flags[] = {p->m_isUpsideDown, p->m_isShip, p->m_isBird, p->m_isBall,
            p->m_isDart, p->m_isRobot, p->m_isSpider, p->m_isSwing, p->m_isDashing,
            p->m_isGoingLeft, p->m_vehicleSize < 1.f};
        int state = static_cast<int>(p->m_playerSpeed * 100.f);
        for (int f : flags) state = state * 2 + (f ? 1 : 0);
        int bits = 3 << (i * 2);
        if (state != m_fields->state[i]) {
            m_fields->state[i] = state;
            m_fields->dirty |= bits;
        }
        // drifted away from the line that matches the current input?
        auto const& path = m_fields->drawn[i * 2 + (hold ? 0 : 1)];
        if (path.empty()) return;
        auto pos = p->getPosition();
        for (auto const& pt : path) {
            float dx = pt.x - pos.x, dy = pt.y - pos.y;
            if (dx * dx + dy * dy < 64.f) return;
        }
        m_fields->dirty |= bits;
    }

    void drawHitboxes() {
        if (!m_player1 || !m_objectLayer) return;
        std::vector<TrailBox> steps;
        steps.swap(g_steps); // taken every frame, even with the trail off
        if (!m_fields->boxes) {
            auto node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1001);
            m_fields->boxes = node;
        }
        auto d = m_fields->boxes.data();
        d->clear();
        bool outer = hbGet("hb-player"), inner = hbGet("hb-inner");
        bool trail = hbGet("hb-trail"), objects = hbGet("hb-objects");
        bool inf = hbGet("hb-inf"), opt = hbGet("hb-opt");

        if (!outer && !inner && !trail && !objects) {
            m_fields->trail.clear();
            this->clearTrailNode();
            return;
        }

        PlayerObject* players[] = {m_player1, m_gameState.m_isDualMode ? m_player2 : nullptr};

        // keep the Infinite Trail from growing forever
        if (m_fields->trailCount >= 20000) this->clearTrailNode();

        // Infinite Trail lives in its own node, the finite one in the deque
        if (!trail || !inf) this->clearTrailNode();
        if (!trail || inf) m_fields->trail.clear();
        if (trail && inf && !m_fields->trailNode) {
            auto node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1001);
            m_fields->trailNode = node;
        }

        auto const trailColor = ccc4f(1.f, 0.6f, 0.f, 0.5f);
        for (int who = 0; who < 2; who++) {
            auto p = players[who];
            if (!p) continue;
            CCRect box = p->getObjectRect();
            if (outer) drawBox(d, box, ccc4f(1.f, 0.f, 0.f, 1.f));
            if (inner) drawBox(d, static_cast<GameObject*>(p)->getObjectRect(0.3f, 0.3f), ccc4f(0.2f, 0.6f, 1.f, 1.f));
        }

        if (trail) {
            for (auto const& t : steps) {
                if (!inf) {
                    m_fields->trail.push_back(t);
                    continue;
                }
                if (m_fields->trailCount >= 20000) break;
                // Optimize: skip a box that still overlaps the last kept one
                auto& last = m_fields->lastKept[t.who];
                if (opt && m_fields->hasLast[t.who] && !movedEnough(t.r, last)) continue;
                drawBox(m_fields->trailNode.data(), t.r, trailColor);
                last = t.r;
                m_fields->hasLast[t.who] = true;
                m_fields->trailCount++;
            }
        }

        if (trail && !inf) {
            size_t cap = static_cast<size_t>(hbTrailLen()) * (players[1] ? 2 : 1) * std::max(1, macro::tps / 60);
            while (m_fields->trail.size() > cap) m_fields->trail.pop_front();
            CCRect kept[2];
            bool haveKept[2] = {false, false};
            for (auto const& t : m_fields->trail) {
                if (opt) {
                    // overlapping boxes of the same player are not drawn
                    if (haveKept[t.who] && !movedEnough(t.r, kept[t.who])) continue;
                    kept[t.who] = t.r;
                    haveKept[t.who] = true;
                }
                drawBox(d, t.r, trailColor);
            }
        }

        if (!objects || !m_objects) {
            m_fields->nearby.clear();
            m_fields->nearbyAge = 0;
            return;
        }
        float range = CCDirector::get()->getWinSize().width / std::max(0.2f, m_objectLayer->getScale());
        auto centre = m_player1->getPosition();
        auto isClose = [&](GameObject* obj, float r) {
            return std::abs(obj->getPositionX() - centre.x) <= r &&
                std::abs(obj->getPositionY() - centre.y) <= r;
        };
        // scan the whole level only every 10 frames, with a wider margin
        if (m_fields->nearbyAge-- <= 0) {
            m_fields->nearbyAge = 9;
            m_fields->nearby.clear();
            for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || obj->m_isTrigger || obj->m_objectType == GameObjectType::Decoration) continue;
                if (isClose(obj, range * 1.5f)) m_fields->nearby.push_back(obj);
            }
        }
        // Optimize: only the area around the player, and identical stacked boxes once
        float objRange = opt ? range * 0.6f : range;
        std::set<std::tuple<int, int, int, int, int>> seen;
        // current rects every frame, so moving objects stay accurate
        for (auto obj : m_fields->nearby) {
            if (!isClose(obj, objRange)) continue;
            auto rect = obj->getObjectRect();
            if (opt) {
                auto key = std::make_tuple(
                    static_cast<int>(rect.origin.x), static_cast<int>(rect.origin.y),
                    static_cast<int>(rect.size.width), static_cast<int>(rect.size.height),
                    static_cast<int>(obj->m_objectType)
                );
                // slopes with the same box can face different ways, so keep them all
                if (obj->m_objectType != GameObjectType::Slope && !seen.insert(key).second) continue;
            }
            auto type = obj->m_objectType;
            bool hazard = type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard;
            bool solid = type == GameObjectType::Solid || type == GameObjectType::Slope;
            auto color = hazard ? ccc4f(1.f, 0.2f, 0.2f, 0.9f)
                : solid ? ccc4f(0.2f, 0.4f, 1.f, 0.9f) : ccc4f(0.2f, 1.f, 0.4f, 0.9f);
            // tilted objects collide with their rotated box, not the flat rect
            if (float rad = roundRadius(obj); rad > 0.f) {
                CCPoint mid{rect.getMidX(), rect.getMidY()};
                auto at = [&](int k) {
                    float t = k * 6.2831853f / 16.f;
                    return CCPoint{mid.x + rad * std::cos(t), mid.y + rad * std::sin(t)};
                };
                for (int k = 0; k < 16; k++) d->drawSegment(at(k), at(k + 1), 0.4f, color);
                continue;
            }
            OBB2D* obb = tiltedBox(obj);
            if (obb) {
                // join the corners in order around the middle, so edges never cross
                std::array<CCPoint, 4> c = {obb->m_corners[0], obb->m_corners[1], obb->m_corners[2], obb->m_corners[3]};
                CCPoint mid = (c[0] + c[1] + c[2] + c[3]) / 4.f;
                std::sort(c.begin(), c.end(), [mid](CCPoint const& a, CCPoint const& b) {
                    return std::atan2(a.y - mid.y, a.x - mid.x) < std::atan2(b.y - mid.y, b.x - mid.x);
                });
                for (int k = 0; k < 4; k++) d->drawSegment(c[k], c[(k + 1) % 4], 0.4f, color);
            } else if (type == GameObjectType::Slope) {
                // a plain slope is solid below the line from bottom left to top right;
                // flip and turn those three corners the same way as the object
                float const sx = obj->m_isFlipX ? -1.f : 1.f, sy = obj->m_isFlipY ? -1.f : 1.f;
                float const a = obj->getRotation() * 0.0174532925f;
                auto corner = [&](float x, float y) {
                    x *= sx; y *= sy;
                    float rx = x * std::cos(a) + y * std::sin(a), ry = y * std::cos(a) - x * std::sin(a);
                    return CCPoint{rect.getMidX() + rx * rect.size.width / 2.f, rect.getMidY() + ry * rect.size.height / 2.f};
                };
                CCPoint const p[3] = {corner(-1.f, -1.f), corner(1.f, -1.f), corner(1.f, 1.f)};
                for (int k = 0; k < 3; k++) d->drawSegment(p[k], p[(k + 1) % 3], 0.4f, color);
            } else {
                drawBox(d, rect, color);
            }
        }
    }

    // run the hidden player, flipping jump at these ticks; returns ticks survived
    int predict(PlayerObject* src, bool draw, int ticks, std::vector<int> const& flips,
                float* y, float* vy, int* flags, bool* stopped) {
        if (stopped) *stopped = false;
        if (!this->trajReady()) return 0;
        auto fake = m_fields->botFake.data();
        auto path = draw ? bot::trace() : nullptr;
        bool held = src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        float startX = src->getPositionX();
        float const dir = src->m_isGoingLeft ? -1.f : 1.f;
        auto& slots = m_fields->slots;
        if (slots.empty()) slots.resize(SIM_SLOTS);
        SimSlot* from = g_resumeSlot >= 0 ? &slots[g_resumeSlot] : nullptr;
        g_saved = false;
        g_startedAt = from ? from->tick : 0;
        if (from) { // carry on from a saved state, the same copy the drift test checks
            held = from->held;
            this->trajStart(fake, from->player.data(), held);
            from->run.load();
            g_fakePlayer = fake;
        } else this->trajStart(fake, src, held);
        g_simulating = true;
        size_t pos = 0;
        while (pos < flips.size() && flips[pos] < g_startedAt) pos++;
        g_ringsMet.clear();
        g_ringTicks.clear();
        g_xs.clear();
        g_ys.clear();
        g_vys.clear();
        g_states.clear();
        g_live.clear();
        if (from && from->tick > 0) { // keep tick numbers lined up after resuming
            g_live.assign(from->tick, 0);
            g_live.back() = from->live;
        }
        g_predicting = true;
        // portals ahead that would change the player's current state
        g_missTick = -1;
        std::vector<GameObject*> want;
        {
            auto p = src;
            int mode = p->m_isShip ? 13 : p->m_isBall ? 47 : p->m_isBird ? 111 : p->m_isDart ? 660
                : p->m_isRobot ? 745 : p->m_isSpider ? 1331 : p->m_isSwing ? 1933 : 12;
            bool mini = p->m_vehicleSize < 1.f;
            for (auto o : m_fields->portals) {
                int id = o->m_objectID;
                bool dual = m_gameState.m_isDualMode;
                float speed = id == 200 ? 0.7f : id == 201 ? 0.9f : id == 202 ? 1.1f : id == 203 ? 1.3f : id == 1334 ? 1.6f : 0.f;
                if (g_ignored.count(o) || (id == 286 && dual) || (id == 287 && !dual)
                    || (speed > 0.f && std::abs(src->m_playerSpeed - speed) < 0.01f)) continue;
                float dx = (o->getPositionX() - startX) * dir;
                if (dx <= 0.f || std::abs(o->getPositionY() - p->getPositionY()) > 600.f) continue;
                if (id == mode || (id == 10 && !p->m_isUpsideDown) || (id == 11 && p->m_isUpsideDown)
                    || (id == 101 && mini) || (id == 99 && !mini)) continue;
                want.push_back(o);
            }
        }
        // sorted by right edge, so each tick only looks at the next portal
        std::vector<std::pair<float, GameObject*>> edges;
        edges.reserve(want.size());
        for (auto o : want) {
            auto r = o->getObjectRect();
            edges.emplace_back(dir > 0.f ? r.getMaxX() : -r.getMinX(), o);
        }
        std::sort(edges.begin(), edges.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        size_t nextEdge = from ? from->edge : 0;
        int i = g_startedAt;
        for (; i < ticks; i++) {
            if (i == g_splitAt) {
                // copy the state into a different player and carry on with that one,
                // so anything the copy misses shows up as drift
                SimRun keep;
                keep.save();
                auto next = m_fields->snapFake.data();
                this->trajStart(next, fake, held);
                keep.load();
                fake = g_fakePlayer = next;
                g_simulating = true;
            }
            bool pressed = false;
            bool const wasGround = fake->m_isOnGround, wasFlipped = fake->m_isUpsideDown;
            while (pos < flips.size() && flips[pos] <= i) {
                held = !held;
                pressed = held;
                if (held) fake->pushButton(PlayerButton::Jump);
                else fake->releaseButton(PlayerButton::Jump);
                pos++;
            }
            g_fakeHold = held;
            g_simTick = i;
            g_onRing = false;
            g_xs.push_back(fake->getPositionX());
            g_ys.push_back(fake->getPositionY());
            g_vys.push_back(static_cast<float>(fake->m_yVelocity));
            g_states.push_back((fake->m_isOnGround ? 1 : 0) | (fake->m_isUpsideDown ? 2 : 0));
            // same order as the game's own physics step
            fake->resetTouchedRings(false);
            fake->resetCollisionLog(false);
            fake->updateInternalActions(g_realDt);
            fake->update(g_realDt);
            // spider: if the press did not teleport the hidden player, do it here
            if (pressed && fake->m_isSpider && wasGround && fake->m_isUpsideDown == wasFlipped)
                fake->spiderTestJump(false);
            collideFake(this, fake, g_realDt);
            fake->updateSpecial(g_realDt);
            fake->updateRotation(g_realDt);
            keepInCorridor(fake);
            // a passed-by-position trigger changes the level: unknown from here
            for (auto t : bot::triggers()) {
                auto e = static_cast<EffectGameObject*>(t);
                if (e->m_isTouchTriggered || e->m_isSpawnTriggered) continue;
                // only gravity, time warp and teleport change the player itself. Past
                // any other trigger keep looking, or hazards behind it stay hidden
                int const id = t->m_objectID;
                if (id != 2066 && id != 1935 && id != 3022) continue;
                if ((t->getPositionX() - startX) * dir > 0.f &&
                    (fake->getPositionX() - t->getPositionX()) * dir >= 0.f) {
                    g_stopWhy = "trigger";
                    g_fakeStop = true;
                }
            }
            // dual portal blind spot fixed
            // a dual portal ahead: player 2 is not simulated, so nothing past it is known
            auto body = fake->getObjectRect();
            for (auto portal : m_fields->duals) {
                bool const used = portal->m_objectID == (m_gameState.m_isDualMode ? 286 : 287);
                if (!used && (portal->getPositionX() - startX) * dir > 0.f && body.intersectsRect(portal->getObjectRect())) {
                    g_stopWhy = "dual portal";
                    g_fakeStop = true;
                }
            }
            if (path && i % 6 == 0) path->push_back(fake->getPosition());
            // moving objects: check where they are now and where they will be, going by how
            // fast they have been moving (the game only collides with them where they are now)
            auto me = fake->getObjectRect();
            CCRect wide = me; // no padding
            bool wave = fake->m_isDart;
            for (auto const& m : bot::movers()) {
                if (m.obj->m_isNoTouch || m.obj->m_isGroupDisabled) continue;
                auto type = m.obj->m_objectType;
                bool hazard = type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard;
                bool solid = type == GameObjectType::Solid || type == GameObjectType::Slope;
                CCPoint move = bot::shift(m, fake->getPositionX(), i + 1);
                // at rest: the game's own collision handles it, with its real shape and
                // D block sliding. The box check below knows neither
                if (std::abs(m.vel.x) < 1.f && std::abs(m.vel.y) < 1.f &&
                    std::abs(move.x) < 1.f && std::abs(move.y) < 1.f) continue;
                if ((hazard || solid) && !bot::known(m, i + 1) &&
                    std::abs(m.obj->getPositionX() - fake->getPositionX()) < 90.f) {
                    g_stopWhy = "moving object";
                    g_fakeStop = true;
                }
                // everything but wave can land on a platform where it will be
                if (!wave && type == GameObjectType::Solid) {
                    auto a = fake->getObjectRect();
                    auto b = m.obj->getObjectRect();
                    b.origin.x += move.x;
                    b.origin.y += move.y;
                    bool flip = fake->m_isUpsideDown;
                    float foot = flip ? -a.getMaxY() : a.getMinY(), head = flip ? -a.getMinY() : a.getMaxY();
                    float top = flip ? -b.getMinY() : b.getMaxY(), bottom = flip ? -b.getMaxY() : b.getMinY();
                    bool across = a.getMaxX() > b.getMinX() && a.getMinX() < b.getMaxX();
                    double fall = flip ? -fake->m_yVelocity : fake->m_yVelocity;
                    int hit = platformContact(foot, head, top, bottom, across, fall);
                    if (hit == 2) g_fakeDead = true;
                    if (hit == 1) {
                        float up = flip ? foot - top : top - foot;
                        fake->setPosition({fake->getPositionX(), fake->getPositionY() + up});
                        fake->m_position.y = fake->getPositionY();
                        fake->m_yVelocity = 0;
                        fake->m_isOnGround = true;
                    }
                    continue;
                }
                if (!hazard && !solid) continue;
                if (!wave && type == GameObjectType::Slope) continue; // the game handles those
                // moving the object forward is the same as moving the player back
                CCRect ahead(wide.origin.x - move.x, wide.origin.y - move.y,
                             wide.size.width, wide.size.height);
                if (touches(ahead, m.obj)) {
                    if (type == GameObjectType::Slope) {
                        g_stopWhy = "moving slope";
                        g_fakeStop = true;
                    } else g_fakeDead = true;
                }
            }
            // no longer stops at triggers: keep looking, so portals past them are seen
            // only a cube in open air ignores a press
            bool cube = !(fake->m_isShip || fake->m_isBird || fake->m_isBall || fake->m_isDart
                || fake->m_isRobot || fake->m_isSpider || fake->m_isSwing);
            g_live.push_back(!cube || fake->m_isOnGround || g_onRing);
            // flew past a wanted portal? (taking a twin stacked beside it counts)
            if (g_missTick < 0) {
                auto rect = fake->getObjectRect();
                float back = dir > 0.f ? rect.getMinX() : -rect.getMaxX();
                for (; nextEdge < edges.size() && back > edges[nextEdge].first; nextEdge++) {
                    auto o = edges[nextEdge].second;
                    bool taken = false;
                    for (auto u : want) {
                        if (u->m_objectID == o->m_objectID && g_used.count(u)
                            && std::abs(u->getPositionX() - o->getPositionX()) < 60.f) taken = true;
                    }
                    if (!taken) { g_missTick = i; g_missObj = o; break; }
                }
            }
            if (g_fakeDead || g_fakeStop) break;
        }
        g_predicting = false;
        if (path) path->push_back(fake->getPosition());
        if (g_saveSlot >= 0 && !g_fakeDead && !g_fakeStop) {
            auto& to = slots[g_saveSlot];
            if (!to.player) {
                if (auto p = PlayerObject::create(1, 1, this, m_objectLayer, true)) {
                    p->setVisible(false);
                    m_objectLayer->addChild(p);
                    to.player = p;
                }
            }
            if (to.player) {
                to.run.save();
                this->trajStart(to.player.data(), fake, held);
                to.run.load();
                to.held = held;
                to.tick = i;
                to.edge = nextEdge;
                to.live = g_live.empty() ? 1 : g_live.back();
                g_saved = true;
            }
        }
        g_resumeSlot = g_saveSlot = -1;
        if (y) *y = fake->getPositionY();
        if (vy) *vy = static_cast<float>(fake->m_yVelocity);
        // report the game mode to the search
        int mode = fake->m_isShip ? 1 : fake->m_isBird ? 2 : fake->m_isBall ? 3 : fake->m_isDart ? 4
            : fake->m_isRobot ? 5 : fake->m_isSpider ? 6 : fake->m_isSwing ? 7 : 0;
        if (flags) *flags = (fake->m_isUpsideDown ? 1 : 0) | (fake->m_isOnGround ? 2 : 0) | (mode << 2);
        g_simulating = false;
        // only count the ticks that were really checked
        int life = g_fakeDead || g_fakeStop ? i : ticks;
        if (stopped) *stopped = g_fakeStop && !g_fakeDead;
        return life;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        this->scanLevel(1500);
        this->drawHitboxes();
        this->updateTrajectory();
    }

    void updateTrajectory() {
        // no preview while the bot runs: they share the hidden player
        if (!g_trajOn || bot::isOn() || tree::isOn() || !this->trajReady() || m_player1->m_isDead) {
            if (!m_fields->linesClear) {
                this->clearLines();
                m_fields->linesClear = true;
            }
            return;
        }
        m_fields->linesClear = false;

        bool dual = m_gameState.m_isDualMode && m_player2;
        if (!dual) {
            m_fields->lines[2]->clear();
            m_fields->lines[3]->clear();
            m_fields->drawn[2].clear();
            m_fields->drawn[3].clear();
        }

        this->checkChanges(m_player1, 0);
        if (dual) this->checkChanges(m_player2, 1);

        // slow refresh for moving objects and newly visible parts of the level
        m_fields->age++;
        if (m_fields->age > 20) { // every 20 frames
            m_fields->age = 0;
            m_fields->dirty = 15;
        }

        // start the next outdated path once the last one is done
        if (m_fields->left <= 0) {
            int count = dual ? 4 : 2;
            int job = -1;
            for (int n = 1; n <= count && job < 0; n++) {
                int j = (m_fields->job + n) % count;
                if (m_fields->dirty & (1 << j)) job = j;
            }
            if (job < 0) return; // everything cached: costs almost nothing
            m_fields->job = job;
            m_fields->dirty &= ~(1 << job);
            auto fake = m_fields->fake.data();
            this->trajStart(fake, job < 2 ? m_player1 : m_player2, job % 2 == 0);
            // Max is counted in 240 TPS ticks, so the look-ahead time stays the same
            m_fields->left = std::min(static_cast<int>(g_trajLen * 0.25f / g_realDt), 4800);
            m_fields->startX = fake->getPositionX();
            m_fields->pts.clear();
            m_fields->pts.push_back(fake->getPosition());
            m_fields->run.save();
        }
        m_fields->run.load();
        bool died = false;
        bool const done = this->trajStep(died);
        m_fields->run.save();
        if (!done) return; // old line stays on screen meanwhile
        char const* why = died ? "death" : g_fakeStop ? g_stopWhy
            : m_fields->left > 0 ? "screen edge" : "full length";
        m_fields->left = 0;

        int job = m_fields->job;
        bool hold = job % 2 == 0;
        auto const& pts = m_fields->pts;
        auto line = m_fields->lines[job].data();
        line->clear();
        m_fields->drawn[job] = pts;
        if (!m_fields->info) {
            m_fields->info = CCLabelBMFont::create("", "chatFont.fnt");
            m_fields->info->setScale(0.55f);
            m_fields->info->setAnchorPoint({0.f, 0.5f});
            m_fields->info->setPosition({5.f, 75.f});
            this->addChild(m_fields->info, 1000);
        }
        m_fields->info->setString(fmt::format("{}: {} pts, stopped by {}",
            hold ? "Hold" : "Release", pts.size(), why).c_str());
        this->trajDraw(line, pts, died,
            hold ? ccc4f(0.2f, 1.f, 0.2f, 0.9f) : ccc4f(1.f, 0.35f, 0.35f, 0.9f));
    }
};

// ---------------------------------------------------------------
// Pathfinder tracking: record player 1 clicks and show a readout
// ---------------------------------------------------------------
class $modify(PathInput, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto pl = PlayLayer::get();
        if (pl && static_cast<GJBaseGameLayer*>(pl) == this && isPlayer1 && m_player1 &&
            button == static_cast<int>(PlayerButton::Jump)) {
            double now = m_gameState.m_levelTime;
            if (down) {
                g_clicks.push_back({now, -1.0, m_player1->getPositionX(),
                    m_player1->getPositionY(), m_player1->m_playerSpeed});
                if (g_clicks.size() > 4) g_clicks.pop_front();
            } else if (!g_clicks.empty() && g_clicks.back().held < 0.0) {
                auto& c = g_clicks.back();
                c.held = now - c.down;
                if (std::lround(c.held * 240.0) <= SWIFT_TICKS) g_swifts++;
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

class $modify(PathPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* hud = nullptr;
    };

    void resetLevel() {
        g_clicks.clear();
        g_swifts = 0;
        PlayLayer::resetLevel();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& hud = m_fields->hud;
        if (!hbGet("pf-on") || !m_player1) {
            if (hud) hud->setVisible(false);
            return;
        }
        if (!hud) {
            hud = CCLabelBMFont::create("", "chatFont.fnt");
            hud->setScale(0.55f);
            hud->setAnchorPoint({0.f, 1.f});
            hud->setPosition({5.f, CCDirector::get()->getWinSize().height - 30.f});
            this->addChild(hud, 1000);
        }
        hud->setVisible(true);

        auto align = [](float y) {
            float a = std::fmod(y, 30.f);
            return a < 0.f ? a + 30.f : a;
        };
        float x = m_player1->getPositionX(), y = m_player1->getPositionY();
        std::string t = fmt::format(
            "X {:.3f}  Y {:.3f}\nSpeed {}  Y vel {:.3f}\nAlign {:.3f}  Swifts {}",
            x, y, speedName(m_player1->m_playerSpeed), m_player1->m_yVelocity,
            align(y), g_swifts);
        for (auto const& c : g_clicks) {
            long ticks = std::lround(c.held * 240.0);
            std::string len = c.held < 0.0 ? std::string("held")
                : fmt::format("{}t{}", ticks, ticks <= SWIFT_TICKS ? " SWIFT" : "");
            t += fmt::format("\n{} @ X {:.2f} Y {:.2f} al {:.2f} {}",
                len, c.x, c.y, align(c.y), speedName(c.speed));
        }
        hud->setString(t.c_str());
    }
};

int predictPlan(PlayLayer* pl, int ticks, std::vector<int> const& flips, float* y, float* vy,
                int* flags, bool* stopped) {
    auto layer = static_cast<TrajectoryPlayLayer*>(pl);
    bool stop = false;
    if (bot::split(pl)) { // separate buttons: only the player being searched
        auto p = bot::side() ? pl->m_player2 : pl->m_player1;
        int const life = layer->predict(p, true, ticks, flips, y, vy, flags, &stop);
        g_other = CCPoint(0.f, 0.f);
        g_ys2.clear();
        if (stopped) *stopped = stop;
        return life;
    }
    int life = layer->predict(pl->m_player1, true, ticks, flips, y, vy, flags, &stop);
    g_other = CCPoint(0.f, 0.f);
    g_ys2.clear();
    // dual mode: run player 2 on the same clicks and keep the worse result
    if (pl->m_gameState.m_isDualMode && pl->m_player2) {
        auto rings = g_ringTicks;
        auto xs = g_xs;
        auto ys = g_ys;
        auto vys = g_vys;
        auto states = g_states;
        auto live = g_live;
        int miss = g_missTick;
        auto missObj = g_missObj;
        float y2 = 0.f, vy2 = 0.f;
        int flags2 = 0;
        bool stop2 = false;
        int life2 = layer->predict(pl->m_player2, false, ticks, flips, &y2, &vy2, &flags2, &stop2);
        g_ys2 = g_ys;
        rings.insert(rings.end(), g_ringTicks.begin(), g_ringTicks.end());
        g_ringTicks = rings;
        for (size_t i = 0; i < live.size() && i < g_live.size(); i++) live[i] = live[i] || g_live[i];
        g_live = live;
        g_xs = xs;
        g_ys = ys;
        g_vys = vys;
        g_states = states;
        g_missTick = miss;
        g_missObj = missObj;
        g_other = CCPoint(y2, vy2);
        // a death on the same tick beats "unknown from here"
        if (life2 < life || (life2 == life && stop && !stop2 && life2 < ticks)) {
            life = life2;
            stop = stop2;
            // y and vy stay player 1's: player 2's are in predictOther()
            if (flags) *flags = flags2;
        }
    }
    if (stopped) *stopped = stop;
    return life;
}

// run each plan straight through, then again moving to a saved copy halfway,
// and compare every tick
std::string driftTest(PlayLayer* pl) {
    constexpr int TICKS = 480, SPLIT = 240;
    std::string out;
    for (int gap : {0, 60, 25}) { // no clicks, slow taps, fast taps
        std::vector<int> flips;
        for (int t = 10; gap && t < TICKS; t += gap) flips.push_back(t);
        g_splitAt = -1;
        int const lifeA = predictPlan(pl, TICKS, flips);
        auto const xs = g_xs, ys = g_ys, vys = g_vys;
        g_splitAt = SPLIT;
        int const lifeB = predictPlan(pl, TICKS, flips);
        g_splitAt = -1;
        std::string result = "match";
        for (size_t i = 0; i < std::min(xs.size(), g_xs.size()); i++) {
            float const dx = g_xs[i] - xs[i], dy = g_ys[i] - ys[i], dv = g_vys[i] - vys[i];
            if (dx != 0.f || dy != 0.f || dv != 0.f) {
                result = fmt::format("DRIFT at tick {} dx {:.4f} dy {:.4f} dv {:.4f}", i, dx, dy, dv);
                break;
            }
        }
        if (result == "match" && lifeA != lifeB) result = "DIFFERENT END";
        if (static_cast<int>(xs.size()) <= SPLIT) result = "not tested (ended before the split)";
        out += fmt::format("gap {}: {} (lived {} / {})\n", gap, result, lifeA, lifeB);
    }
    return out;
}

// ---------- object paths (playing and editor) and the editor hitbox trail ----------
#include <Geode/modify/LevelEditorLayer.hpp>
#include <unordered_map>

// Draws where objects in groups have moved. Only those can be moved by triggers.
struct PathTracer {
    Ref<CCDrawNode> node;
    std::vector<std::pair<GameObject*, CCPoint>> objects; // last seen position
    bool scanned = false;
    int segments = 0;

    void clear() {
        if (node) node->clear();
        objects.clear();
        scanned = false;
        segments = 0;
    }
    void update(GJBaseGameLayer* game) {
        if (!hbGet("hb-paths")) return this->clear();
        if (!game->m_objectLayer || !game->m_objects) return;
        if (!node) {
            node = CCDrawNode::create();
            game->m_objectLayer->addChild(node, 1000);
        }
        if (!scanned) {
            scanned = true;
            for (auto obj : CCArrayExt<GameObject*>(game->m_objects))
                if (obj && !obj->m_isTrigger && obj->m_groupCount > 0)
                    objects.push_back({obj, obj->getRealPosition()});
            return;
        }
        for (auto& [obj, last] : objects) {
            CCPoint const now = obj->getRealPosition();
            if (ccpDistanceSQ(now, last) < 1.f) continue;
            if (segments >= 12000) { node->clear(); segments = 0; } // keep the lag bounded
            node->drawSegment(last, now, 0.5f, ccc4f(1.f, 0.9f, 0.1f, 0.8f));
            segments++;
            last = now;
        }
    }
};

class $modify(PathTracePlayLayer, PlayLayer) {
    struct Fields { PathTracer paths; };
    void resetLevel() {
        PlayLayer::resetLevel();
        m_fields->paths.clear();
        g_steps.clear();
    }
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        m_fields->paths.update(this);
    }
};

class $modify(TraceEditor, LevelEditorLayer) {
    struct Fields {
        PathTracer paths;
        Ref<CCDrawNode> trail;
        Ref<CCDrawNode> preview;
        std::deque<TrailBox> boxes;
        CCRect last[2];
        bool hasLast[2] = {false, false};
        int drawn = 0;
    };

    void clearTraces(bool keepPaths = false) {
        if (!keepPaths) m_fields->paths.clear();
        if (m_fields->trail) m_fields->trail->clear();
        m_fields->boxes.clear();
        m_fields->hasLast[0] = m_fields->hasLast[1] = false;
        m_fields->drawn = 0;
        g_steps.clear();
    }
    bool init(GJGameLevel* level, bool noUI) {
        g_editorTest = false;
        g_steps.clear();
        if (!LevelEditorLayer::init(level, noUI)) return false;
        this->schedule(schedule_selector(TraceEditor::previewTick), 0.25f);
        return true;
    }
    // Object Paths without playtesting: worked out from the Move triggers
    void previewTick(float) {
        auto& node = m_fields->preview;
        if (node) node->clear();
        if (!hbGet("hb-paths")) return m_fields->paths.clear();
        // real paths from the last playtest replace the estimate
        if (g_editorTest || m_fields->paths.segments > 0 || !m_objectLayer || !m_objects) return;
        if (!node) {
            node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1000);
        }

        std::unordered_map<int, std::vector<GameObject*>> groups;
        std::vector<EffectGameObject*> moves;
        for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
            if (!obj) continue;
            if (obj->m_objectID == 901) {
                if (auto e = typeinfo_cast<EffectGameObject*>(obj)) moves.push_back(e);
            }
            if (obj->m_isTrigger) continue;
            forEachGroup(obj, [&](int g) { groups[g].push_back(obj); });
        }
        // left to right, so several moves on one object chain together
        std::sort(moves.begin(), moves.end(), [](auto a, auto b) {
            return a->getPositionX() < b->getPositionX();
        });

        std::unordered_map<GameObject*, CCPoint> at; // where each object has got to
        auto where = [&](GameObject* o) {
            auto it = at.find(o);
            return it != at.end() ? it->second : o->getPosition();
        };
        int segments = 0;
        for (auto t : moves) {
            // these follow the player or camera, so there is no fixed path
            if (t->m_lockToPlayerX || t->m_lockToPlayerY || t->m_lockToCameraX || t->m_lockToCameraY) continue;
            auto members = groups.find(t->m_targetGroupID);
            if (members == groups.end()) continue;

            // 10 in the trigger = 1 block (30 units); small step: 30 = 1 block
            CCPoint offset = t->m_moveOffset * (t->m_smallStep ? 1.f : 3.f);
            if (t->m_useMoveTarget) {
                auto target = groups.find(t->m_centerGroupID);
                if (target == groups.end()) continue;
                auto center = groups.find(t->m_targetModCenterID);
                auto anchor = center != groups.end() ? center->second.front() : members->second.front();
                offset = where(target->second.front()) - where(anchor);
                if (t->m_moveTargetMode == MoveTargetType::XOnly) offset.y = 0.f;
                if (t->m_moveTargetMode == MoveTargetType::YOnly) offset.x = 0.f;
            }
            if (offset.x == 0.f && offset.y == 0.f) continue;

            for (auto obj : members->second) {
                if (segments >= 4000) return; // keep the editor smooth
                // only triggers that fire while this object is on screen
                float const dx = t->getPositionX() - obj->getPositionX();
                if (dx < -450.f || dx > 150.f) continue;
                CCPoint const from = where(obj), to = from + offset;
                node->drawSegment(from, to, 0.5f, ccc4f(0.2f, 0.9f, 1.f, 0.8f));
                node->drawDot(to, 2.f, ccc4f(0.2f, 0.9f, 1.f, 0.9f));
                at[obj] = to;
                segments++;
            }
        }
    }
    void onPlaytest() {
        if (m_fields->preview) m_fields->preview->clear();
        this->clearTraces();
        LevelEditorLayer::onPlaytest();
        g_editorTest = true;
    }
    void onStopPlaytest() {
        g_editorTest = false;
        LevelEditorLayer::onStopPlaytest();
        this->clearTraces(true); // keep the recorded paths until the next playtest
    }
    void postUpdate(float dt) {
        LevelEditorLayer::postUpdate(dt);
        if (!g_editorTest) return;
        m_fields->paths.update(this);
        this->drawTrail();
    }
    void drawTrail() {
        std::vector<TrailBox> steps;
        steps.swap(g_steps);
        auto& f = *m_fields.self();
        if (!hbGet("hb-trail")) {
            if (f.trail) f.trail->clear();
            f.boxes.clear();
            return;
        }
        if (!m_objectLayer) return;
        if (!f.trail) {
            f.trail = CCDrawNode::create();
            m_objectLayer->addChild(f.trail, 1001);
        }
        bool const inf = hbGet("hb-inf"), opt = hbGet("hb-opt");
        auto const color = ccc4f(1.f, 0.6f, 0.f, 0.5f);
        for (auto const& t : steps) {
            if (opt && f.hasLast[t.who] && !movedEnough(t.r, f.last[t.who])) continue;
            f.last[t.who] = t.r;
            f.hasLast[t.who] = true;
            if (!inf) f.boxes.push_back(t);
            else if (f.drawn < 20000) { drawBox(f.trail.data(), t.r, color); f.drawn++; }
        }
        if (inf) return;
        size_t const cap = static_cast<size_t>(hbTrailLen()) * 4 * (m_gameState.m_isDualMode ? 2 : 1);
        while (f.boxes.size() > cap) f.boxes.pop_front();
        f.trail->clear();
        for (auto const& t : f.boxes) drawBox(f.trail.data(), t.r, color);
    }
};

// ---------- speedhack and frame stepper ----------
class StepButtons : public CCMenu {
public:
    ButtonSprite* m_toggle = nullptr;

    static StepButtons* create() {
        auto ret = new StepButtons();
        if (!ret->init()) { delete ret; return nullptr; }
        ret->autorelease();
        ret->setPosition({0.f, 0.f});
        ret->setTouchPriority(-500); // taps here must not count as jumps
        auto add = [ret](ButtonSprite* spr, float x, SEL_MenuHandler cb) {
            spr->setScale(0.7f);
            auto btn = CCMenuItemSpriteExtra::create(spr, ret, cb);
            btn->setPosition({x, 25.f});
            ret->addChild(btn);
        };
        add(ButtonSprite::create("Step"), 35.f, menu_selector(StepButtons::onStep));
        ret->m_toggle = ButtonSprite::create("Resume");
        add(ret->m_toggle, 105.f, menu_selector(StepButtons::onResume));
        return ret;
    }

    void onStep(CCObject*) {
        if (g_frozen) g_stepsLeft = g_stepCount;
        g_frozen = true; // while running, the first tap only freezes
    }
    void onResume(CCObject*) {
        g_frozen = !g_frozen;
        g_stepsLeft = 0;
    }
};

class $modify(StepLayer, GJBaseGameLayer) {
    // must run before the TPS hook, so one step is exactly one physics tick
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("GJBaseGameLayer::update", Priority::First);
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (!g_stepper || !g_frozen || !pl || static_cast<GJBaseGameLayer*>(pl) != this)
            return GJBaseGameLayer::update(dt);
        if (g_stepsLeft <= 0) {
            static_cast<TrajectoryPlayLayer*>(pl)->updateTrajectory();
            return;
        }
        // one tick per call; a big count carries on next frame so the game never hangs
        auto const start = std::chrono::steady_clock::now();
        do {
            --g_stepsLeft;
            int const tps = tpsctl::active ? tpsctl::get() : 240;
            GJBaseGameLayer::update(std::min(1.f, m_gameState.m_timeWarp) / static_cast<float>(tps));
        } while (g_stepsLeft > 0 && std::chrono::steady_clock::now() - start < std::chrono::milliseconds(8));
    }
};

class $modify(SpeedScheduler, CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        bool const playing = pl && !pl->m_isPaused;

        if (pl && pl->m_uiLayer) {
            auto menu = static_cast<StepButtons*>(pl->m_uiLayer->getChildByID("step-buttons"_spr));
            if (!menu && g_stepper) {
                menu = StepButtons::create();
                menu->setID("step-buttons"_spr);
                pl->m_uiLayer->addChild(menu, 1000);
            }
            if (menu) {
                menu->setVisible(g_stepper);
                menu->m_toggle->setString(g_frozen ? "Resume" : "Freeze");
            }
        }

        // music follows the speed and stops while frozen
        float const pitch = playing ? g_speed : 1.f;
        bool const mute = playing && g_stepper && g_frozen;
        static float lastPitch = 1.f;
        static bool lastMute = false;
        if (pitch != lastPitch || mute != lastMute) {
            FMOD::ChannelGroup* master = nullptr;
            auto audio = FMODAudioEngine::sharedEngine();
            if (audio && audio->m_system && audio->m_system->getMasterChannelGroup(&master) == FMOD_OK && master) {
                master->setPitch(pitch);
                master->setPaused(mute);
                lastPitch = pitch;
                lastMute = mute;
            }
        }

        CCScheduler::update(dt * pitch);
    }
};
 