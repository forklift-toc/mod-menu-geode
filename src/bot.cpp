#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
// needed for best-first search
#include <queue>
#include <set>
#include <unordered_set>
#include <tuple>

using namespace geode::prelude;

// defined in main.cpp: orb touches of the last prediction
std::vector<int> const& predictRings();
bool predictDashAt(int tick);
char const* predictWhy();
std::vector<float> const& predictVys();
std::vector<int> const& predictStates();
cocos2d::CCPoint predictOther(); // dual: player 2 height and speed, else 0
int predictMissed();
GameObject* predictMissedPortal();
void predictIgnore(GameObject* portal);
std::vector<float> const& predictXs();
std::vector<char> const& predictLive();
std::vector<float> const& predictYs();
std::vector<float> const& predictYs2();

// defined in trajectory.cpp: saved states
void predictResume(int from, int save);
int predictResumeTick();
bool predictSaved();

// Path bot. Follows one path and only tries a new click when that path dies.

void predictWatchFloor(GameObject* obj);

namespace {
    constexpr int HORIZON = 240;  // ticks looked ahead (240 = 1 second)
    constexpr int REPLAN = 48;    // ticks between checks
    constexpr int BLIND_SIMS = 64; // when the best path ends in something unknown, more searching rarely helps

    constexpr int FINE = 20;      // try every tick this close to a death
    constexpr int COMMIT = 120;   // flight: safe this long is enough to move
    constexpr int STALL = 80;     // sims without progress before moving on

    float stepDt = 0.25f; // game time per physics step (0.25 = 240 TPS)
    int stepsPer240() { return std::clamp(static_cast<int>(std::lround(0.25f / stepDt)), 1, 10000); } // 2.4M TPS; higher overflows the step counts
    int horizon() { return HORIZON * stepsPer240(); } // always 1 second

    // How good a path is. Safe the whole way beats "safe until something unknown",
    // which beats a known death; inside each group later is better.
    int pathScore(int got, bool stopped) {
        if (got >= horizon()) return 3 * horizon();
        return got * 2 + (stopped ? 1 : 0); // survival first
    }
    // safe, or unknown no sooner than half a second ahead
    bool goodEnough(int score) { return score >= 3 * horizon() || (score >= horizon() && score % 2); }

    // one button and its plan. Lane 1 is only used in 2-player dual
    struct Lane {
        std::vector<int> plan;    // flip ticks, counted from the last check
        size_t pos = 0;
        bool held = false;
        int life = 0;
        bool blind = false;       // last search ran into something unknown
    };
    struct State {
        bool on = false;
        Lane lane[2];
        int off = REPLAN;
        int sims = 0, life = 0;   // life and blind: worst of the lanes
        double ms = 0.0, worst = 0.0; // search time: last check, slowest check
        bool blind = false;
        bool split = false;       // the last check planned both players
    } s;
    int g_side = 0; // lane being searched
    std::vector<double> framePerfects[2]; // press times that had a one-tick window
    Lane& cur() { return s.lane[g_side]; }
    PlayerObject* subject(PlayLayer* pl) { return g_side ? pl->m_player2 : pl->m_player1; }

    // ---- swarm view -------------------------------------------------------

    constexpr int MAX_PATHS = 24;
    Ref<CCDrawNode> swarm;
    std::vector<CCPoint> path;
    int drawn = 0;

    bool trialOn() { return Mod::get()->getSavedValue<bool>("bot-trial", false); }
    bool swarmOn() { return Mod::get()->getSavedValue<bool>("bot-swarm", false); }

    void drawPath(std::vector<CCPoint> const& pts, ccColor4F col, float width) {
        for (size_t i = 1; i < pts.size(); i++) swarm->drawSegment(pts[i - 1], pts[i], width, col);
    }

    void clearSwarm(PlayLayer* pl) {
        if (swarm) swarm->removeFromParent();
        swarm = nullptr;
        drawn = 0;
        if (!pl || !swarmOn() || !pl->m_objectLayer) return;
        swarm = CCDrawNode::create();
        pl->m_objectLayer->addChild(swarm, 999);
    }

    // green survived, red with an X died
    void showBranch(bool died) {
        if (!swarm || path.empty() || drawn >= MAX_PATHS) return;
        drawn++;
        auto col = died ? ccc4f(1.f, 0.2f, 0.2f, 0.2f) : ccc4f(0.2f, 1.f, 0.3f, 0.2f);
        drawPath(path, col, 0.25f);
        drawPath(predictPath2(), col, 0.25f);
        if (!died) return;
        auto p = path.back();
        swarm->drawSegment({p.x - 3.f, p.y - 3.f}, {p.x + 3.f, p.y + 3.f}, 0.6f, col);
        swarm->drawSegment({p.x - 3.f, p.y + 3.f}, {p.x + 3.f, p.y - 3.f}, 0.6f, col);
    }

    // ---- moving objects ---------------------------------------------------

    struct Seen { CCPoint pos; double t = 0.0; CCPoint vel{0.f, 0.f}; int hot = 0; double since = 0.0; };
    std::vector<GameObject*> close, trig;
    std::vector<bot::Mover> moving;
    std::unordered_set<GameObject*> movingSet; // fast lookup for the predictor
    std::map<GameObject*, Seen> watch;
    int rescan = 0;
    bool anyHot = false; // something nearby is moving right now
    // where each mover was when the player was at each x. Kept between attempts,
    // so after one death a movement is known ahead of time
    std::map<GameObject*, std::map<int, CCPoint>> tracks;
    int nowKey = 0; // level time in 1/240 s
    constexpr size_t MAX_TRACK = 250000; // recorded positions, so memory can't grow forever
    size_t trackCount = 0;

    bool recorded(GameObject* obj, int x, CCPoint& out) {
        auto t = tracks.find(obj);
        if (t == tracks.end()) return false;
        auto hi = t->second.lower_bound(x);
        if (hi == t->second.end()) {
            // past the record: if it had come to rest, it stays there
            if (t->second.size() < 2) return false;
            auto last = std::prev(hi), before = std::prev(last);
            if (std::abs(last->second.x - before->second.x) > 0.05f ||
                std::abs(last->second.y - before->second.y) > 0.05f) return false;
            out = last->second;
            return true;
        }
        if (hi->first == x) { out = hi->second; return true; }
        if (hi == t->second.begin()) return false;
        auto lo = std::prev(hi);
        if (hi->first - lo->first > 48) return false; // gap: don't guess across it
        float k = static_cast<float>(x - lo->first) / (hi->first - lo->first);
        out = CCPoint(lo->second.x + (hi->second.x - lo->second.x) * k,
               lo->second.y + (hi->second.y - lo->second.y) * k);
        return true;
    }

    // Objects without a group can't be moved by triggers, so they are sorted by
    // x once per level. Grouped ones can be anywhere and are always checked
    std::vector<std::pair<float, Ref<GameObject>>> fixedObjs; // Ref: stays alive while listed
    std::vector<Ref<GameObject>> groupedObjs;
    PlayLayer* indexed = nullptr;
    unsigned int indexedCount = 0;

    bool worldTrigger(int id); // defined below

    void indexObjects(PlayLayer* pl) {
        if (indexed == pl && indexedCount == pl->m_objects->count()) return;
        indexed = pl;
        indexedCount = pl->m_objects->count();
        fixedObjs.clear();
        groupedObjs.clear();
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj) continue;
            if (obj->m_objectType == GameObjectType::Decoration && !obj->m_isTrigger && !worldTrigger(obj->m_objectID)) continue;
            if (obj->m_groupCount > 0) groupedObjs.push_back(obj);
            else fixedObjs.emplace_back(obj->getPositionX(), obj);
        }
        std::sort(fixedObjs.begin(), fixedObjs.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
    }

    void forgetMovers() {
        close.clear();
        trig.clear();
        moving.clear();
        movingSet.clear();
        watch.clear();
        rescan = 0;
        anyHot = false;
    }

    // triggers that move, rotate, toggle or otherwise change the level. The
    // simulation can't follow those, so a path goes blind when it reaches one.
    // (add more ids here if a death turns out to come from a trigger not listed)
    bool worldTrigger(int id) {
        switch (id) {
            case 901:  // move
            case 1346: // rotate
            case 1049: // toggle
            case 1268: // spawn
            case 1347: // follow
            case 2067: // scale
            case 1616: // stop
            case 2066: // gravity
            case 1912: // random
            case 2068: // advanced random
            case 1935: // time warp
            case 1611: // count
            case 1811: // instant count
            case 1814: // follow player y
            case 1815: // collision
            case 3006: // area move
            case 3007: // area rotate
            case 3008: // area scale
            case 3022: // teleport trigger
            case 3033: // keyframe animation
                return true;
            default:
                return false;
        }
    }

    // an object counts as moving for 60 frames after it last changed place,
    // and we keep how fast it was going so the search can look ahead
    void findMovers(PlayLayer* pl) {
        float x = pl->m_player1->getPositionX();
        double now = pl->m_gameState.m_levelTime;
        if (rescan-- <= 0 && pl->m_objects) {
            rescan = 9;
            close.clear();
            trig.clear();
            indexObjects(pl);
            float const dir = pl->m_player1->m_isGoingLeft ? -1.f : 1.f;
            auto consider = [&](GameObject* obj) {
                float dx = (obj->getPositionX() - x) * dir;
                if (obj->m_isTrigger || worldTrigger(obj->m_objectID)) {
                    if (dx > 0.f && dx < 700.f && worldTrigger(obj->m_objectID)) trig.push_back(obj);
                    return;
                }
                if (obj->m_objectType == GameObjectType::Decoration) return;
                // recorded movers are known much further ahead
                if (dx > -100.f && (dx < 1200.f || (dx < 1600.f && recorder::changes(obj))))
                    close.push_back(obj);
            };
            // wide enough for both travel directions
            float const lo = x - 1200.f, hi = x + 1200.f;
            auto it = std::lower_bound(fixedObjs.begin(), fixedObjs.end(), lo,
                [](auto const& entry, float v) { return entry.first < v; });
            for (; it != fixedObjs.end() && it->first <= hi; ++it) consider(it->second);
            for (auto obj : groupedObjs) consider(obj);
        }
        moving.clear();
        movingSet.clear();
        anyHot = false;
        nowKey = static_cast<int>(std::lround(now * 240.0));
        for (auto obj : close) {
            auto pos = obj->getPosition();
            CCPoint was;
            // moved differently this time: the record is wrong from here on.
            // Keep the past, and don't judge the first frame after a reload
            auto const seen = watch.find(obj);
            bool const jumped = seen == watch.end() || now < seen->second.t - 1e-5;
            if (!jumped && recorded(obj, nowKey, was) && (std::abs(was.x - pos.x) > 3.f || std::abs(was.y - pos.y) > 3.f))
            {
                auto& t = tracks[obj];
                auto const from = t.lower_bound(nowKey);
                trackCount -= static_cast<size_t>(std::distance(from, t.end()));
                t.erase(from, t.end());
            }
            // a reload empties "watch", so a new entry counts as one too
            auto const [entry, fresh] = watch.try_emplace(obj, Seen{pos, now, CCPoint(0.f, 0.f), 0, now});
            auto& w = entry->second;
            double dt = now - w.t;
            if (dt > 1e-5) {
                // w.pos is where it was last seen to move, so slow drift adds up
                // over frames instead of being thrown away
                bool moved = std::abs(pos.x - w.pos.x) > 0.05f || std::abs(pos.y - w.pos.y) > 0.05f;
                double const still = now - w.since;
                if (moved) {
                    double const span = std::max(dt, std::min(still, 0.25));
                    w.vel.x = static_cast<float>((pos.x - w.pos.x) / span);
                    w.vel.y = static_cast<float>((pos.y - w.pos.y) / span);
                    w.hot = 60;
                    w.pos = pos;
                    w.since = now;
                } else if (still > 0.25 || std::hypot(w.vel.x, w.vel.y) * still > 0.1) {
                    // at its last speed it would have moved by now: it stopped
                    w.vel.x = 0.f;
                    w.vel.y = 0.f;
                    if (w.hot > 0) w.hot--;
                }
                w.t = now;
            } else if (dt < -1e-5) { // time went backwards (checkpoint, reset)
                w.pos = pos;
                w.t = now;
                w.since = now;
                w.vel.x = 0.f;
                w.vel.y = 0.f;
                w.hot = 0;
            }
            bool known = tracks.count(obj) > 0;
            bool willMove = false;
            if (known) {
                // a reload zeroes the measured speed: take it from the record
                CCPoint next;
                bool const reloaded = fresh || dt < -1e-5;
                if (reloaded && recorded(obj, nowKey + 8, next))
                    w.vel = CCPoint((next.x - pos.x) * 30.f, (next.y - pos.y) * 30.f);
                // nothing recorded ahead (a checkpoint at the end of the record):
                // use the speed it arrived here with
                else if (reloaded && recorded(obj, nowKey - 8, next)) {
                    w.vel = CCPoint((pos.x - next.x) * 30.f, (pos.y - next.y) * 30.f);
                    if (std::abs(w.vel.x) >= 1.f || std::abs(w.vel.y) >= 1.f) w.hot = 60;
                }
                // at rest now, but the record says it leaves within 1.5 s
                auto const& t = tracks[obj];
                for (auto it = t.upper_bound(nowKey); it != t.end() && it->first <= nowKey + 360 && !willMove; ++it)
                    willMove = std::abs(it->second.x - pos.x) > 1.f || std::abs(it->second.y - pos.y) > 1.f;
            }
            // from a noclip recording: moves or toggles within the next 2.5 s
            // one that stays put for now is left to the game's own collision:
            // every mover listed here is checked on every simulated tick
            bool const taped = recorder::differsAfter(obj, nowKey, pos.x, pos.y, obj->m_isGroupDisabled);
            if (taped) willMove = true;
            if (w.hot > 0 || known || taped) {
                if ((w.hot > 0 || known) && trackCount < MAX_TRACK && tracks[obj].insert_or_assign(nowKey, pos).second) trackCount++;
                moving.push_back({obj, w.vel});
                if (willMove || std::abs(w.vel.x) >= 1.f || std::abs(w.vel.y) >= 1.f) movingSet.insert(obj);
                if (w.hot > 0) anyHot = true;
            }
        }
    }

    // ---- jump input -------------------------------------------------------

    bool deepOn() { return Mod::get()->getSavedValue<bool>("bot-boost", false); }
    bool spreadOn() { return Mod::get()->getSavedValue<bool>("bot-spread", true); }

    // Follow one path. Only when it dies, try a new click just before the death.
    // Best first, and it can stop after any path and carry on next frame.
    // best-first queue and result cache
    // ---- memory of real deaths ------------------------------------
    struct Click { double t; bool down; bool respawn = false; }; // t = level time
    struct Fail { std::vector<Click> clicks; double t; int side; };
    double planStart = 0.0; // level time of tick 0 of the current plan
    double tickSec() { return stepDt / 60.0; }
    std::vector<Click> clicksMade[2];  // clicks really made in this attempt, per lane
    std::vector<Fail> fails;  // click histories that really killed the player
    int stuck = 0;            // deaths since the last real progress
    constexpr int RESCUE_AFTER = 3; // hybrid: then hand the spot to the tree search
    double rescueAt = 0.0;          // farthest spot that needed it
    int rescueCount = 0;            // times in a row for that spot
    bool hybridOn() { return Mod::get()->getSettingValue<bool>("hybrid"); }

    // would this plan repeat a death? Walks the clicks already made, then the
    // planned flips, without copying either
    bool repeats(std::vector<int> const& flips, int limit, bool held, Fail const& f) {
        size_t n = 0;
        // the automatic release on respawn isn't a click: ignore it on both sides
        auto skip = [&] { while (n < f.clicks.size() && f.clicks[n].respawn) n++; };
        auto matches = [&](double t, bool down) {
            if (t >= f.t) return true;
            skip();
            if (n >= f.clicks.size() || down != f.clicks[n].down || std::abs(t - f.clicks[n].t) > tickSec() * 0.6) return false;
            n++;
            return true;
        };
        for (auto const& c : clicksMade[g_side])
            if (!c.respawn && !matches(c.t, c.down)) return false;
        bool down = held;
        for (int t : flips) {
            down = !down;
            if (t >= 0 && t < limit && !matches(planStart + t * tickSec(), down)) return false;
        }
        skip();
        return n == f.clicks.size();
    }

    // tick where a predicted path would walk into a remembered death (-1 = none)
    int knownDeath(std::vector<int> const& flips, std::vector<float> const& xs, bool held, int base) {
        int const size = base + static_cast<int>(xs.size());
        int hit = -1;
        for (auto const& f : fails) {
            int const i = static_cast<int>(std::lround((f.t - planStart) / tickSec()));
            if (i <= 0 || i >= size || f.side != g_side) continue;
            if (hit >= 0 && i >= hit) continue;
            if (repeats(flips, size, held, f)) hit = i;
        }
        return hit;
    }

    // can a press at tick t (released after len, 0 = kept) change the path?
    bool useful(std::vector<char> const& live, int t, int len, int gap) {
        int end = t + (len ? len + 2 : gap + 1);
        for (int i = std::max(0, t); i <= end; i++) {
            if (i >= static_cast<int>(live.size()) || live[i]) return true;
        }
        return false;
    }

    // ---- search, all on the hidden player ---------------------------------
    // 1) do nothing  2) one click, in the middle of the safe window
    // 3) steady rhythms when flying  4) tree search with adaptive timing
    struct Branch { std::vector<int> flips; int safe; float y, vy; char const* why; bool flight; };
    std::vector<Branch> branches;
    constexpr size_t MAX_BRANCHES = 3000;

    struct Eval { int got = 0, flags = 0; float y = 0.f, vy = 0.f, two = 0.f; bool stopped = false; };
    struct Cand { std::vector<int> flips; float y = 0.f, vy = 0.f, two = 0.f, vy2 = 0.f, x = 0.f; int slot = -1; unsigned stamp = 0; };
    unsigned liveStamp[bot::LIVE_SLOTS] = {}, liveWrites = 0; // who last wrote each saved state
    enum Phase { QUIET, SINGLE, RHYTHM, TREE };

    struct Search {
        bool active = false;
        Phase phase = QUIET;
        std::vector<std::vector<int>> list; // ready-made plans for the current phase
        size_t at = 0;
        std::vector<std::pair<std::vector<int>, bool>> window; // safe single clicks in a row
        int hold = 0; // single click pass: 0 = tap, 1 = keep holding
        std::vector<Cand> beam, next;
        std::vector<std::pair<int, std::vector<Cand>>> past; // earlier layers
        int choice = 0, tick = 0, seg = 12, fineUntil = 0;
        // states that died even when deciding every tick: tick, height, speed, held
        std::set<std::tuple<int, long, long, long, long, long, bool>> dead;
        // result, read by finish()
        std::vector<int> best;
        int life = -1, sims = 0, flySims = 0;
        bool blind = false, missed = false;
        GameObject* skipped = nullptr;
        int missTick = 0;
        int quietDeath = 0; // where doing nothing dies
        std::vector<char> quietLive; // ticks where a press could do something
        double spent = 0.0, budget = 500.0;
        std::deque<std::vector<int>> orbs; // clicks on orbs a plan passed through
        std::set<std::vector<int>> orbSeen;
    } q;

    bool flying(PlayerObject* p) { return p->m_isShip || p->m_isBird || p->m_isDart || p->m_isSwing; }

    // queue a click on each orb the last plan touched, to be tried first
    void queueOrbs(std::vector<int> const& flips) {
        for (int ring : predictRings()) {
            // every tick across the orb (only every other one until we get stuck)
            int const k = stepsPer240();
            for (int late = -3 * k; late <= 24 * k; late += (stuck >= 2 ? 1 : 2) * k) {
                int const t = ring + late;
                if (t < 0 || q.orbSeen.size() >= (stuck >= 2 ? 1600u : 600u)) continue;
                std::vector<int> f;
                for (int x : flips) if (x < t - 1) f.push_back(x);
                if (cur().held != (f.size() % 2 == 1)) f.push_back(t - 1); // let go first
                f.push_back(t);
                // a dash lasts only while held: try keeping it first
                if (predictDashAt(ring)) {
                    if (q.orbSeen.insert(f).second) q.orbs.push_back(f);
                    for (int len : {8, 16, 24, 32, 48, 64, 96}) {
                        auto g = f;
                        g.push_back(t + len * k);
                        if (q.orbSeen.insert(g).second) q.orbs.push_back(std::move(g));
                    }
                }
                f.push_back(t + 4 * k);
                if (q.orbSeen.insert(f).second) q.orbs.push_back(f);
            }
        }
    }

    // run one plan up to "end" ticks and remember it if it got furthest
    Eval eval(PlayLayer* pl, std::vector<int> const& flips, int end) {
        Eval e;
        path.clear();
        e.got = predictPlan(pl, end, flips, &e.y, &e.vy, &e.flags, &e.stopped);
        e.two = predictOther().x;
        int const miss = predictMissed();
        if (miss >= 0 && miss < e.got) e.got = miss;
        int const base = predictResumeTick(); // xs starts here after a resume
        int const known = knownDeath(flips, predictXs(), cur().held, base);
        if (known >= 0 && known < e.got) { e.got = known; e.stopped = false; }
        // ignored when stuck, so a wrong lesson can't block the only route
        if (stuck < 2) {
            int const learnt = lessons::hit(pl);
            if (learnt >= 0 && base + learnt < e.got) { e.got = base + learnt; e.stopped = false; }
        }
        if (branches.size() < MAX_BRANCHES)
            branches.push_back({flips, e.got, e.y, e.vy, predictWhy(), q.phase == TREE});
        q.sims++;
        showBranch(e.got < end && !e.stopped);
        if (e.got < horizon()) queueOrbs(flips);
        if (e.got > q.life) {
            q.life = e.got;
            q.best = flips;
            q.blind = e.stopped;
            q.missed = miss >= 0;
            q.skipped = predictMissedPortal();
            q.missTick = miss;
        }
        return e;
    }

    void take(std::vector<int> const& flips) {
        q.best = flips;
        q.life = horizon();
        q.blind = q.missed = false;
    }

    void begin(PlayLayer* pl) {
        q = Search();
        branches.clear();
        planStart = pl->m_gameState.m_levelTime;
        q.active = true;
        // one short hitch at most: play the best found and learn from dying
        q.budget = deepOn() ? 50.0 : 20.0;
        // dying over and over here (a frame perfect): search longer, up to 1 s
        if (stuck >= 2) q.budget = std::min(q.budget * 5.0 * stuck, 1000.0);
        clearSwarm(pl);
        // no new input first, then letting go, then the rest of the old plan
        q.list.push_back({});
        if (cur().held) q.list.push_back({0});
        std::vector<int> old;
        for (size_t i = cur().pos; i < cur().plan.size(); i++) old.push_back(std::max(0, cur().plan[i] - s.off));
        if (!old.empty()) q.list.push_back(old);
        std::vector<int> known;
        if (learned::flips(pl, g_side, cur().held, planStart, tickSec(), horizon(), known))
            q.list.insert(q.list.begin() + 1, known);
    }

    // single clicks, latest first, so we act as late as is comfortable
    void startSingle() {
        q.phase = SINGLE;
        q.list.clear();
        q.at = 0;
        q.window.clear();
        int const k = stepsPer240();
        int const last = std::min(q.quietDeath, horizon() - 1);
        for (int t = last; t >= std::max(0, last - 96 * k); t -= k) {
            std::vector<int> f;
            if (cur().held) { // let go, then press again
                if (t < 2 * k) continue;
                f = {t - 2 * k};
            }
            f.push_back(t);
            if (q.hold == 0) f.push_back(t + 4 * k);
            q.list.push_back(f);
        }
    }

    // the middle of a run of safe timings leaves the most room for error
    bool takeWindow() {
        if (q.window.empty()) return false;
        if (q.window.size() == 1) { // only one timing works
            auto const& f = q.window.front().first;
            int const press = f[f.size() - (q.hold == 0 ? 2 : 1)];
            framePerfects[g_side].push_back(planStart + press * tickSec());
        }
        std::vector<std::vector<int>> grounded;
        for (auto const& [f, ground] : q.window) if (ground) grounded.push_back(f);
        take(grounded.empty() ? q.window[q.window.size() / 2].first : grounded[grounded.size() / 2]);
        return true;
    }

    void startTree() {
        q.phase = TREE;
        q.beam = {Cand{}};
        q.next.clear();
        q.past.clear();
        q.at = 0;
        q.choice = q.tick = q.fineUntil = 0;
        q.seg = 12 * stepsPer240();
    }

    // steady tapping: how ship and wave fly level or climb a slope
    void startRhythm() {
        q.phase = RHYTHM;
        q.list.clear();
        q.at = 0;
        int const k = stepsPer240();
        for (int up : {6, 10, 16, 24}) {
            for (int down : {up, up / 2, up * 2}) {
                std::vector<int> f;
                bool held = cur().held;
                for (int t = 0; t < horizon(); t += (held ? up : down) * k) {
                    f.push_back(t);
                    held = !held;
                }
                q.list.push_back(f);
            }
        }
    }

    // pick the calmest survivor: fewest clicks, then closest to the middle
    void endTree() {
        std::vector<float> ys;
        for (auto const& c : q.beam) ys.push_back(c.y);
        std::sort(ys.begin(), ys.end());
        float const mid = ys[ys.size() / 2];
        auto cost = [mid](Cand const& c) { return c.flips.size() * 4.f + std::abs(c.y - mid) * 0.5f + std::abs(c.vy); };
        take(std::min_element(q.beam.begin(), q.beam.end(),
            [&](Cand const& a, Cand const& b) { return cost(a) < cost(b); })->flips);
    }

    bool layerDone() {
        int const k = stepsPer240();
        auto key = [](int tick, Cand const& c) {
            bool const down = cur().held != (c.flips.size() % 2 == 1);
            return std::make_tuple(tick, std::lround(c.y * 4.f), std::lround(c.vy * 2.f),
                std::lround(c.two * 4.f), std::lround(c.vy2 * 2.f), std::lround(c.x * 4.f), down);
        };
        // don't walk into a dead end again, or backing up one layer just rebuilds it
        int const nextTick = std::min(q.tick + q.seg, horizon());
        std::erase_if(q.next, [&](Cand const& c) { return q.dead.count(key(nextTick, c)) > 0; });
        if (q.next.empty()) { // every branch died
            bool const fine = q.seg == 1;
            if (fine) for (auto const& c : q.beam) q.dead.insert(key(q.tick, c));
            if (q.seg > 1) { // go back a little and decide every tick
                q.fineUntil = q.tick + 48 * k;
                int const target = q.tick - 48 * k;
                while (q.past.size() > 1 && q.past.back().first > target) q.past.pop_back();
                q.seg = 1;
            }
            if (q.past.empty()) {
                if (q.tick > 0 || fine) return true; // nothing left to try
                q.at = 0;
                return false;
            }
            q.tick = q.past.back().first;
            q.beam = std::move(q.past.back().second);
            q.past.pop_back();
            q.at = 0;
            return false;
        }
        // same height and speed: keep the one with fewer clicks
        std::map<std::tuple<long, long, long, long, long, bool>, size_t> cells;
        std::vector<Cand> uniq;
        // flight gaps are decided by fractions of a unit: don't merge as much
        auto const p = subject(PlayLayer::get());
        float const cell = q.seg == 1 || stuck >= 2 || flying(p) ? 0.25f : 1.f;
        for (auto& c : q.next) {
            bool const down = cur().held != (c.flips.size() % 2 == 1);
            auto [it, fresh] = cells.try_emplace({std::lround(c.y / cell), std::lround(c.vy * 2.f),
                std::lround(c.two / cell), std::lround(c.vy2 * 2.f), std::lround(c.x * 4.f), down}, uniq.size());
            if (fresh) uniq.push_back(std::move(c));
            else if (c.flips.size() < uniq[it->second].flips.size()) uniq[it->second] = std::move(c);
        }
        std::sort(uniq.begin(), uniq.end(), [](Cand const& a, Cand const& b) { return a.y < b.y; });
        size_t const n = uniq.size(), w = (deepOn() ? 64 : 32) * (stuck >= 2 ? 3 : 1);
        q.past.emplace_back(q.tick, std::move(q.beam));
        q.beam.clear();
        for (size_t i = 0; i < std::min(n, w); i++)
            q.beam.push_back(std::move(uniq[n <= w ? i : i * (n - 1) / (w - 1)]));
        q.next.clear();
        q.at = 0;
        q.tick = std::min(q.tick + q.seg, horizon());
        if (q.tick >= horizon()) { endTree(); return true; }
        if (q.tick >= q.fineUntil) q.seg = 12 * k;
        return false;
    }

    // one simulation; true when the search is over
    bool advance(PlayLayer* pl) {
        // orbs first, once we know that doing nothing is not enough
        if (q.phase != QUIET && !q.orbs.empty()) {
            auto const flips = q.orbs.front();
            q.orbs.pop_front();
            Eval e = eval(pl, flips, horizon());
            if (e.got < horizon()) return false;
            take(flips);
            return true;
        }
        if (q.phase == TREE) {
            if (q.at >= q.beam.size()) return layerDone();
            Cand const& parent = q.beam[q.at];
            Cand c{parent.flips};
            if (q.choice == 1) c.flips.push_back(q.tick); // choice 0 = leave the button alone
            int const end = std::min(q.tick + q.seg, horizon());
            // carry on from the parent's saved state instead of replaying from now.
            // Exact replays when stuck, and in one-button dual (a state holds one player)
            bool const reuse = stuck < 2 && !(pl->m_gameState.m_isDualMode && !s.split);
            int save = -1;
            if (reuse) {
                bool const fresh = parent.slot >= 0
                    && liveStamp[parent.slot - bot::LIVE_SLOT_FIRST] == parent.stamp;
                save = bot::LIVE_SLOT_FIRST + static_cast<int>(liveWrites % bot::LIVE_SLOTS);
                predictResume(fresh ? parent.slot : -1, save);
            }
            Eval e = eval(pl, c.flips, end);
            if (reuse && predictSaved()) {
                c.slot = save;
                c.stamp = liveStamp[save - bot::LIVE_SLOT_FIRST] = ++liveWrites;
            }
            c.x = predictXs().empty() ? 0.f : predictXs().back();
            c.y = e.y;
            c.vy = e.vy;
            c.two = predictOther().x; // dual: both players must match to be twins
            c.vy2 = predictOther().y;
            if (e.stopped && e.got >= q.life) { q.best = c.flips; q.blind = true; return true; }
            if (e.got >= end) q.next.push_back(std::move(c));
            if (++q.choice > 1) { q.choice = 0; q.at++; }
            return false;
        }
        if (q.at >= q.list.size()) { // phase finished
            // flying: a dozen rhythms are far cheaper than every single-click timing
            if (q.phase == QUIET) { if (flying(subject(pl)) || (!s.split && pl->m_gameState.m_isDualMode && pl->m_player2 && flying(pl->m_player2))) startRhythm(); else startSingle(); return false; }
            if (q.phase == RHYTHM) { startSingle(); return false; }
            if (q.phase == SINGLE) {
                if (takeWindow()) return true;
                if (++q.hold < 2) { startSingle(); return false; }
                startTree();
                return false;
            }
            startTree();
            return false;
        }
        auto const flips = q.list[q.at++];
        // a press in open air does nothing: same as not clicking, which already died
        if (q.phase == SINGLE && !cur().held &&
            !useful(q.quietLive, flips[0] - 1, q.hold == 0 ? 4 * stepsPer240() : 0, horizon())) {
            return takeWindow();
        }
        Eval e = eval(pl, flips, horizon());
        if (q.phase == QUIET && q.at == 1) q.quietLive = predictLive();
        // cube in mid-air that dies before landing or touching an orb: no click
        // can change that, so don't burn thousands of simulations on it
        if (q.phase == QUIET && q.at == 1 && !e.stopped && e.got < horizon() && !subject(pl)->m_isOnGround) {
            auto const& live = predictLive();
            int const n = std::min<int>(e.got + 1, live.size());
            if (std::none_of(live.begin(), live.begin() + n, [](char c) { return c != 0; })) return true;
        }
        bool const safe = e.got >= horizon() || (e.stopped && e.got >= horizon() / 2);
        if (q.phase == SINGLE) {
            if (safe) q.window.push_back({flips, (e.flags & 2) != 0});
            else if (takeWindow()) return true; // reached the edge of the window
            return false;
        }
        if (q.phase == QUIET && q.at == 1) q.quietDeath = e.got;
        if (!safe) return false;
        q.best = flips;
        q.life = std::min(e.got, horizon());
        q.blind = e.stopped;
        q.missed = false;
        return true;
    }

    // what the simulation expected from the chosen plan
    std::vector<float> planX, planY, planY2;
    std::vector<float> realY, realY2; // heights really reached since this plan started
    std::string planFlips;
    int planLife = 0, prevLife = 0, prevAfter = 0;
    std::string deathLog;
    // recon: the real player's last physics steps
    struct Tick { float x, y; double vy; bool ground, flip, hold; int k; float px, py, pvy; int pstate; };
    std::vector<float> planVy;
    std::vector<int> planState;
    std::deque<Tick> hist;
    float lastLoggedX = -1e9f;
    constexpr int MAX_LOGGED = 6; // different death spots, so the log stays pasteable

    char const* modeOf(PlayerObject* p) {
        return p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball" : p->m_isDart ? "wave"
            : p->m_isRobot ? "robot" : p->m_isSpider ? "spider" : p->m_isSwing ? "swing" : "cube";
    }

    std::string clickText(std::vector<int> const& flips) {
        if (flips.empty()) return " none";
        std::string out;
        for (int f : flips) out += fmt::format(" {}", f);
        return out;
    }

    // what the search behind the current plan saw, and the one behind the last jump
    std::string searchText, takeoffText;

    std::string recon(PlayLayer* pl, PlayerObject* p, GameObject* killer) {
        std::string out = fmt::format(
            "\n=== DEATH x {:.5f} y {:.5f} | {} | speed {} size {} gravity {} | yvel {:.5f}\n"
            "state: ground {} flipped {} holding {} buffered {} ringJump {} slope {} dashing {} left {} dual {}\n",
            p->getPositionX(), p->getPositionY(), modeOf(p), p->m_playerSpeed, p->m_vehicleSize, p->m_gravityMod,
            static_cast<double>(p->m_yVelocity), p->m_isOnGround, p->m_isUpsideDown, jumpinput::holding(p),
            p->m_jumpBuffered, p->m_stateRingJump, p->m_isOnSlope, p->m_isDashing, p->m_isGoingLeft,
            pl->m_gameState.m_isDualMode);
        if (killer) out += fmt::format("killer: id {} dx {:.5f} dy {:.5f}\n", killer->m_objectID,
            killer->getPositionX() - p->getPositionX(), killer->getPositionY() - p->getPositionY());
        out += fmt::format("plan: clicks{} | predicted safe {}/{} | branches {} | known deaths {}\n",
            clickText(s.lane[pl->m_player2 == p && s.split ? 1 : 0].plan), planLife, horizon(), s.sims, fails.size());

        out += "ticks, oldest first. k = tick of the plan in use | REAL x y yvel ground flip hold | SIM x y yvel ground flip\n";
        bool marked = false;
        for (auto const& h : hist) {
            out += fmt::format("{} | {:.5f} {:.5f} {:.5f} {}{}{}", h.k, h.x, h.y, h.vy, +h.ground, +h.flip, +h.hold);
            if (h.pstate < 0) { out += " | -\n"; continue; }
            out += fmt::format(" | {:.5f} {:.5f} {:.5f} {}{}", h.px, h.py, h.pvy, h.pstate & 1, (h.pstate >> 1) & 1);
            if (!marked && (std::abs(h.py - h.y) > 1.f || std::abs(h.px - h.x) > 1.f)) {
                out += "  <-- FIRST MISMATCH";
                marked = true;
            }
            out += "\n";
        }

        std::map<std::string, int> stops;
        std::vector<Branch const*> tried;
        for (auto const& br : branches) {
            tried.push_back(&br);
            stops[br.safe >= horizon() ? "survived" : br.why[0] ? br.why : "died"]++;
        }
        std::stable_sort(tried.begin(), tried.end(), [](auto a, auto b) { return a->safe > b->safe; });
        out += fmt::format("branches in last search: {} |", tried.size());
        for (auto const& [why, n] : stops) out += fmt::format(" {}={}", why, n);
        out += "\n";
        for (size_t i = 0; i < std::min<size_t>(tried.size(), 30); i++) {
            auto const& br = *tried[i];
            out += fmt::format("  {} safe {} endY {:.5f} yvel {:.5f} '{}' clicks{}\n",
                br.flight ? "F" : "C", br.safe, br.y, br.vy, br.why, clickText(br.flips));
        }

        out += "search behind the last jump: " + (takeoffText.empty() ? std::string("none\n") : takeoffText);
        out += "nearby objects (id type dx dy width height):\n";
        int listed = 0;
        std::vector<std::pair<float, GameObject*>> around;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || obj->m_objectType == GameObjectType::Decoration) continue;
            around.emplace_back(std::hypot(obj->getPositionX() - p->getPositionX(), obj->getPositionY() - p->getPositionY()), obj);
        }
        std::sort(around.begin(), around.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (auto const& [dist, obj] : around) {
            float dx = obj->getPositionX() - p->getPositionX(), dy = obj->getPositionY() - p->getPositionY();
            if (std::abs(dx) > 150.f || std::abs(dy) > 200.f) continue;
            auto r = obj->getObjectRect();
            std::string speed;
            for (auto const& m : moving) {
                if (m.obj == obj) speed = fmt::format(" moving {:.5f} {:.5f}", m.vel.x, m.vel.y);
            }
            out += fmt::format("  {} {} {:.5f} {:.5f} {:.5f} {:.5f}{}\n", obj->m_objectID,
                static_cast<int>(obj->m_objectType), dx, dy, r.size.width, r.size.height, speed);
            if (++listed >= 40) break;
        }
        return out;
    }
    int logged = 0;
    std::string summary() {
        std::vector<Branch const*> tried;
        for (auto const& br : branches) tried.push_back(&br);
        std::stable_sort(tried.begin(), tried.end(), [](auto a, auto b) { return a->safe > b->safe; });
        std::string out = fmt::format("chosen safe {}/{} | branches {} | clicks{}\n",
            q.life, horizon(), tried.size(), clickText(q.best));
        for (size_t i = 0; i < std::min<size_t>(tried.size(), 10); i++) {
            auto const& br = *tried[i];
            out += fmt::format("  safe {} '{}' clicks{}\n", br.safe, br.why, clickText(br.flips));
        }
        return out;
    }

    void finish() {
        if (g_side == 0) {
            prevLife = planLife; // for the death log
            prevAfter = s.off;
        }
        // only give up on a portal once it is too close to reach. Farther
        // ones get another try at the next check
        if (q.missed && q.skipped && q.missTick < 60 * stepsPer240()) predictIgnore(q.skipped);
        searchText = summary();
        Lane& lane = cur();
        lane.plan = q.best;
        lane.life = q.life;
        lane.blind = q.blind;
        lane.pos = 0;
        s.sims = (g_side ? s.sims : 0) + q.sims + q.flySims;
        s.ms = (g_side ? s.ms : 0.0) + q.spent;
        // run the chosen plan once more and keep its positions
        auto pl = PlayLayer::get();
        if (pl) {
            bool stopped = false;
            path.clear();
            int const got = predictPlan(pl, horizon(), lane.plan, nullptr, nullptr, nullptr, &stopped);
            // takeWindow() can pick a timing that was only safe up to something
            // unknown, so don't call it fully safe (or checkpoint on it)
            lane.life = std::min(lane.life, got);
            lane.blind = lane.blind || stopped;
            if (swarm) {
                drawPath(path, ccc4f(1.f, 0.9f, 0.1f, 1.f), 1.f);
                drawPath(predictPath2(), ccc4f(0.2f, 0.9f, 1.f, 1.f), 1.f);
            }
            if (g_side == 0) { // the log follows player 1
                planLife = got;
                planX = predictXs();
                planY = predictYs();
                planVy = predictVys();
                planState = predictStates();
                planY2 = predictYs2();
                planFlips.clear();
                for (int t : lane.plan) planFlips += fmt::format(" {}", t);
                realY.clear();
                realY2.clear();
            }
        }
        // 2-player dual: now search player 2, the level stays frozen
        if (s.split && g_side == 0 && pl && bot::split(pl)) {
            g_side = 1;
            begin(pl);
            return;
        }
        q.active = false;
        s.worst = std::max(s.worst, s.ms);
        s.off = 0;
        s.life = s.lane[0].life;
        s.blind = s.lane[0].blind;
        if (s.split) {
            s.life = std::min(s.life, s.lane[1].life);
            s.blind = s.blind || s.lane[1].blind;
        }
        g_side = 0;
    }

    // start a check: one search, or one per player in 2-player dual
    void startCheck(PlayLayer* pl) {
        g_side = 0;
        s.split = bot::split(pl);
        if (s.split) s.lane[1].held = jumpinput::holding(pl->m_player2);
        else s.lane[1] = Lane();
        begin(pl);
    }

    // works for about `slice` milliseconds, then returns
    void step(PlayLayer* pl, double slice) {
        using clock = std::chrono::steady_clock;
        auto t0 = clock::now();
        auto used = [&] { return std::chrono::duration<double, std::milli>(clock::now() - t0).count(); };
        bool done = false;
        while (!done && used() < slice) {
            done = advance(pl) || q.spent + used() >= q.budget;
            // don't freeze for seconds chasing a perfect path: after 150 ms,
            // one that is safe for 3/4 of the look-ahead is good enough
            if (stuck < 2 && q.life >= horizon() * 3 / 4 && q.spent + used() >= 150.0) done = true;
        }
        q.spent += used();
        if (done) finish(); // out of time: the plan that got furthest is used
    }

    // runs inside the player 1 update, before the physics step
    void tick(PlayLayer* pl) {
        bool const two = s.split && bot::split(pl);
        for (int side = 0; side < (two ? 2 : 1); side++) {
            Lane& lane = s.lane[side];
            auto p = side ? pl->m_player2 : pl->m_player1;
            while (lane.pos < lane.plan.size() && lane.plan[lane.pos] <= s.off) {
                lane.held = !lane.held;
                clicksMade[side].push_back({planStart + s.off * tickSec(), lane.held});
                if (lane.held && p->m_isOnGround)
                    takeoffText = fmt::format("P{} x {:.5f} tick {} | ", side + 1, p->getPositionX(), s.off) + searchText;
                if (two) jumpinput::setSide(pl, side, lane.held);
                else jumpinput::setHold(pl, lane.held);
                lane.pos++;
            }
        }
        s.off++;
    }

    // auto checkpoints
    double spot = 0.0; // latest death (level time) since progress
    float lastSave = 0.f; // last checkpoint x
    int same = 0;                     // deaths without progress
    void* startAt = nullptr; // start position the memory below belongs to
    std::vector<CheckpointObject*> mine; // checkpoints the bot placed

    int updatesPerFrame() {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_isPracticeMode || pl->m_isPaused || !bot::isOn()) return 1;
        return bot::speed();
    }
}

namespace bot {
    std::vector<Mover> const& movers() { return moving; }
    std::string learnFloor(PlayerObject* p) {
        std::string found;
        auto const me = p->getObjectRect();
        for (auto obj : close) {
            if (obj->m_objectType != GameObjectType::Solid || obj->m_isGroupDisabled) continue;
            auto const r = obj->getObjectRect();
            float const gap = p->m_isUpsideDown ? r.getMinY() - me.getMaxY() : me.getMinY() - r.getMaxY();
            if (std::abs(gap) > 3.f || me.getMaxX() <= r.getMinX() || me.getMinX() >= r.getMaxX()) continue;
            if (trackCount < MAX_TRACK && tracks[obj].insert_or_assign(nowKey, obj->getPosition()).second) trackCount++;
            predictWatchFloor(obj);
            found += fmt::format(" id {} groups {}", obj->m_objectID, static_cast<int>(obj->m_groupCount));
        }
        return found;
    }
    void lookForMovers(PlayLayer* pl) { findMovers(pl); }
    bool isMover(GameObject* obj) { return movingSet.count(obj) > 0; }
    CCPoint shift(Mover const& m, float, int ticks) {
        CCPoint then;
        int const key = nowKey + static_cast<int>(std::lround(ticks * stepDt * 4.f));
        float tx, ty;
        bool off;
        if (recorder::at(m.obj, key, tx, ty, off)) {
            auto at = m.obj->getPosition();
            return {tx - at.x, ty - at.y};
        }
        if (recorded(m.obj, key, then)) {
            auto at = m.obj->getPosition();
            return {then.x - at.x, then.y - at.y};
        }
        // past the end of the record: carry on from where the record stops, at
        // the speed it had there, not at the speed it has now
        if (auto t = tracks.find(m.obj); t != tracks.end() && t->second.size() > 1) {
            auto const last = std::prev(t->second.end());
            if (key > last->first && last->first > nowKey) {
                auto first = std::prev(last);
                while (first != t->second.begin() && last->first - first->first < 8) --first;
                float const span = static_cast<float>(last->first - first->first);
                float const more = static_cast<float>(std::min(key - last->first, 96));
                auto const at = m.obj->getPosition();
                return {last->second.x + (last->second.x - first->second.x) / span * more - at.x,
                        last->second.y + (last->second.y - first->second.y) / span * more - at.y};
            }
        }
        float sec = std::min(ticks * stepDt / 60.f, 0.4f); // unknown: assume it keeps its speed for a bit
        return {m.vel.x * sec, m.vel.y * sec};
    }
    bool offAt(GameObject* obj, int ticks) {
        float x, y;
        bool off;
        int const key = nowKey + static_cast<int>(std::lround(ticks * stepDt * 4.f));
        return recorder::at(obj, key, x, y, off) ? off : obj->m_isGroupDisabled;
    }
    bool known(Mover const& m, int ticks) {
        if (recorder::changes(m.obj)) return true;
        CCPoint p;
        return ticks * stepDt / 60.f <= 1.5f ||
            recorded(m.obj, nowKey + static_cast<int>(std::lround(ticks * stepDt * 4.f)), p);
    }
    std::vector<GameObject*> const& triggers() { return trig; }
    std::vector<CCPoint>* trace() {
        if (auto t = tree::trace()) return t;
        return swarm && q.active ? &path : nullptr;
    }
    char const* methodText() { return trialOn() ? "Method: Trial & Error" : "Method: Simulate"; }
    void toggleMethod() {
        if (s.on || brute::isOn()) toggle(); // switch the running bot off first
        Mod::get()->setSavedValue<bool>("bot-trial", !trialOn());
    }
    char const* swarmText() { return swarmOn() ? "Swarm View: ON" : "Swarm View: OFF"; }
    void toggleSwarm() {
        Mod::get()->setSavedValue<bool>("bot-swarm", !swarmOn());
        clearSwarm(PlayLayer::get());
    }
    int side() { return tree::isOn() ? tree::side() : g_side; }
    int tickScale() { return stepsPer240(); }
    double stepSeconds() { return tickSec(); }
    void resume(PlayLayer* pl) {
        s = State();
        s.lane[0].held = jumpinput::holding(pl->m_player1);
        s.off = REPLAN * stepsPer240(); // search right away
        s.on = true;
        q.active = false;
        g_side = 0;
        for (auto& c : clicksMade) c.clear();
        fails.clear(); // recorded before the rescue, they no longer line up
        stuck = same = 0;
        spot = 0.0;
        lastSave = 0.f;
        mine.clear();
    }
    bool framePerfect(double time, bool player2) {
        for (double t : framePerfects[player2 ? 1 : 0]) {
            if (std::abs(t - time) < tickSec() * 0.6) return true;
        }
        return false;
    }
    bool isOn() { return s.on || brute::isOn(); }
    char const* text() { return s.on || brute::isOn() || tree::rescuing() ? "Live Bot: ON" : "Live Bot: OFF"; }
    char const* boostText() {
        return Mod::get()->getSavedValue<bool>("bot-boost", false) ? "Deep Search: ON" : "Deep Search: OFF";
    }
    void toggleBoost() {
        Mod::get()->setSavedValue<bool>("bot-boost", !Mod::get()->getSavedValue<bool>("bot-boost", false));
    }
    int speed() { return std::clamp(Mod::get()->getSavedValue<int>("speed", 1), 1, 20); }
    void setSpeed(int v) { Mod::get()->setSavedValue<int>("speed", std::clamp(v, 1, 20)); }

    char const* spreadText() { return spreadOn() ? "Spread Search: ON" : "Spread Search: OFF"; }
    void toggleSpread() { Mod::get()->setSavedValue<bool>("bot-spread", !spreadOn()); }

    void toggle() {
        // tapping Live Bot during a rescue switches everything off
        if (tree::rescuing()) return tree::toggle();
        if (tree::isOn()) tree::toggle();
        // noclip is on while recording, so no bot may start then
        if (!isOn() && recorder::busy()) {
            Notification::create("Stop recording first", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        if (trialOn() || brute::isOn()) return brute::toggle();
        q.active = false;
        forgetMovers();
        auto pl = PlayLayer::get();
        if (s.on) {
            s.on = false;
            if (pl) {
                jumpinput::setHold(pl, false);
                if (split(pl)) jumpinput::setSide(pl, 1, false);
            }
            return;
        }
        if (!pl || !pl->m_isPracticeMode) {
            Notification::create("Start practice mode first", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        if (pl->m_level && pl->m_level->isPlatformer()) {
            Notification::create("Platformer levels are not supported", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        s = State();
        g_side = 0;
        // movement recorded earlier stays valid unless the start position changed
        if (startAt != static_cast<void*>(pl->m_startPosObject)) {
            tracks.clear();
            trackCount = 0;
        }
        rescueAt = 0.0;
        rescueCount = 0;
        for (auto& c : clicksMade) c.clear();
        for (auto& f : framePerfects) f.clear();
        fails.clear();
        stuck = 0;
        spot = 0.0;
        same = 0;
        mine.clear();
        lastSave = 0.f;
        startAt = pl->m_startPosObject;
        s.lane[0].held = jumpinput::holding(pl->m_player1);
        s.on = true;
        Notification::create("Bot on", NotificationIcon::Success, 1.f)->show();
    }
}

class $modify(BotPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (pl && pl->m_player1 == this && dt > 0.f) stepDt = dt;
        if (s.on && pl && pl->m_isPracticeMode && pl->m_player1 == this && dt > 0.f && !m_isDead) tick(pl);
        PlayerObject::update(dt);
        if (s.on && pl && pl->m_player1 == this && dt > 0.f) {
            size_t const k = static_cast<size_t>(std::max(0, s.off));
            bool const have = k < planX.size() && k < planY.size() && k < planVy.size() && k < planState.size();
            hist.push_back({getPositionX(), getPositionY(), static_cast<double>(m_yVelocity),
                static_cast<bool>(m_isOnGround), static_cast<bool>(m_isUpsideDown), jumpinput::holding(this),
                s.off, have ? planX[k] : 0.f, have ? planY[k] : 0.f, have ? planVy[k] : 0.f, have ? planState[k] : -1});
            if (hist.size() > 120) hist.pop_front();
        }
        // remember where both players really went, to compare on death
        if (s.on && pl && dt > 0.f) {
            if (pl->m_player1 == this && realY.size() < 480) realY.push_back(getPositionY());
            if (pl->m_player2 == this && pl->m_gameState.m_isDualMode && realY2.size() < 480) realY2.push_back(getPositionY());
        }
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    // remember what killed us
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        bool alive = m_player1 && !m_player1->m_isDead;
        PlayLayer::destroyPlayer(player, obj);
        if (!s.on || !alive || (player != m_player1 && player != m_player2) || !player->m_isDead) return;
        float x = player->getPositionX();
        double const died = planStart + s.off * tickSec();
        if (Mod::get()->getSettingValue<bool>("drift-logger") && logged < MAX_LOGGED && m_objects && std::abs(x - lastLoggedX) > 1.f) {
            deathLog += recon(this, player, obj);
            lastLoggedX = x;
            logged++;
        }
        if (fails.size() >= 300) fails.erase(fails.begin());
        int const side = bot::split(this) && player == m_player2 ? 1 : 0;
        fails.push_back({clicksMade[side], died, side});
        if (s.off < s.lane[side].life) lessons::add(this, player, obj); // the sim said this was safe
        if (died > spot + 0.1) { spot = died; same = 0; stuck = 0; }
        else stuck++;
        // otherwise just respawn and try again, avoiding recorded deaths
        if (!hybridOn() || stuck < RESCUE_AFTER) return;
        if (died > rescueAt + 0.5) rescueCount = 0;
        rescueAt = std::max(rescueAt, died);
        rescueCount = std::min(rescueCount + 1, 6);
        // the last rescue from here wasn't enough: start one checkpoint earlier
        if (rescueCount > 1 && m_checkpointArray && m_checkpointArray->count() > 1) {
            this->removeCheckpoint(false);
            mine.clear();
            lastSave = 0.f;
        }
        jumpinput::setHold(this, false);
        if (bot::split(this)) jumpinput::setSide(this, 1, false);
        s.on = false; // the tree search calls bot::resume when it is done
        q.active = false;
        tree::rescue(this, died, rescueCount);
    }

    void resetLevel() {
        // crash guard: the game can be left holding a freed pending checkpoint and
        // crashes removing it here. The bot places its own, so just forget it
        if (s.on) {
            for (auto p : {m_player1, m_player2}) {
                if (p) p->m_pendingCheckpoint = nullptr;
            }
        }
        PlayLayer::resetLevel();
        // start position switched: recorded times and deaths belong to another run
        if (s.on && startAt != static_cast<void*>(m_startPosObject)) {
            startAt = m_startPosObject;
            tracks.clear();
            trackCount = 0;
            for (auto& c : clicksMade) c.clear();
            for (auto& f : framePerfects) f.clear();
            fails.clear();
            mine.clear();
            spot = 0.0;
            same = 0;
            lastSave = 0.f;
        }
        // clicks after the respawn point never happened
        double const now = m_gameState.m_levelTime - tickSec() * 0.5;
        for (auto& c : clicksMade) {
            while (!c.empty() && c.back().t >= now) c.pop_back();
            if (!c.empty() && c.back().down) c.push_back({now - tickSec(), false, true}); // the respawn lets go
        }
        for (auto& f : framePerfects) std::erase_if(f, [now](double t) { return t >= now; });
        q.active = false;
        forgetMovers();
        planX.clear(); // the last life's prediction no longer applies
        planY.clear();
        planY2.clear();
        planVy.clear();
        planState.clear();
        realY.clear();
        realY2.clear();
        planFlips.clear();
        hist.clear();
        takeoffText.clear();
        if (swarm) swarm->clear();
        if (!s.on) return;
        jumpinput::setHold(this, false);
        if (bot::split(this)) jumpinput::setSide(this, 1, false);
        s.lane[0] = s.lane[1] = Lane();
        s.split = false;
        g_side = 0;
        s.blind = false;
        s.off = REPLAN * stepsPer240();
    }

    void onQuit() {
        swarm = nullptr;
        s.on = false;
        for (auto& f : framePerfects) f.clear();
        q.active = false;
        forgetMovers();
        fixedObjs.clear();
        groupedObjs.clear();
        indexed = nullptr;
        tracks.clear();
        trackCount = 0;
        mine.clear();
        if (!deathLog.empty()) {
            (void)utils::file::writeString((Mod::get()->getSaveDir() / "bot-log.txt").string(), deathLog);
            copyOnQuit(deathLog);
            Notification::create("Bot death log copied", NotificationIcon::Success, 2.f)->show();
            deathLog.clear();
            logged = 0;
            lastLoggedX = -1e9f;
        }
        planX.clear();
        planY.clear();
        PlayLayer::onQuit();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& label = m_fields->label;
        // left practice mode: stop the bot, like trial and error does
        if (s.on && !m_isPracticeMode) {
            s.on = false;
            q.active = false;
            forgetMovers();
            jumpinput::setHold(this, false);
            if (bot::split(this)) jumpinput::setSide(this, 1, false);
        }
        if (s.on && !q.active) findMovers(this);
        // check much more often when something nearby is moving
        int const replan = REPLAN * stepsPer240();
        bool const comfy = s.life >= horizon() * 3 / 4;
        int due = anyHot ? replan / 4 : comfy ? replan : replan / 2;
        // a path that dies soon must be rechecked well before it does
        if (!comfy) due = std::min(due, std::max(4, s.life / 3));
        // unknown ahead: look again once we reach it, but never more than every 12 ticks
        if (s.blind) due = std::min(due, std::max(replan / 4, s.life));
        // entering or leaving 2-player dual needs a new check right away
        if (s.split != bot::split(this)) due = 0;
        if (s.on && m_isPracticeMode && !m_player1->m_isDead && !q.active && s.off >= due) {
            startCheck(this);
        }
        // checkpoint after a stretch the bot can see is safe
        if (s.on && !q.active && m_isPracticeMode && !m_player1->m_isDead && s.life >= horizon() && !s.blind) {
            float x = m_player1->getPositionX();
            if (lastSave == 0.f || std::abs(x - lastSave) > 1200.f) lastSave = x;
            if (std::abs(x - lastSave) > 600.f && m_player1->m_isOnGround) {
                mine.push_back(this->markCheckpoint());
                learned::keep(this);
                lastSave = x;
            }
        }
        if (!label) {
            if (!s.on) return;
            label = CCLabelBMFont::create("", "chatFont.fnt");
            label->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            label->setPosition({win.width / 2, win.height - 45.f});
            this->addChild(label, 1000);
        }
        label->setVisible(s.on);
        if (s.on) label->setString(fmt::format(
            "Bot: {} branches, safe for {}/{} ticks, {} deaths known\nsearch {:.0f} ms (worst {:.0f}), {:.2f} ms per branch, {} movers",
            s.sims, s.life, horizon(), fails.size(), s.ms, s.worst, s.ms / std::max(1, s.sims), moving.size()).c_str());
    }
};

// hold the level still while a search is running
class $modify(BotHold, GJBaseGameLayer) {
    void update(float dt) {
        if (s.on && q.active && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) return;
        GJBaseGameLayer::update(dt);
    }
};

// Speed: run several normal game updates per frame instead of one huge one, so
// a checkpoint can be placed within a few ticks of the end of a segment.
class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        // finish the check within this frame, then let the level run.
        // (a 2-player dual runs one short search per player)
        auto pl = PlayLayer::get();
        if (s.on && pl && !pl->m_isPaused) {
            while (q.active) step(pl, q.budget);
        }
        int n = updatesPerFrame();
        if (n <= 1) {
            CCScheduler::update(dt);
            return;
        }
        bool botRun = s.on;
        auto t0 = std::chrono::steady_clock::now();
        float d = std::min(dt, 1.f / 30.f);
        for (int i = 0; i < n; i++) {
            CCScheduler::update(d);
            if (updatesPerFrame() <= 1 || (botRun && !s.on) || q.active) break;
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(60)) break;
        }
    }
};


#ifdef GEODE_IS_ANDROID
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <link.h>
#include <cstring>

using namespace geode::prelude;

// Recon: saves the machine code of the game's physics and collision functions.
// Functions the mod (or any mod) hooks have their first few bytes replaced.
namespace {
struct Image { uintptr_t base = 0; ElfW(Phdr) const* ph = nullptr; int n = 0; char const* want; };

int findImage(dl_phdr_info* info, size_t, void* data) {
    auto img = static_cast<Image*>(data);
    if (!info->dlpi_name || !std::strstr(info->dlpi_name, img->want)) return 0;
    img->base = info->dlpi_addr;
    img->ph = info->dlpi_phdr;
    img->n = info->dlpi_phnum;
    return 1;
}

// calls f(mangled name, address, size) for every exported function
template <class F>
bool forEachFunction(char const* lib, F&& f) {
    Image img;
    img.want = lib;
    if (!dl_iterate_phdr(findImage, &img)) return false;
    ElfW(Dyn) const* dyn = nullptr;
    for (int i = 0; i < img.n; i++)
        if (img.ph[i].p_type == PT_DYNAMIC)
            dyn = reinterpret_cast<ElfW(Dyn) const*>(img.base + img.ph[i].p_vaddr);
    if (!dyn) return false;
    // Android leaves these as offsets, desktop Linux makes them addresses
    auto at = [&](uintptr_t p) { return p < img.base ? img.base + p : p; };
    ElfW(Sym) const* syms = nullptr;
    char const* strs = nullptr;
    uint32_t const* gnu = nullptr;
    uint32_t const* sysv = nullptr;
    for (; dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag == DT_SYMTAB) syms = reinterpret_cast<ElfW(Sym) const*>(at(dyn->d_un.d_ptr));
        if (dyn->d_tag == DT_STRTAB) strs = reinterpret_cast<char const*>(at(dyn->d_un.d_ptr));
        if (dyn->d_tag == DT_GNU_HASH) gnu = reinterpret_cast<uint32_t const*>(at(dyn->d_un.d_ptr));
        if (dyn->d_tag == DT_HASH) sysv = reinterpret_cast<uint32_t const*>(at(dyn->d_un.d_ptr));
    }
    if (!syms || !strs) return false;
    uint32_t count = 0;
    if (sysv) count = sysv[1];
    else if (gnu) {
        uint32_t const buckets = gnu[0], first = gnu[1], bloom = gnu[2];
        auto bucket = reinterpret_cast<uint32_t const*>(reinterpret_cast<ElfW(Addr) const*>(gnu + 4) + bloom);
        auto chain = bucket + buckets;
        uint32_t last = 0;
        for (uint32_t i = 0; i < buckets; i++) if (bucket[i] > last) last = bucket[i];
        if (last >= first) {
            while (!(chain[last - first] & 1)) last++;
            count = last + 1;
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        auto const& s = syms[i];
        if ((s.st_info & 0xf) != STT_FUNC || !s.st_value || !s.st_size) continue;
        f(strs + s.st_name, img.base + s.st_value, static_cast<size_t>(s.st_size));
    }
    return count > 0;
}

    bool wanted(char const* name) {
        for (auto key : {"12PlayerObject", "15GJBaseGameLayer", "9PlayLayer", "10GameObject",
                         "18EnhancedGameObject", "10RingObject", "16PlayerCheckpoint"}) {
            if (std::strstr(name, key)) return true;
        }
        return false;
    }

    void dumpGame() {
        std::string out = fmt::format("gd {} {}\n", Loader::get()->getGameVersion(), GEODE_PLATFORM_NAME);
        int found = 0;
        bool ok = forEachFunction("libcocos2dcpp.so", [&](char const* name, uintptr_t addr, size_t size) {
            if (!wanted(name) || size > 0x20000) return;
            out += fmt::format("F {} {:x} {}\n", name, addr, size);
            auto bytes = reinterpret_cast<unsigned char const*>(addr);
            static char const hex[] = "0123456789abcdef";
            for (size_t i = 0; i < size; i++) {
                out += hex[bytes[i] >> 4];
                out += hex[bytes[i] & 15];
            }
            out += '\n';
            found++;
        });
        auto file = Mod::get()->getSaveDir() / "game-dump.txt";
        bool saved = ok && found && utils::file::writeString(file.string(), out).isOk();
        Notification::create(saved ? fmt::format("Dumped {} functions", found) : std::string("Game dump failed"),
            saved ? NotificationIcon::Success : NotificationIcon::Error, 3.f)->show();
        log::info("game dump: {} functions, {}", found, file);
    }
}

class $modify(DumpMenu, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        static bool done = false;
        if (!done && Mod::get()->getSettingValue<bool>("drift-logger")) {
            done = true;
            dumpGame();
        }
        return true;
    }
};
#endif 