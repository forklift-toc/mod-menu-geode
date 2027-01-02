#include "shared.hpp"
#include "bot.hpp"

static PlayerObject* g_fakePlayer = nullptr;
static int g_killer = 0; // object id that ended the last prediction (0 = unknown)
int predictKiller() { return g_killer; }
static GameObject* g_killObj = nullptr;
GameObject* predictKillObject() { return g_killObj; }
static std::map<GameObject*, int> g_slow; // portals seen to act late, and by how many steps
static std::multiset<GameObject*> g_late; // one entry per step already waited
static std::map<GameObject*, int> g_slow2; // player 2's own portal delays
static std::map<GameObject*, int> g_early2; // and its early portals
static std::set<GameObject*> g_p2Skip; // 2P: portals the real player 2 never took
static std::map<GameObject*, std::pair<int, char const*>> g_padSeen; // what the last run did at each blue pad
static std::map<GameObject*, int> g_early; // portals seen to act before the sim touched them
static std::map<GameObject*, int> g_swaps; // times a correction was taken back
static std::set<GameObject*> g_phantom; // blocks the sim landed on and the real player fell through
static std::vector<GameObject*> g_grounds; // per tick: what the hidden player stood on
// gravity portals usually act late in the same way for a whole gamemode, so what
// one portal showed is the first guess for the next (0 cube ... 7 swing)
static int g_gravityLag[8] = {};
static std::map<GameObject*, int> g_portalMode; // gamemode that last went through each gravity portal
static bool gravityPortal(GameObject* obj) {
    return obj->m_objectID == 10 || obj->m_objectID == 11 || obj->m_objectID == 2926;
}
static int modeOf(PlayerObject* p) {
    return p->m_isShip ? 1 : p->m_isBird ? 2 : p->m_isBall ? 3 : p->m_isDart ? 4
        : p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0;
}
static void countGravityLag(GameObject* obj, int by) {
    auto const m = g_portalMode.find(obj);
    if (m != g_portalMode.end())
        g_gravityLag[m->second] = std::clamp(g_gravityLag[m->second] + by, -2, 3);
}
static std::vector<std::pair<int, GameObject*>> g_flips; // tick and portal, last prediction
// the same for player 2's route being played: the other player is searched
// after it, which overwrites g_flips
static std::vector<std::pair<int, GameObject*>> g_p2Flips;
static std::vector<std::pair<int, GameObject*>> g_p1Flips; // and player 1's
// teleports: the ones the last prediction used, and where the game really put us
static std::vector<std::pair<int, GameObject*>> g_tps;
struct Landing { float y; bool flipped; };
static std::map<GameObject*, Landing> g_landings;
static bool g_lenient = false; // ignore guessed crashes into moving blocks
// orbs seen to ignore a held click: the oldest press (in steps) they may still take
static std::map<GameObject*, int> g_fresh;
static std::map<GameObject*, int> g_firedAge; // press age when the sim last fired each orb
static std::set<GameObject*> g_ghost; // orbs the game doesn't have where the sim does
// dash orbs the real game has shown to travel with the player
static std::set<GameObject*> g_followers;
// grouped orbs can be switched on and off, so these are only missing around one x
static std::map<GameObject*, float> g_ghostAt;
static bool ghostOrb(GameObject* orb, float x) {
    if (g_ghost.count(orb)) return true;
    auto const at = g_ghostAt.find(orb);
    return at != g_ghostAt.end() && std::abs(x - at->second) < 45.f;
}
static std::vector<std::pair<int, GameObject*>> g_fired; // tick and orb, last prediction
static int g_pressTick = -1000;
static GameObject* g_padNear = nullptr; // closest blue pad to the hidden player this tick
static int g_splitAt = -1; // drift test: move to a saved copy at this tick
// tree search: saved states a prediction can resume from and write to (-1 = none)
static constexpr int SIM_SLOTS = bot::LIVE_SLOT_FIRST + bot::LIVE_SLOTS;
static std::vector<std::pair<int, float>> g_speeds; // dual: player 1's speed changes, by tick
static float g_twinY = 0.f; // second player created by a dual portal mid-simulation
static int g_resumeSlot = -1, g_saveSlot = -1, g_startedAt = 0;
static bool g_saved = false;
// shared dual: speed portals only player 2 touched, fed back into player 1's run
static std::vector<std::pair<int, float>> g_speedsBack;
// 2P: where the real game changed speed (x, speed). One player touching a portal
// changes both, but a player searched alone only sees its own touch
static std::vector<std::pair<float, float>> g_realSpeeds;
static std::string g_speedsKey; // the level they were loaded for
// kept on disk, so each spot only has to surprise us once
static std::filesystem::path speedsFile(PlayLayer* pl) {
    auto const key = fmt::format("speeds-{}-{}.txt", static_cast<int>(pl->m_level->m_levelID.value()),
        std::hash<std::string>{}(std::string(pl->m_level->m_levelName)));
    return std::filesystem::path(Mod::get()->getSaveDir().string()) / key;
}
static void loadSpeeds(PlayLayer* pl) {
    if (!pl || !pl->m_level) return;
    auto const file = speedsFile(pl).string();
    if (file == g_speedsKey) return;
    g_speedsKey = file;
    g_realSpeeds.clear();
    std::istringstream in(utils::file::readString(file).unwrapOr(""));
    float x, speed;
    while (in >> x >> speed) g_realSpeeds.push_back({x, speed});
}
static int g_redo = 0; // how many times this pair has been run again
// shared dual: gravity portals one player takes turn the other the opposite way
struct GravEvent {
    int tick; bool flipped; int mode; // mode: of the player who took it
    bool operator==(GravEvent const&) const = default;
};
static std::vector<GravEvent> g_gravs;     // player 1's
static std::vector<GravEvent> g_gravsBack; // player 2's
// walked off an edge: the game still takes a ground jump while the fall is this slow
// (real jumps seen at 0.57 and 1.48; the exact limit is an estimate. A MISMATCH
// with sim st 1, real st 0 while nothing is pressed means it's too high)
static bool g_ledge = false;
static constexpr double LEDGE_FALL = -1.0; // off: a later log showed the game refusing these jumps
// shared dual: player 2's line, drawn beside player 1's
static std::vector<cocos2d::CCPoint> g_path2;
std::vector<cocos2d::CCPoint> const& predictPath2() { return g_path2; }
void predictResume(int from, int save) { g_resumeSlot = from; g_saveSlot = save; }
int predictResumeTick() { return g_startedAt; }
void predictLenient(bool on) { g_lenient = on; }
static int g_heldAtStart = -1; // tree search: button state to start from (-1 = the real one)
void predictHeld(int held) { g_heldAtStart = held; }
static std::vector<std::pair<int, int>> const* g_walk = nullptr;
void predictWalk(std::vector<std::pair<int, int>> const* walk) { g_walk = walk; }
static void walkFake(PlayerObject* p, int dir) {
    p->releaseButton(PlayerButton::Left);
    p->releaseButton(PlayerButton::Right);
    if (dir) p->pushButton(dir < 0 ? PlayerButton::Left : PlayerButton::Right);
}
// hazards that follow the player aren't where the sim looks: remember the height
// at which they killed the real one, around the place it happened
struct KillZone {
    float y, from, to; bool floor; bool off = false;
    bool spot = false; // only right at this height, not everything past it
    bool covers(float px, float py) const {
        if (px < from || px > to) return false;
        if (spot) return std::abs(py - y) <= 1.5f;
        return floor ? py <= y + 0.5f : py >= y - 0.5f;
    }
};
static std::vector<KillZone> g_zones;
struct KillBox { cocos2d::CCRect box; float x; GameObject* obj; };
static std::vector<KillBox> g_boxes; // where moving objects really killed
// what each toggle orb switched when it was really clicked
struct ToggleFx { std::vector<GameObject*> off, on; };
static std::map<GameObject*, ToggleFx> g_toggles;
static std::set<GameObject*> g_simOff, g_simOn; // state of the current sim run
static GameObject* g_toggleOrb = nullptr; // clicked for real, effect not read yet
static std::map<GameObject*, bool> g_toggleBefore;
static PlayLayer* g_toggleLayer = nullptr;
static void watchToggle(PlayLayer* pl, GameObject* orb) {
    if (pl != g_toggleLayer) { g_toggles.clear(); g_toggleLayer = pl; }
    g_toggleBefore.clear();
    for (auto o : CCArrayExt<GameObject*>(pl->m_objects))
        if (o->m_groupCount > 0) g_toggleBefore[o] = o->m_isGroupDisabled;
    g_toggleOrb = orb;
}
static void readToggle(PlayLayer* pl) {
    if (!g_toggleOrb || pl != g_toggleLayer) return;
    ToggleFx fx;
    bool usable = true;
    for (auto const& [o, was] : g_toggleBefore) {
        if (o->m_isGroupDisabled == was) continue;
        if (!was) { fx.off.push_back(o); continue; }
        // switched on: only hazards can be simulated, a new solid keeps the old stop
        if (o->m_objectType == GameObjectType::Solid) usable = false;
        if (o->m_objectType == GameObjectType::Hazard || o->m_objectType == GameObjectType::AnimatedHazard) fx.on.push_back(o);
    }
    // nothing changed (reloaded, or a delayed spawn): learn nothing
    if (usable && (!fx.off.empty() || !fx.on.empty())) g_toggles[g_toggleOrb] = fx;
    g_toggleOrb = nullptr;
}
// floor and ceiling the game really set after each dual portal
static std::map<GameObject*, std::pair<float, float>> g_dualBounds;
static GameObject* g_dualEntered = nullptr; // real entry, limits not read yet
std::string predictEntries();
void predictForgetPortals() { predictEntries(); g_p2Skip.clear(); g_padSeen.clear(); g_dualBounds.clear(); g_realSpeeds.clear(); g_speedsKey.clear(); g_dualEntered = nullptr; g_slow.clear(); g_slow2.clear(); g_early2.clear(); g_early.clear(); g_flips.clear(); g_p2Flips.clear(); g_p1Flips.clear(); g_swaps.clear(); g_fresh.clear(); g_firedAge.clear(); g_ghost.clear(); g_followers.clear(); g_ghostAt.clear(); g_fired.clear(); g_zones.clear(); g_boxes.clear(); g_portalMode.clear(); g_phantom.clear(); g_grounds.clear(); g_tps.clear(); g_landings.clear(); std::fill(std::begin(g_gravityLag), std::end(g_gravityLag), 0); }
// 0 = nothing new, 1 = the real player touches it but ignored the held click,
// 2 = the real player isn't touching it at all (toggled off or moved away)
int predictOrbMissed(int tick, PlayerObject* real) {
    for (auto const& [t, obj] : g_fired) {
        if (t != tick) continue;
        bool const touching = real && real->m_touchingRings && real->m_touchingRings->containsObject(obj);
        if (touching) {
            // held since before this search: any press made during it is still fine.
            // Pressed during it and refused all the same: it has to be newer than that
            auto const age = g_firedAge.find(obj);
            int const limit = std::max(0, (age == g_firedAge.end() ? 1 << 30 : age->second) - 1);
            auto const had = g_fresh.find(obj);
            if (had != g_fresh.end() && had->second <= limit) return 0;
            g_fresh[obj] = limit;
            return 1;
        }
        // never write off a dash orb: it can follow the player, so one bad guess
        // hid it from the sim for the rest of the level. "Needs a fresh click"
        // above is still learned
        if (obj->m_objectID == 1704 || obj->m_objectID == 1751) return 0;
        // an older click may already be used up: try "needs a fresh click"
        // before deciding the orb isn't there
        auto const age = g_firedAge.find(obj);
        if (age != g_firedAge.end() && age->second > 0 && age->second < (1 << 30)
            && !g_fresh.count(obj)) {
            g_fresh[obj] = age->second - 1;
            return 1;
        }
        // fake orbs are often grouped (toggled off later, so the sim still sees them)
        if (obj->m_groupCount > 0) {
            if (!real || ghostOrb(obj, real->getPositionX())) return 0;
            g_ghostAt[obj] = real->getPositionX();
            return 2;
        }
        return g_ghost.insert(obj).second ? 2 : 0;
    }
    return 0;
}
// the sim landed on this tick and the real player kept falling: if it was a block
// under the hidden player's feet, stop colliding with it. Returns it, or null
GameObject* predictPhantom(int tick, float x, float simY, bool flipped) {
    if (tick < 0 || tick >= static_cast<int>(g_grounds.size())) return nullptr;
    auto const obj = g_grounds[tick];
    if (!obj || bot::isMover(obj)) return nullptr;
    auto const r = obj->getObjectRect();
    float const top = flipped ? r.getMinY() : r.getMaxY();
    float const depth = std::abs(simY - top); // half the hitbox: 15, 9 mini, 5 or 3 wave
    bool const under = x > r.getMinX() - 12.f && x < r.getMaxX() + 12.f;
    if (!under || depth < 3.f || depth > 17.f) return nullptr;
    return g_phantom.insert(obj).second ? obj : nullptr;
}
// the sim fired several stacked orbs with one click and the game went another way:
// keep the first and stop firing the rest. True if something was learned
bool predictStacked(int tick) {
    bool first = true, learned = false;
    for (auto const& [t, obj] : g_fired) {
        if (t != tick) continue;
        if (first) first = false;
        else if (g_ghost.insert(obj).second) learned = true;
    }
    return learned;
}
bool predictLate(int tick) {
    for (auto const& [t, obj] : g_p1Flips)
        if (t == tick) {
            // "late" takes back an earlier "early" (a few times, never forever)
            if (auto e = g_early.find(obj); e != g_early.end()) {
                if (++g_swaps[obj] > 6) return false;
                if (--e->second <= 0) {
                    g_early.erase(e);
                    g_slow.emplace(obj, 0); // known now: don't guess it again
                }
                return true;
            }
            int& wait = g_slow[obj];
            // the most a portal can be late, as time rather than a step count
            if (wait >= 30 * std::max(1, bot::tickScale() / 16)) return false;
            if (wait == 0) countGravityLag(obj, 1);
            wait++;
            return true;
        }
    return false;
}
bool predictEarly(int tick) {
    for (auto const& [t, obj] : g_p1Flips)
        if (t == tick) {
            if (auto s = g_slow.find(obj); s != g_slow.end() && s->second > 0) {
                if (++g_swaps[obj] > 6) return false;
                if (--s->second == 0) countGravityLag(obj, -1); // stays as a known 0
                return true;
            }
            int& step = g_early[obj];
            if (step >= 3) return false;
            // step 1 only undoes the gravity portals' shrunken box: on size and mode
            // portals it changes nothing, so start those at 2
            step += step == 0 && !gravityPortal(obj) ? 2 : 1;
            return true;
        }
    return false;
}
bool predictSaved() { return g_saved; }
// 2P speed changes replayed from a recorded x: the game took this one later
bool predictMoveSpeed(float from, float to) {
    bool moved = false;
    for (auto& [x, speed] : g_realSpeeds)
        if (x > from - 3.f && x <= from + 1.f && to > x) { x = to; moved = true; }
    auto const pl = PlayLayer::get();
    if (moved && pl && pl->m_level) {
        std::string out;
        for (auto const& [at, s] : g_realSpeeds) out += fmt::format("{} {}\n", at, s);
        (void)utils::file::writeString(speedsFile(pl).string(), out);
    }
    return moved;
}
// 2P: the portal the sim took on this tick does nothing for player 2
void predictKeepP2Flips() { g_p2Flips = g_flips; }
void predictKeepP1Flips() { g_p1Flips = g_flips; }
// for the log: the portals learning can see around this tick, and what it knows
std::string predictFlipNote(bool second, int tick) {
    auto const& flips = second ? g_p2Flips : g_p1Flips;
    auto const& slow = second ? g_slow2 : g_slow;
    auto const& early = second ? g_early2 : g_early;
    std::string out = fmt::format("  LEARNDBG p{} tick {} | {} kept portals:", second ? 2 : 1, tick, flips.size());
    for (auto const& [t, obj] : flips) {
        if (std::abs(t - tick) > 30) continue;
        auto const s = slow.find(obj);
        auto const e = early.find(obj);
        out += fmt::format(" [t{} id{} x{:.5f} slow{} early{} skip{}]", t, obj->m_objectID, obj->getPositionX(),
            s == slow.end() ? -1 : s->second, e == early.end() ? -1 : e->second,
            second ? static_cast<int>(g_p2Skip.count(obj)) : 0);
    }
    return out;
}
bool predictLateP2(int tick) {
    for (auto const& [t, obj] : g_p2Flips)
        if (t == tick) {
            int& wait = g_slow2[obj];
            if (wait >= 30 * std::max(1, bot::tickScale() / 16)) return false;
            ++wait;
            return true;
        }
    return false;
}
void predictEarlyP2(int tick) {
    for (auto const& [t, obj] : g_p2Flips)
        if (t == tick) {
            auto const it = g_slow2.find(obj);
            if (it != g_slow2.end() && it->second > 0) --it->second;
            return;
        }
}
bool predictEarlierP2(int tick) {
    for (auto const& [t, obj] : g_p2Flips)
        if (t == tick) {
            if (auto s = g_slow2.find(obj); s != g_slow2.end() && s->second > 0) {
                if (++g_swaps[obj] > 6) return false;
                --s->second;
                return true;
            }
            int& step = g_early2[obj];
            if (step >= 3) return false;
            ++step; // step 1 only undoes the gravity portal's shrunken box
            return true;
        }
    return false;
}
bool predictSkipP2(int tick) {
    for (auto const& [t, obj] : g_p2Flips)
        if (t == tick) return g_p2Skip.insert(obj).second;
    return false;
}
// for the log: why a blue pad did or didn't fire in the sim
std::string predictPadNote(GameObject* obj) {
    auto const it = g_padSeen.find(obj);
    if (it == g_padSeen.end()) return "the sim never touched it";
    return fmt::format("sim tick {}: {}", it->second.first, it->second.second);
}
static float g_deadW = 0.f, g_deadH = 0.f; // hidden player's hitbox where it last died
cocos2d::CCPoint predictDeadSize() { return {g_deadW, g_deadH}; }
void predictKillZone(float x, float y, bool floor) { g_zones.push_back({y, x - 150.f, x + 600.f, floor}); }
// platforms that sink under the player: how far they had dropped, each tick
// after landing, measured on the real player
struct Sink { cocos2d::CCRect rest; std::vector<float> drop; int realTick = -1; };
static std::map<GameObject*, Sink> g_sinks;
static std::map<GameObject*, int> g_simSink; // ticks ridden in this sim run
static PlayLayer* g_sinkLayer = nullptr;
static bool standsOn(PlayerObject* p, cocos2d::CCRect const& r, float slack) {
    auto const me = p->getObjectRect();
    float const gap = p->m_isUpsideDown ? r.getMinY() - me.getMaxY() : me.getMinY() - r.getMaxY();
    return std::abs(gap) <= slack && me.getMaxX() > r.getMinX() && me.getMinX() < r.getMaxX();
}
void predictWatchFloor(GameObject* obj) {
    if (obj->m_groupCount == 0) return; // no group, nothing can move it
    if (g_sinkLayer != PlayLayer::get()) { g_sinks.clear(); g_sinkLayer = PlayLayer::get(); }
    // back up by what it has already sunk, so the rest position is the start one
    auto r = obj->getObjectRect();
    r.origin.y += obj->m_startPosition.y - obj->getPositionY();
    g_sinks.try_emplace(obj, Sink{r});
}
void predictRealFloor(PlayerObject* p) {
    if (g_sinkLayer != PlayLayer::get()) return;
    for (auto& [obj, s] : g_sinks) {
        if (!p->m_isOnGround || !standsOn(p, obj->getObjectRect(), 3.f)) { s.realTick = -1; continue; }
        size_t const n = static_cast<size_t>(++s.realTick);
        if (n == s.drop.size()) s.drop.push_back(s.rest.getMinY() - obj->getObjectRect().getMinY());
    }
}
void predictForgetZones() { g_zones.clear(); g_boxes.clear(); }
void predictKillBox(GameObject* obj, float x) { g_boxes.push_back({obj->getObjectRect(), x, obj}); }
// one place only: a death with no killer says nothing about the rest of the level
void predictKillSpot(float x, float y, bool floor) { g_zones.push_back({y, x - 3.f, x + 3.f, floor, false, true}); }
// could the hidden player still fire an orb with the press it is holding?
static int g_otherBits = 0;       // shared dual: player state the last run can't show
static std::vector<int> g_states2; // shared dual: player 2's ground and gravity per tick
std::vector<int> const& predictStates2() { return g_states2; }
int predictClick() {
    if (!g_fakePlayer) return 0;
    // mini and dashing go in too, or the tree merges them with normal states
    return (g_fakePlayer->m_stateRingJump ? 1 : 0) | (g_fakePlayer->m_jumpBuffered ? 2 : 0)
        | (g_fakePlayer->m_vehicleSize < 1.f ? 4 : 0) | (g_fakePlayer->m_isDashing ? 8 : 0)
        | g_otherBits;
}
static bool g_fakeDead = false;
static bool g_fakeStop = false;  // prediction ends at things we must not activate
static bool g_simulating = false;
static bool g_fakeHold = false;          // is this path holding jump?
static std::set<GameObject*> g_used;     // pads/orbs already used by this path
static std::map<GameObject*, int> g_usedAt; // tick each orb last fired on
static float g_tpX = -1e9f, g_tpY = 0.f; // where this path last teleported
static char const* g_stopWhy = "";
static PlayerObject* g_src = nullptr; // real player the hidden one is copying
char const* predictWhy() { return g_stopWhy; } // why the last prediction stopped ("" = died or finished)
// ticks at which the simulated player first touched each orb
static int g_simTick = 0;
int predictTickNow() { return g_simTick; } // for the freeze recorder, read from its thread
static bool g_movedRing = false; // this orb contact was tested at its moved position
static std::vector<RingObject*> g_touching; // orbs the hidden player overlapped on the last tick
static bool g_predicting = false; // the bot is predicting, not the preview line
static std::set<GameObject*> g_ringsMet;
static std::vector<int> g_ringTicks;
static std::set<int> g_dashTicks; // ticks where a dash orb was first touched
// orbs of any kind under the hidden player on each tick, for the multi-click search
static std::map<int, int> g_orbsAt;
int predictOrbsAt(int tick) {
    auto const it = g_orbsAt.find(tick);
    return it == g_orbsAt.end() ? 0 : it->second;
}
bool predictDashAt(int tick) { return g_dashTicks.count(tick) > 0; }
static std::set<int> g_multiTicks; // ticks where a multi-activate orb was first touched
bool predictMultiAt(int tick) { return g_multiTicks.count(tick) > 0; }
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
static std::vector<char> g_minis; // per tick: was the player mini
std::vector<char> const& predictMinis() { return g_minis; }
std::vector<float> const& predictYs() { return g_ys; }
static std::vector<float> g_ys2; // player 2 heights of the last prediction
std::vector<float> const& predictYs2() { return g_ys2; }
static std::vector<float> g_vys2; // player 2 speeds, for the log
std::vector<float> const& predictVys2() { return g_vys2; }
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
static double g_timeStep = 0.0;
static float g_realDt = 0.25f; // step the game last used for the real player
static bool g_dtSeen = false;  // false until a real step since the last reset
bool predictStepKnown() { return g_dtSeen; }
// pathfinder tab: tracking only for now, no searching yet
struct ClickInfo {
    double down;          // level time of the press
    double held = -1.0;   // seconds held, -1 while still held
    float x, y, speed;
};
static std::deque<ClickInfo> g_clicks; // last few player 1 clicks
static int g_swifts = 0;
// a multi-activate orb that ate a real press, per player
static RingObject* g_swiftOrb[2] = {nullptr, nullptr};

// swift = pressed and released on the same frame (240 TPS tick), so 0 ticks held
static constexpr int SWIFT_TICKS = 0;

static char const* speedName(float s) {
    return s < 0.8f ? "0.5x" : s < 1.0f ? "1x" : s < 1.2f ? "2x" : s < 1.45f ? "3x" : "4x";
}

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
    {3503, {12.8, false}},
    {3511, {12.8, false}},
    {3514, {9.6, false}},
    {3515, {7.68, false}},
    {3605, {8.944, false}},
    {8409, {-3.6545, true}},
    {14003, {4.48, false}},
    {14011, {8.32, false}},
    {14014, {6.24, false}},
    {133003, {-14, false}},
    {133206, {12, false}},
    {133214, {12, false}},
    {133303, {12.522, false}},
    {133311, {11.448, false}},
    {133314, {9.2982, false}},
    {133315, {7.4388, false}},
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
std::string learnedText() {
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
            perfect += fmt::format("P{} at {:.5f}s\n", who + 1, c.t);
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
    double vel = it->second.yVel;
    // green orb on the ground modes: follows the jump speed, which changes with
    // the speed portal. A value saved at one speed is wrong at the others
    bool const flies = p->m_isShip || p->m_isBird || p->m_isDart || p->m_isSwing;
    if (obj->m_objectID == 1022 && !flies) {
        float const sp = p->m_playerSpeed;
        vel = sp < 0.8f ? 10.620032 : sp < 1.0f ? 11.180032 : sp < 1.2f ? 11.420032 : 11.230032;
        if (p->m_isBall || p->m_isSpider) vel *= 0.7;
        if (p->m_vehicleSize < 1.f) vel *= 0.8;
    }
    if (it->second.flips) p->flipGravity(!p->m_isUpsideDown, true);
    p->m_yVelocity = p->m_isUpsideDown ? -vel : vel;
    p->m_isOnGround = false;
    p->m_isAccelerating = true; // or the ship/ufo speed cap cuts the boost at once
    return true;
}

// airborne speed change per step, [0] real player, [1] hidden player
// split by gamemode, mini and flip: one mixed average can't be compared
static double g_gravSum[2][32] = {};
static long g_gravN[2][32] = {};

std::string predictGravity() {
    static char const* const names[8] = {"cube", "ship", "ufo", "ball", "wave", "robot", "spider", "swing"};
    std::string text = fmt::format("GRAVITY per step, dt {:.6f}", g_realDt);
    for (int k = 0; k < 32; k++) {
        if (!g_gravN[0][k] && !g_gravN[1][k]) continue;
        auto avg = [k](int i) { return g_gravN[i][k] ? g_gravSum[i][k] / g_gravN[i][k] : 0.0; };
        text += fmt::format("\n  {} mini {} flip {}: real {:.6f} ({} steps) sim {:.6f} ({} steps)",
            names[k / 4], (k / 2) % 2, k % 2, avg(0), g_gravN[0][k], avg(1), g_gravN[1][k]);
        for (int i = 0; i < 2; i++) { g_gravSum[i][k] = 0.0; g_gravN[i][k] = 0; }
    }
    return text;
}

// record the real step, so TPS mods and time warp are followed
// What the real game does with clicks played by hand (robot, Tree Search off,
// Recon Logger on). Uploaded on death, restart or quit
namespace autotest { void upload(std::string const& text); }
static std::string g_hand;
static int g_handSteps = 0; // physics steps still to record after a click

static void handNote(char const* what, PlayerObject* p) {
    if (g_hand.size() > 200000) return;
    auto pl = PlayLayer::get();
    g_hand += fmt::format("{} t {:.5f} x {:.5f} y {:.5f} vy {:.5f} ground {} ringjump {} buffered {}\n",
        what, pl ? static_cast<double>(pl->m_gameState.m_levelTime) : 0.0, p->getPositionX(),
        p->getPositionY(), static_cast<double>(p->m_yVelocity), +p->m_isOnGround,
        +p->m_stateRingJump, +p->m_jumpBuffered);
}

static void handSend() {
    if (!g_hand.empty()) autotest::upload("=== HAND CLICKS ===\n" + g_hand);
    g_hand.clear();
    g_handSteps = 0;
}

class $modify(TrajectoryPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (pl && pl->m_player1 == this && dt > 0.f) {
            g_realDt = dt;
            // how much the slope clock moves per step, measured on the real player
            static double last = 0.0;
            double const d = m_totalTime - last;
            if (d > 0.0 && d < 0.05) g_timeStep = d;
            last = m_totalTime;
            g_dtSeen = true;
        }
        double const was = m_yVelocity;
        bool const air = !m_isOnGround && !m_isDashing && !m_isDart;
        PlayerObject::update(dt);
        if (g_handSteps > 0 && !g_simulating && pl && pl->m_player1 == this && dt > 0.f) {
            g_handSteps--;
            handNote("  step", this);
        }
        int const who = g_simulating ? 1 : pl && pl->m_player1 == this ? 0 : -1;
        double const dv = std::abs(m_yVelocity - was);
        // jumps and boosts change the speed far more than one step of gravity
        if (who >= 0 && air && !m_isOnGround && dt > 0.f && dv > 1e-6 && dv < 2.0 * dt) { // 0 = at top speed
            int const k = modeOf(this) * 4 + (m_vehicleSize < 1.f ? 2 : 0) + (m_isUpsideDown ? 1 : 0);
            g_gravSum[who][k] += dv;
            g_gravN[who][k]++;
        }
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
        bool const armed = m_stateRingJump;
        if (real && !g_simulating && armed && object->m_objectID == 1594) watchToggle(pl, object); // before it switches
        PlayerObject::ringJump(object, skipCheck);
        if (real && !g_simulating && object->m_isMultiActivate && armed
            && (!m_stateRingJump || m_yVelocity != oldY || m_isUpsideDown != oldFlip)) {
            int const who = pl->m_player2 == this;
            g_swiftOrb[who] = object;
            g_hand += fmt::format("SWIFT ATE P{} t {:.5f} id {} orb {:.5f} {:.5f} player {:.5f} {:.5f} vy {:.5f} -> {:.5f}\n",
                who + 1, pl->m_gameState.m_levelTime, object->m_objectID, object->getPositionX(),
                object->getPositionY(), getPositionX(), getPositionY(), oldY, m_yVelocity);
        }
        if (g_handSteps > 0 && real && !g_simulating) handNote("  orb fired", this);
        if (real) learnBoost(this, object, oldY, oldFlip);
        // a dash orb far from where it was placed, but right on the player, follows it
        if (real && (object->m_objectID == 1704 || object->m_objectID == 1751)
            && std::abs(object->getPositionX() - object->m_startPosition.x) > 30.f
            && std::abs(object->getPositionX() - getPositionX()) < 10.f)
            g_followers.insert(object);
        // the game just fired this orb, so drop any lesson that says it doesn't work
        if (real && (m_yVelocity != oldY || m_isUpsideDown != oldFlip)) {
            g_ghost.erase(object);
            g_ghostAt.erase(object);
            // keep g_fresh: firing on a new click doesn't disprove "needs a fresh
            // click", and dropping it here made the same lesson repeat forever
        }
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
    bool const mini = p->m_vehicleSize < 1.f;
    // the real wave rests 10 from the floor, not 15 like the other modes
    float half = p->m_isDart ? (mini ? 6.f : 10.f) : (mini ? 9.f : 15.f);
    float y = p->getPositionY();
    float low = g_corrFloor + half, high = g_corrFloor + g_corrHeight - half;
    // far outside in one tick means the limits are wrong: drop them
    if (y > high + 20.f || y < low - 20.f) { g_corrHeight = 0.f; return; }
    bool const down = p->m_isUpsideDown;
    bool const resting = p->m_isOnGround && (down ? y >= high - 0.01f && p->m_yVelocity > 0.0
        : y <= low + 0.01f && p->m_yVelocity < 0.0);
    if (resting) p->m_yVelocity = 0;
    if (y >= low && y <= high) return;
    bool bottom = y < low;
    float to = bottom ? low : high;
    p->setPosition({p->getPositionX(), to});
    p->m_position.y = to;
    bool const landed = bottom != p->m_isUpsideDown;
    // the game's own landing: without it a held ball or cube never reacts
    if (landed) p->hitGround(nullptr, p->m_isUpsideDown);
    p->m_yVelocity = 0;
    p->m_isOnGround = landed;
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
    p->m_stateHitHead = 0;   // same for H blocks
    p->m_stateNoAutoJump = 0; // and J blocks
    layer->checkCollisions(p, dt, false);
    if (g_corrHeight <= 0.f) return;
    float const low = g_corrFloor - 20.f, high = g_corrFloor + g_corrHeight + 20.f;
    float const after = p->getPositionY();
    if (before >= low && before <= high && (after < low || after > high)) {
        p->setPosition({p->getPositionX(), before});
        p->m_position.y = before;
    }
}

struct Entering { GameObject* portal; int tick; float x, y; };
struct EntryStats {
    int count = 0, best = -1;
    float x = 0, y = 0, minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
};
static std::vector<Entering> g_entering; // this prediction
static std::map<std::pair<int, int>, EntryStats> g_entries; // by portal id and x

// call when a prediction ends
static void countEntries(int endTick) {
    for (auto const& e : g_entering) {
        auto& s = g_entries[{e.portal->m_objectID, static_cast<int>(e.portal->getPositionX())}];
        s.count++;
        s.minX = std::min(s.minX, e.x);
        s.maxX = std::max(s.maxX, e.x);
        s.minY = std::min(s.minY, e.y);
        s.maxY = std::max(s.maxY, e.y);
        if (endTick - e.tick > s.best) { s.best = endTick - e.tick; s.x = e.x; s.y = e.y; }
    }
    g_entering.clear();
}

std::string predictEntries() {
    std::string out;
    for (auto const& [key, s] : g_entries)
        out += fmt::format("\nPORTAL id {} at {}: {} entries, x {:.5f}..{:.5f} y {:.5f}..{:.5f}, "
            "best lived {} ticks after entering at x {:.5f} y {:.5f}",
            key.first, key.second, s.count, s.minX, s.maxX, s.minY, s.maxY, s.best, s.x, s.y);
    g_entries.clear();
    return out;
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
    bool const wasBall = p->m_isBall;
    p->toggleFlyMode(id == 13, true);
    p->toggleRollMode(id == 47, true);
    p->toggleBirdMode(id == 111, true);
    p->toggleDartMode(id == 660, true);
    p->toggleRobotMode(id == 745, true);
    p->toggleSpiderMode(id == 1331, true);
    p->toggleSwingMode(id == 1933, true);
    // ball to cube on the floor: the real player has no fall speed left, the
    // hidden one kept one tick of ball gravity
    if (id == 12 && wasBall && p->m_isOnGround && std::abs(p->m_yVelocity) < 0.2) p->m_yVelocity = 0.0;
    // ball: 8 blocks, spider: 9, flying modes: 10, cube and robot: none
    g_corrHeight = id == 12 || id == 745 ? 0.f : id == 47 ? 240.f : id == 1331 ? 270.f : 300.f;
    // already this mode for real: the game's own limits are right
    if (id == g_srcMode) g_corrHeight = 0.f;
    float bottom = portal->getPositionY() - g_corrHeight / 2.f;
    g_corrFloor = std::max(90.f, std::floor(bottom / 30.f) * 30.f);
}

// The sim teleported on this tick and the real player ended up somewhere else:
// remember the real height and gravity for this portal
bool predictTeleport(int tick, float y, bool flipped) {
    for (auto const& [t, obj] : g_tps) {
        if (t != tick) continue;
        auto const it = g_landings.find(obj);
        if (it != g_landings.end() && std::abs(it->second.y - y) <= 2.f && it->second.flipped == flipped) return false;
        g_landings[obj] = {y, flipped};
        return true;
    }
    return false;
}

static int g_swapTick = -1; // step on which a mode portal last fired
static void usePortal(PlayerObject* p, GameObject* portal) {
    // every mode portal the search goes through, to see where it can be survived
    int const pid = portal->m_objectID;
    if (g_predicting && (pid == 12 || pid == 13 || pid == 47 || pid == 111 || pid == 660 || pid == 745
        || pid == 1331 || pid == 1933)) {
        bool seen = false;
        for (auto const& e : g_entering) seen = seen || e.portal == portal;
        if (!seen) g_entering.push_back({portal, g_simTick, p->getPositionX(), p->getPositionY()});
    }
    switch (portal->m_objectID) {
        case 10: p->flipGravity(false, true); break;
        case 11: p->flipGravity(true, true); break;
        case 2926: p->flipGravity(!p->m_isUpsideDown, true); break;
        case 99: p->togglePlayerScale(false, true); break;
        case 101: p->togglePlayerScale(true, true); break;
        case 200: p->updateTimeMod(0.7f, true); break;
        case 201: p->updateTimeMod(0.9f, true); break;
        case 202: p->updateTimeMod(1.1f, true); break;
        case 203: p->updateTimeMod(1.3f, true); break;
        case 1334: p->updateTimeMod(1.6f, true); break;
        case 45: case 46: break; // mirror: no effect on physics
        // classic teleport: move to the height of the linked exit
        case 747:
            if (auto out = static_cast<TeleportPortalObject*>(portal)->m_orangePortal) {
                // the game doesn't fire a second teleport to the same exit right away
                if (std::abs(p->getPositionX() - g_tpX) < 30.f && std::abs(out->getPositionY() - g_tpY) < 1.f) break;
                g_tpX = p->getPositionX();
                g_tpY = out->getPositionY();
                float y = out->getPositionY();
                auto const seen = g_landings.find(portal);
                if (seen != g_landings.end()) {
                    y = seen->second.y;
                    if (p->m_isUpsideDown != seen->second.flipped) p->flipGravity(seen->second.flipped, true);
                }
                if (g_predicting) g_tps.push_back({g_simTick, portal});
                p->setPosition({p->getPositionX(), y});
                p->m_position.y = y;
                // the game keeps the ground flag through a teleport
            } else { g_stopWhy = "teleport"; g_fakeStop = true; }
            break;
        case 749: break; // exit portal: does nothing by itself
        case 2902: g_stopWhy = "teleport"; g_fakeStop = true; break;
        default:
            if (g_predicting) g_swapTick = g_simTick;
            switchFake(p, portal);
    }
}

// moving platform contact. All heights are "gravity up" (negate y when flipped).
// 0 = no contact, 1 = land on it, 2 = crash into its side or underside,
// 3 = flying mode slides along its underside
static int platformContact(float foot, float head, float top, float bottom, bool xOverlap, double fall, bool flies) {
    if (!xOverlap || foot > top || head < bottom) return 0;
    if (fall <= 0.0 && top - foot <= 10.f) return 1;
    if (flies && fall >= 0.0 && head - bottom <= 10.f) return 3;
    float mid = (foot + head) / 2.f; // only the small inner box dies
    return mid - 4.5f < top && mid + 4.5f > bottom ? 2 : 0;
}

// solids the simulation handles itself, at their predicted position
static bool ghosted(PlayerObject* p, GameObject* obj) {
    if (!g_predicting) return false;
    if (g_simOff.count(obj) || (g_sinkLayer == PlayLayer::get() && g_sinks.count(obj))) return true;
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
    if (ring) {
        p->ringJump(static_cast<RingObject*>(obj), false);
        // gravity orbs: the hidden player can get the speed but not the flip
        loadBoosts();
        auto it = g_learned.find(boostKey(p, obj));
        // pink dash speed depends on the orb's angle: never copy a stored one
        if (obj->m_objectID != 1751 && it != g_learned.end() && it->second.flips && p->m_isUpsideDown == oldFlip)
            return applyBoost(p, obj);
    }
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
            // a moving orb is still drawn at its old spot while the level is frozen
            if (g_predicting && object && bot::isMover(object) && !g_movedRing) return;
            // fake orbs (no touch, switched off, proven missing) must not count:
            // timing clicks for them used up the tries meant for the real ones
            if (object && (object->m_isNoTouch
                || (g_predicting ? bot::offAt(object, g_simTick + 1) || ghostOrb(object, player->getPositionX())
                    : object->m_isGroupDisabled))) return;
            g_onRing = true;
            if (object) g_touching.push_back(object);
            // remember where orbs are, clicked or not
            if (object && g_ringsMet.insert(object).second) {
                g_ringTicks.push_back(g_simTick);
                if (object->m_objectID == 1704 || object->m_objectID == 1751) g_dashTicks.insert(g_simTick);
            }
            // every tick of contact, so the search can swift anywhere inside the orb
            if (object && object->m_isMultiActivate) g_multiTicks.insert(g_simTick);
            // orbs touched on the same tick share one click
            bool shared = g_ringClickTick == g_simTick;
            if (!g_fakeHold || !object || (!player->m_stateRingJump && !shared)) return; // no unused click: pass through
            // a multi-activate orb fires again on a new click, never twice in one tick
            if (g_used.count(object)) {
                // multi-activate black orb: the first click fires it, the next one
                // goes past the orb and acts as a normal click, in every gamemode
                auto const at = g_usedAt.find(object);
                if (player->m_isRobot && g_movedRing && at != g_usedAt.end() && at->second == g_simTick) {
                    player->m_stateRingJump = false;
                    return;
                }
                if (object->m_objectID == 1330) {
                    if (!player->m_isRobot) return;
                    // robot (from the game logs): a click on a later tick fires the
                    // orb again
                }
                if (!object->m_isMultiActivate || (at != g_usedAt.end() && at->second == g_simTick)) return;
            }
            // one click fires one blue orb: two overlapping ones would flip gravity back
            if (shared && object->m_objectID == 84)
                for (auto const& f : g_fired)
                    if (f.first == g_simTick && f.second->m_objectID == 84) return;
            // toggled off, or proven missing in the real game
            // with a recording, ask whether it is on when the player gets there, not now
            bool const off = g_predicting ? bot::offAt(object, g_simTick + 1) : object->m_isGroupDisabled;
            if (off || object->m_isNoTouch || (g_predicting && ghostOrb(object, player->getPositionX()))) return;
            if (g_predicting) {
                auto const fresh = g_fresh.find(object);
                if (fresh != g_fresh.end() && (g_pressTick < 0 || g_simTick - g_pressTick > fresh->second)) return;
            }
            // the real player already used this one, so it will not fire again
            if (!object->m_isMultiActivate && g_src && object->hasBeenActivatedByPlayer(g_src)) return;
            if (shared) player->m_stateRingJump = true;
            int id = object->m_objectID;
            // wave on a pink dash orb: the game ignored every click made before
            // touching it, so only a press on the contact step fires
            if (g_predicting && id == 1751 && player->m_isDart
                && (g_pressTick < 0 || g_simTick != g_pressTick)) return;
            // dash, trigger and teleport orbs can't be predicted safely
            if (id == 1594 && g_toggleLayer == PlayLayer::get()) {
                if (auto fx = g_toggles.find(object); fx != g_toggles.end()) {
                    g_used.insert(object);
                    g_usedAt[object] = g_simTick;
                    g_simOff.insert(fx->second.off.begin(), fx->second.off.end());
                    g_simOn.insert(fx->second.on.begin(), fx->second.on.end());
                    return;
                }
            }
            if (id == 1594 || id == 3027) { // dash orbs are no longer refused
                g_stopWhy = id == 1594 ? "toggle orb" : "teleport orb"; g_fakeStop = true; return;
            }
            g_used.insert(object);
            g_usedAt[object] = g_simTick;
            bool dash = id == 1704 || id == 1751; // a speed copy can't dash
            bool const wasUp = player->m_isUpsideDown;
            if (nativeBoost(this, player, object, true) || (!dash && applyBoost(player, object))) {
                // blue orb: whichever path ran may have set the speed without flipping
                if (id == 84 && player->m_isUpsideDown == wasUp) {
                    double const v = player->m_yVelocity;
                    player->flipGravity(!wasUp, true);
                    player->m_yVelocity = -v; // the flip halves it: set it again
                }
                // pink dash orb: flips gravity as it starts the dash
                if (id == 1751 && player->m_isUpsideDown == wasUp) player->flipGravity(!wasUp, true);
                player->m_stateRingJump = false; // click used up
                g_ringClickTick = g_simTick;
                if (g_predicting) {
                    g_fired.push_back({g_simTick, object});
                    g_firedAge[object] = g_pressTick < 0 ? 1 << 30 : g_simTick - g_pressTick;
                }
            }
            else { g_stopWhy = "new orb (hit it once)"; g_fakeStop = true; }
            return;
        }
        GJBaseGameLayer::playerTouchedRing(player, object);
    }
    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (g_fakePlayer && player == g_fakePlayer) {
            // same rule as passed triggers: only stop for ones that change the player
            int const id = object ? object->m_objectID : 0;
            if (id == 2066 || id == 1935 || id == 3022) { g_stopWhy = "trigger"; g_fakeStop = true; }
            return; // never fire it for real
        }
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    void bumpPlayer(PlayerObject* player, EffectGameObject* object) {
        if (g_nativeCall) { GJBaseGameLayer::bumpPlayer(player, object); return; }
        if (g_fakePlayer && player == g_fakePlayer) {
            // proven not to fire in the real game
            if (!object || (g_predicting && g_ghost.count(object)) || !g_used.insert(object).second) return;
            if (!object->m_isMultiActivate && g_src && object->hasBeenActivatedByPlayer(g_src)) return;
            if (!nativeBoost(this, player, object, false) && !applyBoost(player, object)) { g_stopWhy = "new pad (hit it once)"; g_fakeStop = true; }
            else if (g_predicting) g_fired.push_back({g_simTick, object}); // checked like orbs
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
        if (dual && object) g_dualEntered = object;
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

static bool touches(CCRect const& r, GameObject* obj, float depth = 0.f);
static OBB2D* tiltedBox(GameObject* obj);

class $modify(TrajectoryMirror, GJBaseGameLayer) {
    // the hidden player never sees coins, collectibles or dual portals
    void collisionCheckObjects(PlayerObject* player, std::vector<GameObject*>* objects, int count, float dt) {
        // D, H, J, F and S blocks. A moving one is tested where it will be on
        // this tick, not where it is while the level is frozen
        auto const isSpecial = [](int id) {
            return id == 1755 || id == 1859 || id == 1813 || id == 2866 || id == 1829;
        };
        auto const specialBlock = [&](GameObject* obj, cocos2d::CCPoint const& vel) {
            int const id = obj->m_objectID;
            if (!isSpecial(id)) return;
            auto box = player->getObjectRect();
            if (g_predicting && bot::isMover(obj)) {
                auto const move = bot::shift({obj, vel}, 0.f, g_simTick + 1);
                box.origin.x -= move.x;
                box.origin.y -= move.y;
            }
            if (!touches(box, obj)) return;
            // D block: the wave may slide here instead of dying
            if (id == 1755) player->m_stateDartSlide = 1;
            // H block: hitting it with the head is safe. J block: a held button doesn't jump again
            if (id == 1859) player->m_stateHitHead = 1;
            if (id == 1813) player->m_stateNoAutoJump = 1;
            // F block: a head hit flips gravity. S block: ends a dash
            if (id == 2866) player->m_stateFlipGravity = 1;
            if (id == 1829 && player->m_isDashing) player->stopDashing();
        };
        if (!g_fakePlayer || player != g_fakePlayer || !objects) {
            GJBaseGameLayer::collisionCheckObjects(player, objects, count, dt);
            return;
        }
        static std::vector<GameObject*> safe; // reused: this runs every simulated tick
        safe.clear();
        static std::vector<GameObject*> bluePads; // unused ones under the player
        bluePads.clear();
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
                if (obj->m_isGroupDisabled || obj->m_isNoTouch) continue; // switched off
                if (g_p2Skip.count(obj) && PlayLayer::get() && g_src == PlayLayer::get()->m_player2) continue;
                auto box = player->getObjectRect();
                // a bare edge touch flips a step later
                auto const& earlies = PlayLayer::get() && g_src == PlayLayer::get()->m_player2 ? g_early2 : g_early;
                auto const early = earlies.find(obj);
                // the game takes a tilted gravity portal only once the boxes overlap
                // this far (measured: not yet at 0.53, taken at 0.59)
                float depth = 0.f;
                if (early != earlies.end()) {
                    // first the exact edge, then one unit ahead of it
                    float const pad = 1.1f * std::max(0, early->second - 1);
                    box = CCRect(box.origin.x - pad, box.origin.y - pad,
                                 box.size.width + 2 * pad, box.size.height + 2 * pad);
                }
                // tilted gravity and speed portals need a small overlap first. One log
                // shows a gravity portal not taken at 0.26 units and taken at 0.43
                else if ((id == 10 || id == 11 || id == 2926 || (id >= 200 && id <= 203) || id == 1334) && tiltedBox(obj))
                    depth = 0.35f;
                else if (id == 10 || id == 11 || id == 2926)
                    box = CCRect(box.origin.x + 0.05f, box.origin.y + 0.05f,
                                 box.size.width - 0.1f, box.size.height - 0.1f);
                // a gravity portal the real player already used won't fire again
                if (g_src && gravityPortal(obj)) {
                    auto used = static_cast<EffectGameObject*>(obj);
                    if (!used->m_isMultiActivate && used->hasBeenActivatedByPlayer(g_src)) continue;
                }
                // the real game was still mini on the step a cube portal fired, with
                // the size portal beside it: size changes wait for the next step
                if (g_predicting && (id == 99 || id == 101) && g_swapTick == g_simTick) continue;
                if (touches(box, obj, depth) && !g_used.count(obj)) {
                    if (g_predicting && gravityPortal(obj)) {
                        int const mode = modeOf(player);
                        g_portalMode[obj] = mode;
                        // first visit: start from what this gamemode showed so far. It takes
                        // two late portals: one alone made the next ones come out early
                        if (g_gravityLag[mode] > 1 && !g_slow.count(obj) && early == earlies.end())
                            g_slow.emplace(obj, 1);
                    }
                    bool const second = PlayLayer::get() && g_src == PlayLayer::get()->m_player2;
                    auto const& delays = second ? g_slow2 : g_slow;
                    auto const slow = delays.find(obj);
                    if (slow != delays.end() && static_cast<int>(g_late.count(obj)) < slow->second) {
                        g_late.insert(obj);
                        continue;
                    }
                    g_used.insert(obj);
                    static std::set<int> const timed = {10, 11, 12, 13, 47, 99, 101, 111,
                        200, 201, 202, 203, 660, 745, 1331, 1334, 1933, 2926};
                    if (g_predicting && timed.count(id)) g_flips.push_back({g_simTick, obj});
                    usePortal(player, obj);
                }
                continue;
            }
            // movers are handled after this loop, with their measured speed
            if (!g_predicting || !bot::isMover(obj)) specialBlock(obj, {0.f, 0.f});
            // blue pads can flip without bumpPlayer: remember them so a miss can be learned
            if (id == 67 && g_predicting) {
                if (g_ghost.count(obj)) { g_padSeen[obj] = {g_simTick, "learned as not firing"}; continue; }
                auto const gap = [&](GameObject* o) {
                    return std::abs(o->getPositionX() - player->getPositionX())
                        + std::abs(o->getPositionY() - player->getPositionY());
                };
                if (gap(obj) < 60.f && (!g_padNear || gap(obj) < gap(g_padNear))) g_padNear = obj;
            }
            // a blue pad fires once. The game never records that for the hidden
            // player, so without this it flips gravity again on every tick
            if (id == 67 && g_predicting && touches(player->getObjectRect(), obj)) {
                auto used = static_cast<EffectGameObject*>(obj);
                char const* what = g_ghost.count(obj) ? "learned as not firing"
                    : g_used.count(obj) ? "counted as already used"
                    : g_src && !used->m_isMultiActivate && used->hasBeenActivatedByPlayer(g_src) ? "used by the real player"
                    : g_phantom.count(obj) ? "learned as not there" : "given to the game";
                // keep the first touch: later ticks would only say "already used"
                auto const [it, added] = g_padSeen.emplace(obj, std::make_pair(g_simTick, what));
                if (!added && g_simTick <= it->second.first) it->second = {g_simTick, what};
            }
            if (id == 67) {
                auto pad = static_cast<EffectGameObject*>(obj);
                if (!pad->m_isMultiActivate) {
                    if (g_used.count(obj) || (g_src && pad->hasBeenActivatedByPlayer(g_src))) continue;
                    if (touches(player->getObjectRect(), obj)) bluePads.push_back(obj);
                }
            }
            if (g_predicting && g_phantom.count(obj)) continue;
            if (ghosted(player, obj)) continue;
            safe.push_back(obj);
        }
        // a moving one may not be in the game's list yet when the path gets there
        if (g_predicting)
            for (auto const& m : bot::movers())
                if (isSpecial(m.obj->m_objectID) && !m.obj->m_isNoTouch && !bot::offAt(m.obj, g_simTick + 1))
                    specialBlock(m.obj, m.vel);
        bool const wasUp = player->m_isUpsideDown;
        GJBaseGameLayer::collisionCheckObjects(player, &safe, static_cast<int>(safe.size()), dt);
        if (player->m_isUpsideDown != wasUp)
            for (auto pad : bluePads) g_used.insert(pad);
    }

    // speed portals hit by the hidden player must not change the real game speed
    void updateTimeMod(float speed, bool players, bool noEffects) {
        if (g_simulating) {
            if (g_fakePlayer) g_fakePlayer->updateTimeMod(speed, true);
            return;
        }
        auto const pl = PlayLayer::get();
        if (pl && static_cast<GJBaseGameLayer*>(pl) == this && bot::split(pl) && m_player1
            && !m_player1->m_isDead && std::abs(m_player1->m_playerSpeed - speed) > 0.01f) {
            float const x = m_player1->getPositionX();
            loadSpeeds(pl);
            auto const known = std::find_if(g_realSpeeds.begin(), g_realSpeeds.end(), [&](auto const& e) {
                return e.second == speed && std::abs(e.first - x) < 60.f;
            });
            bool changed = true;
            if (known == g_realSpeeds.end()) g_realSpeeds.push_back({x, speed});
            else if (x < known->first) known->first = x;
            else changed = false;
            if (changed && pl->m_level) {
                std::string out;
                for (auto const& [at, s] : g_realSpeeds) out += fmt::format("{} {}\n", at, s);
                (void)utils::file::writeString(speedsFile(pl).string(), out);
            }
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

void drawBox(CCDrawNode* d, CCRect const& r, ccColor4F col, float width) {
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

// how far this box reaches into each tilted gravity portal nearby, in units.
// Negative = a gap. The sim takes one once this passes its depth (0.35)
std::string predictPortalDepth(PlayLayer* pl, PlayerObject* p) {
    std::string out;
    if (!pl || !pl->m_objects || !p) return out;
    auto const r = p->getObjectRect();
    CCPoint mine[4] = {{r.getMinX(), r.getMinY()}, {r.getMaxX(), r.getMinY()},
                       {r.getMaxX(), r.getMaxY()}, {r.getMinX(), r.getMaxY()}};
    for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
        int const id = obj->m_objectID;
        if ((id != 10 && id != 11 && id != 2926) || std::abs(obj->getPositionX() - p->getPositionX()) > 45.f
            || std::abs(obj->getPositionY() - p->getPositionY()) > 45.f) continue;
        auto obb = tiltedBox(obj);
        if (!obb) continue;
        CCPoint axes[4] = {{1.f, 0.f}, {0.f, 1.f},
            obb->m_corners[1] - obb->m_corners[0], obb->m_corners[3] - obb->m_corners[0]};
        float depth = 1e9f;
        for (auto const& axis : axes) {
            float a0 = 1e9f, a1 = -1e9f, b0 = 1e9f, b1 = -1e9f;
            for (int k = 0; k < 4; k++) {
                float a = mine[k].x * axis.x + mine[k].y * axis.y;
                float b = obb->m_corners[k].x * axis.x + obb->m_corners[k].y * axis.y;
                a0 = std::min(a0, a); a1 = std::max(a1, a);
                b0 = std::min(b0, b); b1 = std::max(b1, b);
            }
            float const len = std::hypot(axis.x, axis.y);
            if (len > 0.f) depth = std::min(depth, (std::min(a1, b1) - std::max(a0, b0)) / len);
        }
        out += fmt::format(" [id{} x{:.5f} y{:.5f} rot{:.5f} depth {:.5f}]", id, obj->getPositionX(),
            obj->getPositionY(), obj->getRotation(), depth);
    }
    return out;
}

// does this upright box touch the object's real shape (circle, tilted or flat)?
static bool touches(CCRect const& r, GameObject* obj, float depth) {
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
        // depth: how far the two must overlap, in units, before it counts
        float const len = std::hypot(axis.x, axis.y);
        if (std::min(a1, b1) - std::max(a0, b0) < depth * len) return false;
    }
    return true;
}

// a slope is a triangle: half of its box is open air. Tilted ones use the box test
static bool touchesSlope(CCRect const& r, GameObject* obj) {
    if (tiltedBox(obj)) return touches(r, obj);
    auto const box = obj->getObjectRect();
    float const sx = obj->m_isFlipX ? -1.f : 1.f, sy = obj->m_isFlipY ? -1.f : 1.f;
    float const a = obj->getRotation() * 0.0174532925f;
    auto corner = [&](float x, float y) {
        x *= sx; y *= sy;
        float const rx = x * std::cos(a) + y * std::sin(a), ry = y * std::cos(a) - x * std::sin(a);
        return CCPoint{box.getMidX() + rx * box.size.width / 2.f, box.getMidY() + ry * box.size.height / 2.f};
    };
    CCPoint const tri[3] = {corner(-1.f, -1.f), corner(1.f, -1.f), corner(1.f, 1.f)};
    CCPoint const mine[4] = {{r.getMinX(), r.getMinY()}, {r.getMaxX(), r.getMinY()},
                             {r.getMaxX(), r.getMaxY()}, {r.getMinX(), r.getMaxY()}};
    // apart if any side of either shape separates them
    CCPoint const axes[5] = {{1.f, 0.f}, {0.f, 1.f},
        {tri[0].y - tri[1].y, tri[1].x - tri[0].x},
        {tri[1].y - tri[2].y, tri[2].x - tri[1].x},
        {tri[2].y - tri[0].y, tri[0].x - tri[2].x}};
    for (auto const& axis : axes) {
        float a0 = 1e9f, a1 = -1e9f, b0 = 1e9f, b1 = -1e9f;
        for (auto const& c : mine) {
            float const d = c.x * axis.x + c.y * axis.y;
            a0 = std::min(a0, d); a1 = std::max(a1, d);
        }
        for (auto const& c : tri) {
            float const d = c.x * axis.x + c.y * axis.y;
            b0 = std::min(b0, d); b1 = std::max(b1, d);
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
    std::multiset<GameObject*> late;
    std::map<GameObject*, int> usedAt;
    int ringClickTick = -1, srcMode = 0, pressTick = -1000;
    float tpX = -1e9f, tpY = 0.f;
    char const* why = "";
    std::vector<RingObject*> touching;
    float corrFloor = 0.f, corrHeight = 0.f;
    bool ledge = false;
    void save() {
        player = g_fakePlayer; src = g_src;
        dead = g_fakeDead; stop = g_fakeStop; hold = g_fakeHold;
        used = g_used; late = g_late; usedAt = g_usedAt;
        tpX = g_tpX; tpY = g_tpY;
        ringClickTick = g_ringClickTick; srcMode = g_srcMode; pressTick = g_pressTick;
        why = g_stopWhy;
        touching = g_touching;
        corrFloor = g_corrFloor; corrHeight = g_corrHeight;
        ledge = g_ledge;
    }
    void load() const {
        g_fakePlayer = player; g_src = src;
        g_fakeDead = dead; g_fakeStop = stop; g_fakeHold = hold;
        g_used = used; g_late = late; g_usedAt = usedAt;
        g_tpX = tpX; g_tpY = tpY;
        g_ringClickTick = ringClickTick; g_srcMode = srcMode; g_pressTick = pressTick;
        g_stopWhy = why;
        g_touching = touching;
        g_corrFloor = corrFloor; g_corrHeight = corrHeight;
        g_ledge = ledge;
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
        Ref<PlayerObject> twinFake; // player 2 past a dual portal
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
        std::vector<GameObject*> rounds; // hazards with a circle hitbox (saws)
        std::vector<GameObject*> catchers; // what can stop or turn a falling player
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
                || g_fakePlayer == snapFake.data() || g_fakePlayer == twinFake.data()) g_fakePlayer = nullptr;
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
            if (obj && g_simOff.count(obj)) return;
            g_killer = obj ? obj->m_objectID : 0;
            g_killObj = obj;
            g_fakeDead = true;
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        g_dtSeen = false;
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
            // blocks, slopes, orbs, pads, gravity, mode and teleport portals
            static std::set<int> const catchIds = {36, 84, 141, 1022, 1330, 1333, 1594, 1704, 1751, 3004, 3027,
                35, 67, 140, 1332, 3005, 10, 11, 2926, 12, 13, 47, 111, 660, 745, 1331, 1933, 286, 747, 2902};
            if (obj->m_objectType == GameObjectType::Solid || obj->m_objectType == GameObjectType::Slope
                || catchIds.count(obj->m_objectID)) m_fields->catchers.push_back(obj);
            if (obj->m_objectRadius > 0.f && (obj->m_objectType == GameObjectType::Hazard
                || obj->m_objectType == GameObjectType::AnimatedHazard)) m_fields->rounds.push_back(obj);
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
        for (auto ref : {&m_fields->fake, &m_fields->botFake, &m_fields->snapFake, &m_fields->twinFake}) {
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

    // exact: src is a hidden player in the middle of a run (saving or resuming a
    // state), so its input state is copied as is and nothing new gets pressed
    void trajStart(PlayerObject* fake, PlayerObject* src, bool hold, bool exact = false) {
        g_fakePlayer = fake;
        auto cp = m_fields->cp.data();
        g_fakeDead = false;
        g_fakeStop = false;
        g_killer = 0;
        g_killObj = nullptr;
        g_swapTick = -1;
        g_fakeHold = hold;
        g_used.clear();
        g_usedAt.clear();
        readToggle(this);
        g_simOff.clear();
        g_simOn.clear();
        g_simSink.clear();
        g_late.clear();
        g_tpX = -1e9f;
        g_ringClickTick = -1;
        g_pressTick = -1000;
        g_stopWhy = "";
        g_corrHeight = 0.f;
        // the player is alive here, so a zone that already covers this spot is wrong
        if (!exact) for (auto& z : g_zones) {
            float const x = src->getPositionX(), y = src->getPositionY();
            z.off = z.covers(x, y);
        }
        // already in a dual: hold the hidden players inside the game's real floor and ceiling
        if (m_gameState.m_isDualMode) {
            float const lo = this->getMinPortalY(), hi = this->getMaxPortalY();
            if (hi - lo >= 200.f && hi - lo <= 330.f) { g_corrFloor = lo; g_corrHeight = hi - lo; }
        }
        g_ledge = false;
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
        // sets every speed-dependent value, not just the label
        fake->updateTimeMod(src->m_playerSpeed, true);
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
        // slope timing and strength, for a search that starts on a slope
        fake->m_totalTime = src->m_totalTime;
        fake->m_slopeStartTime = src->m_slopeStartTime;
        fake->m_slopeEndTime = src->m_slopeEndTime;
        fake->m_slopeVelocity = src->m_slopeVelocity;
        fake->m_currentSlopeYVelocity = src->m_currentSlopeYVelocity;
        fake->m_slopeAngle = src->m_slopeAngle;
        fake->m_slopeAngleRadians = src->m_slopeAngleRadians;
        fake->m_touchingGround = src->m_touchingGround;
        fake->m_accelerationOrSpeed = src->m_accelerationOrSpeed;
        fake->m_isAccelerating = src->m_isAccelerating;
        fake->m_platformerXVelocity = src->m_platformerXVelocity;
        fake->m_isGoingLeft = src->m_isGoingLeft;
        fake->m_isPlatformer = src->m_isPlatformer;
        fake->m_holdingLeft = src->m_holdingLeft;
        fake->m_holdingRight = src->m_holdingRight;
        fake->m_gravity = src->m_gravity;
        fake->setPosition(src->getPosition());
        fake->m_isDead = false;
        fake->m_position = src->m_position;
        fake->m_currentSlope = src->m_currentSlope;
        fake->m_lastGroundObject = src->m_lastGroundObject;
        fake->m_preLastGroundObject = src->m_preLastGroundObject;
        fake->m_collidedTopMinY = src->m_collidedTopMinY;
        fake->m_collidedBottomMaxY = src->m_collidedBottomMaxY;
        // a teleport portal the source is already inside has fired: don't fire it again
        for (auto o : m_fields->portals) {
            if (o->m_objectID != 747 || !touches(src->getObjectRect(), o)) continue;
            if (auto out = static_cast<TeleportPortalObject*>(o)->m_orangePortal) {
                g_used.insert(o);
                g_tpX = src->getPositionX();
                g_tpY = out->getPositionY();
            }
        }
        // forget what the last simulation was touching
        for (auto log : {fake->m_collisionLogTop, fake->m_collisionLogBottom,
                         fake->m_collisionLogLeft, fake->m_collisionLogRight}) {
            if (log) log->removeAllObjects();
        }
        fake->setVisible(false);
        if (fake->m_touchingRings) fake->m_touchingRings->removeAllObjects();
        fake->m_touchedRings.clear();
        // orbs the source is already inside: a press fires them at once
        g_touching.clear();
        if (src->m_touchingRings)
            for (auto ring : CCArrayExt<RingObject*>(src->m_touchingRings)) g_touching.push_back(ring);
        // set the input state directly, so click counters see nothing
        fake->m_holdingButtons[static_cast<int>(PlayerButton::Jump)] = hold;
        // if already holding, keep the real buffer state (no free new click)
        // the tree search can start with the button already down while a respawn has
        // released it on the real player: that is not a new click
        bool held = g_heldAtStart >= 0 ? g_heldAtStart == 1
            : src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        fake->m_jumpBuffered = hold && (!held || src->m_jumpBuffered || src->m_isShip);
        // an unused click only carries over if the real button is down: after a
        // respawn the flag can be set with nothing held, and a dash orb won't fire
        bool const realHeld = src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        fake->m_stateRingJump = hold && (!held || (realHeld && src->m_stateRingJump));
        // a saved state taken while holding must not get its used click back, or
        // resumed runs fire orbs that a full replay doesn't
        if (exact) {
            fake->m_jumpBuffered = src->m_jumpBuffered;
            fake->m_stateRingJump = src->m_stateRingJump;
        }
        // the Hold preview line never calls pushButton, so start the spider teleport here
        // (the search passes the real input state, so this does not run for it)
        if (!exact && hold && !held && src->m_isSpider && src->m_isOnGround) fake->spiderTestJump(false);

        g_simulating = false;
    }

    // run a small slice of the path; true when the path is finished
    bool trajStep(bool& died) {
        auto fake = m_fields->fake.data();
        float step = g_realDt;
        float scale = std::max(0.2f, m_objectLayer->getScale());
        float reach = CCDirector::get()->getWinSize().width / scale;
        auto inRange = [&] { return std::abs(fake->getPositionX() - m_fields->startX) < reach || g_trajLen > 1200; }; // long ones run off screen
        g_simulating = true;
        // at most about 1 ms of work per frame, however heavy the level is
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; m_fields->left > 0 && !g_fakeDead && !g_fakeStop && inRange(); i++) {
            if (i % 4 == 0 && i > 0 && std::chrono::steady_clock::now() - start > std::chrono::microseconds(bot::tickScale() > 4 ? 4000 : 1000)) break;
            // same order as the game's own physics step
            fake->resetTouchedRings(false);
            fake->resetCollisionLog(false);
            fake->updateInternalActions(step);
            fake->m_totalTime += g_timeStep; // or a slope launch never builds up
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
            m_fields->left--;
            // one point per 240 TPS tick is plenty, even at a very high TPS
            if (m_fields->left % bot::tickScale() == 0) m_fields->pts.push_back(fake->getPosition());
        }
        g_simulating = false;
        died = g_fakeDead;
        return m_fields->left <= 0 || g_fakeDead || g_fakeStop || !inRange();
    }

    void trajDraw(CCDrawNode* d, std::vector<CCPoint> const& pts, bool died, ccColor4F col) {
        if (pts.size() < 2) return;
        // skip points by distance, not count, or repeated jumps turn into zigzags
        size_t prev = 0;
        for (size_t i = 1; i < pts.size(); i++) {
            if (i + 1 < pts.size()
                && std::abs(pts[i].x - pts[prev].x) < 6.f
                && std::abs(pts[i].y - pts[prev].y) < 6.f) continue;
            d->drawSegment(pts[prev], pts[i], 0.8f, col);
            prev = i;
        }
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

    // a dual state is only usable if both halves were saved at the same tick
    bool pairReady(int slot) {
        auto& s = m_fields->slots;
        return s.size() > static_cast<size_t>(slot + SIM_SLOTS) && s[slot].tick > 0
            && s[slot + SIM_SLOTS].tick == s[slot].tick;
    }

    void dropSlot(int slot) {
        auto& s = m_fields->slots;
        if (slot >= 0 && s.size() > static_cast<size_t>(slot)) s[slot].tick = -1;
    }

    // run the hidden player, flipping jump at these ticks; returns ticks survived
    int predict(PlayerObject* src, bool draw, int ticks, std::vector<int> const& flips,
                float* y, float* vy, int* flags, bool* stopped) {
        if (stopped) *stopped = false;
        if (!this->trajReady()) return 0;
        auto fake = m_fields->botFake.data();
        auto path = draw ? bot::trace() : nullptr;
        if (!draw && src == m_player2 && bot::trace()) {
            g_path2.clear();
            path = &g_path2;
        }
        bool held = g_heldAtStart >= 0 ? g_heldAtStart == 1
            : src->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
        float startX = src->getPositionX();
        float const dir = src->m_isGoingLeft ? -1.f : 1.f;
        auto& slots = m_fields->slots;
        if (slots.empty()) slots.resize(SIM_SLOTS * 2);
        SimSlot* from = g_resumeSlot >= 0 && slots[g_resumeSlot].tick >= 0 ? &slots[g_resumeSlot] : nullptr;
        g_saved = false;
        g_startedAt = from ? from->tick : 0;
        if (from) { // carry on from a saved state, the same copy the drift test checks
            held = from->held;
            this->trajStart(fake, from->player.data(), held, true);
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
        g_grounds.clear();
        g_minis.clear();
        g_live.clear();
        g_flips.clear();
        g_tps.clear();
        g_fired.clear();
        if (from && from->tick > 0) { // keep tick numbers lined up after resuming
            g_live.assign(from->tick, 0);
            g_live.back() = from->live;
        }
        g_predicting = true;
        if (bot::split(this)) loadSpeeds(this);
        bool const shared = m_gameState.m_isDualMode && !bot::split(this);
        if (src == m_player1) { g_speeds.clear(); g_gravs.clear(); }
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
                // platformer turns around: "portal ahead was missed" means nothing
                if (g_walk || o->m_isGroupDisabled || o->m_isNoTouch) continue;
                if (g_ignored.count(o) || (id == 286 && dual) || (id == 287 && !dual)
                    || (speed > 0.f && std::abs(src->m_playerSpeed - speed) < 0.01f)) continue;
                float dx = (o->getPositionX() - startX) * dir;
                if (dx <= 0.f || std::abs(o->getPositionY() - p->getPositionY()) > 600.f) continue;
                if (id == mode || (id == 10 && !p->m_isUpsideDown) || (id == 11 && p->m_isUpsideDown)
                    || (id == 101 && mini) || (id == 99 && !mini)) continue;
                // 2P: a gravity portal turns only the player touching it, so neither
                // side has to take one. Dying is what rules a path out
                if (bot::split(this) && gravityPortal(o)) continue;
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
        // saws close enough to matter for this run
        std::vector<GameObject*> saws;
        for (auto o : m_fields->rounds)
            if (std::abs(o->getPositionX() - startX) < std::max(3000.f, ticks * 2.5f)) saws.push_back(o);
        // found once per run: scanning every catcher on every tick adds up at a high TPS
        std::vector<std::remove_reference_t<decltype(*m_fields->catchers.begin())>> dashOrbs;
        for (auto o : m_fields->catchers)
            if (o->m_objectID == 1704 || o->m_objectID == 1751) dashOrbs.push_back(o);
        int i = g_startedAt;
        SimRun twin;
        bool twinOn = false, twinHeld = false;
        g_twinY = 0.f;
        size_t walkAt = 0;
        if (g_walk) { // the direction already held where this run starts
            int dir = 0;
            while (walkAt < g_walk->size() && (*g_walk)[walkAt].first < i) dir = (*g_walk)[walkAt++].second;
            walkFake(fake, dir);
        }
        for (; i < ticks; i++) {
            while (g_walk && walkAt < g_walk->size() && (*g_walk)[walkAt].first <= i)
                walkFake(fake, (*g_walk)[walkAt++].second);
            if (i == g_splitAt) {
                // copy the state into a different player and carry on with that one,
                // so anything the copy misses shows up as drift
                SimRun keep;
                keep.save();
                auto next = m_fields->snapFake.data();
                this->trajStart(next, fake, held, true);
                keep.load();
                fake = g_fakePlayer = next;
                g_simulating = true;
            }
            bool pressed = false;
            bool const wasGround = fake->m_isOnGround, wasFlipped = fake->m_isUpsideDown;
            bool const wasSlope = fake->m_isOnSlope || fake->m_wasOnSlope;
            size_t const usedBefore = g_used.size();
            g_simTick = i;
            auto inside = std::move(g_touching);
            g_touching.clear();
            // the game dashes on the click itself if we're already on a dash orb. The
            // touch list can miss that first contact, so test the boxes directly
            for (auto o : dashOrbs) {
                // a dash orb locked to the player's x goes where the sim goes,
                // not where it sits while the level is frozen
                bool const known = g_followers.count(o) > 0;
                bool const near = std::abs(o->getPositionX() - src->getPositionX()) < 10.f;
                bool const moved = std::abs(o->getPositionX() - o->m_startPosition.x) > 30.f;
                // riding: the orb travels with the player once it has reached where
                // the orb was placed. It is then always in contact
                bool const riding = (known || (moved && near))
                    && fake->getPositionX() >= o->m_startPosition.x;
                bool const follows = riding || near;
                // still where the level put it: a press there hits it, even
                // though it moves later (the usual contact check skips movers)
                bool const parked = std::abs(o->getPositionX() - o->m_startPosition.x) <= 1.f;
                if (bot::isMover(o) && !follows && !parked) continue;
                auto box = fake->getObjectRect();
                if (follows) {
                    box.origin.x -= fake->getPositionX() - o->getPositionX();
                    // a learned follower is frozen wherever it was left: test at its centre
                    if (known) box.origin.y = o->getPositionY() - box.size.height / 2.f;
                    for (auto const& m : bot::movers())
                        if (m.obj == o) box.origin.y -= bot::shift(m, fake->getPositionX(), i + 1).y;
                }
                // its hitbox can lag behind where it is drawn, so don't test a rider
                if (!riding && !touches(box, o)) continue;
                auto const ring = static_cast<RingObject*>(o);
                if (std::find(inside.begin(), inside.end(), ring) == inside.end()) inside.push_back(ring);
            }
            int orbsHere = 0;
            for (auto ring : inside)
                if (ring && !ring->m_isGroupDisabled && !ring->m_isNoTouch
                    && !ghostOrb(ring, fake->getPositionX())) orbsHere++;
            g_orbsAt[i] = orbsHere;
            // ground state before the first press of this tick
            bool groundFirst = false;
            int presses = 0;
            while (pos < flips.size() && flips[pos] <= i) {
                held = !held;
                pressed = held;
                if (held) {
                    g_pressTick = i;
                    if (g_ledge) fake->m_isOnGround = true; // just off an edge
                    // like the game: an orb we are already in takes the click instead
                    // of a ground jump. The hidden player's own orb list stays empty
                    // (we intercept the touch), so hide the ground from pushButton
                    // robot, several clicks on one tick (from hand-played logs):
                    // each orb under the player eats one, the next jumps.
                    // Two orbs: the third click jumps
                    if (!presses++) groundFirst = fake->m_isOnGround;
                    bool eaten = false;
                    if (fake->m_isRobot && presses > 1 && g_ringClickTick == i) {
                        int fired = 0;
                        for (auto ring : inside)
                            if (ring && g_used.count(ring)) fired++;
                        eaten = presses <= fired;
                        fake->m_isOnGround = !eaten && groundFirst;
                    }
                    bool const ground = fake->m_isOnGround;
                    bool orb = false;
                    for (auto ring : inside)
                        if (ring && (!g_used.count(ring) || (ring->m_isMultiActivate
                                && (ring->m_objectID != 1330 || (fake->m_isRobot && g_usedAt[ring] != i))))
                            && !ring->m_isGroupDisabled && !ring->m_isNoTouch
                            && !ghostOrb(ring, fake->getPositionX())
                            && (ring->m_isMultiActivate || !g_src || !ring->hasBeenActivatedByPlayer(g_src))) orb = true;
                    if (orb) fake->m_isOnGround = false;
                    size_t const before = g_used.size();
                    fake->pushButton(PlayerButton::Jump);
                    g_fakeHold = true;
                    // these touches were already tested where the orb is on this tick.
                    // Without the flag a moving orb ignores the click until after the step
                    g_movedRing = true;
                    for (auto ring : inside) this->playerTouchedRing(fake, ring);
                    g_movedRing = false;
                    if (eaten) fake->m_jumpBuffered = false;
                    if (orb && g_used.size() == before && g_ringClickTick != i) fake->m_isOnGround = ground; // none fired
                    g_ledge = false;
                }
                else fake->releaseButton(PlayerButton::Jump);
                pos++;
            }
            // press, release, press on the ground: the game still jumps, but the
            // sim can end the tick airborne with no speed. Redo it as one press
            if (presses > 1 && held && groundFirst && !fake->m_isRobot && g_ringClickTick != i
                && !fake->m_isOnGround && fake->m_yVelocity == 0.0) {
                fake->releaseButton(PlayerButton::Jump);
                fake->m_isOnGround = true;
                fake->pushButton(PlayerButton::Jump);
            }
            g_fakeHold = held;
            g_simTick = i;
            g_onRing = false;
            g_xs.push_back(fake->getPositionX());
            g_ys.push_back(fake->getPositionY());
            g_vys.push_back(static_cast<float>(fake->m_yVelocity));
            g_states.push_back((fake->m_isOnGround || g_ledge ? 1 : 0) | (fake->m_isUpsideDown ? 2 : 0));
            g_grounds.push_back(fake->m_isOnGround ? static_cast<GameObject*>(fake->m_lastGroundObject) : nullptr);
            g_minis.push_back(fake->m_vehicleSize < 1.f);
            float const speedWas = fake->m_playerSpeed;
            // the game steps player 1 first, so a portal it takes has already
            // turned player 2 before player 2 moves on this same tick
            if (shared && src == m_player2) {
                int const mode = fake->m_isShip ? 1 : fake->m_isBall ? 2 : fake->m_isBird ? 3
                    : fake->m_isDart ? 4 : fake->m_isRobot ? 5 : fake->m_isSpider ? 6 : fake->m_isSwing ? 7 : 0;
                for (auto const& e : g_gravs)
                    if (e.tick == i && e.mode == mode) fake->flipGravity(!e.flipped, true);
            }
            // same order as the game's own physics step
            fake->resetTouchedRings(false);
            fake->resetCollisionLog(false);
            fake->updateInternalActions(g_realDt);
            fake->m_totalTime += g_timeStep; // or a slope launch never builds up
            fake->update(g_realDt);
            // spider: if the press did not teleport the hidden player, do it here
            if (pressed && fake->m_isSpider && wasGround && fake->m_isUpsideDown == wasFlipped)
                fake->spiderTestJump(false);
            g_padNear = nullptr;
            bool const before = fake->m_isUpsideDown;
            collideFake(this, fake, g_realDt);
            // gravity flipped and no portal or orb claimed it: it was the pad
            if (g_padNear && fake->m_isUpsideDown != before
                && (g_fired.empty() || g_fired.back().first != i)
                && (g_flips.empty() || g_flips.back().first != i))
                g_fired.push_back({i, g_padNear});
            fake->updateSpecial(g_realDt);
            fake->updateRotation(g_realDt);
            keepInCorridor(fake);
            // Above 240 TPS the game throws the player off a slope harder than the
            // hidden player gets thrown, by the ratio of the step lengths (seen at
            // 600 TPS: 15.78 real, 6.31 simulated). At 240 TPS this changes nothing
            if (g_timeStep <= 0.0 && !held && wasGround && wasSlope && !fake->m_isOnGround && g_used.size() == usedBefore
                && fake->m_isUpsideDown == wasFlipped
                && (wasFlipped ? -fake->m_yVelocity : fake->m_yVelocity) > 2.0)
                fake->m_yVelocity *= 0.25 / g_realDt;
            {
                double const fall = fake->m_isUpsideDown ? fake->m_yVelocity : -fake->m_yVelocity;
                bool const walks = !(fake->m_isShip || fake->m_isBird || fake->m_isDart || fake->m_isSwing
                    || fake->m_isBall);
                // the real mini cube refused jumps one tick after leaving an edge
                // but a mini robot did jump as it left one (from a tree log)
                bool const mini = fake->m_vehicleSize < 1.f && !fake->m_isRobot;
                bool const slow = walks && !mini && !fake->m_isOnGround && fake->m_isUpsideDown == wasFlipped
                    && g_used.size() == usedBefore && fall >= 0.0 && fall <= LEDGE_FALL;
                // starts only from the ground, so the top of a jump doesn't count
                g_ledge = slow && (wasGround || g_ledge);
            }
            // a passed-by-position trigger changes the level: unknown from here
            for (auto t : bot::triggers()) {
                auto e = static_cast<EffectGameObject*>(t);
                if (e->m_isTouchTriggered || e->m_isSpawnTriggered) continue;
                // only gravity, time warp and teleport change the player itself. Past
                // any other trigger keep looking, or hazards behind it stay hidden
                int const id = t->m_objectID;
                if (id != 2066 && id != 1935 && id != 3022) continue;
                if ((t->getPositionX() - startX) * dir > 3.f &&
                    (fake->getPositionX() - t->getPositionX()) * dir >= 0.f) {
                    g_stopWhy = "trigger";
                    g_fakeStop = true;
                }
            }
            // player 2: step it on the same input
            if (twinOn) {
                SimRun main;
                main.save();
                twin.load();
                auto p2 = g_fakePlayer;
                auto const in2 = std::move(g_touching);
                g_touching.clear();
                bool const ground2 = p2->m_isOnGround, flipped2 = p2->m_isUpsideDown;
                bool pressed2 = false;
                if (twinHeld != held) {
                    twinHeld = g_fakeHold = held;
                    pressed2 = held;
                    if (held) {
                        p2->pushButton(PlayerButton::Jump);
                        for (auto ring : in2) this->playerTouchedRing(p2, ring);
                    } else p2->releaseButton(PlayerButton::Jump);
                }
                float const speed2 = p2->m_playerSpeed;
                p2->resetTouchedRings(false);
                p2->resetCollisionLog(false);
                p2->updateInternalActions(g_realDt);
                p2->m_totalTime += g_timeStep; // or a slope launch never builds up
                p2->update(g_realDt);
                if (pressed2 && p2->m_isSpider && ground2 && p2->m_isUpsideDown == flipped2)
                    p2->spiderTestJump(false);
                collideFake(this, p2, g_realDt);
                p2->updateSpecial(g_realDt);
                p2->updateRotation(g_realDt);
                keepInCorridor(p2);
                // whichever player touched a speed portal, both get it
                if (fake->m_playerSpeed != speedWas) p2->updateTimeMod(fake->m_playerSpeed, true);
                else if (p2->m_playerSpeed != speed2) fake->updateTimeMod(p2->m_playerSpeed, true);
                g_twinY = p2->getPositionY();
                twin.save();
                main.load();
                if (twin.dead) g_fakeDead = true;
                if (twin.stop) { g_fakeStop = true; g_stopWhy = twin.why; }
            }
            // gravity is only linked while both are in the same gamemode. That is the
            // mode each simulated player has on that tick, not the frozen real one
            if (shared && m_player2 && (src == m_player1 || src == m_player2)) {
                bool const first = src == m_player1;
                int const mode = fake->m_isShip ? 1 : fake->m_isBall ? 2 : fake->m_isBird ? 3
                    : fake->m_isDart ? 4 : fake->m_isRobot ? 5 : fake->m_isSpider ? 6 : fake->m_isSwing ? 7 : 0;
                bool portal = false;
                if (!g_flips.empty() && g_flips.back().first == i) {
                    int const id = g_flips.back().second->m_objectID;
                    portal = (id == 10 || id == 11 || id == 2926) && fake->m_isUpsideDown != wasFlipped;
                }
                if (portal && first) g_gravs.push_back({i, fake->m_isUpsideDown, mode});
                else if (portal) g_gravsBack.push_back({i, fake->m_isUpsideDown, mode});
                // player 2's portals turn player 1 after it has already moved
                if (first)
                    for (auto const& e : g_gravsBack)
                        if (e.tick == i && e.mode == mode) fake->flipGravity(!e.flipped, true);
            }
            // 2P: take the speed change where the game really made it
            if (!g_realSpeeds.empty() && !g_xs.empty() && bot::split(this)) {
                for (auto const& [x, speed] : g_realSpeeds) {
                    if (g_xs.back() >= x || fake->getPositionX() < x) continue;
                    int const id = speed < 0.8f ? 200 : speed < 1.f ? 201 : speed < 1.2f ? 202 : speed < 1.45f ? 203 : 1334;
                    // a respawn also sets the speed: only trust a spot by a portal
                    for (auto o : m_fields->portals)
                        if (o->m_objectID == id && std::abs(o->getPositionX() - x) < 80.f) {
                            fake->updateTimeMod(speed, true);
                            break;
                        }
                }
            }
            // already dual: player 2 is predicted after player 1, on its speeds
            if (shared && src == m_player1) {
                for (auto const& [tick, speed] : g_speedsBack)
                    if (tick == i) fake->updateTimeMod(speed, true);
                if (fake->m_playerSpeed != speedWas) g_speeds.push_back({i, fake->m_playerSpeed});
            } else if (shared && src == m_player2) {
                if (fake->m_playerSpeed != speedWas) g_speedsBack.push_back({i, fake->m_playerSpeed});
                for (auto const& [tick, speed] : g_speeds)
                    if (tick == i) fake->updateTimeMod(speed, true);
            }
            auto body = fake->getObjectRect();
            bool gone = false; // player 2 reached the exit portal
            for (auto portal : m_fields->duals) {
                if ((portal->getPositionX() - startX) * dir <= 0.f || !body.intersectsRect(portal->getObjectRect())) continue;
                bool const entry = portal->m_objectID == 286;
                if (twinOn) {
                    // exit: player 2 is removed, player 1 carries on alone
                    if (!entry) twinOn = false;
                } else if (!entry && m_gameState.m_isDualMode && !bot::split(this)) {
                    if (src == m_player2) gone = true;
                } else if (entry && !m_gameState.m_isDualMode && !m_levelSettings->m_twoPlayerMode) {
                    // make player 2: same place, gravity and y velocity mirrored
                    SimRun main;
                    main.save();
                    auto p2 = m_fields->twinFake.data();
                    this->trajStart(p2, fake, held);
                    g_simulating = true;
                    g_src = main.src;
                    p2->flipGravity(!fake->m_isUpsideDown, true);
                    p2->m_yVelocity = -fake->m_yVelocity;
                    bool const cube = !(p2->m_isShip || p2->m_isBird || p2->m_isBall || p2->m_isDart
                        || p2->m_isSpider || p2->m_isSwing);
                    g_corrHeight = p2->m_isBall ? 240.f : p2->m_isSpider || cube ? 270.f : 300.f;
                    g_corrFloor = std::max(90.f, std::floor((portal->getPositionY() - g_corrHeight / 2.f) / 30.f) * 30.f);
                    // seen for real before: use that instead of the guess
                    if (auto it = g_dualBounds.find(portal); it != g_dualBounds.end()) {
                        g_corrFloor = it->second.first;
                        g_corrHeight = it->second.second - it->second.first;
                    }
                    float const height = g_corrHeight, floor = g_corrFloor;
                    twin.save();
                    main.load();
                    g_corrHeight = height;
                    g_corrFloor = floor;
                    twinOn = true;
                    twinHeld = held;
                } else if (entry != m_gameState.m_isDualMode) {
                    g_stopWhy = "dual portal";
                    g_fakeStop = true;
                }
            }
            if (gone && !g_fakeDead) break; // nothing left to check for player 2
            if (path && i % 6 == 0) path->push_back(fake->getPosition());
            // moving objects: check where they are now and where they will be, going by how
            // fast they have been moving (the game only collides with them where they are now)
            auto me = fake->getObjectRect();
            CCRect wide = me; // no padding
            bool wave = fake->m_isDart;
            for (auto const& m : bot::movers()) {
                if (m.obj->m_isNoTouch || bot::offAt(m.obj, i + 1)) continue;
                static std::set<int> const orbIds = {36, 84, 141, 1022, 1330, 1333, 1594, 1704, 1751, 3004, 3027};
                if (orbIds.count(m.obj->m_objectID)) {
                    // test the orb where it will be on this tick
                    auto shifted = bot::shift(m, fake->getPositionX(), i + 1);
                    int const id = m.obj->m_objectID;
                    if ((id == 1704 || id == 1751) && std::abs(m.obj->getPositionX() - src->getPositionX()) < 10.f)
                        shifted.x = fake->getPositionX() - m.obj->getPositionX();
                    auto box = fake->getObjectRect();
                    box.origin.x -= shifted.x;
                    box.origin.y -= shifted.y;
                    if (touches(box, m.obj)) {
                        g_movedRing = true;
                        this->playerTouchedRing(fake, static_cast<RingObject*>(m.obj));
                        g_movedRing = false;
                    }
                    continue;
                }
                auto type = m.obj->m_objectType;
                bool hazard = type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard;
                bool solid = type == GameObjectType::Solid || type == GameObjectType::Slope;
                CCPoint move = bot::shift(m, fake->getPositionX(), i + 1);
                // at rest: the game's own collision handles it, with its real shape and
                // D block sliding. The box check below knows neither
                bool const hidden = type != GameObjectType::Slope && bot::isMover(m.obj);
                if (!hidden && std::abs(m.vel.x) < 1.f && std::abs(m.vel.y) < 1.f &&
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
                    int hit = platformContact(foot, head, top, bottom, across, fall,
                        fake->m_isShip || fake->m_isBird || fake->m_isSwing);
                    // ride a sinking platform: stay on it if the gap is no more
                    // than it moved away this tick
                    if (hit == 0 && wasGround && across && fall <= 0.0 && flip == wasFlipped) {
                        float const was = bot::shift(m, fake->getPositionX(), i).y;
                        float const drop = flip ? move.y - was : was - move.y;
                        float const gap = foot - top;
                        if (drop > 0.f && gap > 0.f && gap <= drop + 0.01f) hit = 1;
                    }
                    // a box guess: the finest search pass lets the real game decide
                    if (hit == 2 && !g_lenient) { g_fakeDead = true; g_killer = m.obj->m_objectID; g_killObj = m.obj; }
                    if (hit == 3) {
                        float down = head - bottom;
                        fake->setPosition({fake->getPositionX(), fake->getPositionY() + (flip ? down : -down)});
                        fake->m_position.y = fake->getPositionY();
                        fake->m_yVelocity = 0;
                    }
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
                if (type == GameObjectType::Slope ? touchesSlope(ahead, m.obj) : touches(ahead, m.obj)) {
                    if (type == GameObjectType::Slope) {
                        g_stopWhy = "moving slope";
                        g_fakeStop = true;
                    } else { g_fakeDead = true; g_killer = m.obj->m_objectID; g_killObj = m.obj; }
                }
            }
            // learned sinking platforms: stand on them where they will be
            if (g_sinkLayer == this) for (auto const& [obj, s] : g_sinks) {
                if (s.drop.empty() || fake->m_isDart || obj->m_isGroupDisabled) continue;
                auto const ridden = g_simSink.find(obj);
                size_t const n = ridden == g_simSink.end() ? 0 : static_cast<size_t>(ridden->second);
                auto r = s.rest;
                r.origin.y -= s.drop[std::min(n, s.drop.size() - 1)];
                bool const flip = fake->m_isUpsideDown;
                double const fall = flip ? -fake->m_yVelocity : fake->m_yVelocity;
                if (fall > 0.0 || !standsOn(fake, r, ridden == g_simSink.end() ? 6.f : 2.f)) continue;
                auto const me = fake->getObjectRect();
                float const move = flip ? r.getMinY() - me.getMaxY() : r.getMaxY() - me.getMinY();
                fake->setPosition({fake->getPositionX(), fake->getPositionY() + move});
                fake->m_position.y = fake->getPositionY();
                fake->m_yVelocity = 0;
                fake->m_isOnGround = true;
                g_simSink[obj] = static_cast<int>(n) + 1;
            }
            // wall hit: a still solid inside the small inner box kills. The game's
            // collision call doesn't always report it on the hidden player
            if (!fake->m_isDart) {
                static PlayLayer* wallLayer = nullptr;
                static std::vector<std::pair<float, GameObject*>> walls; // by x
                if (wallLayer != this) {
                    wallLayer = this;
                    walls.clear();
                    for (auto o : CCArrayExt<GameObject*>(m_objects))
                        if (o->m_objectType == GameObjectType::Solid) walls.emplace_back(o->getPositionX(), o);
                    std::sort(walls.begin(), walls.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
                }
                auto const core = fake->getObjectRect(0.3f, 0.3f);
                float const px = fake->getPositionX();
                for (auto it = std::lower_bound(walls.begin(), walls.end(), px - 200.f,
                        [](auto const& a, float x) { return a.first < x; });
                    it != walls.end() && it->first <= px + 200.f; ++it) {
                    auto o = it->second;
                    if (o->m_isNoTouch || o->m_isPassable || o->m_isGroupDisabled || g_simOff.count(o)
                        || bot::isMover(o)) continue;
                    if (core.intersectsRect(o->getObjectRect())) { g_fakeDead = true; g_killer = o->m_objectID; g_killObj = o; }
                }
            }
            // still saws: don't rely on the game's collision call to report them
            auto const body2 = fake->getObjectRect();
            for (auto o : saws) {
                if (o->m_isNoTouch || o->m_isGroupDisabled || g_simOff.count(o) || bot::isMover(o)) continue;
                if (std::abs(o->getPositionX() - fake->getPositionX()) > roundRadius(o) + 60.f) continue;
                if (touches(body2, o)) { g_fakeDead = true; g_killer = o->m_objectID; g_killObj = o; }
            }
            for (auto o : g_simOn)
                if (!o->m_isNoTouch && std::abs(o->getPositionX() - fake->getPositionX()) < 90.f
                    && fake->getObjectRect().intersectsRect(o->getObjectRect())) { g_fakeDead = true; g_killer = o->m_objectID; g_killObj = o; }
            // Upside down at full speed with nothing above: the player flies out of
            // the level. That takes seconds, longer than the search looks ahead, so
            // without this the route there counts as safe
            if (i % 8 == 0 && !g_fakeDead && !g_fakeStop && g_corrHeight <= 0.f && !m_gameState.m_isDualMode
                && fake->m_isUpsideDown && fake->m_yVelocity >= 14.0 && !fake->m_isDashing
                // only after a long climb, or a short hop off a pad counts as falling out
                && fake->getPositionY() > src->getPositionY() + 600.f
                && !(fake->m_isShip || fake->m_isBird || fake->m_isDart || fake->m_isSwing)) {
                float const px = fake->getPositionX(), py = fake->getPositionY();
                bool caught = false;
                for (auto o : m_fields->catchers) {
                    float const ahead = (o->getPositionX() - px) * dir;
                    if (ahead > -60.f && ahead < 1800.f && o->getPositionY() > py - 60.f
                        && !o->m_isNoTouch && !o->m_isGroupDisabled) { caught = true; break; }
                }
                if (!caught) { g_fakeDead = true; g_killer = 99998; } // log only: fell out of the level
            }
            // no longer stops at triggers: keep looking, so portals past them are seen
            // only a cube in open air ignores a press
            bool cube = !(fake->m_isShip || fake->m_isBird || fake->m_isBall || fake->m_isDart
                || fake->m_isRobot || fake->m_isSpider || fake->m_isSwing);
            g_live.push_back(!cube || fake->m_isOnGround || g_ledge || g_onRing);
            // flew past a wanted portal? (taking a twin stacked beside it counts)
            // shared dual: a portal this player passes can be the other player's
            if (g_missTick < 0 && !shared) {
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
            for (auto const& z : g_zones) {
                float const x = fake->getPositionX(), y = fake->getPositionY();
                if (!z.off && z.covers(x, y)) {
                    g_fakeDead = true;
                    g_killer = 99999; // log only: a learned kill height
                }
            }
            for (auto const& k : g_boxes) {
                // switched off since (toggle orb or trigger): it can't kill now
                if (k.obj && k.obj->m_isGroupDisabled) continue;
                if (std::abs(fake->getPositionX() - k.x) <= 8.f && fake->getObjectRect().intersectsRect(k.box)) {
                    g_fakeDead = true;
                    g_killer = 99999;
                }
            }
            if (g_fakeDead || g_fakeStop) break;
        }
        countEntries(g_simTick);
        g_predicting = false;
        if (path) path->push_back(fake->getPosition());
        // a saved state holds one player only, so past a dual portal we replay
        if (g_saveSlot >= 0 && !twinOn && g_simOff.empty() && g_simOn.empty() && g_sinks.empty() && !g_fakeDead && !g_fakeStop) {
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
                this->trajStart(to.player.data(), fake, held, true);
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
        if (flags) *flags = (fake->m_isUpsideDown ? 1 : 0) | (fake->m_isOnGround || g_ledge ? 2 : 0) | (mode << 2);
        g_simulating = false;
        // only count the ticks that were really checked
        if (g_fakeDead) {
            auto const box = fake->getObjectRect();
            g_deadW = box.size.width;
            g_deadH = box.size.height;
        }
        int life = g_fakeDead || g_fakeStop ? i : ticks;
        if (stopped) *stopped = g_fakeStop && !g_fakeDead;
        return life;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        // learn the real dual limits, one frame after the player entered
        if (g_dualEntered && m_gameState.m_isDualMode) {
            float const lo = this->getMinPortalY(), hi = this->getMaxPortalY();
            if (hi - lo >= 200.f && hi - lo <= 330.f) g_dualBounds[g_dualEntered] = {lo, hi};
            log::info("dual limits {} to {}", lo, hi);
        }
        g_dualEntered = nullptr;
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
            m_fields->left = static_cast<int>(std::min(g_trajLen * 0.25 / g_realDt, 2e9)); // no cap
            m_fields->startX = fake->getPositionX();
            m_fields->pts.clear();
            m_fields->pts.push_back(fake->getPosition());
            m_fields->run.save();
        }
        m_fields->run.load();
        bool died = false;
        bool const done = this->trajStep(died);
        m_fields->run.save();
        if (!done) {
            // at a high TPS a path takes many frames: show it growing
            static int frames = 0;
            if (bot::tickScale() > 4 && ++frames % 8 == 0 && m_fields->pts.size() > 1) {
                int const j = m_fields->job;
                auto part = m_fields->lines[j].data();
                part->clear();
                this->trajDraw(part, m_fields->pts, false,
                    j % 2 == 0 ? ccc4f(0.2f, 1.f, 0.2f, 0.9f) : ccc4f(1.f, 0.35f, 0.35f, 0.9f));
            }
            return; // otherwise the old line stays on screen
        }
        char const* why = died ? "death" : g_fakeStop ? g_stopWhy
            : m_fields->left > 0 ? "screen edge" : "full length";
        m_fields->left = 0;
        m_fields->pts.push_back(m_fields->fake->getPosition()); // the exact end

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
            }
        }
        bool const record = pl && static_cast<GJBaseGameLayer*>(pl) == this && isPlayer1 && m_player1
            && m_player1->m_isRobot && button == static_cast<int>(PlayerButton::Jump)
            && !tree::isOn() && Mod::get()->getSettingValue<bool>("drift-logger");
        if (record) {
            handNote(down ? "PRESS before" : "RELEASE before", m_player1);
            g_handSteps = 8;
        }
        // the press after an eaten one, checked before the game acts on it.
        // Always logged, so a missed overlap shows up too
        if (down && pl && static_cast<GJBaseGameLayer*>(pl) == this
            && button == static_cast<int>(PlayerButton::Jump)) {
            int const who = isPlayer1 ? 0 : 1;
            auto const p = isPlayer1 ? m_player1 : m_player2;
            if (auto const orb = g_swiftOrb[who]; orb && p) {
                bool const on = p->getObjectRect().intersectsRect(orb->getObjectRect());
                if (on) g_swifts++;
                g_hand += fmt::format("SWIFT NEXT P{} t {:.5f} x {:.5f} y {:.5f} vy {:.5f} on orb {}\n",
                    who + 1, m_gameState.m_levelTime, p->getPositionX(), p->getPositionY(),
                    static_cast<double>(p->m_yVelocity), +on);
                g_swiftOrb[who] = nullptr;
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
        if (record) handNote("  after", m_player1);
    }
};

class $modify(PathPlayLayer, PlayLayer) {
    struct Fields {
        CCLabelBMFont* hud = nullptr;
    };

    void onQuit() {
        handSend();
        PlayLayer::onQuit();
    }

    void resetLevel() {
        handSend();
        g_clicks.clear();
        g_swifts = 0;
        g_swiftOrb[0] = g_swiftOrb[1] = nullptr;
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
    g_dashTicks.clear(); // filled by both players
    g_multiTicks.clear();
    g_otherBits = 0;
    g_states2.clear();
    if (bot::split(pl)) { // separate buttons: only the player being searched
        auto p = bot::side() ? pl->m_player2 : pl->m_player1;
        int const life = layer->predict(p, true, ticks, flips, y, vy, flags, &stop);
        g_other = CCPoint(0.f, 0.f);
        g_ys2.clear();
        if (stopped) *stopped = stop;
        return life;
    }
    // dual on one button: each player is saved in its own half of the slots
    bool const pair = pl->m_gameState.m_isDualMode && pl->m_player2;
    g_path2.clear();
    int from = g_resumeSlot;
    int const save = g_saveSlot;
    if (pair && from >= 0 && !layer->pairReady(from)) from = -1;
    if (!g_redo) { g_speedsBack.clear(); g_gravsBack.clear(); }
    predictResume(from, save);
    int life = layer->predict(pl->m_player1, true, ticks, flips, y, vy, flags, &stop);
    bool const saved1 = g_saved;
    // one player only: the other half of this slot is now out of date
    if (!pair && saved1) layer->dropSlot(save + SIM_SLOTS);
    g_other = CCPoint(g_twinY, 0.f);
    g_ys2.clear();
    // dual mode: run player 2 on the same clicks and keep the worse result
    if (pl->m_gameState.m_isDualMode && pl->m_player2) {
        auto rings = g_ringTicks;
        auto xs = g_xs;
        auto ys = g_ys;
        auto vys = g_vys;
        auto states = g_states;
        auto minis = g_minis;
        auto grounds = g_grounds;
        auto live = g_live;
        auto portalTicks = g_flips;
        auto orbTicks = g_fired;
        int miss = g_missTick;
        auto missObj = g_missObj;
        // player 2's run resets these: keep player 1's
        int const killer = g_killer;
        auto killObj = g_killObj;
        auto why = g_stopWhy;
        int const click1 = predictClick(); // player 1's, before player 2 runs
        float y2 = 0.f, vy2 = 0.f;
        int flags2 = 0;
        bool stop2 = false;
        // what player 1 just ran with; player 2 collects a fresh list
        auto const usedSpeeds = g_speedsBack;
        auto const usedGravs = g_gravsBack;
        g_speedsBack.clear();
        g_gravsBack.clear();
        predictResume(from < 0 ? -1 : from + SIM_SLOTS, saved1 ? save + SIM_SLOTS : -1);
        // player 1 decides how far this branch can go: don't run past that
        int const ticks2 = life < ticks ? life + 1 : ticks;
        int life2 = layer->predict(pl->m_player2, false, ticks2, flips, &y2, &vy2, &flags2, &stop2);
        if (saved1 && !g_saved) layer->dropSlot(save);
        g_saved = saved1 && g_saved;
        // player 2 changed both players' speed or gravity: run the pair again
        // only compare what both runs covered
        auto speedsSeen = usedSpeeds;
        std::erase_if(speedsSeen, [&](auto const& e) { return e.first >= ticks2; });
        auto gravsSeen = usedGravs;
        std::erase_if(gravsSeen, [&](auto const& e) { return e.tick >= ticks2; });
        if ((g_speedsBack != speedsSeen || g_gravsBack != gravsSeen) && g_redo < 4) {
            if (saved1) layer->dropSlot(save);
            if (auto trace = bot::trace()) trace->clear();
            g_redo++;
            predictResume(-1, save);
            int const again = predictPlan(pl, ticks, flips, y, vy, flags, stopped);
            g_redo--;
            return again;
        }
        g_ys2 = g_ys;
        g_vys2 = g_vys;
        g_states2 = g_states;
        // whether each can act (spider: on ground) must keep branches apart
        g_otherBits = (click1 << 4) | ((flags2 & 31) << 8);
        rings.insert(rings.end(), g_ringTicks.begin(), g_ringTicks.end());
        // in path order for both players: found() and the orb presses rely on it
        std::sort(rings.begin(), rings.end());
        rings.erase(std::unique(rings.begin(), rings.end()), rings.end());
        g_ringTicks = rings;
        for (size_t i = 0; i < live.size() && i < g_live.size(); i++) live[i] = live[i] || g_live[i];
        g_live = live;
        // dual: player 2 can be the only one touching a speed portal (both get
        // the speed). Keep its ticks, or the timing of that portal is never learned
        if (!bot::split(pl))
            for (auto const& e : g_flips) {
                int const id = e.second->m_objectID;
                if ((id >= 200 && id <= 203) || id == 1334) portalTicks.push_back(e);
            }
        g_flips = portalTicks;
        g_fired = orbTicks;
        g_xs = xs;
        g_ys = ys;
        g_vys = vys;
        g_states = states;
        g_minis = minis;
        g_grounds = grounds;
        g_missTick = miss;
        g_missObj = missObj;
        g_other = CCPoint(y2, vy2);
        // a death on the same tick beats "unknown from here"
        if (life2 < life || (life2 == life && stop && !stop2 && life2 < ticks2)) {
            life = life2;
            stop = stop2;
            // y and vy stay player 1's: player 2's are in predictOther()
            if (flags) *flags = flags2;
            g_killer = -g_killer; // log only: negative = player 2
        } else {
            g_killer = killer;
            g_killObj = killObj;
            g_stopWhy = why;
        }
    }
    if (stopped) *stopped = stop;
    return life;
}

// run each plan straight through, then again moving to a saved copy halfway,
// and compare every tick
std::string driftTest(PlayLayer* pl) {
    constexpr int TICKS = 480, SPLIT = 12;
    std::string out;
    for (int gap : {0, 60, 25}) { // no clicks, slow taps, fast taps
        std::vector<int> flips;
        for (int t = 10; gap && t < TICKS; t += gap) flips.push_back(t);
        g_splitAt = -1;
        int const lifeA = predictPlan(pl, TICKS, flips);
        auto const xs = g_xs, ys = g_ys, vys = g_vys;
        auto const ys2 = g_ys2, vys2 = g_vys2;
        g_splitAt = SPLIT;
        int const lifeB = predictPlan(pl, TICKS, flips);
        g_splitAt = -1;
        std::string result = "match";
        for (size_t i = 0; i < std::min(xs.size(), g_xs.size()); i++) {
            float const dx = g_xs[i] - xs[i], dy = g_ys[i] - ys[i], dv = g_vys[i] - vys[i];
            if (dx != 0.f || dy != 0.f || dv != 0.f) {
                result = fmt::format("DRIFT at tick {} dx {:.5f} dy {:.5f} dv {:.5f}", i, dx, dy, dv);
                break;
            }
        }
        for (size_t i = 0; result == "match" && i < std::min(ys2.size(), g_ys2.size()); i++) {
            float const dy = g_ys2[i] - ys2[i], dv = g_vys2[i] - vys2[i];
            if (dy != 0.f || dv != 0.f)
                result = fmt::format("P2 DRIFT at tick {} dy {:.5f} dv {:.5f}", i, dy, dv);
        }
        if (result == "match" && lifeA != lifeB) result = "DIFFERENT END";
        if (static_cast<int>(xs.size()) <= SPLIT) result = "not tested (ended before the split)";
        out += fmt::format("gap {}: {} (lived {} / {})\n", gap, result, lifeA, lifeB);
    }
    return out;
}


void refreshTrajectory(PlayLayer* pl) {
    static_cast<TrajectoryPlayLayer*>(pl)->updateTrajectory();
}
  
   