// Tree search over the whole level, one chunk at a time:
// search from a checkpoint, play the route for real, checkpoint, repeat.
#include <atomic>
#include <mutex>
#include <thread>
#include "bot.hpp"
inline std::string g_treeLessons; // same variable as in shared.hpp
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <tuple>

using namespace geode::prelude;

namespace autotest { void upload(std::string const& text); } // autotest.cpp

// defined in main.cpp
int predictMissed();
int predictTickNow();
bool predictStepKnown();
cocos2d::CCPoint predictOther();
std::vector<char> const& predictLive();
std::vector<int> const& predictRings();
int predictOrbsAt(int tick);
bool predictDashAt(int tick);
bool predictMultiAt(int tick);
void predictResume(int from, int save);
int predictResumeTick();
bool predictLate(int tick);
bool predictSkipP2(int tick);
bool predictLateP2(int tick);
void predictEarlyP2(int tick);
bool predictEarlierP2(int tick);
void predictKeepP2Flips();
void predictKeepP1Flips();
std::string predictPortalDepth(PlayLayer* pl, PlayerObject* p);
std::string predictFlipNote(bool second, int tick);
bool predictMoveSpeed(float from, float to);
std::string predictPadNote(GameObject* obj);
bool predictTeleport(int tick, float y, bool flipped);
bool predictStacked(int tick);
void predictHeld(int held);
GameObject* predictPhantom(int tick, float x, float simY, bool flipped);
bool predictEarly(int tick);
int predictOrbMissed(int tick, PlayerObject* real);
void predictForgetPortals();
void predictForgetZones();
void predictKillZone(float x, float y, bool floor);
void predictKillSpot(float x, float y, bool floor);
void predictKillBox(GameObject* obj, float x);
cocos2d::CCPoint predictDeadSize();
void predictLenient(bool on);
bool predictSaved();
int predictClick();
char const* predictWhy();
int predictKiller();
std::string predictEntries();
GameObject* predictKillObject();
std::vector<float> const& predictXs();
std::vector<float> const& predictYs();
std::vector<float> const& predictYs2();
std::string predictGravity();
std::vector<float> const& predictVys2();
std::vector<cocos2d::CCPoint> const& predictPath2();
std::vector<float> const& predictVys();
std::vector<int> const& predictStates();
std::vector<int> const& predictStates2();
std::vector<char> const& predictMinis();

namespace {
    constexpr int CHUNK = 360;       // searched ahead, in 1/240 s (1.5 s)
    constexpr int COMMIT = 180;      // played before the next search (0.75 s)
    constexpr int SLOTS = 96;        // same as SIM_SLOTS in main.cpp
    constexpr int MAX_SIMS = 32000;   // per chunk and step size
    constexpr int MAX_LINES = 1500;
    constexpr int STALL = 600;       // tries without getting farther before jumping back
    constexpr size_t MAX_ORB_PLANS = 4000; // per chunk and step size

    using Key = std::tuple<int, long, long, long, long, int, bool, long>;
    struct Node { std::vector<int> flips; int tick; bool held; int next = 0; int slot = -1; Key key{}; unsigned stamp = 0;
        int step = 0;           // finer split length, 0 = the normal one
        int lived = 0;          // farthest either choice got
        bool grew = false;      // a choice survived
        bool useless = false; };  // pressing does nothing here
    // a real death: the clicks that led to it, and when it happened
    // skip: clicks this close to the death don't count (-1 = margin())
    struct Fail { std::vector<int> flips; int tick; int skip = -1; bool died = false; };
    // one state of the 2P wave sweep
    struct Ray { std::vector<int> flips; bool held = false; float y = 0.f; int slot = -1; unsigned stamp = 0; };
    struct Lane { // one player's search. Lane 1 is only used in 2-player dual
        std::vector<Node> todo;
        std::set<Key> seen;          // twin branches are only searched once
        bool startHeld = false;
        int dec = 0, sims = 0;       // ticks between splits (0 = not set yet)
        int best = 0, stale = 0;     // farthest tick reached, tries since then
        int jumps = 0;               // jumps back since the last progress
        int dry = 0;                 // stalls in a row (backtracking doesn't count)
        std::vector<int> plan;
        int commit = 0;              // 0 = no route yet
        bool tried = false;          // remembered route already tried
        bool replayOnly = false;     // set once saved states prove wrong here
        int rejects = 0;             // routes the full replay refused
        int resumed = 0;             // tries started from a saved state
        int coarse = 0, refinedAt = 0; // step to return to, once past a tight spot
        std::vector<int> bestFlips;  // clicks of the farthest branch
        bool playedPart = false;     // tried once
        int farPlayed = 0;           // length of the last far branch handed to the game
        std::vector<int> known;      // remembered route the sim refused
        int knownLen = 0;
        std::deque<std::vector<int>> orbs; // presses aimed at orbs, tried first
        std::deque<std::pair<int, std::vector<int>>> spams; // end tick, clicks
        std::set<int> spamSeen;      // areas that already got spam patterns
        int hovering = 0;            // UFO tap rhythms still to try, before splitting
        int checked = 0;             // how far the chosen route was simulated
        std::vector<int> carry;      // rest of the last route, checked but not played
        int carryLen = 0;
        std::vector<int> trust;      // same, kept in case this search finds nothing
        int trustLen = 0;
        int probes = 0;              // guesses already handed to the real game
        std::set<std::vector<int>> orbSeen;
        std::vector<Ray> beam;       // 2P wave: states alive at beamTick
        int beamTick = 0;
        bool beamOff = false;        // it failed here: use the tree instead
        bool fine = false;           // second sweep for spam parts: keep closer states apart
        std::map<int, size_t> orbCount; // orb presses queued per half second
        std::deque<std::vector<int>> late; // presses late in an orb, only when stuck
        std::vector<Node> shelf;     // set aside by a jump back, searched later
        std::vector<Fail> fails;     // real deaths in this chunk
        std::vector<int> retry;      // route played when a correction was learned
        int retryLen = 0, retryPlay = 0;
        bool rolled = false;         // branches were cut: restart fully if they run out
        int wall = 0;                // farthest death by a grouped or moving object
        bool soft = false;           // that wall is unproven: walk up to it and look again
        bool exactTried = false;     // dual: already searched again without saved states
    };
    // a jump back only postpones a branch: its parent already counts it as tried,
    // so deleting it would lose it for good
    void shelve(Lane& l) {
        l.todo.back().slot = -1; // its saved state will be overwritten
        l.shelf.push_back(std::move(l.todo.back()));
        l.todo.pop_back();
    }
    // clicks this close to a death can't save it, so they don't count
    int margin() { return 1; }

    // tick where this route repeats a real death (-1 = it doesn't)
    int repeats(std::vector<Fail> const& fails, std::vector<int> const& flips, int reach) {
        int hit = -1;
        for (auto const& f : fails) {
            int const cut = f.tick - (f.skip < 0 ? margin() : f.skip);
            if (cut <= 0 || reach < f.tick || (hit >= 0 && f.tick >= hit)) continue;
            auto const a = std::lower_bound(flips.begin(), flips.end(), cut);
            auto const b = std::lower_bound(f.flips.begin(), f.flips.end(), cut);
            if (std::equal(flips.begin(), a, f.flips.begin(), b)) hit = f.tick;
        }
        return hit;
    }
    // a branch the real player died on
    void drop(Lane& l) {
        l.seen.erase(l.todo.back().key);
        l.todo.pop_back();
    }
    // objects that killed the real player: they are certainly there
    std::set<GameObject*> proven;
    // grouped and moving objects may not be there when the player arrives
    bool shaky() {
        int const id = predictKiller();
        auto const o = predictKillObject();
        // a recorded object is where the sim says: trust that death
        // a grouped object may be a door that a trigger opens later: it looks
        // still until then. Once the real player dies on it, it is trusted
        return o && id != 99999 && id != 99998 && !proven.count(o) && !recorder::changes(o)
            && (o->m_groupCount > 0 || bot::isMover(o));
    }
    // in a soft lane, such a death at the wall counts as "unknown from here"
    bool soften(Lane& l, int got, int end, bool& stopped) {
        if (got >= end || stopped || !shaky()) return false;
        l.wall = std::max(l.wall, got);
        auto const deaths = std::count_if(l.fails.begin(), l.fails.end(), [](Fail const& f) { return f.died; });
        if (!l.soft || deaths >= 6 || got < l.wall - 24 * bot::tickScale()) return false;
        return stopped = true;
    }
    // where the player was when a chunk started
    // precision levels: keep near-identical heights apart and look farther ahead
    bool precise() { return Mod::get()->getSettingValue<bool>("tree-precision"); }
    struct Spot { float x = 0.f, y = 0.f, vy = 0.f; int state = 0; bool held = false; bool flies = false; float y2 = 0.f; float vy2 = 0.f; int state2 = 0; };
    bool same(Spot const& a, Spot const& b) {
        // wave and ship: a fraction of a unit or of speed decides the next gap
        // a route that differs by a hair is a different alignment, not the same dead end
        if (precise())
            return std::abs(a.x - b.x) < 0.02f && std::abs(a.y - b.y) < 0.005f
                && std::abs(a.vy - b.vy) < 0.005f && a.state == b.state && a.held == b.held
                && std::abs(a.y2 - b.y2) < 0.005f && std::abs(a.vy2 - b.vy2) < 0.005f && a.state2 == b.state2;
        return std::abs(a.x - b.x) < 0.25f && std::abs(a.y - b.y) < (a.flies ? 0.1f : 0.5f)
            && std::abs(a.vy - b.vy) < (a.flies ? 0.05f : 0.2f)
            && a.state == b.state && a.held == b.held
            && std::abs(a.y2 - b.y2) < (a.flies ? 0.1f : 0.5f)
            // asymmetric duals: player 2's speed and gravity make it another state too
            && std::abs(a.vy2 - b.vy2) < (a.flies ? 0.05f : 0.2f) && a.state2 == b.state2;
    }
    // a dash in progress when the checkpoint was made. The respawn lets go of
    // the button, which ends the dash in the real game but not in the sim
    struct Dash {
        bool on = false;
        double x = 0.0, y = 0.0, angle = 0.0, time = 0.0;
        Ref<DashRingObject> ring;
    };
    struct Chunk {
        Dash dash[2];
        Spot start;
        std::vector<Spot> dead; // ends of this chunk that led nowhere
        Lane lane[2];
        Ref<CheckpointObject> cp;
        bool split = false;
        double time = 0.0;       // level time at the start
    };

    enum Phase { OFF, SEARCH, PLAY, DEAD, ARM, MARK }; // ARM, MARK: rescue starting
    constexpr int RESCUE_TRIES = 5000;
    int rescueTries = RESCUE_TRIES;
    bool helping = false;            // rescuing the live bot
    double goal = 0.0;               // level time to reach before handing back
    Phase phase = OFF;
    std::vector<Chunk> chunks;
    std::vector<CCPoint> points;
    Ref<CCDrawNode> treeDraw;
    Ref<CCLabelBMFont> treeLabel;
    int tickNo = 0, commit = 0, lines = 0, total = 0;
    size_t pos[2] = {0, 0};
    bool held[2] = {false, false}, simulating = false;
    int cur = 0; // lane being searched
    double searchSec = 0.0; // time spent searching, not playing
    constexpr double GIVE_UP = 600.0;          // search seconds without getting farther
    double reached = 0.0, reachedAt = 0.0;    // farthest level time searched, and when
    long long simTicks = 0;                   // ticks really simulated, for the log
    int orbTries = 0;
    unsigned variety = 0;                     // grows on every step back to an earlier chunk
    int rescues = 0;                          // stuck routes played since the last progress
    int extensions = 0;                       // extra time given for finer steps, same span
    void progress(double time) {
        if (time > reached + 0.1) { reached = time; reachedAt = searchSec; rescues = 0; extensions = 0; }
    }
    std::chrono::steady_clock::time_point sliceStart;
    bool slicing = false;

    double rate() {
        double sec = searchSec;
        if (slicing) sec += std::chrono::duration<double>(std::chrono::steady_clock::now() - sliceStart).count();
        return sec > 0.0 ? total / sec : 0.0;
    }

    // places where walking into something the sim can't see killed the real player
    struct Exit { float x = 0.f, y = 0.f; };
    bool blind = false; // the route being played ends somewhere unsimulated
    std::vector<Exit> bad;

    bool isBad(float x, float y) {
        for (auto const& b : bad)
            // only the same entry: a wide ban shut a whole portal after two deaths
            if (std::abs(b.x - x) < 3.f && std::abs(b.y - y) < 1.5f) return true;
        return false;
    }

    void say(char const* text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    // ---- log, only with Recon Logger on ----
    constexpr size_t MAX_LOG = 120000; // oldest lines are dropped first
    std::string treeLog;
    std::string deathLog; // deaths only, never trimmed from the start
    std::vector<float> simX, simY;    // what the sim expects for the route being played
    bool wasGrounded = false; // player 1 on the last step, for crush deaths
    bool tolerated = false; // a gravity portal was a step off: played on anyway
    bool mismatched = false;
    bool drifted = false;             // real player clearly left the route: don't reuse its rest
    bool relearn = false;             // the sim was just corrected: search this chunk again
    float relearnX = -1e9f;           // where the last such restart happened
    int relearnCount = 0;             // restarts in a row at that spot
    bool whole = false;               // setting: search on to the end of the level before playing
    int offset = 0;                   // ticks of the replayed route already played
    int firstOff = -1;                // route tick where the real y velocity first differed
    int speedWatch = 0;     // ticks left to log around a speed change
    std::string speedState; // last line logged, so only changes are written
    int modeLate = -1; // tick a late portal was last learned from y velocity
    int lateAt = -1, lateTick = 0;    // a mode portal is slow: still measuring by how much
    float lateVy = 0;
    // a late speed portal being measured: since when, the x step it should give
    int speedAt = -1;
    float speedStep = 0, speedTol = 0, speedLastX = 0;
    int speedTick = 0;
    float speedFromX = 0;
    // a player 2 portal the sim took and the game didn't, being measured
    int p2At = -1, p2Tick = 0;
    bool p2Flip = false;
    int lateUp = -1;                  // -1 = mode portal, 0/1 = gravity, 2/3 = size the game should end up with
    bool realRun = false;             // playing without the sim's approval
    int doubtAt = -1;                 // such a run: tick where the sim says it dies
    std::string doubt;                // and what the sim says does it
    unsigned slotStamp[SLOTS] = {}, stampNo = 0; // who last wrote each saved state
    int rebase = 0, nextLook = 0;     // in-play hazard check: its start, and the next one

    // dual is slow to simulate: whole level there searched for ages without playing
    bool wholeNow() {
        auto pl = PlayLayer::get();
        return whole && !(pl && pl->m_gameState.m_isDualMode);
    }
    int horizon() { return (wholeNow() ? 240 * 600 : precise() ? CHUNK * 2 : CHUNK) * bot::tickScale(); }
    int after = 0;                   // steps still to log after a mismatch
    std::vector<float> simVy;
    std::vector<float> simVy2;
    std::vector<int> simState2;      // 2P: player 2's simulated state
    std::vector<float> simY2;        // dual: player 2 heights the sim expects
    std::deque<std::string> recent2; // last ticks of player 2, sim against real
    bool mismatched2 = false;
    bool drifted2 = false;           // 2P: player 2 left its route
    std::vector<int> simState;       // 1 = on ground, 2 = flipped
    std::vector<char> simMini;
    std::deque<std::string> recent;  // last ticks, sim against real
    std::map<std::string, int> fates; // why branches ended, since the last chunk event
    int farthest = 0;
    float farX = 0.f, farY = 0.f; // where the farthest branch ended

    bool logging() { return Mod::get()->getSettingValue<bool>("drift-logger"); }

    // dual: player 2 with no input, sim beside real, printed if player 2 dies
    std::vector<float> p2Sim;
    std::vector<std::string> p2Real;
    bool p2Taken = false;
    int p2Life = 0;

    // Freeze recorder. The log is written to tree-live.txt while searching, and a
    // second thread reports where the game stopped if it hangs: a frozen or
    // force closed game never reaches saveLog
    std::mutex logLock;
    bool logDirty = false;
    std::atomic<unsigned> beat{0};
    std::atomic<char const*> stage{"idle"};
    std::atomic<int> atChunk{0}, atTries{0}, atStep{0};
    std::atomic<bool> watching{false};

    auto liveFile(char const* name) { return Mod::get()->getSaveDir() / name; }

    void flushLive() {
        if (!logDirty) return;
        std::lock_guard<std::mutex> lock(logLock);
        (void)utils::file::writeString(liveFile("tree-live.txt"), treeLog);
        logDirty = false;
    }

    void startWatchdog() {
        static bool started = false;
        if (started) return;
        started = true;
        auto const file = liveFile("tree-hang.txt");
        std::thread([file] {
            unsigned last = 0;
            int still = 0;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                unsigned const now = beat.load();
                if (!watching.load() || now != last) {
                    // it came back (slow, or the app was in the background)
                    if (still >= 4) (void)utils::file::writeString(file, "");
                    last = now;
                    still = 0;
                    continue;
                }
                if (++still != 4) continue;
                (void)utils::file::writeString(file, fmt::format(
                    "HANG: no frame for 4 s | in {} | chunk {} tries {} step {} | sim tick {}\n",
                    stage.load(), atChunk.load(), atTries.load(), atStep.load(), predictTickNow()));
            }
        }).detach();
    }

    void note(std::string const& line) {
        // kept for Copy Learned, even with logging off
        if (line.rfind("LEARNED", 0) == 0 && g_treeLessons.size() < 8000) g_treeLessons += line + "\n";
        if (!logging()) return;
        std::lock_guard<std::mutex> lock(logLock);
        // deaths are also kept apart: a long run trims the start of the log
        if ((line.rfind("DIED", 0) == 0 || line.rfind("KILLER", 0) == 0 || line.rfind("  before death", 0) == 0 || line.rfind("PORTALDEPTH", 0) == 0)
            && deathLog.size() < 12000) {
            if (line.rfind("DIED", 0) == 0) deathLog += fmt::format("chunk {} ", atChunk.load());
            deathLog += line + "\n";
        }
        // and where the sim first went wrong, which is usually why
        static int keep = 0;
        if (line.find("MISMATCH") != std::string::npos) keep = 16;
        if (keep > 0 && deathLog.size() < 12000 && line.rfind("DIED", 0) != 0) {
            deathLog += line + "\n";
            keep--;
        }
        treeLog += line + "\n";
        while (treeLog.size() > MAX_LOG) treeLog.erase(0, treeLog.find('\n') + 1);
        logDirty = true;
    }

    // special blocks, pads and gravity portals next to a problem, for the log
    void noteNearby(PlayLayer* pl, PlayerObject* p) {
        if (!logging() || !pl->m_objects) return;
        static std::set<int> const ids = {1755, 1813, 1829, 1859, 2866, 35, 67, 140, 1332, 3005, 10, 11, 99, 101, 2926};
        int shown = 0;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!ids.count(o->m_objectID) || std::abs(o->getPositionX() - p->getPositionX()) > 60.f
                || std::abs(o->getPositionY() - p->getPositionY()) > 60.f) continue;
            auto const box = o->getObjectRect();
            auto const me = p->getObjectRect();
            note(fmt::format("  near {} at x {:.5f} y {:.5f} rot {:.5f} box {:.5f} {:.5f} {:.5f} {:.5f} player {:.5f} {:.5f} {:.5f} {:.5f}",
                o->m_objectID, o->getPositionX(), o->getPositionY(), o->getRotation(),
                box.getMinX(), box.getMinY(), box.size.width, box.size.height,
                me.getMinX(), me.getMinY(), me.size.width, me.size.height));
            if (o->m_objectID == 67) note(fmt::format("    pad: {}", predictPadNote(o)));
            if (++shown >= 12) break;
        }
    }

    std::vector<float> farXs, farYs; // path of the farthest branch

    // picture of the level around a problem. One cell is 10 x 10 units, up is up
    // # block  / slope  ^ hazard  O orb  _ pad  . path  X the spot
    void drawMap(PlayLayer* pl, float cx, float cy, std::vector<float> const& xs, std::vector<float> const& ys) {
        if (!logging() || !pl->m_objects) return;
        constexpr int W = 36, H = 18;
        constexpr float CELL = 10.f;
        float const left = cx - 240.f, bottom = cy - 90.f;
        std::vector<std::string> grid(H, std::string(W, ' '));
        auto put = [&](float x, float y, char c) {
            int const col = static_cast<int>(std::floor((x - left) / CELL));
            int const row = static_cast<int>(std::floor((y - bottom) / CELL));
            if (col >= 0 && col < W && row >= 0 && row < H) grid[H - 1 - row][col] = c;
        };
        for (size_t i = 0; i < xs.size() && i < ys.size(); i++) put(xs[i], ys[i], '.');
        static std::set<int> const orbs = {36, 84, 141, 1022, 1330, 1333, 1594, 1704, 1751, 3004, 3027};
        static std::set<int> const pads = {35, 67, 140, 1332, 3005};
        std::string list;
        int listed = 0;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (std::abs(o->getPositionX() - cx) > 300.f || std::abs(o->getPositionY() - cy) > 150.f) continue;
            if (o->m_isNoTouch || o->m_isGroupDisabled) continue;
            auto const type = o->m_objectType;
            char const c = orbs.count(o->m_objectID) ? 'O' : pads.count(o->m_objectID) ? '_'
                : type == GameObjectType::Solid ? '#' : type == GameObjectType::Slope ? '/'
                : type == GameObjectType::Hazard || type == GameObjectType::AnimatedHazard ? '^' : 0;
            if (!c) continue;
            auto const r = o->getObjectRect();
            // every cell the hitbox covers
            int const nx = static_cast<int>(r.size.width / CELL), ny = static_cast<int>(r.size.height / CELL);
            for (int i = 0; i <= nx; i++)
                for (int j = 0; j <= ny; j++)
                    put(std::min(r.getMinX() + i * CELL, r.getMaxX() - 0.1f),
                        std::min(r.getMinY() + j * CELL, r.getMaxY() - 0.1f), c);
            if ((c == 'O' || c == '_') && listed++ < 8)
                list += fmt::format(" {}@({:.5f},{:.5f})", o->m_objectID, o->getPositionX(), o->getPositionY());
        }
        put(cx, cy, 'X');
        note(fmt::format("MAP x {:.5f}..{:.5f} y {:.5f}..{:.5f} |{}", left, left + W * CELL, bottom, bottom + H * CELL, list));
        for (auto const& row : grid) note("|" + row + "|");
    }

    std::string where(PlayLayer* pl, PlayerObject* p = nullptr) {
        if (!p) p = pl->m_player1;
        char const* mode = p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball" : p->m_isDart ? "wave"
            : p->m_isRobot ? "robot" : p->m_isSpider ? "spider" : p->m_isSwing ? "swing" : "cube";
        return fmt::format("x {:.5f} y {:.5f} vy {:.5f} {} speed {} ground {} flip {} mini {} hold {}",
            p->getPositionX(), p->getPositionY(), static_cast<double>(p->m_yVelocity), mode, p->m_playerSpeed,
            +p->m_isOnGround, +p->m_isUpsideDown, p->m_vehicleSize < 1.f ? 1 : 0, +jumpinput::holding(p));
    }


    std::string farKill; // what ended the farthest branch in the sim

    std::string fateText() {
        std::string out = fmt::format("farthest {} at x {:.5f} y {:.5f} |", farthest, farX, farY);
        for (auto const& [why, n] : fates) out += fmt::format(" {}={}", why, n);
        out += farKill;
        farKill.clear();
        fates.clear();
        farthest = 0;
        return out;
    }

    void saveLog(bool copy = true) {
        if (treeLog.empty()) return;
        auto const all = "=== TREE LOG ===\n--- every death this run ---\n"
            + (deathLog.empty() ? std::string("none\n") : deathLog) + "--- log ---\n" + treeLog;
        (void)utils::file::writeString((Mod::get()->getSaveDir() / "tree-log.txt").string(), all);
        autotest::upload(all);
        if (copy) { // manual play only writes the file, the clipboard is left alone
            copyOnQuit(all);
            say("Tree log copied");
        }
        treeLog.clear();
        deathLog.clear();
        logDirty = false;
        (void)utils::file::writeString(liveFile("tree-live.txt"), "");
    }

    void setHold(PlayLayer* pl, int side, bool want) {
        held[side] = want;
        if (bot::split(pl)) jumpinput::setSide(pl, side, want);
        else if (side == 0) jumpinput::setHold(pl, want, true);
    }

    // sections the real player has already got through: the clicks and how long.
    // Kept in memory only, and replayed when a chunk starts at the same spot
    std::map<std::string, std::pair<std::vector<int>, int>> locked;
    std::string lockKey(Chunk const& c) {
        auto const pl = PlayLayer::get();
        if (!pl || !pl->m_level) return "";
        auto const& a = c.start;
        return fmt::format("{} {} {:.3f} {:.1f} {:.1f} {:.2f} {} {}", static_cast<int>(pl->m_level->m_levelID.value()),
            std::string(pl->m_level->m_levelName), c.time, a.x, a.y, a.vy, a.state, +c.lane[0].startHeld);
    }

    Chunk newChunk(PlayLayer* pl, bool h0, bool h1) {
        Chunk c;
        c.split = bot::split(pl);
        c.time = pl->m_gameState.m_levelTime;
        PlayerObject* const players[2] = {pl->m_player1, pl->m_player2};
        for (int i = 0; i < 2; i++) {
            auto p = players[i];
            if (!p || !p->m_isDashing) continue;
            c.dash[i] = {true, p->m_dashX, p->m_dashY, p->m_dashAngle, p->m_dashStartTime, p->m_dashRing};
        }
        c.lane[0].startHeld = h0;
        c.lane[0].todo = {Node{{}, 0, h0}};
        c.lane[1].startHeld = h1;
        c.lane[1].todo = {Node{{}, 0, h1}};
        return c;
    }

    void restoreDash(PlayLayer* pl) {
        if (chunks.empty()) return;
        PlayerObject* const players[2] = {pl->m_player1, pl->m_player2};
        for (int i = 0; i < 2; i++) {
            auto p = players[i];
            auto const& d = chunks.back().dash[i];
            // a dash only lasts while the button is held
            if (!p || !d.on || p->m_isDashing || !held[bot::split(pl) ? i : 0]) continue;
            p->m_isDashing = true;
            p->m_dashX = d.x;
            p->m_dashY = d.y;
            p->m_dashAngle = d.angle;
            p->m_dashStartTime = d.time;
            p->m_dashRing = d.ring;
            note(fmt::format("DASH restored player {} at chunk {}", i + 1, chunks.size()));
        }
    }

    void stop(PlayLayer* pl, char const* why) {
        note(predictGravity());
        phase = OFF;
        helping = false;
        predictLenient(false);
        if (treeLabel) treeLabel->setVisible(false);
        if (pl) {
            setHold(pl, 0, false);
            setHold(pl, 1, false);
        }
        if (why) say(why);
        note(fmt::format("COST {} ticks per try, {} orb tries, whole level {}",
            total ? simTicks / total : 0, orbTries, +whole));
        note(fmt::format("STOP {} | total tries {} at {:.0f}/s over {:.1f}s | {}", why ? why : "off", total, rate(), searchSec, fateText()));
        saveLog();
    }

    // one point is recorded every 6 ticks: draw only the new part of a branch
    void drawFrom(int tick, ccColor4F col, float width) {
        if (!treeDraw || points.size() < 2) return;
        for (size_t i = std::max(1, tick / 6); i < points.size(); i++) {
            if (++lines > MAX_LINES) { treeDraw->clear(); lines = 0; }
            treeDraw->drawSegment(points[i - 1], points[i], width, col);
        }
        // shared dual: player 2 in cyan
        auto const& other = predictPath2();
        for (size_t i = std::max(1, tick / 6); i < other.size(); i++) {
            if (++lines > MAX_LINES) { treeDraw->clear(); lines = 0; }
            treeDraw->drawSegment(other[i - 1], other[i], width, ccc4f(0.2f, 0.9f, 1.f, col.a));
        }
    }

    Node root(bool down) { return Node{{}, 0, down}; }

    // saved states belong to one search: after anything else, replay instead
    void forget(Chunk& c) {
        for (auto& l : c.lane)
            for (auto& n : l.todo) n.slot = -1;
    }

    // click list for the logs, marking inputs that share a tick:
    // "36 SWIFT" = press and release, "36 SWIFT+CLICK" = then pressed again
    std::string clickText(std::vector<int> const& flips, bool startHeld, int upTo) {
        std::string out;
        bool held = startHeld;
        for (size_t i = 0; i < flips.size() && flips[i] < upTo;) {
            int const t = flips[i];
            size_t n = 0;
            while (i < flips.size() && flips[i] == t) { i++; n++; }
            out += fmt::format(" {}", t);
            size_t const presses = held ? n / 2 : (n + 1) / 2;
            if (n == 2) out += held ? " RELEASE+CLICK" : " SWIFT";
            else if (n > 2) out += fmt::format(" x{} CLICKS", presses);
            if (n % 2) held = !held;
        }
        return out;
    }

    // drop click pairs that leave the simulated path as it was (spam on the floor
    // or ceiling). In the air nothing may move; resting, the sim bounces 0.3
    void pruneClicks(PlayLayer* pl, std::vector<int>& flips, int len) {
        if (len <= 0 || flips.size() < 2) return;
        bool stopped = false;
        auto run = [&](std::vector<int> const& f) {
            points.clear();
            simulating = true;
            int const got = predictPlan(pl, len, f, nullptr, nullptr, nullptr, &stopped);
            simulating = false;
            return got;
        };
        int const got = run(flips);
        bool const halt = stopped;
        auto y = predictYs();
        auto y2 = predictYs2();
        auto st = predictStates();
        auto st2 = predictStates2();
        auto same = [](std::vector<float> const& a, std::vector<float> const& b,
            std::vector<int> const& was, std::vector<int> const& state) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); i++) {
                bool const rest = i < was.size() && i < state.size() && (was[i] & state[i] & 1);
                if (std::abs(a[i] - b[i]) > (rest ? 0.35f : 0.01f)) return false;
            }
            return true;
        };
        size_t const before = flips.size();
        // this all runs in one frame: stop after 40 ms and keep what was pruned
        auto const stopAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
        // even spam: keep only every 4th or 2nd tap, if the sim still survives and
        // ends at the same height. The zigzag gets wider, so tight gaps refuse it
        auto ends = [](std::vector<float> const& a, std::vector<float> const& b) {
            return a.size() == b.size() && (a.empty() || std::abs(a.back() - b.back()) <= 0.01f);
        };
        for (size_t i = 0; i + 4 < flips.size() && std::chrono::steady_clock::now() < stopAt; i++) {
            int const gap = flips[i + 1] - flips[i];
            size_t last = i + 1;
            while (last + 1 < flips.size() && flips[last + 1] - flips[last] == gap) last++;
            for (size_t n : {4, 2}) {
                size_t const m = (last - i) / (2 * n) * (2 * n); // taps replaced
                if (!m) continue;
                std::vector<int> f(flips.begin(), flips.begin() + i);
                for (size_t j = 0; j <= m; j += n) f.push_back(flips[i + j]);
                f.insert(f.end(), flips.begin() + i + m + 1, flips.end());
                if (run(f) == got && stopped == halt && ends(y, predictYs()) && ends(y2, predictYs2())) {
                    flips = std::move(f);
                    break;
                }
            }
            if (last < flips.size()) i = std::max(i, std::min(last, flips.size() - 1) - 1);
        }
        // the pairs pass compares whole paths, so take the new one as its reference
        run(flips);
        y = predictYs();
        y2 = predictYs2();
        st = predictStates();
        st2 = predictStates2();
        for (size_t block : {64, 16, 4, 2}) {
            for (size_t i = 0; i + block <= flips.size() && std::chrono::steady_clock::now() < stopAt;) {
                auto f = flips;
                f.erase(f.begin() + i, f.begin() + i + block);
                if (run(f) == got && stopped == halt && same(y, predictYs(), st, predictStates())
                    && same(y2, predictYs2(), st2, predictStates2())) flips = std::move(f);
                else i += block == 2 ? 1 : block;
            }
        }
        if (flips.size() != before) note(fmt::format("PRUNE clicks {} -> {}", before, flips.size()));
    }

    // Don't start the next search right at a mode portal: the jump that has to
    // meet it is then already locked in. Cut back to 100 units before it, or if
    // that leaves too little, play on until 40 units past it. xs[from + n] is
    // the x after n more ticks, "most" is the longest commit allowed
    template <class Xs>
    int clearOfPortals(PlayLayer* pl, Xs const& xs, int from, int upTo, int most) {
        static std::set<int> const modes = {12, 13, 47, 111, 660, 745, 1331, 1933};
        int const size = static_cast<int>(xs.size());
        int const least = 48 * bot::tickScale();
        auto x = [&](int n) { return static_cast<float>(xs[from + n]); };
        if (upTo < 1 || from + upTo >= size) return upTo;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!modes.count(obj->m_objectID)) continue;
            float const lo = obj->getPositionX() - 100.f, hi = obj->getPositionX() + 40.f;
            if (x(upTo) < lo || x(upTo) > hi || x(0) >= lo) continue;
            int n = upTo;
            while (n > 0 && x(n) >= lo) n--;
            if (n < least) {
                n = upTo;
                while (n < most && from + n + 1 < size && x(n) <= hi) n++;
                if (x(n) <= hi) continue; // the route doesn't get past it
            }
            note(fmt::format("PORTAL {} at {:.5f}: commit {} -> {} ticks", obj->m_objectID, obj->getPositionX(), upTo, n));
            upTo = n;
        }
        return upTo;
    }

    void found(PlayLayer* pl, std::vector<int> flips, int upTo, int end) {
        // replay the whole route once without saved states before trusting it
        stage = "route replay";
        pruneClicks(pl, flips, end + 1);
        bool stopped = false;
        points.clear();
        simulating = true;
        // one tick past the end: a stop on tick "end" (where the branch found it)
        // is not seen by a replay that is only "end" ticks long
        int got = predictPlan(pl, end + 1, flips, nullptr, nullptr, nullptr, &stopped);
        simulating = false;
        if (soften(chunks.back().lane[cur], got, end + 1, stopped)) {
            // stop 60 steps short of the predicted hit. Don't walk less than 48
            // steps: a dead end throws such a short chunk away again
            if (got < 108 * bot::tickScale()) return;
            upTo = std::min(upTo, got - 60 * bot::tickScale());
        }
        got = std::min(got, end);
        // safe well past the shortest commit: play up to 0.5 s before the failure
        if (got < end && !stopped && got >= 168 * bot::tickScale()) {
            end = got;
            upTo = std::min(upTo, got - 120 * bot::tickScale());
        }
        if (got < end && !stopped) {
            note(fmt::format("REJECTED on replay: {}/{} ticks '{}' killer {} x {:.5f} y {:.5f}", got, end, predictWhy(),
                predictKiller(), predictXs().empty() ? 0.f : predictXs().back(), predictYs().empty() ? 0.f : predictYs().back()));
            auto& l = chunks.back().lane[cur];
            int const k = bot::tickScale();
            if (!l.playedPart && got >= 180 * k) { // the start is fine: go that far
                l.playedPart = true;
                l.replayOnly = true;
                forget(chunks.back());
                upTo = std::min(upTo, got - 120 * k);
            } else {
            l.replayOnly = true;
            while (l.todo.size() > 1 && l.todo.back().tick >= got) l.todo.pop_back();
            l.seen.clear();
            forget(chunks.back());
            return;
            }
        }
        if (!stopped) upTo = clearOfPortals(pl, predictXs(), 0, upTo, got - 60 * bot::tickScale());
        // unknown ahead: walk only as far as the sim got, never past it
        if (stopped) upTo = std::min(upTo, end);
        // the sim can't see past a dual portal in some cases (2-player levels), so
        // when it is this close, fly through it for real and search from inside
        bool const atDual = stopped && std::string(predictWhy()) == "dual portal"
            && end <= 48 * bot::tickScale();
        // the sim checked nothing: never walk into that blind
        if (end <= 0 && !atDual) return;
        // these clicks already killed the real player: never play them again
        if (repeats(chunks.back().lane[cur].fails, flips, std::max(got, upTo)) >= 0) return;
        // died there before: find another way in
        if (stopped && predictYs().size() > 1 && isBad(predictXs().back(), predictYs().back())) return;
        // shared dual: player 2 can drift from the sim, so re-check from the real state often.
        // Not below 48 steps: a dead end throws away every shorter chunk in a row, which
        // rewound whole dual sections
        if (pl->m_gameState.m_isDualMode && !bot::split(pl))
            upTo = std::min(upTo, 90 * bot::tickScale());
        // toggle orb: the sim can't know what it switches, so it stops there. Play the
        // click for real, then search again from the changed level
        if (stopped && std::string(predictWhy()) == "toggle orb")
            upTo = end + 4 * bot::tickScale();
        // just far enough to be dual: the sim has checked nothing past the portal
        if (atDual) upTo = end + 2 * bot::tickScale();
        // and no playback path may fly on blind past what the sim covered there
        if (stopped && std::string(predictWhy()) == "dual portal")
            upTo = std::min(upTo, static_cast<int>(predictYs().size()) + 2 * bot::tickScale());
        // don't checkpoint inside an orb that hasn't been clicked: the next search
        // would start with its earlier press timings already gone
        if (!stopped && !chunks.back().split) {
            int const k = bot::tickScale();
            auto const& rings = predictRings(); // first touch of each orb, in path order
            for (auto it = rings.rbegin(); it != rings.rend(); ++it) {
                int const ring = *it;
                if (upTo <= ring - 8 * k || upTo > ring + 72 * k) continue;
                bool clicked = false;
                for (int t : flips) if (t >= ring - 3 * k && t < upTo) clicked = true;
                int const before = ring - 8 * k;
                if (clicked || before < 12 * k) continue;
                note(fmt::format("ORB CUT chunk {} orb at tick {}: play {} instead of {}", chunks.size(), ring, before, upTo));
                upTo = before;
            }
        }
        // ship: before playing anything, carry many heights and speeds forward in
        // the sim alone, and only commit the start of the line that gets furthest
        if (!stopped && !chunks.back().split && !pl->m_gameState.m_isDualMode && pl->m_player1->m_isShip) {
            int const k = bot::tickScale();
            int const from = std::max(24 * k, upTo / 2), seg = 12 * k, goal = from + 2 * CHUNK * k;
            bool const startHeld = chunks.back().lane[cur].startHeld;
            std::vector<int> head;
            for (int x : flips) if (x < from) head.push_back(x);
            std::vector<std::vector<int>> live{head};
            std::vector<int> deepest = flips;
            int reached = end;
            simulating = true;
            for (int t = from; t < goal && !live.empty(); t += seg) {
                std::vector<std::vector<int>> next;
                std::set<std::pair<int, int>> taken; // one route per height and speed
                for (auto const& route : live) {
                    for (bool hold : {false, true}) {
                        auto child = route;
                        bool const held = startHeld != (child.size() % 2 == 1);
                        if (held != hold) child.push_back(t);
                        bool halt = false;
                        points.clear();
                        int const lived = predictPlan(pl, t + seg, child, nullptr, nullptr, nullptr, &halt);
                        if (lived > reached) { reached = lived; deepest = child; }
                        if (lived < t + seg || halt || predictYs().empty() || predictVys().empty()) continue;
                        std::pair<int, int> const key{static_cast<int>(std::lround(predictYs().back() / 3.f)),
                            static_cast<int>(std::lround(predictVys().back() * 2.f))};
                        if (taken.insert(key).second) next.push_back(std::move(child));
                    }
                }
                // too many: keep an even spread, not just the first ones
                constexpr size_t WIDTH = 48;
                if (next.size() > WIDTH) {
                    std::vector<std::vector<int>> spread;
                    for (size_t i = 0; i < WIDTH; i++) spread.push_back(std::move(next[i * next.size() / WIDTH]));
                    next = std::move(spread);
                }
                live = std::move(next);
            }
            note(fmt::format("SIM BRANCH from tick {}: reached {} of {} (was {}), {} routes left", from, reached, goal, end, live.size()));
            flips = deepest;
            if (reached > end) { // only shorten the commit if branching found something
                end = got = reached;
                upTo = std::min(upTo, std::max(24 * k, reached - 120 * k));
            }
            // the checks below read the traces of the route being played
            points.clear();
            predictPlan(pl, end + 1, flips, nullptr, nullptr, nullptr, &stopped);
            simulating = false;
        }
        // don't play into a state the next chunk already failed from
        {
            auto const& xs = predictXs();
            auto const& ys = predictYs();
            auto const& vys = predictVys();
            auto const& st = predictStates();
            size_t const at = static_cast<size_t>(upTo);
            if (!chunks.back().split && at < xs.size() && at < ys.size() && at < vys.size() && at < st.size()) {
                size_t flipsBefore = std::lower_bound(flips.begin(), flips.end(), upTo) - flips.begin();
                bool const down = chunks.back().lane[0].startHeld != (flipsBefore % 2 == 1);
                Spot here{xs[at], ys[at], vys[at], st[at], down};
                // shared dual: another player 2 height is another state
                auto const& ys2 = predictYs2();
                if (at < ys2.size()) {
                    here.y2 = ys2[at];
                    auto const& vys2 = predictVys2();
                    auto const& st2 = predictStates2();
                    if (at < vys2.size()) here.vy2 = vys2[at];
                    if (at < st2.size()) here.state2 = st2[at];
                }
                here.flies = chunks.back().start.flies;
                for (auto const& d : chunks.back().dead)
                    if (same(d, here)) return;
            }
        }
        blind = stopped || upTo > end; // walking past what was checked
        // unknown ahead: don't play far past what was checked
        if (stopped && got < end) upTo = std::min(upTo, std::max(got, 24 * bot::tickScale()));
        if (cur == 0) { // the mismatch check follows player 1
            simX = predictXs();
            simY = predictYs();
            simVy = predictVys();
            simState = predictStates();
            simMini = predictMinis();
            predictKeepP1Flips();
            if (!chunks.back().split) { // 2P: player 2 keeps its own
                predictKeepP2Flips();
                simY2 = predictYs2();
                simVy2 = predictVys2();
                simState2.clear();
                recent2.clear();
                mismatched2 = drifted2 = false;
            }
            recent.clear();
            tolerated = false;
            mismatched = false;
            drifted = false;
            offset = rebase = nextLook = 0;
            firstOff = -1;
            after = 0;
        }
        std::string const clicks = clickText(flips, chunks.back().lane[cur].startHeld, upTo);
        note(fmt::format("ROUTE chunk {} play {} of {} ticks, stopped '{}', total tries {} at {:.0f}/s, clicks{}",
            chunks.size(), upTo, end, stopped ? predictWhy() : "", total, rate(), clicks));
        realRun = false;
        doubtAt = -1;
        auto& ch = chunks.back();
        ch.lane[cur].plan = flips;
        ch.lane[cur].commit = upTo;
        if (cur == 1 && chunks.back().split) { // 2P: player 2 was predicted alone
            predictKeepP2Flips();
            simY2 = predictYs();
            simVy2 = predictVys();
            simState2 = predictStates();
            recent2.clear();
            mismatched2 = drifted2 = false;
        }
        // only the ticks that survived the replay may be carried forward
        ch.lane[cur].checked = std::min(got, end);
        // 2-player dual: the other player needs a route too before playing
        if (ch.split && !ch.lane[1 - cur].commit) {
            cur = 1 - cur;
            // or the second player is logged with the first one's farthest point
            farthest = 0;
            fates.clear();
            // progress is measured per player: without this the second one has to
            // get past the first one's farthest point before the give-up timer resets
            reached = ch.time;
            reachedAt = searchSec;
            rescues = 0;
            return;
        }
        commit = ch.split ? std::min(ch.lane[0].commit, ch.lane[1].commit) : upTo;
        tickNo = 0;
        pos[0] = pos[1] = 0;
        drawFrom(0, ccc4f(1.f, 0.9f, 0.1f, 0.9f), 0.8f);
        phase = PLAY;
    }

    // Play clicks whatever the sim thinks of them. The sim still runs beside the
    // real player, so the log shows exactly where it is wrong
    void playReal(PlayLayer* pl, Lane& c, std::vector<int> flips, int len, int checked) {
        bool stopped = false;
        points.clear();
        simulating = true;
        int const lives = predictPlan(pl, len + 1, flips, nullptr, nullptr, nullptr, &stopped);
        simulating = false;
        doubtAt = -1;
        if (lives < len && !stopped) {
            doubtAt = lives;
            auto const size = predictDeadSize();
            doubt = fmt::format("sim hitbox {:.5f} x {:.5f}", size.x, size.y);
            if (auto o = predictKillObject()) {
                auto const r = o->getObjectRect();
                doubt += fmt::format(", killer {} box x {:.5f} y {:.5f} w {:.5f} h {:.5f}",
                    o->m_objectID, r.getMinX(), r.getMinY(), r.size.width, r.size.height);
            }
        }
        simX = predictXs();
        simY = predictYs();
        simVy = predictVys();
        simState = predictStates();
        simMini = predictMinis();
        predictKeepP1Flips();
        predictKeepP2Flips();
        simY2 = predictYs2();
        simVy2 = predictVys2();
        recent.clear();
        recent2.clear();
        tolerated = false;
        mismatched = mismatched2 = drifted = drifted2 = blind = false;
        after = offset = rebase = nextLook = 0;
        firstOff = -1;
        realRun = true;
        c.plan = std::move(flips);
        c.commit = commit = len;
        c.checked = checked;
        tickNo = 0;
        pos[0] = pos[1] = 0;
        phase = PLAY;
    }

    void trim(PlayLayer* pl) {
        auto list = pl->m_checkpointArray;
        CCObject* mine = chunks.back().cp.data();
        if (!list || !mine || !list->containsObject(mine)) return;
        int strays = 0;
        while (list->lastObject() != mine) { pl->removeCheckpoint(false); strays++; }
        if (strays) note(fmt::format("TRIMMED {} extra checkpoints after chunk {}", strays, chunks.size()));
    }

    // A branch that lasts 3/4 of the chunk is good enough to play the first half
    // of: the next search starts from a new state and often gets through at once.
    // If it was a trap, the dead end is remembered and these clicks are not reused
    bool playFarthest(PlayLayer* pl, Lane& c, int least = CHUNK * 3 / 4) {
        int const k = bot::tickScale();
        // again only when at least 0.5 s farther than the last one played
        if (c.best < std::max(least * k, c.farPlayed + 120 * k)) return false;
        int const side = cur;
        c.farPlayed = c.best;
        auto const flips = c.bestFlips; // found() may change the lane
        note(fmt::format("FARTHEST chunk {} trying {} ticks, playing {}", chunks.size(), c.best, COMMIT * k));
        auto p = side ? pl->m_player2 : pl->m_player1;
        bool const flying = p->m_isDart || p->m_isShip || p->m_isBird || p->m_isSwing;
        // stop well short of where this branch ended, or the next search starts
        // too late to line up an orb or a landing
        int const play = std::max(24 * k, std::min((flying ? COMMIT / 2 : COMMIT) * k, c.best - 120 * k));
        found(pl, flips, play, c.best);
        // 2P: moving on to the other player counts as played
        return phase != SEARCH || cur != side;
    }

    bool goSoft(Lane& c) {
        if (c.soft || c.wall <= 0 || c.wall + 24 * bot::tickScale() < c.best) return false;
        note(fmt::format("SOFT wall chunk {} tick {}: grouped or moving, walking up to look", chunks.size(), c.wall));
        c.soft = true;
        c.dec = c.sims = c.best = c.stale = c.jumps = c.dry = c.coarse = c.refinedAt = 0;
        c.replayOnly = c.rolled = false;
        c.bestFlips.clear();
        c.seen.clear();
        c.orbs.clear();
        c.orbSeen.clear();
        c.spams.clear();
        c.spamSeen.clear();
        c.late.clear();
        c.shelf.clear();
        c.todo = {Node{{}, 0, c.startHeld}};
        reachedAt = searchSec;
        return true;
    }

    // exact data of everything that can collide around a dead end: the map is too
    // coarse to tell which side of a slope is solid, and it leaves out portals
    void dumpObjects(PlayLayer* pl, float cx, float cy) {
        if (!logging() || !pl->m_objects) return;
        CCRect const area(cx - 90.f, cy - 70.f, 120.f, 120.f);
        note(fmt::format("OBJECTS around x {:.5f} y {:.5f}", cx, cy));
        int shown = 0;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (o->m_objectType == GameObjectType::Decoration) continue;
            if (std::abs(o->getPositionX() - cx) > 300.f) continue;
            auto const r = o->getObjectRect();
            if (!r.intersectsRect(area)) continue;
            note(fmt::format("  id {} type {} pos {:.5f} {:.5f} box {:.5f} {:.5f} {:.5f} {:.5f} rot {:.5f} scale {:.5f} {:.5f} flip {} {} groups {} notouch {} off {}",
                o->m_objectID, static_cast<int>(o->m_objectType), o->getPositionX(), o->getPositionY(),
                r.getMinX(), r.getMinY(), r.size.width, r.size.height, o->getRotation(),
                o->getScaleX(), o->getScaleY(), +o->m_isFlipX, +o->m_isFlipY,
                static_cast<int>(o->m_groupCount), +o->m_isNoTouch, +o->m_isGroupDisabled));
            // orbs: what the mod reads for multi-activate
            static std::set<int> const orbs = {36, 84, 141, 1022, 1330, 1333, 1594, 1704, 1751, 3004, 3027};
            if (orbs.count(o->m_objectID))
                note(fmt::format("    orb {} multi activate {}", o->m_objectID,
                    +static_cast<EffectGameObject*>(o)->m_isMultiActivate));
            if (++shown >= 80) break;
        }
    }

    // nothing left in this chunk
    void exhausted(PlayLayer* pl) {
        stage = "dead end handling";
        auto& c = chunks.back().lane[cur];
        int const k = bot::tickScale();
        if (farthest > 0) drawMap(PlayLayer::get(), farX, farY, farXs, farYs);
        note(fmt::format("DEAD END chunk {} step {} tries {} at {:.0f}/s | {}", chunks.size(), c.dec, c.sims, rate(), fateText()));
        note("ENTRIES" + predictEntries());
        // the kept branches ran out: now restart this chunk fully
        if (c.rolled) {
            // the restart drops the best route: play its start first
            if (playFarthest(pl, c, CHUNK / 2)) return;
            c.rolled = false;
            c.dec = c.sims = c.best = c.stale = c.jumps = c.dry = c.coarse = c.refinedAt = 0;
            c.replayOnly = false;
            c.bestFlips.clear();
            c.seen.clear();
            c.orbs.clear();
            c.orbSeen.clear();
            c.spams.clear();
            c.spamSeen.clear();
            c.late.clear();
            c.shelf.clear();
            c.todo = {root(c.startHeld)};
            return;
        }
        // dual saved states may drift and hide the only route: one exact pass
        if (pl->m_gameState.m_isDualMode && !bot::split(pl) && !c.exactTried) {
            c.exactTried = c.replayOnly = true;
            c.sims = c.best = c.stale = c.jumps = c.dry = 0;
            c.seen.clear();
            c.orbs.clear();
            c.orbSeen.clear();
            c.spams.clear();
            c.spamSeen.clear();
            c.late.clear();
            c.shelf.clear();
            c.todo = {root(c.startHeld)};
            return;
        }
        if (goSoft(c)) return;
        // the walk up got far but less than half a chunk: still walk it, or a
        // finer pass forgets it and dies early again
        if (c.soft && playFarthest(pl, c, 108)) return;
        // about to throw this search away: play the start of a long route first
        // robot: not before the finer passes, or timings are never tried
        bool const robotCoarse = (cur ? pl->m_player2 : pl->m_player1)->m_isRobot && c.dec > 1;
        if (!robotCoarse && playFarthest(pl, c, precise() ? CHUNK / 4 : CHUNK / 2)) return;
        // nothing lasts even 0.2 s from here: the mistake is earlier, so skip the
        // finest pass. Not for wave, where single ticks do matter
        auto game = PlayLayer::get();
        auto lead = cur ? game->m_player2 : game->m_player1;
        bool const wave = lead->m_isDart || (game->m_gameState.m_isDualMode && !chunks.back().split
            && game->m_player2->m_isDart);
        bool const doomed = chunks.size() > 1 && !wave && !lead->m_isSpider
            && ((c.dec <= k && c.best < 48 * k) || (c.dec <= 4 * k && c.best < 24 * k));
        // above 960 TPS single ticks are far finer than any input needs, and a
        // pass at that step took most of the search time
        // a tight wave can need single ticks even at a high TPS
        int const finest = wave || lead->m_isRobot || game->m_gameState.m_isDualMode ? 1 : std::max(1, k / 4);
        if (c.dec > finest && !doomed) { // try again with finer timing
            c.dec = c.dec > 4 * k ? 4 * k : c.dec > k ? k : finest;
            c.sims = 0;
            c.best = c.stale = c.jumps = c.dry = 0;
            c.seen.clear();
            c.orbs.clear();
            c.orbSeen.clear();
            c.spams.clear();
            c.spamSeen.clear();
            c.late.clear();
            c.shelf.clear();
            c.todo = {root(c.startHeld)};
            if (extensions < 3) { extensions++; reachedAt = searchSec; } // time for finer steps, but not forever
            return;
        }
        // the real game played these clicks before, so they are the best guess
        if (!chunks.back().split && c.knownLen > 0) {
            int const len = c.knownLen;
            c.knownLen = 0;
            // ask the sim again (it may have learned something since). Playing a
            // route it still says dies has only ever produced that same death
            bool stopped = false;
            points.clear();
            simulating = true;
            int const got = predictPlan(pl, len + 1, c.known, nullptr, nullptr, nullptr, &stopped);
            simulating = false;
            // don't play it if the sim says it dies: it dies the same way for real
            if (got < len && !stopped)
                note(fmt::format("SIM says the remembered route dies at {} of {} ticks", got, len));
            if ((got >= len || stopped) && repeats(c.fails, c.known, len) < 0) {
                note(fmt::format("REMEMBERED chunk {} playing {} ticks without the sim", chunks.size(), len));
                // stop 0.2 s early: its last ticks can already be a lost position
                playReal(pl, c, c.known, std::min(len, std::max(24 * k, len - 48 * k)), 0);
                return;
            }
        }
        // The sim says nothing survives, but it can be wrong (it has rejected
        // stretches the real player then walked through). Before going back, let
        // the real game try the last search's route. Other guesses always died
        // exactly where the sim said, so they are no longer played
        if (!chunks.back().split && c.probes < 1 && (wave || c.best >= 24 * k)) {
            c.probes++;
            int const len = c.trustLen;
            // a guess that stops before the predicted death proves nothing, and
            // these clicks may already have killed the real player
            if (len > 0 && len > c.best + 12 * k && repeats(c.fails, c.trust, len + 4 * k) < 0) {
                note(fmt::format("PROBE chunk {} playing {} ticks", chunks.size(), len));
                playReal(pl, c, c.trust, len, len);
                return;
            }
        }
        if (chunks.size() == 1) {
            if (!helping && c.best > 0) {
                bool stopped = false;
                points.clear();
                simulating = true;
                int const lived = predictPlan(pl, c.best + 24 * k, c.bestFlips, nullptr, nullptr, nullptr, &stopped);
                simulating = false;
                auto const& xs = predictXs();
                auto const& ys = predictYs();
                auto const& vys = predictVys();
                auto const& st = predictStates();
                std::string const clicks = clickText(c.bestFlips, c.startHeld, INT_MAX);
                note(fmt::format("BEST player {} held {} lived {} limits {:.5f} to {:.5f} clicks{}", cur + 1,
                    +c.startHeld, lived, pl->getMinPortalY(), pl->getMaxPortalY(), clicks));
                for (size_t i = 0; i < xs.size() && i < ys.size() && i < vys.size() && i < st.size(); i += std::max<size_t>(1, ys.size() / 40))
                    note(fmt::format("  t {} x {:.5f} y {:.5f} vy {:.5f} st {}", i, xs[i], ys[i], vys[i], st[i]));
                dumpObjects(pl, farX, farY);
            }
            if (!helping) return stop(pl, "Tree: no route found. Try starting a bit earlier");
            stop(pl, nullptr);
            return bot::resume(pl);
        }
        // the mistake is earlier: drop this checkpoint and keep searching the last chunk
        int const stuck = cur;
        bool const twoP = chunks.back().split;
        trim(pl);
        auto list = pl->m_checkpointArray;
        if (list && list->count() > 0) pl->removeCheckpoint(false);
        Spot const failed = chunks.back().start;
        chunks.pop_back();
        chunks.back().dead.push_back(failed);
        locked.erase(lockKey(chunks.back()));
        variety++;
        // Flying: a bad alignment is set long before the gap that shows it. Each
        // dead end at the same wall goes back one more chunk (up to 3 extra)
        static float wallX = 0.f;
        static int wallHits = 0;
        if (failed.x > wallX + 200.f || failed.x < wallX - 1200.f) { wallX = failed.x; wallHits = 0; }
        else wallHits++;
        // falling away at full speed is also set up long before it shows
        bool const flung = std::abs(failed.vy) >= 14.f;
        (void)flung;
        int extra = 0; // one checkpoint at a time: jumping further threw away good precise inputs
        // a chunk that only moved a few ticks holds no real choice: go back past it
        // chunks from before the 2-player part only ever fill lane 0: their lane 1
        // is always empty and would drop every one of them, back to the start
        while (chunks.size() > 1 && (chunks.back().lane[chunks.back().split ? stuck : 0].commit < 48 * k || extra-- > 0)) {
            trim(pl);
            if (list && list->count() > 0) pl->removeCheckpoint(false);
            Spot const spot = chunks.back().start;
            chunks.pop_back();
            chunks.back().dead.push_back(spot);
            locked.erase(lockKey(chunks.back()));
        }
        // another route that ends almost the same way hits the same dead end:
        // drop the last second of this chunk's choices too (more each time)
        auto& prev = chunks.back();
        // 2P: the other player's route was fine, keep it and search only this one
        cur = twoP && prev.split ? stuck : 0;
        if (twoP && prev.split) {
            // what the sim expected for the kept player belongs to a later chunk
            if (stuck) { simX.clear(); simY.clear(); simVy.clear(); simState.clear(); simMini.clear(); }
            else simY2.clear();
        }
        for (auto& l : prev.lane) {
            if (twoP && prev.split && &l != &prev.lane[stuck]) continue;
            int const played = l.commit;
            l.commit = 0;
            // playing these clicks led into the dead end: never commit them again
            if (played > 0) {
                Fail trap{{}, played + margin()};
                for (int f : l.plan)
                    if (f < played) trap.flips.push_back(f);
                l.fails.push_back(std::move(trap));
            }
            l.orbs.clear();
            l.late.clear();
            l.beam.clear(); // sweep again: the trapped route is now in fails
            l.beamOff = l.fine = false;
            if (l.todo.empty()) continue;
            // changes after the played part would lead to this same dead end
            int const target = std::min(l.todo.back().tick, played) - 90 * k * ++l.jumps;
            while (l.todo.size() > 1 && l.todo.back().tick > target) shelve(l);
            l.stale = l.dry = 0;
            // tries spent finding the trapped route don't count against the next one,
            // or the chunk runs out almost at once and gives up
            l.sims = 0;
            l.best = l.todo.back().tick;
        }
        forget(prev);
        phase = DEAD;
        pl->resetLevel();
    }

    void handBack(PlayLayer* pl) {
        stop(pl, nullptr);
        bot::resume(pl);
    }

    void makeDrawing(PlayLayer* pl) {
        if (treeDraw) treeDraw->removeFromParent();
        treeDraw = CCDrawNode::create();
        pl->m_objectLayer->addChild(treeDraw, 999);
        lines = total = 0;
        searchSec = 0.0;
        reached = reachedAt = 0.0;
        rescues = 0;
        simTicks = 0;
        orbTries = 0;
        variety = 0;
        // quitting a level mid-search leaves these behind: don't report them here
        fates.clear();
        farthest = 0;
        farKill.clear();
        relearn = false;
        relearnX = -1e9f;
        relearnCount = 0;
        bad.clear();
        proven.clear();
        blind = false;
        if (treeLabel) treeLabel->removeFromParent();
        treeLabel = CCLabelBMFont::create("", "chatFont.fnt");
        treeLabel->setScale(0.6f);
        auto const win = CCDirector::get()->getWinSize();
        treeLabel->setPosition({win.width / 2, win.height - 60.f});
        pl->addChild(treeLabel, 1000);
    }

    bool flyMode(int mode) { return mode == 1 || mode == 2 || mode == 4 || mode == 7; }
    // shared dual: player 2's mode in the last prediction, or in a stored key
    int mode2() { return (predictClick() >> 10) & 7; }
    int mode2(Key const& key) { return (std::get<5>(key) >> 18) & 7; }

    Key makeKey(int end, float y, float vy, float cell, int flags, bool down) {
        // finest pass near orbs: an alignment can hang on hundredths of a unit
        if (cell < 0.6f && !flyMode(flags >> 2) && !predictRings().empty()) cell = std::min(cell, 0.01f);
        if (precise()) cell = std::min(cell, cell < 0.1f ? 0.002f : 0.01f);
        // a fresh press and a used up one look alike until the next orb: keep both
        flags |= predictClick() << 8;
        // player 2 gets as fine as player 1 on finer passes, or its tight alignments merge
        float const fine2 = std::max(flyMode(mode2()) ? 8.f : 2.f, 1.f / cell);
        return Key{end, std::lround(y / cell), std::lround(vy * (cell > 1.f ? 1.f : cell < 0.005f ? 256.f : cell < 0.1f ? 64.f : cell < 0.5f ? 8.f : 2.f)),
            std::lround(predictOther().x * fine2), std::lround(predictOther().y * fine2), flags, down,
            // same tick and height but a different x is a different speed alignment
            predictXs().empty() ? 0L : std::lround(predictXs().back() * (cell < 0.1f ? 32.f : 4.f))};
    }

    // for each orb the last simulation touched, queue a press at every tick across it
    void queueOrbs(Lane& l, std::vector<int> const& flips, int reach) {
        int const k = bot::tickScale();
        int const first = whole ? reach - CHUNK * k : 0; // older spots were already tried
        int const stride = std::clamp(l.dec, 1, k); // every tick on the finest pass
        size_t const most = (whole ? MAX_ORB_PLANS * 25 : MAX_ORB_PLANS) * (k / stride);
        if (l.orbSeen.empty()) l.orbCount.clear(); // a new pass starts over
        // flying modes: how long it stays held after the orb changes where you go,
        // so a short tap alone misses most lines
        bool flies = false, wave = false, robot = false;
        if (auto const pl = PlayLayer::get()) {
            auto const p = cur ? pl->m_player2 : pl->m_player1;
            flies = p && (p->m_isDart || p->m_isShip || p->m_isBird || p->m_isSwing);
            wave = p && p->m_isDart;
            robot = p && p->m_isRobot; // jump height follows how long it is held
        }
        // dual: both players' orbs share the same room, so give them twice as much
        auto const layer = PlayLayer::get();
        bool const pair = layer && layer->m_gameState.m_isDualMode && !bot::split(layer);
        size_t const cap = pair ? most : most / 2;
        auto press = [&](int t, bool dash = false, bool isLate = false, bool multi = false, bool edge = false) {
            // late presses have their own room, so they never push out normal ones
            if (t < 0 || t < first) return;
            // one pot for the whole chunk ran out on the first orbs, and the ones
            // further on never got a timed press
            // edge presses have their own room too, so orbs never push them out
            size_t& used = l.orbCount[edge ? -1000000 - t / (120 * k) : isLate ? -1 - t / (120 * k) : t / (120 * k)];
            if (used >= cap) return;
            auto& q = isLate ? l.late : l.orbs;
            std::vector<int> f;
            for (int x : flips) if (x < t - k) f.push_back(x);
            if (l.startHeld != (f.size() % 2 == 1)) { // holding: let go first
                if (t < k) return;
                f.push_back(t - k);
            }
            f.push_back(t);
            // edges go to the front of the queue (whole level pops from the back)
            auto add = [&](std::vector<int> g) {
                if (!l.orbSeen.insert(g).second) return false;
                if (edge && !whole) q.push_front(std::move(g));
                else q.push_back(std::move(g));
                return true;
            };
            // swift: press and let go on the same tick. On orbs (dash, toggle, black)
            // it matters in every mode; landings and edges only on foot
            if (!flies || !edge) {
                auto g = f;
                g.push_back(t);
                add(std::move(g));
            }
            // swift, then click again on the same tick, as often as the orbs
            // need. Each count is simulated, only a surviving plan gets played
            // only inside orbs: anywhere else one click already jumps
            if (int const orbs = robot || predictMultiAt(t) ? predictOrbsAt(t) : 0; orbs > 0) {
                auto many = f; // ends with the first click at t
                // one click per orb here, then one more to jump
                int const need = orbs + 1;
                for (int clicks = 2; clicks <= need; clicks++) {
                    many.push_back(t); // release
                    many.push_back(t); // click
                }
                add(many); // keep holding
                for (int len : {1, 8, 24, 48, 96}) {
                    auto g = many;
                    g.push_back(t + len * k);
                    add(std::move(g));
                }
            }
            if (robot && edge) {
                for (int len : {1, 2, 3, 4, 6, 8, 12, 16, 20, 24, 32, 40, 48, 56, 64, 96}) {
                    auto g = f;
                    g.push_back(t + len * k);
                    add(std::move(g));
                }
                add(f); // keep holding
            }
            // a dash lasts only while held: keep holding first, then let go
            // after different lengths
            if (dash) {
                add(f);
                for (int len : {1, 2, 6, 8, 12, 16, 20, 24, 32, 40, 48, 64, 80, 96, 128, 160, 192, 288}) {
                    auto g = f;
                    g.push_back(t + len * k);
                    add(std::move(g));
                }
            }
            // multi-activate orbs take a new click each time: try 2 and 3 clicks
            if (multi) {
                for (int gap : {1, 2, 4, 8, 12, 24}) {
                    auto g = f; // ends with the first press
                    for (int c = 1; c < 3; c++) {
                        g.push_back(t + ((c - 1) * gap + 1) * k); // release
                        g.push_back(t + c * gap * k);             // press again
                        auto plan = g;
                        plan.push_back(t + (c * gap + 1) * k);
                        if (l.orbSeen.insert(plan).second) q.push_back(std::move(plan));
                        // robot: jump height follows how long the last press is held
                        if (robot)
                            for (int len : {8, 16, 24, 48}) {
                                auto held = g;
                                held.push_back(t + (c * gap + len) * k);
                                if (l.orbSeen.insert(held).second) q.push_back(std::move(held));
                            }
                    }
                }
            }
            if (flies && !dash) {
                add(f); // keep holding
                for (int len : {12, 32, 64}) {
                    auto g = f;
                    g.push_back(t + len * k);
                    add(std::move(g));
                }
                // a blue or green orb turns a wave at once, and the exit
                // often needs a much shorter tap
                if (wave) for (int len : {1, 2, 6, 8, 16, 20, 24, 48}) {
                    auto g = f;
                    g.push_back(t + len * k);
                    add(std::move(g));
                }
            }
            // micro clicks and releases: the other timings here are whole 240 TPS
            // ticks, so also try holds and gaps of 1 or 2 real ticks
            if (k > 1 && isLate) { // only once stuck: these used up the try budget
                bool const releases = f.size() >= 2 && f[f.size() - 2] == t - k;
                for (int gap : {0, 1, 2}) {
                    if (gap && !releases) break;
                    auto base = f;
                    if (gap) base[base.size() - 2] = t - gap; // let go just before
                    for (int len : {1, 2}) {
                        auto g = base;
                        g.push_back(t + len);
                        add(std::move(g));
                    }
                    if (gap) { add(base); base.push_back(t + 4 * k); add(std::move(base)); }
                }
            }
            f.push_back(t + 4 * k);
            if (add(std::move(f))) used++;
        };
        // flying: an orb fires on contact if the button is held with an unused click,
        // so some lines must stay released through the orb and press after it
        auto skip = [&](int ring) {
            for (int lead : {1, 4, 12}) {
                int const off = ring - lead * k;
                if (off < 0 || off < first) continue;
                std::vector<int> f;
                for (int x : flips) if (x < off) f.push_back(x);
                if (l.startHeld != (f.size() % 2 == 1)) f.push_back(off); // let go
                for (int len : {8, 16, 24, 32, 48, 64, 96}) {
                    size_t& used = l.orbCount[-2000000 - ring / (120 * k)];
                    if (used >= cap) return;
                    auto g = f;
                    g.push_back(ring + len * k); // press again past it
                    if (l.orbSeen.insert(g).second) { l.orbs.push_back(std::move(g)); used++; }
                }
            }
        };
        for (int ring : predictRings()) {
            if (flies && !predictDashAt(ring)) skip(ring);
            // every 4th press first, then the gaps: same presses, but a wide
            // window is found sooner. Whole level pops from the back, so reversed
            for (int pass = 0; pass < 2; pass++)
                // every step right around the orb (frame perfects), wider further out
                for (int t = ring - 3 * k; t <= ring + 24 * k; t += std::abs(t - ring) <= 3 * k ? 1 : stride) {
                    bool const coarse = (t - (ring - 3 * k)) % (4 * stride) == 0;
                    if (coarse == (pass == (whole ? 1 : 0))) press(t, predictDashAt(ring), false, predictMultiAt(ring));
                }
            // an orb can be touched for longer than 24 steps
            for (int t = ring + 24 * k + stride; t <= ring + 48 * k; t += stride)
                press(t, predictDashAt(ring), true, predictMultiAt(ring));
        }
        // frame perfects: press on the exact step of a landing or of leaving a block
        int const base = predictResumeTick();
        for (auto st : {&predictStates(), &predictStates2()}) {
            for (size_t i = 1; i < st->size(); i++) {
                bool const was = (*st)[i - 1] & 1, now = (*st)[i] & 1;
                if (was == now) continue;
                int const t = base + static_cast<int>(i);
                if (now) { // landed
                    for (int d : {0, 1, 2, std::max(1, k / 2), k, 2 * k})
                        press(t + d, false, false, false, true);
                } else { // edge jump: t is the first tick in the air
                    for (int d : {8 * k, 6 * k, 4 * k, 3 * k, 2 * k, k, std::max(1, k / 2),
                                  std::max(1, k / 4), 4, 3, 2, 1, 0})
                        press(t - d, false, false, false, true);
                }
            }
        }
        // robot: let go shortly before the death (spike above a jump)
        if (robot) {
            for (int d = 1; d <= 48 * k; d++) {
                int const t = reach - d;
                if (t < 0 || t < first) continue;
                std::vector<int> f;
                for (int x : flips) if (x < t) f.push_back(x);
                if (l.startHeld == (f.size() % 2 == 1)) continue; // not holding then
                size_t& used = l.orbCount[-3000000 - t / (120 * k)];
                if (used >= cap) break;
                f.push_back(t);
                if (l.orbSeen.insert(f).second) { l.orbs.push_back(std::move(f)); used++; }
            }
        }
    }

    // cut a branch that reaches a known trap. The finest pass ignores lessons,
    // so a wrong one can't block the only route
    void avoid(PlayLayer* pl, Lane const& l, int& got, bool& stopped) {
        if (l.dec <= bot::tickScale()) return;
        // wave dies on slopes: don't walk up to a moving one blind. The finest
        // pass still does, as the sim's slope box can be too big
        if (stopped && std::string(predictWhy()) == "moving slope") stopped = false;
        int const i = lessons::hit(pl);
        if (i >= 0 && predictResumeTick() + i < got) { got = predictResumeTick() + i; stopped = false; }
    }

    bool pastEnd(PlayLayer* pl) {
        return whole && !predictXs().empty() && predictXs().back() >= pl->m_levelLength;
    }

    // one queued orb press, simulated from the checkpoint
    void tryOrb(PlayLayer* pl, Lane& c) {
        int const k = bot::tickScale();
        int const chunk = horizon(), ahead = COMMIT * k;
        // whole level: newest first, those are at the frontier
        auto flips = std::move(whole ? c.orbs.back() : c.orbs.front());
        if (whole) c.orbs.pop_back();
        else c.orbs.pop_front();
        // a plan that ends holding has no release after its press
        bool const holds = c.startHeld != (flips.size() % 2 == 1);
        int const press = flips[flips.size() - (holds ? 1 : 2)];
        int const deepest = c.todo.empty() ? 0 : c.todo.back().tick;
        int const end = std::min(std::max(press + 48 * k, flips.back() + 24 * k), chunk);

        // don't replay the whole route for every orb press: start from the deepest
        // saved state on this branch that shares its clicks and comes before the press
        int from = -1;
        if (!c.replayOnly) {
            for (size_t d = c.todo.size(); d-- > 0;) {
                auto const& n = c.todo[d];
                if (n.tick > press - k || n.slot < 0 || slotStamp[n.slot] != n.stamp) continue;
                auto const cut = std::lower_bound(flips.begin(), flips.end(), n.tick);
                if (!std::equal(flips.begin(), cut, n.flips.begin(), n.flips.end())) continue;
                from = n.slot;
                break;
            }
        }

        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        points.clear();
        simulating = true;
        // keep the end state, so the branches after this orb don't replay it all
        int save = c.replayOnly ? -1 : static_cast<int>(c.todo.size()) % SLOTS;
        if (save == from) save = -1;
        int slot = -1;
        unsigned stamp = 0;
        auto keep = [&] {
            if (save >= 0 && predictSaved()) {
                slot = save;
                stamp = slotStamp[save] = ++stampNo;
            }
            else slot = -1, stamp = 0;
        };
        predictResume(from, save);
        int end2 = end;
        int got = predictPlan(pl, end2, flips, &y, &vy, &flags, &stopped);
        simulating = false;
        keep();
        soften(c, got, end2, stopped);
        c.sims++;
        c.stale++; // orb tries count towards a stall too
        total++;
        orbTries++;
        simTicks += std::max(0, got - predictResumeTick());
        int const miss = predictMissed();
        // flying past a portal isn't a death: the finest pass allows it, or a portal
        // on another path blocks the only route
        if (miss >= 0 && miss < got && c.dec > k) { got = miss; stopped = false; }
        // the game already proved these clicks die, whatever the sim says
        int const dies = repeats(c.fails, flips, got);
        if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }
        avoid(pl, c, got, stopped);

        // the orb worked but it died later: it only needs another input after
        // it. Cut the plan short of the death and let the tree carry on there
        bool salvaged = false;
        if (got < end && !stopped && got > press + 6 * k) {
            end2 = std::max(press + 2 * k, got - 8 * k);
            flips.erase(std::lower_bound(flips.begin(), flips.end(), end2), flips.end());
            points.clear();
            simulating = true;
            predictResume(from, save);
            got = predictPlan(pl, end2, flips, &y, &vy, &flags, &stopped);
            simulating = false;
            keep();
            total++;
            simTicks += std::max(0, got - predictResumeTick());
            if (got < end2 || stopped) return;
            if (repeats(c.fails, flips, got) >= 0) return; // the game says these die
            salvaged = true;
        }

        if (got < end2 && !stopped) return;
        // unknown ahead: stop short of it, so the next search has room to react
        if (stopped) return found(pl, flips, std::clamp(std::max(got - 120 * k, (flags >> 2) == 1 ? 0 : got / 3), 24 * k, ahead), got);
        if (!salvaged && (end2 >= chunk || pastEnd(pl))) return found(pl, flips, ahead, end2);
        // nothing new reached. On the finest pass keep it anyway: another timing
        // here can be the alignment a later orb needs
        if (end2 <= deepest - (salvaged ? 24 * k : 0) && c.dec > k) return;
        bool const down = c.startHeld != (flips.size() % 2 == 1);
        Key const key = makeKey(end2, y, vy, c.dec < bot::tickScale() ? 0.05f : 0.5f, flags, down);
        if (!c.seen.insert(key).second) return;
        if (end2 > c.best) {
            c.best = end2;
            c.bestFlips = flips;
            c.stale = c.jumps = c.dry = 0;
            progress(chunks.back().time + end2 * bot::stepSeconds());
        }
        c.todo.push_back(Node{std::move(flips), end2, down, 0, slot, key, stamp});
    }

    // wave: regular spam as one move, at several rates, including uneven ones
    void queueSpam(Lane& c, Node const& n) {
        int const k = bot::tickScale();
        if (!c.spamSeen.insert(n.tick / (24 * k)).second) return;
        int const end = std::min(n.tick + 48 * k, horizon());
        std::pair<int, int> const rates[] = {{1,1},{2,2},{3,3},{4,4},{6,6},{8,8},{12,12},{16,16},
            {2,1},{1,2},{3,2},{2,3},{4,3},{3,4}};
        for (auto [a, b] : rates)
            for (int first = 0; first < 2; first++) {
                auto f = n.flips;
                bool down = n.held;
                if (down != (first == 0)) { f.push_back(n.tick); down = !down; }
                for (int t = n.tick + (down ? a : b); t < end; t += down ? a : b) {
                    f.push_back(t);
                    down = !down;
                }
                c.spams.push_back({end, std::move(f)});
            }
    }

    // UFO corridors: splitting one tap at a time rarely lands on a steady rhythm.
    // Try every even tap spacing from the chunk start before anything else
    void queueHover(Lane& c) {
        int const k = bot::tickScale();
        int const end = std::min(CHUNK * k, horizon());
        int const release = 4 * k; // letting go does nothing to a UFO
        // usual hover spacing first (24 ticks), then outwards: 12 to 44
        for (int off = 0; off <= 20; off++)
            for (int sign : {-1, 1}) {
                int const gap = 24 + sign * off;
                if ((!off && sign > 0) || gap < 12) continue;
                for (int phase = 0; phase < gap; phase += 2) {
                    std::vector<int> f;
                    if (c.startHeld) f.push_back(0);
                    for (int t = (phase + (c.startHeld ? 2 : 0)) * k; t < end; t += gap * k) {
                        f.push_back(t);
                        if (t + release < end) f.push_back(t + release);
                    }
                    c.spams.push_back({end, std::move(f)});
                }
            }
        c.hovering = static_cast<int>(c.spams.size());
    }

    // deepest saved state on this branch that shares these clicks and is before "before"
    int savedBefore(Lane const& c, std::vector<int> const& flips, int before) {
        if (c.replayOnly) return -1;
        for (size_t d = c.todo.size(); d-- > 0;) {
            auto const& n = c.todo[d];
            if (n.tick > before || n.slot < 0 || slotStamp[n.slot] != n.stamp) continue;
            auto const cut = std::lower_bound(flips.begin(), flips.end(), n.tick);
            if (std::equal(flips.begin(), cut, n.flips.begin(), n.flips.end())) return n.slot;
        }
        return -1;
    }

    void trySpam(PlayLayer* pl, Lane& c) {
        int const end = c.spams.front().first;
        auto flips = std::move(c.spams.front().second);
        c.spams.pop_front();
        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        points.clear();
        simulating = true;
        // every pattern starts 48 steps before its end: resume from before that
        predictResume(savedBefore(c, flips, end - 48 * bot::tickScale()), -1);
        int got = predictPlan(pl, end, flips, &y, &vy, &flags, &stopped);
        simulating = false;
        c.sims++;
        c.stale++;
        total++;
        simTicks += std::max(0, got - predictResumeTick());
        int const miss = predictMissed();
        if (miss >= 0 && miss < got && c.dec > bot::tickScale()) { got = miss; stopped = false; }
        int const dies = repeats(c.fails, flips, got);
        if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }
        avoid(pl, c, got, stopped);
        bool const hover = c.hovering > 0;
        if (hover) c.hovering--;
        if (got < end || stopped) {
            // a rhythm that got farthest: split on from 0.2 s before it failed
            int const cut = got - 48 * bot::tickScale();
            if (hover && !stopped && cut > 0 && got > c.best) {
                flips.erase(std::lower_bound(flips.begin(), flips.end(), cut), flips.end());
                c.best = got;
                c.bestFlips = flips;
                c.stale = c.jumps = c.dry = 0;
                bool const held = c.startHeld != (flips.size() % 2 == 1);
                c.todo.push_back(Node{std::move(flips), cut, held});
            }
            return;
        }
        // lasted the whole chunk: play it
        if (end >= horizon()) return found(pl, std::move(flips), COMMIT * bot::tickScale(), end);
        bool const down = c.startHeld != (flips.size() % 2 == 1);
        Key const key = makeKey(end, y, vy, 0.05f, flags, down);
        if (!c.seen.insert(key).second) return;
        if (end > c.best) {
            c.best = end;
            c.bestFlips = flips;
            c.stale = c.jumps = c.dry = 0;
            progress(chunks.back().time + end * bot::stepSeconds());
        }
        c.todo.push_back(Node{std::move(flips), end, down, 0, -1, key});
    }

    // 2-player wave, each player on its own: move every live state forward
    // together, one short step at a time, instead of going down one branch.
    // A dead-end pocket just dies out while the other states carry on
    void sweep(PlayLayer* pl, Lane& c) {
        constexpr int WIDTH = 32; // parents + both children fit in the saved states
        stage = "wave sweep";
        int const k = bot::tickScale();
        // the second pass clicks twice as finely: less room needed in a tight gap
        int const step = std::max(1, c.fine ? k / 4 : k / 2);
        if (c.beam.empty()) {
            c.beam.push_back({{}, c.startHeld});
            c.beamTick = 0;
        }
        int const from = c.beamTick, end = from + step;

        bool used[SLOTS] = {};
        for (auto const& r : c.beam)
            if (r.slot >= 0 && slotStamp[r.slot] == r.stamp) used[r.slot] = true;
        int spare = 0;
        std::vector<Ray> born;
        std::map<std::tuple<long, bool, int>, size_t> here; // state -> place in born
        std::vector<int> unknown; // a route that reached something the sim can't see
        int unknownAt = 0;
        bool done = false;
        std::vector<int> whole_;
        float wholeOff = 0.f; // how far that one ends from the middle
        float const mid = (pl->getMinPortalY() + pl->getMaxPortalY()) / 2.f;

        int dead = 0, same = 0; // why branches were dropped, for the log
        for (auto const& r : c.beam) {
            for (int press = 0; press < 2; press++) {
                auto flips = r.flips;
                if (press) flips.push_back(from);
                bool const held = r.held != static_cast<bool>(press);
                while (spare < SLOTS && used[spare]) spare++;
                int const save = spare < SLOTS ? spare : -1;
                int const resume = r.slot >= 0 && slotStamp[r.slot] == r.stamp ? r.slot : -1;
                float y = 0.f, vy = 0.f;
                int flags = 0;
                bool stopped = false;
                points.clear();
                simulating = true;
                predictResume(resume, save);
                int got = predictPlan(pl, end, flips, &y, &vy, &flags, &stopped);
                simulating = false;
                unsigned stamp = 0;
                if (predictSaved() && save >= 0) {
                    stamp = slotStamp[save] = ++stampNo;
                }
                total++;
                simTicks += std::max(0, got - predictResumeTick());
                // flying past a portal isn't a death for a wave: don't cut those
                int const dies = repeats(c.fails, flips, got);
                if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }
                if (stopped) {
                    if (got > unknownAt) { unknownAt = got; unknown = std::move(flips); }
                    continue;
                }
                if (got < end) { dead++; continue; }
                // several may finish: take the one ending nearest the middle, or
                // holding into the ceiling wins for having no clicks
                if (end >= horizon() || pastEnd(pl)) {
                    float const off = std::abs(y - mid);
                    if (!done || off < wholeOff - 3.f || (off < wholeOff + 3.f && flips.size() < whole_.size())) {
                        whole_ = std::move(flips);
                        wholeOff = off;
                    }
                    done = true;
                    continue;
                }
                // a fresh click and a used one differ at the next orb: keep both
                auto const [it, added] = here.try_emplace(
                    std::make_tuple(std::lround(y * (c.fine ? 8.f : 2.f)), held, flags | (predictClick() << 8)), born.size());
                if (!added) {
                    same++;
                    // same state by two ways: keep the one that clicked less, or
                    // the route fills up with clicks that change nothing
                    auto& other = born[it->second];
                    if (flips.size() >= other.flips.size()) continue;
                    if (other.slot >= 0) {
                        used[other.slot] = false;
                        spare = std::min(spare, other.slot);
                    }
                }
                if (stamp) used[save] = true;
                Ray ray{std::move(flips), held, y, stamp ? save : -1, stamp};
                if (added) born.push_back(std::move(ray));
                else born[it->second] = std::move(ray);
            }
        }
        progress(chunks.back().time + from * bot::stepSeconds());

        // every 5th step, and the step where all die: how many states are left
        // and at what heights (h = held)
        if (logging() && !done && ((from / step) % (c.fine ? 10 : 5) == 0 || born.empty())) {
            std::vector<std::pair<float, bool>> at;
            if (born.empty()) for (auto const& r : c.beam) at.push_back({r.y, r.held});
            else for (auto const& r : born) at.push_back({r.y, r.held});
            std::sort(at.begin(), at.end());
            std::string ys;
            for (auto const& [h, held] : at) ys += fmt::format(" {:.5f}{}", h, held ? "h" : "");
            note(fmt::format("BEAM p{} {} tick {} alive {} died {} merged {} |{}{}", cur + 1,
                c.fine ? "fine" : "coarse", born.empty() ? from : end, born.size(), dead, same,
                born.empty() ? " last alive:" : "", ys));
        }

        auto take = [&](std::vector<int> flips, int upTo, int len, char const* what) {
            int const side = cur;
            note(fmt::format("SWEEP player {} {} at tick {}", side + 1, what, len));
            c.beamOff = true; // if the replay refuses it, the tree takes over
            c.beam.clear();
            found(pl, std::move(flips), upTo, len);
        };
        if (done) return take(std::move(whole_), 120 * k, end, "got through");
        if (born.empty()) {
            if (unknownAt >= 24 * k)
                return take(std::move(unknown), std::max(24 * k, unknownAt - 120 * k), unknownAt, "reached the unknown");
            auto const& r = c.beam[c.beam.size() / 2];
            note(fmt::format("SWEEP player {} ran out at tick {} y {:.5f}", cur + 1, from, r.y));
            // the finer pass goes first, however far this one got: committing a
            // dead end's start can put the right gap out of reach
            if (!c.fine) {
                c.fine = true;
                c.beam.clear();
                return;
            }
            if (from >= 168 * k) return take(r.flips, 120 * k, from, "all end");
            c.beamOff = true;
            c.beam.clear();
            return;
        }
        // too many: thin out the crowded heights only. Picking every n-th state
        // dropped the few inside a narrow gap, and on the fine pass even the
        // highest released one
        if (born.size() > WIDTH) {
            std::sort(born.begin(), born.end(), [](Ray const& a, Ray const& b) { return a.y < b.y; });
            // held and released are kept apart: find the smallest spacing that fits
            std::vector<size_t> pick;
            for (float gap = 0.25f; ; gap *= 1.25f) {
                pick.clear();
                int last[2] = {-1, -1}; // place in pick
                size_t top[2] = {born.size(), born.size()};
                for (size_t i = 0; i < born.size(); i++) {
                    int const h = born[i].held;
                    top[h] = i;
                    if (last[h] >= 0 && born[i].y - born[pick[last[h]]].y < gap) continue;
                    last[h] = static_cast<int>(pick.size());
                    pick.push_back(i);
                }
                // the highest of each always stays (the lowest is picked first)
                for (int h = 0; h < 2; h++)
                    if (last[h] >= 0) pick[last[h]] = top[h];
                if (pick.size() <= WIDTH) break;
            }
            std::vector<Ray> kept;
            for (size_t i : pick) kept.push_back(std::move(born[i]));
            born = std::move(kept);
        }
        c.beam = std::move(born);
        c.beamTick = end;
    }

    // grow one branch
    void advance(PlayLayer* pl) {
        auto& c = chunks.back().lane[cur];
        int const k = bot::tickScale();
        int const chunk = horizon(), ahead = COMMIT * k;
        stage = "search step";
        atChunk = static_cast<int>(chunks.size());
        atTries = total;
        atStep = c.dec;
        predictLenient(c.dec && c.dec <= k);
        if (!c.dec) {
            // wave and ship need finer timing from the start (this also keeps
            // the wave pass shallow enough to use saved states)
            auto p = cur ? pl->m_player2 : pl->m_player1;
            auto need = [](PlayerObject* q) {
                return q->m_isDart ? (q->m_vehicleSize < 1.f ? 2 : 4) : q->m_isBall ? 4 : q->m_isShip || q->m_isBird || q->m_isSwing || q->m_isSpider ? 8 : 12;
            };
            int base = need(p);
            if (pl->m_gameState.m_isDualMode && !bot::split(pl) && pl->m_player2) {
                base = std::min({base, need(pl->m_player2), 4});
                note(fmt::format("DUAL p2 {}", where(pl, pl->m_player2)));
            }
            c.dec = base * k;
            // id 458 kills the sim near the start: where is it, and is it live?
            for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
                if (o->m_objectID != 458 || o->getPositionX() > 200.f) continue;
                auto const r = o->getObjectRect();
                note(fmt::format("OBJ458 pos {:.5f} {:.5f} box {:.5f} {:.5f} {:.5f} {:.5f} disabled {} notouch {} groups {}",
                    o->getPositionX(), o->getPositionY(), r.origin.x, r.origin.y, r.size.width, r.size.height,
                    +o->m_isGroupDisabled, +o->m_isNoTouch, static_cast<int>(o->m_groupCount)));
            }
            // which kind of dual the bot thinks it is in, and where player 2 is
            note(fmt::format("STATE dual {} split {} stopped '{}'", +pl->m_gameState.m_isDualMode,
                +bot::split(pl), predictWhy()));
            if (pl->m_gameState.m_isDualMode && bot::split(pl) && pl->m_player2)
                note(fmt::format("SPLIT p2 {}", where(pl, pl->m_player2)));
            note(fmt::format("SEARCH chunk {} player {} tps {:.0f} p1 {}", chunks.size(), cur + 1, 1.0 / bot::stepSeconds(), where(pl)));
            {
                // the plain run with the button up: where does it end, and why?
                bool stop = false;
                bool const down = jumpinput::holding(pl->m_player1);
                int const len = 360 * k;
                int const got = predictPlan(pl, len, down ? std::vector<int>{0} : std::vector<int>{},
                    nullptr, nullptr, nullptr, &stop);
                note(fmt::format("NOCLICK {}/{} ticks stopped {} '{}' killer {} last x {:.5f} y {:.5f}", got, len,
                    +stop, predictWhy(), predictKiller(), predictXs().empty() ? 0.f : predictXs().back(),
                    predictYs().empty() ? 0.f : predictYs().back()));
            }
            c.hovering = 0;
            if (p && p->m_isBird) queueHover(c);
        }
        // Start from what the last search already checked, but don't play it yet:
        // search on from shortly before its end, so there is room to steer
        if (c.carryLen >= 120 * k) {
            int const from = c.carryLen - 60 * k;
            c.carryLen = 0;
            std::vector<int> flips;
            for (int f : c.carry)
                if (f < from) flips.push_back(f);
            bool const down = c.startHeld != (flips.size() % 2 == 1);
            c.todo.push_back(Node{std::move(flips), from, down});
        }
        if (!c.tried) { // the remembered route first
            c.tried = true;
            if (!chunks.back().split && !helping) {
                if (auto it = locked.find(lockKey(chunks.back())); it != locked.end()) {
                    auto [clicks, len] = std::move(it->second);
                    locked.erase(it); // stored again only if it gets through again
                    note(fmt::format("LOCKED chunk {} replaying {} ticks", chunks.size(), len));
                    playReal(pl, c, std::move(clicks), len, 0);
                    return;
                }
            }
            std::vector<int> known;
            bool const h = c.startHeld; // the game can drop a held button on respawn
            if (learned::flips(pl, cur, h, pl->m_gameState.m_levelTime, bot::stepSeconds(), CHUNK * k, known)) {
                // inputs you played: run them for real with the sim beside, so
                // it learns where it's wrong, whether or not it agrees with them
                double const seen = learned::watched(pl, pl->m_gameState.m_levelTime);
                // stop 0.5 s short of the last click: that run may have died right after
                // it, and a checkpoint saved there would already be doomed
                int const len = std::min(CHUNK * k, static_cast<int>(seen / bot::stepSeconds()) - 120 * k);
                if (!chunks.back().split && len >= 24 * k) {
                    note(fmt::format("STUDY chunk {} playing {} watched ticks", chunks.size(), len));
                    playReal(pl, c, known, len, 0);
                    return;
                }
                note(fmt::format("REMEMBERED chunk {} checking an old route", chunks.size()));
                // check a full chunk, play only half: never commit up to the edge of what was checked
                found(pl, known, ahead, CHUNK * k);
                // a stale remembered route failing says nothing about saved states
                if (phase == SEARCH) c.replayOnly = false;
                // the sim refused it: search first, and keep it for if that fails
                if (phase == SEARCH && !chunks.back().split && !known.empty()) {
                    int const len = std::min(ahead, known.back() + 1);
                    if (len >= 48 * k) {
                        c.known = std::move(known);
                        c.knownLen = len;
                    }
                }
                return;
            }
        }
        if (chunks.back().split && !c.beamOff && (cur ? pl->m_player2 : pl->m_player1)->m_isDart)
            return sweep(pl, c);
        // everything newer is used up: go back to what a jump set aside
        if (c.todo.empty() && !c.shelf.empty()) {
            c.todo.push_back(std::move(c.shelf.back()));
            c.shelf.pop_back();
        }
        // whole level: a press that ends behind the deepest branch can't add anything,
        // but simulating it that far costs thousands of ticks. Drop it unsimulated
        // (and forget it, so it can be queued again after a jump back)
        if (whole && !c.todo.empty()) {
            int const deepest = c.todo.back().tick;
            while (!c.orbs.empty()) {
                auto const& f = c.orbs.back();
                int const press = f[f.size() - (c.startHeld != (f.size() % 2 == 1) ? 1 : 2)];
                if (std::max(press + 48 * k, f.back() + 24 * k) > deepest) break;
                c.orbSeen.erase(f);
                c.orbs.pop_back();
            }
        }
        // after a correction: the old clicks first. If they now die, branch
        // from shortly before that
        if (c.retryLen) {
            int const len = std::min(c.retryLen, horizon());
            c.retryLen = 0;
            auto old = std::move(c.retry);
            float y = 0.f, vy = 0.f;
            int flags = 0;
            bool stopped = false;
            points.clear();
            simulating = true;
            int got = predictPlan(pl, len, old, &y, &vy, &flags, &stopped);
            int const dies = repeats(c.fails, old, got);
            if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }
            if (got >= len && !stopped) {
                simulating = false;
                return found(pl, old, std::min(c.retryPlay, len), len);
            }
            int const t = std::min(got, len) - 60 * k;
            if (t > c.todo.back().tick) {
                std::vector<int> prefix;
                for (int x : old) if (x < t) prefix.push_back(x);
                stopped = false;
                got = predictPlan(pl, t, prefix, &y, &vy, &flags, &stopped);
                bool const down = c.startHeld != (prefix.size() % 2 == 1);
                if (got >= t && !stopped) {
                    Key const key = makeKey(t, y, vy, 0.05f, flags, down);
                    if (c.seen.insert(key).second) {
                        c.best = t;
                        c.bestFlips = prefix;
                        c.todo.push_back(Node{std::move(prefix), t, down, 0, -1, key});
                    }
                }
            }
            simulating = false;
            c.sims++;
            total++;
            return;
        }
        int const room = (cur ? pl->m_player2 : pl->m_player1)->m_isRobot ? 4 : 1;
        // stuck: now try the late orb presses too
        if (c.orbs.empty() && !c.late.empty() && (c.stale >= STALL || c.todo.empty())) c.orbs.swap(c.late);
        // take turns: orb presses must not starve the normal search
        if (!c.orbs.empty() && c.sims < MAX_SIMS * room * (precise() ? 4 : 1) && (c.sims % 2 == 0 || c.todo.empty())) return tryOrb(pl, c);
        // still stuck close to the start after many tries: this step is too coarse
        // here, so go finer now rather than using up the whole budget first
        // wave only: in other modes exhausted() would go back instead of going finer
        if ((cur ? pl->m_player2 : pl->m_player1)->m_isDart
            && c.dec > k && c.sims >= 1500 && c.best < 60 * k) c.sims = MAX_SIMS * (precise() ? 4 : 1);
        if (c.todo.empty() || c.sims >= MAX_SIMS * room * (precise() ? 4 : 1)) return exhausted(pl);
        // Depth first keeps changing only the latest decisions. If that gets no
        // farther, drop the last second (more each time) to change earlier ones
        if (c.stale >= STALL * room) {
            if (goSoft(c)) return;
            c.stale = 0;
            // flying: half a chunk is worth playing at the first stall. Waiting for
            // jumps back didn't work, as every small gain reset their count
            auto const lead = cur ? pl->m_player2 : pl->m_player1;
            bool const air = lead->m_isDart || lead->m_isShip || lead->m_isBird || lead->m_isSwing;
            if (playFarthest(pl, c, air || c.jumps >= 2 ? CHUNK / 2 : CHUNK * 3 / 4)) return;
            c.dry++;
            // a whole level tree never runs out, so the finer step in exhausted()
            // never comes: halve it here when stalls repeat (tight ship gaps)
            if (wholeNow() && c.dry >= 2 && c.dec > 1) {
                if (!c.coarse) c.coarse = c.dec;
                c.dec = std::max(1, c.dec / 2); // down to one physics tick
                c.refinedAt = c.best;
                c.dry = 0;
                c.seen.clear();
                if (extensions < 3) { extensions++; reachedAt = searchSec; } // time to use it
                note(fmt::format("FINER step {} at tick {}", c.dec, c.best));
            }
            // back at most halfway at first. Still stuck after two jumps: the wrong
            // turn is earlier (wrong side of a wall), so allow going back to the start
            c.jumps++;
            int const target = std::max(c.jumps > 2 ? 0 : c.best / 2, c.best - 90 * k * c.jumps);
            while (c.todo.size() > 1 && c.todo.back().tick > target) shelve(c);
        }
        // finest step and still no farther after many jumps: the mistake is earlier
        if (c.dec <= std::max(1, k / 4) && c.dry >= 5 && chunks.size() > 1) return exhausted(pl);
        if (!c.spams.empty() && c.sims < MAX_SIMS * room && (c.hovering > 0 || c.sims % 3 == 0))
            return trySpam(pl, c);
        auto& n = c.todo.back();
        if (n.next > 1) {
            // both choices died almost at once: split finer right here, down to
            // one tick, instead of waiting for a whole finer pass
            auto const who = cur ? pl->m_player2 : pl->m_player1;
            int const used = n.step ? n.step : c.dec;
            bool const air = who->m_isDart || who->m_isShip || who->m_isSwing;
            if (air && !n.grew && !n.useless && used > 1 && n.lived - n.tick < 4 * used) {
                if (who->m_isDart) queueSpam(c, n);
                n.step = used / 2;
                n.next = 0;
                return;
            }
            c.todo.pop_back();
            return;
        }
        // after failures, try some splits press-first, so the search doesn't
        // keep walking into the same path. Both choices are still tried
        bool const swap = variety && ((static_cast<unsigned>(n.tick) * 2654435761u + variety * 40503u * 65537u) >> 16) % 4 == 0;
        bool const flip = (n.next++ == 1) != swap;
        auto flips = n.flips;
        if (flip) flips.push_back(n.tick);
        bool const down = n.held != flip;
        int const from = n.tick;
        // a mode change inside a chunk: step as finely as the mode here needs
        int const at = (std::get<5>(n.key) & 0xff) >> 2; // 0 at a root
        bool const mini = std::get<5>(n.key) & 0x400; // size can change inside a chunk
        auto limit = [&](int m) {
            return m == 4 ? std::min(c.dec, (mini ? 2 : 4) * k) : m == 5 ? 1 : m == 3 ? std::min(c.dec, 4 * k) : m == 1 || m == 2 || m == 6 || m == 7 ? std::min(c.dec, 8 * k) : c.dec;
        };
        int const step = n.step ? n.step : std::min(limit(at), limit(mode2(n.key)));
        int const end = std::min(from + step, chunk);

        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        points.clear();
        simulating = true;
        int const depth = static_cast<int>(c.todo.size());
        bool const fresh = n.slot >= 0 && slotStamp[n.slot] == n.stamp; // not overwritten since
        // wave resumes too: found() replays the whole route before playing it, and
        // sets replayOnly if a saved state turns out to be wrong
        // dual uses them too: found() replays every route in full before playing it
        bool const noSaves = c.replayOnly;
        int const resume = noSaves || !fresh ? -1 : n.slot;
        unsigned const parentStamp = n.stamp;
        predictResume(resume, noSaves ? -1 : depth % SLOTS);
        int got = predictPlan(pl, end, flips, &y, &vy, &flags, &stopped);
        // now and then run a resumed try again from the start. If they differ,
        // saved states lose something here: stop using them for this chunk
        if (resume >= 0 && ++c.resumed % 64 == 0) {
            float y2 = 0.f, vy2 = 0.f;
            int flags2 = 0;
            bool stop2 = false;
            predictResume(-1, depth % SLOTS);
            int const full = predictPlan(pl, end, flips, &y2, &vy2, &flags2, &stop2);
            if (full != got || std::abs(y2 - y) > 0.05f || std::abs(vy2 - vy) > 0.05f || flags2 != flags) {
                note(fmt::format("DRIFT resumed at {}: lived {} vs {} y {:.5f} vs {:.5f} vy {:.5f} vs {:.5f} flags {} vs {}",
                    from, got, full, y, y2, vy, vy2, flags, flags2));
                c.replayOnly = true;
            }
            got = full; y = y2; vy = vy2; flags = flags2; stopped = stop2;
        }
        simulating = false;
        int const slot = predictSaved() ? depth % SLOTS : resume;
        soften(c, got, end, stopped);
        unsigned stamp = parentStamp;
        if (predictSaved()) stamp = slotStamp[slot] = ++stampNo;
        c.sims++;
        c.stale++;
        total++;
        simTicks += std::max(0, got - predictResumeTick());
        int const miss = predictMissed();
        // flying past a portal isn't a death: the finest pass allows it, or a portal
        // on another path blocks the only route
        if (miss >= 0 && miss < got && c.dec > k) { got = miss; stopped = false; }
        if (got < chunk) queueOrbs(c, flips, got);
        // the game already proved these clicks die, whatever the sim says
        int const dies = repeats(c.fails, flips, got);
        if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }
        avoid(pl, c, got, stopped);
        // n is still valid: nothing has been added to the list yet
        n.lived = std::max(n.lived, got);
        if (got >= end) n.grew = true;

        if (logging()) {
            if (got > farthest && !predictXs().empty()) {
                farthest = got;
                farX = predictXs().back();
                farY = predictYs().back();
                farXs = predictXs();
                farYs = predictYs();
                farKill.clear();
                if (got < end && !stopped) {
                    auto const size = predictDeadSize();
                    farKill = fmt::format(" | player box {:.5f} x {:.5f} mode {} mini {} killer {}",
                        size.x, size.y, flags >> 2, +((predictClick() & 4) != 0), predictKiller());
                }
                if (auto o = predictKillObject()) {
                    auto const r = o->getObjectRect();
                    farKill += fmt::format(" | sim killer {} box x {:.5f} y {:.5f} w {:.5f} h {:.5f} groups {} moving {}",
                        o->m_objectID, r.getMinX(), r.getMinY(), r.size.width, r.size.height,
                        static_cast<int>(o->m_groupCount), +bot::isMover(o));
                }
            }
            char const* why = predictWhy();
            fates[got >= end && !stopped ? std::string("survived") : why[0] ? std::string(why)
                : fmt::format("hit{}", predictKiller())]++;
        }

        // nothing in this stretch reacts to a press, so don't split here
        if (!flip && !n.held) {
            auto const& live = predictLive();
            bool useless = true;
            for (int i = std::max(0, from - 1); i < end && i < static_cast<int>(live.size()); i++)
                if (live[i]) useless = false;
            if (useless) { n.next = 2; n.useless = true; }
        }

        if (got < end && !stopped) return;
        // unknown ahead: walk up to it for real and look again
        // play at least 0.1 s: committing a tick at a time left checkpoints nothing could survive
        // unknown ahead: stop short of it, so the next search has room to react
        if (stopped) return found(pl, flips, std::clamp(std::max(got - 120 * k, (flags >> 2) == 1 ? 0 : got / 3), 24 * k, ahead), got);
        if (end >= chunk || pastEnd(pl)) return found(pl, flips, ahead, end);
        int const mode = flags >> 2; // 1 ship, 2 ufo, 4 wave, 7 swing
        bool const flies = flyMode(mode) || flyMode(mode2());
        // flying: play 0.5 s once 1.25 s is safe, so a tight gap right after
        // the checkpoint has already been seen
        if (!wholeNow() && !precise() && flies && end >= 300 * k) return found(pl, flips, 120 * k, end);
        // flying states rarely repeat exactly, so merge near ones (less so on the finest pass)
        // ship alignments differ by fractions of a unit: merge far less on the finest pass
        float const cell = !flyMode(mode) ? (c.dec > k ? 0.05f : 0.01f) : c.dec > k ? (mode == 4 ? 0.125f : mode == 1 ? 0.125f : 0.5f) : mode == 2 ? 0.5f : mode == 1 ? 0.03f : 0.06f;
        // below 1/240 s, branches one tick apart differ by very little
        Key key = makeKey(end, y, vy, mode == 5 ? 0.01f : c.dec < k ? std::min(cell, 0.05f) : cell, flags, down);
        // robot: same height and speed but a different hold time still jumps
        // differently from here, so don't merge them
        if ((flags >> 2) == 5 && down) {
            int const since = end - (flips.empty() ? 0 : flips.back());
            std::get<5>(key) |= std::min(since, 1023) << 21;
        }
        if (c.seen.insert(key).second) {
            // past the tight spot: back to the fast step
            if (c.coarse && end > c.refinedAt + CHUNK * k) {
                c.dec = c.coarse;
                c.coarse = 0;
            }
            if (end > c.best) {
                c.best = end;
                c.bestFlips = flips;
                c.stale = c.jumps = c.dry = 0;
                progress(chunks.back().time + end * bot::stepSeconds());
            }
            c.todo.push_back(Node{std::move(flips), end, down, 0, slot, key, stamp});
        }
    }
}

namespace tree {
    bool isOn() { return phase != OFF; }
    std::vector<CCPoint>* trace() { return simulating ? &points : nullptr; }
    char const* text() { return isOn() ? "Tree Search: ON" : "Tree Search: OFF"; }
    bool rescuing() { return helping; }
    int side() { return cur; }

    void rescue(PlayLayer* pl, double diedAt, int effort) {
        rescueTries = RESCUE_TRIES * std::max(1, effort);
        makeDrawing(pl);
        chunks.clear();
        helping = true;
        whole = false;
        cur = 0;
        goal = diedAt + 1.0; // 1 s past where it kept dying
        phase = ARM;         // starts after the respawn
    }

    void toggle() {
        auto pl = PlayLayer::get();
        if (isOn()) return stop(pl, nullptr);
        if (recorder::busy()) return say("Stop recording first");
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        if (pl->m_level && pl->m_level->isPlatformer()) return say("Platformer levels are not supported");
        learned::watch(pl); // inputs you just played, before the restart drops them
        if (bot::isOn()) bot::toggle();

        makeDrawing(pl);
        note(fmt::format("TAPE {} moving objects", recorder::movingCount()));
        for (auto const& line : recorder::mismatches()) note(line);

        predictForgetZones(); // deaths from an earlier search must not block this one
        cur = 0;
        relearn = false;
        speedAt = p2At = -1;
        whole = Mod::get()->getSettingValue<bool>("tree-whole-level");
        chunks.clear();
        pl->markCheckpoint();
        phase = ARM; // the search starts after one real step, at the right TPS
        pl->resetLevel();
    }
}

void predictRealFloor(PlayerObject* p);

class $modify(TreePlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        // the sim line assumes no input: after a press it can't be compared
        if (phase == OFF && p2Taken && pl && pl->m_player2 == this && jumpinput::holding(this)) p2Real.clear(), p2Life = -1;
        if (phase == OFF && p2Taken && p2Life >= 0 && pl && pl->m_player2 == this && dt > 0.f && !m_isDead && p2Real.size() < static_cast<size_t>(960 * bot::tickScale())) {
            size_t const n = p2Real.size();
            p2Real.push_back(fmt::format("  t {} sim y {} | real x {:.5f} y {:.5f} vy {:.5f} hold {}", n,
                n < p2Sim.size() ? fmt::format("{:.5f}", p2Sim[n]) : std::string("-"),
                getPositionX(), getPositionY(), static_cast<double>(m_yVelocity), +jumpinput::holding(this)));
        }
        if (phase == PLAY && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            static float lastDt = 0.f;
            if (logging() && std::abs(dt - lastDt) > 0.0005f) {
                note(fmt::format("STEP dt {:.5f} (was {:.5f}) tick {}", dt, lastDt, tickNo));
                lastDt = dt;
            }
            auto& ch = chunks.back();
            wasGrounded = m_isOnGround;
            // the button can be lost after a respawn: match what the sim assumed
            if (tickNo == 0) {
                // a lone release on tick 0: pressing first would make the real
                // player jump, which the sim never did, so just stay released
                auto const& start = ch.lane[0].plan;
                if (held[0] && !jumpinput::holding(pl->m_player1) && pos[0] == 0 && !start.empty()
                    && start[0] <= 0 && (start.size() < 2 || start[1] > 0)) {
                    held[0] = false;
                    pos[0] = 1;
                    note("START released on tick 0, no repress");
                }
                if (jumpinput::holding(pl->m_player1) != held[0]) {
                    // on swing a second press flips gravity again: show when this happens
                    note(fmt::format("REPRESS at chunk start, hold {}", +held[0]));
                    auto p1 = pl->m_player1;
                    // in these modes a new press acts at once (swing flips gravity),
                    // but the sim assumed the button was already down: only mark it held
                    if (held[0] && (p1->m_isSwing || p1->m_isBird || p1->m_isBall || p1->m_isSpider)) {
                        int const jump = static_cast<int>(PlayerButton::Jump);
                        p1->m_holdingButtons[jump] = true;
                        if (pl->m_gameState.m_isDualMode && !bot::split(pl) && pl->m_player2)
                            pl->m_player2->m_holdingButtons[jump] = true;
                    }
                    else {
                        // a new press would fire an orb we're already inside, but the
                        // sim counts this button as already down: hide the orb from it
                        auto p2 = pl->m_gameState.m_isDualMode && !bot::split(pl) ? pl->m_player2 : nullptr;
                        for (auto p : {p1, p2})
                            if (held[0] && p && p->m_touchingRings) p->m_touchingRings->removeAllObjects();
                        setHold(pl, 0, held[0]);
                        for (auto p : {p1, p2})
                            if (held[0] && p) p->m_stateRingJump = false;
                    }
                }
                if (m_isSwing) note(fmt::format("SWING start hold {} buffered {} ringjump {} flip {}",
                    +held[0], +m_jumpBuffered, +m_stateRingJump, +m_isUpsideDown));
                if (bot::split(pl) && jumpinput::holding(pl->m_player2) != held[1]) setHold(pl, 1, held[1]);
                restoreDash(pl); // after the press, or the release before it ends it again
            }
            for (int side = 0; side < (ch.split && bot::split(pl) ? 2 : 1); side++) {
                auto const& plan = ch.lane[side].plan;
                while (pos[side] < plan.size() && plan[pos[side]] <= tickNo) {
                    setHold(pl, side, !held[side]);
                    pos[side]++;
                }
            }
            // the first place the real player leaves the simulated route
            size_t const i = static_cast<size_t>(tickNo);
            if (i < simY.size() && i < simVy.size() && i < simState.size()) {
                float const y = getPositionY();
                int const state = (m_isOnGround ? 1 : 0) | (m_isUpsideDown ? 2 : 0);
                // wrong height or gravity: the rest of this route was checked from
                // a state that never happens
                // the game flipped gravity one tick before the sim, but height and
                // speed are identical: only the flag differs. "Learning" that moved
                // the portal back and forth forever (early, late, early...)
                bool const flagOnly = i + 1 < simState.size() && ((state ^ simState[i]) & 2)
                    && !((state ^ simState[i + 1]) & 2) && std::abs(y - simY[i]) < 0.05f
                    && std::abs(static_cast<float>(m_yVelocity) - simVy[i]) < 0.05f;
                if (std::abs(y - simY[i]) > 2.f || (((state ^ simState[i]) & 2) && !flagOnly)
                    || (m_isShip && std::abs(static_cast<float>(m_yVelocity) - simVy[i]) > 0.5f)) drifted = true;
                predictRealFloor(this);
                // every tick, so a small error or a short mode change can't hide
                if (logging()) note(fmt::format(
                    "TRACE t {} x {:.5f} mode {} mini {} | sim y {:.5f} vy {:.5f} st {} | real y {:.5f} vy {:.5f} st {} hold {}",
                    tickNo, getPositionX(), m_isShip ? "ship" : m_isBird ? "ufo" : m_isBall ? "ball" : m_isDart ? "wave"
                        : m_isRobot ? "robot" : m_isSpider ? "spider" : m_isSwing ? "swing" : "cube",
                    +(m_vehicleSize < 1.f), simY[i], simVy[i], simState[i], y, static_cast<float>(m_yVelocity),
                    state, +jumpinput::holding(this)));
                if (logging() && (!mismatched || after > 0)) {
                    float const vy = static_cast<float>(m_yVelocity);
                    recent.push_back(fmt::format("  t {} sim y {:.5f} vy {:.5f} st {} | real y {:.5f} vy {:.5f} st {} hold {}",
                        tickNo, simY[i], simVy[i], simState[i], y, vy, state, +jumpinput::holding(this)));
                    if (recent.size() > 12) recent.pop_front();
                    // catch the first difference, long before the positions drift apart
                    if (mismatched) { // shows if the game is a step late or never does it
                        note(recent.back());
                        after--;
                    } else if (!((state ^ simState[i]) == 1 && std::abs(y - simY[i]) < 0.05f
                            && std::abs(vy - simVy[i]) < 0.05f) // only the ground flag: harmless
                        && !(state == simState[i] && (state & 1) && std::abs(y - simY[i]) <= 1.01f
                            && std::abs(vy - simVy[i]) < 0.01f) // 1 unit ground jitter
                        && (std::abs(y - simY[i]) > 0.5f || std::abs(vy - simVy[i]) > 0.5f || (state != simState[i] && !flagOnly))) {
                        mismatched = true;
                        note(fmt::format("MISMATCH tick {} x {:.5f} dashing {}", tickNo, getPositionX(), +m_isDashing));
                        if (m_isOnGround) note("  FLOOR" + bot::learnFloor(this));
                        note(fmt::format("  slope on {} was {} angle {:.5f} slopeVel {:.5f} curYVel {:.5f}",
                            +m_isOnSlope, +m_wasOnSlope, static_cast<float>(m_slopeAngle),
                            static_cast<float>(m_slopeVelocity), static_cast<float>(m_currentSlopeYVelocity)));
                        if (m_touchingRings)
                            for (auto ring : CCArrayExt<RingObject*>(m_touchingRings))
                                note(fmt::format("  orb id {} at x {:.5f} y {:.5f} multi {} moving {}", ring->m_objectID,
                                    ring->getPositionX(), ring->getPositionY(), +ring->m_isMultiActivate, +bot::isMover(ring)));
                        noteNearby(pl, this);
                        note(predictFlipNote(false, static_cast<int>(i) + offset - rebase));
                        std::string near;
                        for (int x : ch.lane[0].plan)
                            if (x >= tickNo - 24 && x <= tickNo + 8) near += fmt::format(" {}", x);
                        note(fmt::format("  route clicks near:{}", near.empty() ? " none" : near));
                        for (auto const& line : recent) note(line);
                        after = 8;
                    }
                }
            }
            // a teleport put us elsewhere than the sim: learn it and search again
            if (i >= 2 && i < simY.size() && i < simState.size() && !pl->m_gameState.m_isDualMode
                // the game really jumped, it isn't just a step behind
                && std::abs(getPositionY() - simY[i - 1]) > 30.f
                && std::abs(getPositionY() - simY[i]) > 2.f
                && predictTeleport(static_cast<int>(i) - 1 + offset - rebase, getPositionY(), m_isUpsideDown)) {
                relearn = !realRun;
                note(fmt::format("LEARNED teleport exit y {:.5f} flip {} at x {:.5f}",
                    getPositionY(), +m_isUpsideDown, getPositionX()));
            }
            // what decides when a speed portal acts: log every change around one
            if (logging()) {
                auto const two = pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr;
                bool const simChanged = i >= 3 && i < simX.size()
                    && std::abs((simX[i] - simX[i - 1]) - (simX[i - 2] - simX[i - 3])) > 0.03f;
                if (simChanged) note(fmt::format("SPEED sim step {:.5f} at tick {}", simX[i] - simX[i - 1], tickNo));
                auto const touching = [&](PlayerObject* pc) {
                    std::string out;
                    if (!pc || !pl->m_objects) return out;
                    static std::set<int> const ids = {200, 201, 202, 203, 1334};
                    for (auto o : CCArrayExt<GameObject*>(pl->m_objects))
                        if (ids.count(o->m_objectID) && std::abs(o->getPositionX() - pc->getPositionX()) < 90.f
                            && pc->getObjectRect().intersectsRect(o->getObjectRect()))
                            out += fmt::format("{}@{:.5f} ", o->m_objectID, o->getPositionX());
                    return out;
                };
                static float last1 = 0.f, last2 = 0.f;
                float const now1 = m_playerSpeed, now2 = two ? two->m_playerSpeed : 0.f;
                if (simChanged || (tickNo > 1 && (now1 != last1 || now2 != last2))) speedWatch = 80 * bot::tickScale();
                last1 = now1; last2 = now2;
                if (speedWatch > 0) {
                    speedWatch--;
                    auto const line = fmt::format("speed {} {} hold {} {} touch [{}] [{}]", now1, now2,
                        +jumpinput::holding(this), two ? +jumpinput::holding(two) : 0, touching(this), touching(two));
                    if (line != speedState) {
                        speedState = line;
                        note(fmt::format("SPEED tick {} x {:.5f} {}", tickNo, getPositionX(), line));
                    }
                }
            }
            // the overlap on the step the game really flipped, and the step before
            if (logging()) {
                static std::string before[2];
                static bool wasFlipped[2] = {false, false};
                static int lastTick[2] = {-9, -9};
                for (int side = 0; side < 2; side++) {
                    auto p = side ? (pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr) : pl->m_player1;
                    if (!p) continue;
                    auto const now = predictPortalDepth(pl, p);
                    bool const flipped = p->m_isUpsideDown;
                    // only between neighbouring ticks, never across a restart
                    if (flipped != wasFlipped[side] && tickNo == lastTick[side] + 1 && !(now.empty() && before[side].empty()))
                        note(fmt::format("PORTALDEPTH p{} tick {} flip {} | taken{} | before{}",
                            side + 1, tickNo, +flipped, now, before[side]));
                    before[side] = now;
                    wasFlipped[side] = flipped;
                    lastTick[side] = tickNo;
                }
            }
            // dual on one button: follow player 2 as well, or its errors are invisible
            if (pl->m_gameState.m_isDualMode && pl->m_player2 && i < simY2.size()) {
                auto p2 = pl->m_player2;
                float const y2 = p2->getPositionY();
                float const off = std::abs(y2 - simY2[i]);
                if (off > 2.f) (bot::split(pl) ? drifted2 : drifted) = true;
                // learn the whole delay at once. One step per restart took up to 30
                // searches, and never ended for a portal player 2 doesn't take
                if (p2At >= 0) {
                    if (tickNo <= p2At) p2At = -1;
                    else if (p2->m_isUpsideDown == p2Flip) {
                        for (int n = tickNo - p2At - 1; n > 0; n--) predictLateP2(p2Tick);
                        note(fmt::format("LEARNED player 2 portal is {} steps later", tickNo - p2At));
                        p2At = -1;
                        relearn = !realRun;
                    }
                    // 30 = the most predictLate accepts. A shorter wait wrongly
                    // marked slow portals as never taken
                    else if (tickNo - p2At >= 30 * std::max(1, bot::tickScale() / 16)) {
                        predictEarlyP2(p2Tick); // take back the first step
                        if (predictSkipP2(p2Tick)) note("LEARNED player 2 does not take that portal");
                        p2At = -1;
                        relearn = !realRun;
                    }
                }
                // 2P: portal timing was only learned for player 1. The sim flipped
                // player 2 on this tick and the game didn't: that portal is slow
                if (p2At < 0 && bot::split(pl) && i > 0 && i < simState2.size() && ((simState2[i] ^ simState2[i - 1]) & 2)
                    && static_cast<bool>(simState2[i] & 2) != p2->m_isUpsideDown
                    && predictLateP2(static_cast<int>(i) - 1 + offset - rebase)) {
                    p2At = tickNo;
                    p2Tick = static_cast<int>(i) - 1 + offset - rebase;
                    p2Flip = simState2[i] & 2;
                    note(fmt::format("LEARNED late portal for player 2 at x {:.5f}", p2->getPositionX()));
                }
                // and the other way round: the game flipped player 2 one step
                // before the sim does
                else if (p2At < 0 && bot::split(pl) && i + 1 < simState2.size() && ((simState2[i + 1] ^ simState2[i]) & 2)
                    && static_cast<bool>(simState2[i + 1] & 2) == p2->m_isUpsideDown
                    && predictEarlierP2(static_cast<int>(i) + offset - rebase)) {
                    relearn = !realRun;
                    note(fmt::format("LEARNED early portal for player 2 at x {:.5f}", p2->getPositionX()));
                }
                if (logging()) {
                    recent2.push_back(fmt::format("  p2 t {} sim y {:.5f} vy {:.5f} | real x {:.5f} y {:.5f} vy {:.5f} flip {} ground {} hold {}",
                        tickNo, simY2[i], i < simVy2.size() ? simVy2[i] : 0.f, p2->getPositionX(), y2, static_cast<double>(p2->m_yVelocity),
                        +p2->m_isUpsideDown, +p2->m_isOnGround, +jumpinput::holding(p2)));
                    if (recent2.size() > 12) recent2.pop_front();
                    // a wave in a tight corridor dies from 1 unit of error
                    if (!mismatched2 && off > (p2->m_isDart ? 0.4f : 1.5f)) {
                        mismatched2 = true;
                        note(fmt::format("P2 MISMATCH tick {} x {:.5f}", tickNo, p2->getPositionX()));
                        noteNearby(pl, p2);
                        {
                            std::string states;
                            for (size_t k = i > 3 ? i - 3 : 0; k < i + 3 && k < simState2.size(); k++)
                                states += fmt::format(" {}:{}", k, simState2[k]);
                            note(fmt::format("  LEARNDBG p2 split {} p2At {} p2Tick {} offset {} rebase {} real flip {} sim states{}",
                                +bot::split(pl), p2At, p2Tick, offset, rebase, +p2->m_isUpsideDown, states));
                            note(predictFlipNote(true, static_cast<int>(i) + offset - rebase));
                        }
                        for (auto const& line : recent2) note(line);
                        // which clicks playback had sent to each player by now
                        for (int side = 0; side < 2; side++) {
                            auto const& plan = chunks.back().lane[side].plan;
                            std::string sent;
                            for (size_t k = pos[side] > 6 ? pos[side] - 6 : 0; k < pos[side] && k < plan.size(); k++)
                                sent += fmt::format(" {}", plan[k]);
                            note(fmt::format("  p{} sent{} | next {} | held {} split {}", side + 1, sent,
                                pos[side] < plan.size() ? plan[pos[side]] : -1, +held[side], +bot::split(pl)));
                        }
                    }
                }
            }
            // count the steps until the game takes a slow speed portal, and learn
            // them all at once: one per restart is far too slow at a high TPS
            float const realStep = getPositionX() - speedLastX;
            speedLastX = getPositionX();
            if (speedAt >= 0) {
                if (tickNo <= speedAt) speedAt = -1;
                else {
                    bool const taken = std::abs(realStep - speedStep) < speedTol;
                    bool learnt = speedTick >= 0; // one step was already learned
                    if (taken && speedTick >= 0) {
                        for (int n = tickNo - speedAt - 1; n > 0; n--) predictLate(speedTick);
                        note(fmt::format("LEARNED speed portal is {} steps later", tickNo - speedAt));
                    }
                    else if (taken && predictMoveSpeed(speedFromX, getPositionX() - realStep * 0.5f)) {
                        learnt = true;
                        note(fmt::format("LEARNED speed change is at x {:.5f}, not {:.5f}", getPositionX(), speedFromX));
                    }
                    if (taken || tickNo - speedAt > 3 * bot::tickScale()) {
                        speedAt = -1;
                        if (learnt) relearn = !realRun;
                    }
                }
            }
            // speed portals only show in x. Act only on the step where the sim's
            // speed changed, so other x errors never teach a portal anything
            if (i < simX.size()) {
                float const err = getPositionX() - simX[i];
                if (std::abs(err) > 0.5f) drifted = true;
                if (i >= 3) {
                    float const change = (simX[i] - simX[i - 1]) - (simX[i - 2] - simX[i - 3]);
                    bool const counted = modeLate >= 0 && tickNo >= modeLate && tickNo - modeLate <= 6 * bot::tickScale();
                    // the x step shrinks as the TPS rises, so the limit does too
                    // and never below what a float x can resolve this far into a level
                    float const grain = std::nextafter(std::abs(simX[i]), 1e9f) - std::abs(simX[i]);
                    float const least = std::max({0.004f, 4.f * grain,
                        static_cast<float>(0.03 * 240.0 * bot::stepSeconds())});
                    // late shows in this one step: the total x error also carries
                    // old rounding drift, which can cancel it out or swamp it
                    float const stepErr = realStep - (simX[i] - simX[i - 1]);
                    bool const late = std::abs(stepErr) > least && stepErr * change < 0.f;
                    bool const early = !late && std::abs(err) > least && err * change > 0.f
                        && std::abs(err) < std::abs(change) * 5.f; // a portal can be a few ticks off
                    if (speedAt < 0 && !counted && std::abs(change) > least && (late || early)) {
                        int const at = static_cast<int>(i) - 2 + offset - rebase;
                        // the portal can be logged a step or two after "at"
                        int hit = -1;
                        for (int t = at; late && hit < 0 && t <= at + 2; t++)
                            if (predictLate(t)) hit = t;
                        // late with no portal there: a recorded speed change, measure that
                        if (late || predictEarly(at)) {
                            if (late) { // restart once it's measured
                                speedAt = tickNo;
                                speedTick = hit;
                                speedFromX = getPositionX();
                                speedStep = simX[i] - simX[i - 1];
                                speedTol = std::abs(change) * 0.25f;
                            }
                            else relearn = !realRun;
                            note(fmt::format("LEARNED {} speed portal at x {:.5f} (off {:.5f})",
                                late ? "late" : "early", getPositionX(), err));
                        }
                    }
                }
            }
            // the sim landed on something the game fell straight through. On the
            // landing tick the two are still close, so look a few ticks back
            size_t const back = 4 * static_cast<size_t>(bot::tickScale());
            for (size_t j = i > back ? i - back : 1; j <= i && i < simY.size()
                    && j < simState.size() && j < simVy.size(); j++) {
                if (!(simState[j] & 1) || (simState[j - 1] & 1) || m_isOnGround
                    || std::abs(getPositionY() - simY[i]) <= 1.5f
                    || std::abs(static_cast<float>(m_yVelocity) - simVy[j - 1]) >= 0.3f) continue;
                if (auto o = predictPhantom(static_cast<int>(j) + offset - rebase, getPositionX(), simY[j], simState[j] & 2)) {
                    relearn = !realRun;
                    auto const r = o->getObjectRect();
                    note(fmt::format("LEARNED phantom block {} box x {:.5f} y {:.5f} w {:.5f} h {:.5f} groups {}",
                        o->m_objectID, r.getMinX(), r.getMinY(), r.size.width, r.size.height,
                        static_cast<int>(o->m_groupCount)));
                }
            }
            // count the steps until the game takes a slow portal, and learn them all at once
            if (lateAt >= 0) {
                float const vy = static_cast<float>(m_yVelocity);
                if (tickNo <= lateAt || tickNo - lateAt > 3 * bot::tickScale()) lateAt = -1;
                else if (lateUp < 0 ? std::abs(std::abs(vy) - std::abs(lateVy)) > 1.f
                    : lateUp < 2 ? static_cast<int>(m_isUpsideDown) == lateUp
                    : static_cast<int>(m_vehicleSize < 1.f) == lateUp - 2) {
                    for (int n = tickNo - lateAt - 1; n > 0; n--) predictLate(lateTick);
                    note(fmt::format("LEARNED portal is {} steps later", tickNo - lateAt - 1));
                    // one step off on gravity is only a couple of units: note it
                    // and play on, instead of restarting at every portal
                    // not on the wave: one step there is enough to hit the next slope
                    if (lateUp >= 0 && tickNo - lateAt == 1 && !m_isDart) tolerated = true; // gravity or size
                    else relearn = !realRun;
                    lateAt = -1;
                }
                else lateVy = vy;
            }
            // the sim flipped gravity on this tick and the game didn't: that portal is slow
            if (i > 0 && i < simState.size() && ((simState[i] ^ simState[i - 1]) & 2)
                && static_cast<bool>(simState[i] & 2) != m_isUpsideDown && predictLate(static_cast<int>(i) - 1 + offset - rebase)) {
                note(fmt::format("LEARNED late portal at x {:.5f}", getPositionX()));
                lateAt = tickNo;
                lateTick = static_cast<int>(i) - 1 + offset - rebase;
                lateUp = (simState[i] & 2) ? 1 : 0;
            }
            // the game flipped gravity one tick before the sim did: that portal is early
            else if (i + 1 < simState.size() && ((simState[i + 1] ^ simState[i]) & 2)
                && static_cast<bool>(simState[i + 1] & 2) == m_isUpsideDown
                && std::abs(static_cast<float>(m_yVelocity) - simVy[i]) >= 0.05f
                && predictEarly(static_cast<int>(i) + offset - rebase)) {
                if (m_isDart) relearn = !realRun; // wave: search again from the corrected portal
                else tolerated = true;
                note(fmt::format("LEARNED early portal at x {:.5f}", getPositionX()));
            }
            // the sim changed speed at a mode portal and the game still has the old one
            else if (i > 0 && i < simVy.size() && i < simState.size()
                && !((simState[i] ^ simState[i - 1]) & 2) // a gravity flip is not a mode portal
                // nor is the tick after one, where a wave turns around
                && !(i >= 2 && ((simState[i - 1] ^ simState[i - 2]) & 2))
                && std::abs(simVy[i] - simVy[i - 1]) > 1.f
                && std::abs(static_cast<float>(m_yVelocity) - simVy[i - 1]) < 0.3f
                && predictLate(static_cast<int>(i) - 1 + offset - rebase)) {
                note(fmt::format("LEARNED late mode portal at x {:.5f}", getPositionX()));
                modeLate = tickNo;
                lateAt = tickNo;
                lateTick = static_cast<int>(i) - 1 + offset - rebase;
                lateUp = -1;
                lateVy = static_cast<float>(m_yVelocity);
            }
            // size portals (mini / big): late and early, like gravity
            bool const mini = m_vehicleSize < 1.f;
            if (i > 0 && i < simMini.size() && simMini[i] != simMini[i - 1]
                && static_cast<bool>(simMini[i]) != mini && predictLate(static_cast<int>(i) - 1 + offset - rebase)) {
                note(fmt::format("LEARNED late size portal at x {:.5f}", getPositionX()));
                lateAt = tickNo;
                lateTick = static_cast<int>(i) - 1 + offset - rebase;
                lateUp = 2 + simMini[i];
            }
            else if (i + 1 < simMini.size() && simMini[i + 1] != simMini[i]
                && static_cast<bool>(simMini[i + 1]) == mini && predictEarly(static_cast<int>(i) + offset - rebase)) {
                relearn = !realRun;
                note(fmt::format("LEARNED early size portal at x {:.5f}", getPositionX()));
            }
            // stacked orbs: the game didn't end up where firing all of them would
            // once the height is off, a speed difference says nothing about orbs
            bool const onPath = i < simY.size() && std::abs(getPositionY() - simY[i]) <= 3.f;
            if (tickNo > 2 && onPath && i < simVy.size() && std::abs(static_cast<float>(m_yVelocity) - simVy[i]) > 2.f
                && std::abs(static_cast<float>(m_yVelocity) - simVy[i - 1]) > 2.f) {
                int const now = static_cast<int>(i) + offset - rebase;
                if (predictStacked(now) || predictStacked(now - 1)) {
                    relearn = !realRun;
                    note(fmt::format("LEARNED stacked orb does not fire at x {:.5f}", getPositionX()));
                }
            }
            // the sim fired an orb 2 ticks ago and the game didn't
            // a wave is over 3 units off 2 ticks after a missed dash orb: compare with
            // the height from before the sim fired it, or the miss is never learned
            if (i >= 2 && i < simY.size() && i < simVy.size() && std::abs(getPositionY() - simY[i - 2]) <= 12.f
                && std::abs(static_cast<float>(m_yVelocity) - simVy[i]) > 0.4f) {
                int const now = static_cast<int>(i) + offset - rebase;
                if (firstOff < 0) firstOff = now;
                // blame the orb only if the game carried on as if nothing fired
                if (firstOff >= now - 2 && i >= 2
                    && std::abs(static_cast<float>(m_yVelocity) - simVy[i - 2]) < 1.f) {
                    if (int const why = predictOrbMissed(now - 2, this)) {
                        relearn = !realRun;
                        note(fmt::format("LEARNED {} at x {:.5f}",
                            why == 1 ? "orb needs a fresh click" : "orb is not there", getPositionX()));
                    }
                }
            }
            // the real player outlived the prediction: the sim is wrong, show how
            if (doubtAt >= 0 && tickNo > doubtAt + 2) {
                auto const box = getObjectRect();
                note(fmt::format("SIM WRONG: alive past tick {} | {} | real hitbox {:.5f} x {:.5f} at x {:.5f} y {:.5f}",
                    doubtAt, doubt, box.size.width, box.size.height, getPositionX(), getPositionY()));
                doubtAt = -1;
            }
            tickNo++;
        }
        PlayerObject::update(dt);
    }
};

class $modify(TreePlayLayer, PlayLayer) {
    // the real game died: the simulation was wrong, so try the next branch
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        // the game can reset mode and ground flag while dying: read them first
        bool const wave = player && player->m_isDart;
        bool const grounded = player && (player->m_isOnGround || (player == m_player1 && wasGrounded));
        double const speedY = player ? static_cast<double>(player->m_yVelocity) : 0.0;
        PlayLayer::destroyPlayer(player, obj);
        if (phase == OFF && p2Taken && player == m_player2 && player->m_isDead && !p2Real.empty()) {
            note(fmt::format("P2 DIED killer id {} | sim lived {} ticks | x {:.5f} y {:.5f}",
                obj ? obj->m_objectID : 0, p2Life, player->getPositionX(), player->getPositionY()));
            for (size_t i = p2Real.size() > 60 ? p2Real.size() - 60 : 0; i < p2Real.size(); i++) note(p2Real[i]);
            p2Real.clear(); // once per attempt
            saveLog(false);
        }
        if (phase != PLAY || (player != m_player1 && player != m_player2) || !player->m_isDead) return;
        bool const second = player == m_player2;
        // died while a slow portal was still being measured: that route was built
        // on the old timing. Search again, don't ban it or learn kill zones from it
        if (!realRun && (speedAt >= 0 || p2At >= 0)
            && (relearnCount < 3 || std::abs(player->getPositionX() - relearnX) > 60.f)) {
            speedAt = p2At = -1;
            relearn = true;
            note(fmt::format("DIED while measuring a portal at x {:.5f}, searching again", player->getPositionX()));
            return;
        }
        // record where the movers were at the moment of death. Without this the
        // record stops a frame short, and the sim repeats the same death
        bot::lookForMovers(this);
        note(fmt::format("DIED tick {} player {} killer id {} | {}", tickNo, second ? 2 : 1,
            obj ? obj->m_objectID : 0, where(this, player)));
        note(fmt::format("  before death: wave {} ground {} vy {:.5f}", +wave, +grounded, speedY));
        if (obj) proven.insert(obj);
        if (obj) // a grouped or moving killer means the sim looked in the wrong place
            note(fmt::format("KILLER at x {:.5f} y {:.5f} groups {} moving {}", obj->getPositionX(),
                obj->getPositionY(), static_cast<int>(obj->m_groupCount), +bot::isMover(obj)));
        if (m_gameState.m_isDualMode)
            note(fmt::format("DUAL limits {:.5f} to {:.5f} | p2 y {:.5f} died {}", this->getMinPortalY(),
                this->getMaxPortalY(), m_player2->getPositionY(), +(player == m_player2)));
        noteNearby(this, player);
        note(predictFlipNote(second, tickNo + offset - rebase));
        // killer id 0: no object to blame, so list everything around the death
        if (!obj && m_objects) {
            note(fmt::format("  NOKILLER p{} ground y {:.5f} portal limits {:.5f} to {:.5f}", second ? 2 : 1,
                player->getPositionY(), this->getMinPortalY(), this->getMaxPortalY()));
            int shown = 0;
            for (auto o : CCArrayExt<GameObject*>(m_objects)) {
                if (std::abs(o->getPositionX() - player->getPositionX()) > 45.f
                    || std::abs(o->getPositionY() - player->getPositionY()) > 45.f) continue;
                auto const box = o->getObjectRect();
                note(fmt::format("    obj id {} type {} at {:.5f} {:.5f} rot {:.5f} box {:.5f} {:.5f} {:.5f} {:.5f} off {} notouch {}",
                    o->m_objectID, static_cast<int>(o->m_objectType), o->getPositionX(), o->getPositionY(),
                    o->getRotation(), box.origin.x, box.origin.y, box.size.width, box.size.height,
                    +o->m_isGroupDisabled, +o->m_isNoTouch));
                if (++shown >= 25) break;
            }
        }
        drawMap(this, player->getPositionX(), player->getPositionY(), simX, second ? simY2 : simY);
        if (logging() && second && !recent2.empty()) {
            for (auto const& line : recent2) note(line);
        } else if (logging() && !mismatched) {
            note(fmt::format("  no mismatch before death, sim checked {} ticks", simY.size()));
            for (auto const& line : recent) note(line);
        }
        // the killer is reported far from where we died: it follows the player
        if (obj) {
            auto const box = obj->getObjectRect();
            float const px = player->getPositionX(), py = player->getPositionY();
            if (px < box.getMinX() - 30.f || px > box.getMaxX() + 30.f) {
                predictKillZone(px, py, obj->getPositionY() < py);
                note(fmt::format("LEARNED kill height y {:.5f} at x {:.5f}", py, px));
            }
        }
        // a moving killer the sim passed: it is there whenever we are at this x
        if (obj && (obj->m_groupCount > 0 || bot::isMover(obj))
            && player->getObjectRect().intersectsRect(obj->getObjectRect())) {
            predictKillBox(obj, player->getPositionX());
            note(fmt::format("LEARNED death box id {} at x {:.5f}", obj->m_objectID, player->getPositionX()));
        }
        // died inside the part the sim had checked: remember it
        if (static_cast<size_t>(tickNo) < simX.size()) lessons::add(this, player, obj);
        phase = DEAD;
        float const x = m_player1->getPositionX(), y = m_player1->getPositionY();
        // ban where the sim stopped looking, not where the player died further on
        if (blind && !simX.empty() && !simY.empty() && !isBad(simX.back(), simY.back())) {
            bad.push_back({simX.back(), simY.back()});
            note(fmt::format("BANNED entry x {:.5f} y {:.5f}", simX.back(), simY.back()));
        }
        auto& ch = chunks.back();
        cur = ch.split && player == m_player2 ? 1 : 0;
        ch.lane[cur].commit = 0; // the other player's route is kept
        auto& lane = ch.lane[cur];
        // a wave turns at once, so even a click on the last tick can save it
        Fail fail{{}, tickNo, wave ? 0 : -1, true};
        // died at the same moment again: the sim is wrong here, and moving the
        // last click doesn't help. Ask for a change further back each time
        int const k = bot::tickScale();
        int again = 0;
        for (auto const& f : lane.fails)
            if (f.died && std::abs(f.tick - tickNo) <= 4 * k) again++;
        if (again) {
            fail.skip = std::max(0, std::min({12 * k * again, 60 * k, tickNo - 1}));
            note(fmt::format("SAME death x{}: clicks in the last {} ticks no longer count", again + 1, fail.skip));
        }
        int const keep = tickNo - std::max(0, fail.skip);
        for (int f : lane.plan)
            if (f < tickNo) fail.flips.push_back(f);
        // a death after a tolerated portal says nothing about these clicks
        if (!tolerated) lane.fails.push_back(std::move(fail));
        // a used up try limit must not end the search right after a death
        lane.sims = std::min(lane.sims, MAX_SIMS - 2000);
        lane.carryLen = 0; // that route is wrong from here on
        // the game disproved the far route: don't make later ones beat it
        lane.farPlayed = std::min(lane.farPlayed, offset + tickNo);
        lane.best = 0;
        lane.bestFlips.clear();
        if (lane.fails.size() <= 8) { reached = ch.time; reachedAt = searchSec; } // fresh give-up timer
        while (lane.todo.size() > 1 && lane.todo.back().tick >= keep) drop(lane);
        // a guess that left the simulated route shows the sim was wrong, so what it
        // marked as already searched can't be trusted: start this chunk afresh.
        // A wave death too: the few tries left after it only reach the finest
        // step, which can't get out of a wrong pocket
        if ((realRun && mismatched) || tolerated || wave) {
            lane.dec = lane.sims = lane.best = lane.stale = lane.jumps = lane.dry = 0;
            lane.coarse = lane.refinedAt = 0;
            lane.replayOnly = false;
            lane.seen.clear();
            lane.orbs.clear();
            lane.orbSeen.clear();
            lane.spams.clear();
            lane.spamSeen.clear();
            lane.late.clear();
            lane.shelf.clear();
            lane.todo = {root(lane.startHeld)};
        }
        lane.beam.clear(); // sweep again, without the clicks that died
        lane.beamOff = false;
        forget(chunks.back());
        trim(this);
    }

    void resetLevel() {
        // our own restarts set DEAD first, so this one came from somewhere else
        if (phase == PLAY && m_player1)
            note(fmt::format("RESET during playback without a logged death: tick {} dead {} | {}",
                tickNo, +m_player1->m_isDead, where(this)));
        if (phase != OFF) { // crash guard, see bot.cpp
            for (auto p : {m_player1, m_player2}) {
                if (p) p->m_pendingCheckpoint = nullptr;
            }
        }
        // the game loads the LAST checkpoint. Any made after ours (auto checkpoints
        // during a long play) would start the search from the wrong place
        if (phase != OFF && phase != ARM && !chunks.empty()) {
            // ours can vanish from the list while others stay: put it back, last,
            // so the game loads it. An empty list is a real full restart
            CCObject* ours = chunks.back().cp.data();
            // DEAD = the search asked for this reset, so it is not a menu restart
            if (ours && m_checkpointArray && (m_checkpointArray->count() > 0 || phase == DEAD)
                && !m_checkpointArray->containsObject(ours)) {
                note(fmt::format("CHECKPOINT restored: chunk {}, {} in list", chunks.size(), m_checkpointArray->count()));
                m_checkpointArray->addObject(ours);
            }
            trim(this);
        }
        // a jump still held through the respawn would fire on the first tick
        if (phase != OFF && phase != ARM && !chunks.empty()
            && !chunks.back().lane[0].startHeld && m_player1) {
            jumpinput::setHold(this, false);
            m_player1->m_jumpBuffered = false;
        }
        PlayLayer::resetLevel();
        p2Taken = false;
        p2Real.clear();
        if (phase == OFF) return;
        if (phase == ARM || chunks.empty()) { phase = MARK; return; }
        // a full restart removed our checkpoint: the saved route no longer lines up
        CCObject* mine = chunks.back().cp.data();
        if (mine && (!m_checkpointArray || !m_checkpointArray->containsObject(mine)))
        {
            note(fmt::format("CHECKPOINT missing: {} in list, chunk {}",
                m_checkpointArray ? m_checkpointArray->count() : 0, chunks.size()));
            return stop(this, "Tree: level restarted, search stopped");
        }
        // shows if the game respawned us somewhere other than this chunk's start
        auto const& at = chunks.back().start;
        if (std::abs(m_player1->getPositionX() - at.x) > 3.f || std::abs(m_player1->getPositionY() - at.y) > 3.f)
            note(fmt::format("RESPAWN off: x {:.5f} y {:.5f}, chunk {} starts x {:.5f} y {:.5f}",
                m_player1->getPositionX(), m_player1->getPositionY(), chunks.size(), at.x, at.y));
        setHold(this, 0, chunks.back().lane[0].startHeld);
        setHold(this, 1, chunks.back().lane[1].startHeld);
        restoreDash(this);
        phase = SEARCH;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (phase == OFF && !p2Taken && logging() && !bot::isOn() && m_gameState.m_isDualMode
            && m_player2 && !m_player1->m_isDead && !m_player2->m_isDead && predictStepKnown() && !bot::split(this)) {
            predictResume(-1, -1);
            p2Life = predictPlan(this, 960 * bot::tickScale(), {}); // 4 s at any TPS
            p2Sim = predictYs2();
            p2Taken = true;
        }
        if (phase == OFF) return;
        if (!m_isPracticeMode) return stop(this, nullptr);
        if (phase == MARK) {
            // wait for one real step, or the sim would guess the step length
            if (m_player1->m_isDead || !predictStepKnown()) return;
            held[0] = jumpinput::holding(m_player1);
            held[1] = bot::split(this) && jumpinput::holding(m_player2);
            auto first = newChunk(this, held[0], held[1]);
            first.cp = markCheckpoint();
            first.start.x = m_player1->getPositionX();
            first.start.y = m_player1->getPositionY();
            if (m_gameState.m_isDualMode && m_player2) {
                first.start.y2 = m_player2->getPositionY();
                first.start.vy2 = static_cast<float>(m_player2->m_yVelocity);
                first.start.state2 = (m_player2->m_isOnGround ? 1 : 0) | (m_player2->m_isUpsideDown ? 2 : 0);
            }
            chunks.push_back(std::move(first));
            phase = SEARCH;
            return;
        }
        if (phase != PLAY || relearn) return; // relearn: the scheduler restarts the chunk
        bot::lookForMovers(this); // learn how things move as we play past them
        // movers have moved since the search: check the rest of the route from here
        int const tk = bot::tickScale();
        if (!helping && !whole && !realRun && lateAt < 0 && !m_gameState.m_isDualMode && !m_player1->m_isDead
            && tickNo >= std::max(48 * tk, nextLook) && tickNo < commit) {
            nextLook = tickNo + 24 * tk;
            auto& lane = chunks.back().lane[0];
            std::vector<int> rest;
            for (size_t i = pos[0]; i < lane.plan.size(); i++) rest.push_back(std::max(0, lane.plan[i] - tickNo));
            bool stopped = false;
            int const got = predictPlan(this, 120 * tk, rest, nullptr, nullptr, nullptr, &stopped);
            rebase = offset + tickNo;
            firstOff = -1;
            // closer than 0.1 s is too late to steer
            auto const hit = predictKillObject();
            if (got >= 24 * tk && got < 120 * tk && !stopped && hit && (shaky() || recorder::changes(hit))) {
                note(fmt::format("DODGE tick {}: {} hits in {} ticks, searching again", tickNo, predictKiller(), got));
                commit = lane.commit = tickNo;
                lane.checked = 0;
            }
        }
        if (tickNo < commit) return;
        if (helping && m_gameState.m_levelTime >= goal) return handBack(this);
        // survived: lock it in and search from here
        note(fmt::format("COMMIT tick {} | {}", tickNo, where(this)));
        fates.clear();
        farthest = 0;
        learned::keep(this);
        if (!chunks.back().split && !helping && tickNo > 0) {
            std::vector<int> clicks;
            for (int f : chunks.back().lane[0].plan)
                if (f < tickNo) clicks.push_back(f);
            locked[lockKey(chunks.back())] = {std::move(clicks), tickNo};
        }
        progress(m_gameState.m_levelTime);
        cur = 0;
        auto next = newChunk(this, held[0], held[1]);
        next.cp = markCheckpoint();
        next.start = {m_player1->getPositionX(), m_player1->getPositionY(),
            static_cast<float>(m_player1->m_yVelocity),
            (m_player1->m_isOnGround ? 1 : 0) | (m_player1->m_isUpsideDown ? 2 : 0), held[0],
            m_player1->m_isShip || m_player1->m_isDart
                || m_player1->m_isBird || m_player1->m_isSwing};
        if (m_gameState.m_isDualMode && m_player2) {
            next.start.y2 = m_player2->getPositionY();
            next.start.vy2 = static_cast<float>(m_player2->m_yVelocity);
            next.start.state2 = (m_player2->m_isOnGround ? 1 : 0) | (m_player2->m_isUpsideDown ? 2 : 0);
            next.start.flies = next.start.flies || m_player2->m_isShip || m_player2->m_isDart
                || m_player2->m_isBird || m_player2->m_isSwing;
        }
        for (int side = 0; side < 2; side++) {
            auto const& done = chunks.back().lane[side];
            auto& l = next.lane[side];
            // a frame runs several ticks, so we can be past commit: count from
            // where the player really is, or clicks shift and get pressed twice
            // the simulation drifted: the unplayed rest can't be trusted
            int const checked = (side ? drifted2 : drifted) ? 0 : done.checked;
            l.carryLen = checked - tickNo;
            for (int f : done.plan)
                if (f >= tickNo && f < checked) l.carry.push_back(f - tickNo);
            l.trust = l.carry;
            l.trustLen = std::max(0, l.carryLen);
        }
        note(fmt::format("CARRY len {} drifted {}", next.lane[0].carryLen, +drifted));
        // whole level: the rest of the route is already checked, play on
        auto& l = next.lane[0];
        int const k = bot::tickScale();
        int const seg = clearOfPortals(PlayLayer::get(), simX, tickNo,
            std::min(COMMIT * k, l.carryLen - 120 * k), l.carryLen - 60 * k);
        if (whole && !next.split && !drifted && seg >= 48 * k) {
            l.plan = l.carry;
            l.checked = l.carryLen;
            l.commit = commit = seg;
            auto cut = [](auto& v) { v.erase(v.begin(), v.begin() + std::min<size_t>(v.size(), tickNo)); };
            cut(simX);
            cut(simY);
            cut(simVy);
            cut(simState);
            cut(simMini);
            cut(simY2);
            offset += tickNo;
            tickNo = 0;
            pos[0] = pos[1] = 0;
            recent.clear();
            recent2.clear();
            tolerated = false;
            mismatched = mismatched2 = false;
            blind = false;
            chunks.push_back(std::move(next));
            return;
        }
        chunks.push_back(std::move(next));
        phase = SEARCH;
    }

    void levelComplete() {
        if (phase != OFF) stop(this, "Tree: level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        phase = OFF;
        helping = false;
        saveLog();
        chunks.clear();
        predictForgetPortals();
        treeDraw = nullptr;
        treeLabel = nullptr;
        PlayLayer::onQuit();
    }
};

// hold the level still while searching
class $modify(TreeHold, GJBaseGameLayer) {
    void update(float dt) {
        if (phase == SEARCH && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) return;
        GJBaseGameLayer::update(dt);
    }
};

class $modify(TreeScheduler, CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        beat++;
        watching = phase != OFF && logging() && pl && !pl->m_isPaused;
        if (watching) { startWatchdog(); flushLive(); }
        stage = "game update";
        // early, late, early... at one portal never settles: after 3 restarts
        // at the same spot, play on and let the real game decide
        if (relearn && phase == PLAY && pl && pl->m_player1) {
            float const x = pl->m_player1->getPositionX();
            if (std::abs(x - relearnX) > 60.f) relearnCount = 0;
            relearnX = x;
            if (++relearnCount > 3) {
                relearn = false;
                note(fmt::format("RELEARN limit at x {:.5f}, playing on", x));
            }
        }
        // don't play on (or checkpoint) a route built on the old guess
        if (relearn && phase == PLAY && pl && !pl->m_isPaused && !chunks.empty()) {
            relearn = false;
            speedAt = p2At = -1;
            auto& ch = chunks.back();
            // a correction only changes what comes after it: keep the branches
            // from before (with room, the sim can reach a portal a bit early)
            int const cut = tickNo - 40 * bot::tickScale();
            for (auto& l : ch.lane) {
                l.retry = l.plan;
                l.retryLen = l.commit ? std::max(l.checked, l.commit) : 0;
                l.retryPlay = l.commit;
                if (l.todo.empty()) l.todo = {root(l.startHeld)};
                while (l.todo.size() > 1 && l.todo.back().tick >= cut) l.todo.pop_back();
                // keep only the branches still in the list as "seen", so ones
                // that died under the old guess can be tried again
                l.seen.clear();
                for (auto& n : l.todo) { n.next = 0; l.seen.insert(n.key); }
                l.rolled = l.todo.size() > 1;
                l.orbs.clear();
                l.orbSeen.clear();
                l.spams.clear();
                l.spamSeen.clear();
                l.late.clear();
                l.shelf.clear();
                l.carry.clear();
                l.carryLen = l.trustLen = 0;
                l.commit = l.sims = l.stale = l.jumps = l.dry = 0;
                if (!l.rolled) l.dec = 0;
                l.best = l.todo.back().tick;
                l.tried = true; // the remembered route was checked with the old guess
                // records from the old guess must not block routes found now
                l.farPlayed = l.coarse = l.refinedAt = l.rejects = 0;
                l.bestFlips = l.todo.back().flips;
                l.playedPart = false;
                if (!l.rolled) l.replayOnly = false;
                // a sweep that got through switched itself off: run it again,
                // now with the corrected sim
                l.beam.clear();
                l.beamOff = l.fine = false;
            }
            forget(ch); // saved states hold the old guess
            reached = ch.time;
            reachedAt = searchSec;
            rescues = 0;
            cur = 0;
            trim(pl);
            phase = DEAD;
            pl->resetLevel();
        }
        if (phase == SEARCH && pl && !pl->m_isPaused) {
            bot::lookForMovers(pl); // recorded movements, also right after a respawn
            auto const t0 = std::chrono::steady_clock::now();
            sliceStart = t0;
            slicing = true;
            while (phase == SEARCH && std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(50)) { // fewer redraws, more searching
                // simulate from the button state the clicks assume, not the
                // real player's: a respawn can drop it and invert every click
                predictHeld(chunks.back().lane[cur].startHeld);
                flushLive(); // before the step, so a crash inside it keeps the log
                advance(pl);
            }
            stage = "game update";
            predictHeld(-1);
            slicing = false;
            searchSec += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            // don't grind forever during a rescue: give the live bot another go
            if (helping && phase == SEARCH && total >= rescueTries) handBack(pl);
            // an impossible part: stop instead of backtracking for minutes
            else if (!helping && phase == SEARCH && searchSec - reachedAt > GIVE_UP) {
                // play what was found first: from a later checkpoint the tight
                // part is a small search. Stop only if there is nothing new to play
                auto& c = chunks.back().lane[cur];
                int const before = c.farPlayed;
                bool const played = rescues < 6 && playFarthest(pl, c, CHUNK / 2);
                if (!played && c.farPlayed == before) stop(pl, "Tree: stuck, search stopped");
                else { rescues++; reachedAt = searchSec; }
            }
        }
        // show progress, so a long search doesn't look like a freeze
        if (pl && treeLabel) {
            treeLabel->setVisible(phase == SEARCH);
            if (phase == SEARCH) treeLabel->setString(fmt::format("Tree: searching, {} tries, {:.0f}/s", total, rate()).c_str());
        }
        CCScheduler::update(dt);
        // play finished routes faster: extra whole updates with the same dt
        if (phase == OFF) return;
        int const speed = static_cast<int>(Mod::get()->getSettingValue<int64_t>("tree-play-speed"));
        for (int n = 1; n < speed; n++) {
            auto now = PlayLayer::get();
            if (!now || now->m_isPaused || relearn || (phase != PLAY && phase != DEAD)) break;
            CCScheduler::update(dt);
        }
    }
};  
 
