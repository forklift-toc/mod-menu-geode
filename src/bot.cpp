#include "bot.hpp"
#include "brute.hpp"
#include "input.hpp"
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

// Path bot. Follows one path and only tries a new click when that path dies.

namespace {
    constexpr int HORIZON = 240;  // ticks looked ahead (240 = 1 second)
    constexpr int REPLAN = 48;    // ticks between checks
    constexpr int BLIND_SIMS = 64; // when the best path ends in something unknown, more searching rarely helps

    constexpr int FINE = 20;      // try every tick this close to a death
    constexpr int COMMIT = 120;   // flight: safe this long is enough to move
    constexpr int STALL = 80;     // sims without progress before moving on

    float stepDt = 0.25f; // game time per physics step (0.25 = 240 TPS)
    int stepsPer240() { return std::clamp(static_cast<int>(std::lround(0.25f / stepDt)), 1, 16); }
    int horizon() { return HORIZON * stepsPer240(); } // always 1 second

    // How good a path is. Safe the whole way beats "safe until something unknown",
    // which beats a known death; inside each group later is better.
    int pathScore(int got, bool stopped) {
        if (got >= horizon()) return 3 * horizon();
        return got * 2 + (stopped ? 1 : 0); // survival first
    }
    // safe, or unknown no sooner than half a second ahead
    bool goodEnough(int score) { return score >= 3 * horizon() || (score >= horizon() && score % 2); }

    struct State {
        bool on = false;
        std::vector<int> plan;    // flip ticks, counted from the last check
        int off = REPLAN;
        size_t pos = 0;
        bool held = false;
        int sims = 0, life = 0;
        bool blind = false;       // last search ran into something unknown
    } s;

    // ---- swarm view -------------------------------------------------------

    constexpr int MAX_PATHS = 24;
    Ref<CCDrawNode> swarm;
    std::vector<CCPoint> path, bestPath;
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
        bestPath.clear();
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
        if (!died) return;
        auto p = path.back();
        swarm->drawSegment({p.x - 3.f, p.y - 3.f}, {p.x + 3.f, p.y + 3.f}, 0.6f, col);
        swarm->drawSegment({p.x - 3.f, p.y + 3.f}, {p.x + 3.f, p.y - 3.f}, 0.6f, col);
    }

    // ---- moving objects ---------------------------------------------------

    struct Seen { CCPoint pos; double t = 0.0; CCPoint vel{0.f, 0.f}; int hot = 0; };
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
            for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
                if (!obj) continue;
                float dx = (obj->getPositionX() - x) * (pl->m_player1->m_isGoingLeft ? -1.f : 1.f);
                if (obj->m_isTrigger || worldTrigger(obj->m_objectID)) {
                    if (dx > 0.f && dx < 700.f && worldTrigger(obj->m_objectID)) trig.push_back(obj);
                    continue;
                }
                if (obj->m_objectType == GameObjectType::Decoration) continue;
                if (dx > -100.f && dx < 600.f) close.push_back(obj);
            }
        }
        moving.clear();
        movingSet.clear();
        anyHot = false;
        nowKey = static_cast<int>(std::lround(now * 240.0));
        for (auto obj : close) {
            auto pos = obj->getPosition();
            CCPoint was;
            // moved differently this time: that record is wrong
            if (recorded(obj, nowKey, was) && (std::abs(was.x - pos.x) > 3.f || std::abs(was.y - pos.y) > 3.f))
            {
                trackCount -= tracks[obj].size();
                tracks.erase(obj);
            }
            auto& w = watch.try_emplace(obj, Seen{pos, now}).first->second;
            double dt = now - w.t;
            if (dt > 1e-5) {
                bool moved = std::abs(pos.x - w.pos.x) > 0.05f || std::abs(pos.y - w.pos.y) > 0.05f;
                if (moved) {
                    w.vel.x = static_cast<float>((pos.x - w.pos.x) / dt);
                    w.vel.y = static_cast<float>((pos.y - w.pos.y) / dt);
                    w.hot = 60;
                } else {
                    w.vel.x = 0.f;
                    w.vel.y = 0.f;
                    if (w.hot > 0) w.hot--;
                }
                w.pos = pos;
                w.t = now;
            } else if (dt < -1e-5) { // time went backwards (checkpoint, reset)
                w.pos = pos;
                w.t = now;
                w.vel.x = 0.f;
                w.vel.y = 0.f;
                w.hot = 0;
            }
            bool known = tracks.count(obj) > 0;
            if (w.hot > 0 || known) {
                if (trackCount < MAX_TRACK && tracks[obj].insert_or_assign(nowKey, pos).second) trackCount++;
                moving.push_back({obj, w.vel});
                movingSet.insert(obj);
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
    struct Click { double t; bool down; }; // t = level time
    struct Fail { std::vector<Click> clicks; double t; };
    double planStart = 0.0; // level time of tick 0 of the current plan
    double tickSec() { return stepDt / 60.0; }
    std::vector<Click> clicksMade;  // clicks really made in this attempt
    std::vector<Fail> fails;  // click histories that really killed the player

    // would these clicks repeat a death? Compares everything before the death spot
    bool repeats(std::vector<Click> const& plan, Fail const& f) {
        size_t n = 0;
        for (auto const& c : plan) {
            if (c.t >= f.t) continue;
            if (n >= f.clicks.size() || c.down != f.clicks[n].down || std::abs(c.t - f.clicks[n].t) > tickSec() * 0.6) return false;
            n++;
        }
        return n == f.clicks.size();
    }

    // tick where a predicted path would walk into a remembered death (-1 = none)
    int knownDeath(std::vector<int> const& flips, std::vector<float> const& xs, bool held) {
        if (xs.empty()) return -1;
        int hit = -1;
        for (auto const& f : fails) {
            int const i = static_cast<int>(std::lround((f.t - planStart) / tickSec()));
            if (i <= 0 || i >= static_cast<int>(xs.size())) continue;
            auto plan = clicksMade;
            bool down = held;
            for (int t : flips) {
                down = !down;
                if (t >= 0 && t < static_cast<int>(xs.size())) plan.push_back({planStart + t * tickSec(), down});
            }
            if (!repeats(plan, f)) continue;
            if (hit < 0 || i < hit) hit = i;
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

    struct Node {
        int rank;  // higher is tried sooner
        int order; // tie: newest first
        std::vector<int> flips;
        bool operator<(Node const& o) const { return rank != o.rank ? rank < o.rank : order < o.order; }
    };
    struct Result { int got, flags; float y, vy; bool stopped; std::vector<int> rings; int miss; GameObject* portal; std::vector<char> live; float y2; char const* why = ""; };
    constexpr int ROOT = 1000000;
    // every path the last search simulated, for the recon log
    struct Branch { std::vector<int> flips; int safe; float y, vy; char const* why; bool flight; };
    std::vector<Branch> branches;
    constexpr size_t MAX_BRANCHES = 3000;
    struct Cand { std::vector<int> flips; bool held; float y, vy; CCPoint two; int flags = 0; };

    struct Search {
        bool active = false;
        std::priority_queue<Node> todo;
        // flight search (ship, ufo, wave, swing): grow paths forward in short
        // hold/release pieces and keep a spread of different heights
        bool fly = false;
        std::vector<Cand> beam, next;
        // earlier layers, so a tight spot can be retried without starting over
        std::vector<std::pair<int, std::vector<Cand>>> past;
        int tick = 0, fineUntil = 0;
        size_t at = 0;
        int choice = 0, seg = 12, width = 24, longLife = 0;
        std::vector<int> longest;
        int order = 0;
        // paths already simulated from this start, so the second pass never repeats one
        std::map<std::vector<int>, Result> cache;
        void push(int rank, std::vector<int> flips) { todo.push({rank, order++, std::move(flips)}); }
        // deaths already explored: where and how it died, plus the click history it had
        std::set<std::tuple<int, int, int, int, int, int, int>> seen;
        std::vector<int> best;
        std::map<int, int> visits; // deaths expanded per spot, so one dead end can't eat the budget
        bool missed = false; // best path survives but skips a portal
        GameObject* skipped = nullptr;
        int missTick = 0;
        bool blind = false; // the best path ends in something we can't simulate
        int score = -1;     // pathScore of the best path
        bool triedFly = false;
        int life = 0, sims = 0, flySims = 0, gap = 4, back = 72, limit = 600; // flySims
        double spent = 0.0, budget = 500.0; // milliseconds
        int lastGain = 0;        // q.sims at the last improvement
        bool commit = false;     // flight path is good enough
        bool longStopped = false; // longest attempt ended in something unknown
    } q;

    std::vector<int> straight() { // no new input: just let go
        return s.held ? std::vector<int>{0} : std::vector<int>{};
    }

    // starting points: let go, keep the current input, and the old plan
    // "keep holding" is now explored
    void pushRoots() {
        if (s.held) q.push(ROOT, {});
        if (!q.best.empty()) q.push(ROOT + 1, q.best);
        q.push(ROOT + 2, straight());
    }

    // both players are one state: searched together, further ahead
    bool dualNow() {
        auto pl = PlayLayer::get();
        return pl && pl->m_gameState.m_isDualMode && pl->m_player2;
    }
    constexpr int DUAL_WIDTH = 96;

    // keep a spread over BOTH heights: widen the grid until few enough paths are left
    std::vector<Cand> spreadDual(std::vector<Cand>& all, size_t width) {
        for (float cell = 1.f;; cell *= 1.3f) {
            std::map<std::tuple<long, long, long, long, bool>, size_t> cells;
            std::vector<size_t> keep;
            for (size_t i = 0; i < all.size(); i++) {
                auto const& c = all[i];
                auto [it, isNew] = cells.try_emplace({std::lround(c.y / cell), std::lround(c.two.x / cell),
                    std::lround(c.vy), std::lround(c.two.y), c.held}, keep.size());
                if (isNew) keep.push_back(i);
                else if (c.flips.size() < all[keep[it->second]].flips.size()) keep[it->second] = i;
            }
            if (keep.size() > width && cell < 200.f) continue;
            std::vector<Cand> out;
            for (size_t i : keep) out.push_back(std::move(all[i]));
            return out;
        }
    }

    void flyReset(int seg, int width) {
        q.seg = seg;
        q.width = width;
        q.beam = {Cand{{}, s.held, 0.f, 0.f, {0.f, 0.f}}};
        q.next.clear();
        q.at = 0;
        q.choice = 0;
        q.past.clear();
        q.tick = 0;
        q.fineUntil = 0;
    }

    void flyEnd(bool found) {
        q.fly = false;
        if (found) {
            // the path ending nearest the middle of all survivors has the most room left
            std::sort(q.beam.begin(), q.beam.end(), [](auto const& a, auto const& b) { return a.y < b.y; });
            q.best = q.beam[q.beam.size() / 2].flips;
            q.life = horizon();
            q.score = 3 * horizon();
        } else if (pathScore(q.longLife, q.longStopped) > q.score) { // never replace a "safe until unknown" path with a death; hand the best attempt to the click search
            q.best = q.longest;
            q.life = q.longLife;
            q.score = pathScore(q.longLife, q.longStopped);
        } else return;
        q.blind = !found && q.longStopped;
        q.missed = false;
        q.push(ROOT + 3, q.best);
    }

    // simulates one new piece
    void flyStep(PlayLayer* pl) {
        bool const dual = dualNow();
        int const k = stepsPer240(), far = horizon();
        if (q.at >= q.beam.size()) { // layer finished
            if (q.next.empty() && dual) {
                if (q.seg <= k) return flyEnd(false);
                q.fineUntil = std::max(q.fineUntil, q.tick + 24 * k);
                q.seg = std::max(k, q.seg / 2);
                q.width = std::min(q.width * 2, DUAL_WIDTH * 4);
                int const back = q.tick - 120 * k; // half a second
                while (!q.past.empty() && q.tick > std::max(0, back)) {
                    q.tick = q.past.back().first;
                    q.beam = std::move(q.past.back().second);
                    q.past.pop_back();
                }
                q.at = 0;
                return;
            }
            if (q.next.empty()) {
                // already half a second safe: take it and look again later
                if (q.longLife >= COMMIT * k) {
                    q.commit = true;
                    return flyEnd(false);
                }
                // stuck: back up a little and go finer, only around this spot
                if (q.seg == 1) return flyEnd(false);
                q.fineUntil = std::max(q.fineUntil, q.tick + q.seg + 12);
                q.seg = q.seg > 6 ? 6 : q.seg > 3 ? 3 : 1;
                q.width = q.seg > 3 ? 32 : 48;
                int const back = q.tick - 24;
                while (!q.past.empty() && q.tick > std::max(0, back)) {
                    q.tick = q.past.back().first;
                    q.beam = std::move(q.past.back().second);
                    q.past.pop_back();
                }
                q.at = 0;
                return;
            }
            // one path per height and speed, then an even spread from lowest to highest
            if (dual) {
                auto kept = spreadDual(q.next, q.width);
                q.past.emplace_back(q.tick, std::move(q.beam));
                q.beam = std::move(kept);
                q.next.clear();
                q.at = 0;
                q.tick = std::min(q.tick + q.seg, far);
                if (q.tick >= far) return flyEnd(true);
                if (q.tick >= q.fineUntil) { q.seg = 4 * k; q.width = DUAL_WIDTH; }
            } else {
            std::map<std::tuple<long, long, long, long, bool, int>, size_t> cells;
            std::vector<Cand> uniq;
            for (auto& c : q.next) {
                float const cell = q.seg > 6 ? 6.f : 1.5f; // keep near-identical paths apart when tight
                auto [it, isNew] = cells.try_emplace({std::lround(c.y / cell), std::lround(c.vy),
                    std::lround(c.two.x / 6.f), std::lround(c.two.y),
                    // swing: same spot with other gravity or button state is a different path
                    pl->m_player1->m_isSwing && c.held, c.flags & ~2}, uniq.size());
                if (isNew) uniq.push_back(std::move(c));
                else if (c.flips.size() < uniq[it->second].flips.size()) uniq[it->second] = std::move(c);
            }
            std::sort(uniq.begin(), uniq.end(), [](auto const& a, auto const& b) { return a.y < b.y; });
            size_t n = uniq.size(), w = q.width;
            q.past.emplace_back(q.tick, std::move(q.beam));
            q.beam.clear();
            for (size_t i = 0; i < std::min(n, w); i++)
                q.beam.push_back(std::move(uniq[n <= w ? i : i * (n - 1) / (w - 1)]));
            q.next.clear();
            q.at = 0;
            q.tick = std::min(q.tick + q.seg, horizon());
            if (q.tick >= horizon()) return flyEnd(true);
            if (q.seg < 12 && q.tick >= q.fineUntil) { q.seg = 12; q.width = 24; } // past it
            }
        }
        auto const& from = q.beam[q.at];
        bool hold = q.choice == 1;
        Cand c{from.flips, hold, 0.f, 0.f, {0.f, 0.f}};
        int start = q.tick, end = std::min(start + q.seg, far);
        if (hold != from.held) c.flips.push_back(start);
        bool stopped = false;
        path.clear();
        int got = predictPlan(pl, end, c.flips, &c.y, &c.vy, &c.flags, &stopped);
        c.two = predictOther();
        if (predictMissed() >= 0) got = std::min(got, predictMissed());
        int known = knownDeath(c.flips, predictXs(), s.held);
        if (known >= 0 && known < got) { got = known; stopped = false; }
        if (branches.size() < MAX_BRANCHES) branches.push_back({c.flips, got, c.y, c.vy, predictWhy(), true});
        q.flySims++; // shown on screen only: must not count toward the click search limit
        showBranch(got < end && !stopped);
        if (got > q.longLife) { q.longLife = got; q.longest = c.flips; q.longStopped = stopped; }
        if (got >= end) q.next.push_back(std::move(c));
        if (++q.choice > 1) { q.choice = 0; q.at++; }
    }

    void begin(PlayLayer* pl) {
        q = Search();
        branches.clear();
        planStart = pl->m_gameState.m_levelTime;
        q.active = true;
        q.back = deepOn() ? 144 : 72;
        q.limit = deepOn() ? 2000 : 600;
        q.budget = deepOn() ? 1500.0 : 500.0;
        // keep the rest of the old plan if it is still safe
        for (size_t i = s.pos; i < s.plan.size(); i++) q.best.push_back(std::max(0, s.plan[i] - s.off));
        int flags = 0;
        q.life = predictPlan(pl, horizon(), q.best, nullptr, nullptr, &flags, &q.blind);
        bool const whole = q.life >= horizon();
        q.life = std::min(q.life, horizon());
        if (dualNow() && !whole && !q.blind) q.life = std::min(q.life, horizon() - 1);
        q.score = pathScore(q.life, q.blind);
        // same grounded bonus for the old plan
        if (q.life >= horizon() && !q.blind && (flags >> 2 == 0 || flags >> 2 == 5) && (flags & 2)) q.score++;
        int known = knownDeath(q.best, predictXs(), s.held);
        if (known >= 0 && known < q.life) { q.life = known; q.blind = false; q.score = known * 2; }
        int miss = predictMissed();
        if (miss >= 0) { q.score = (std::min(miss, q.life) + q.life / 8) * 2; q.missed = q.life >= horizon(); q.skipped = predictMissedPortal(); q.missTick = miss; }
        q.sims = 1;
        clearSwarm(pl);
        pushRoots();
        auto p = pl->m_player1;
        auto flies = [](PlayerObject* o) { return o->m_isShip || o->m_isBird || o->m_isDart || o->m_isSwing; };
        q.fly = flies(p) || (pl->m_gameState.m_isDualMode && pl->m_player2 && flies(pl->m_player2));
        if (q.fly) {
            q.triedFly = true;
            q.limit = 2000; // tight flying needs more than 600 branches
            flyReset(12, 24);
        }
        if (dualNow()) { // any game mode
            q.fly = q.triedFly = true;
            q.budget = deepOn() ? 20000.0 : 8000.0; // the level waits while this runs
            flyReset(4 * stepsPer240(), DUAL_WIDTH);
        }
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
            "\n=== DEATH x {:.2f} y {:.2f} | {} | speed {} size {} gravity {} | yvel {:.3f}\n"
            "state: ground {} flipped {} holding {} buffered {} ringJump {} slope {} dashing {} left {} dual {}\n",
            p->getPositionX(), p->getPositionY(), modeOf(p), p->m_playerSpeed, p->m_vehicleSize, p->m_gravityMod,
            static_cast<double>(p->m_yVelocity), p->m_isOnGround, p->m_isUpsideDown, jumpinput::holding(p),
            p->m_jumpBuffered, p->m_stateRingJump, p->m_isOnSlope, p->m_isDashing, p->m_isGoingLeft,
            pl->m_gameState.m_isDualMode);
        if (killer) out += fmt::format("killer: id {} dx {:.1f} dy {:.1f}\n", killer->m_objectID,
            killer->getPositionX() - p->getPositionX(), killer->getPositionY() - p->getPositionY());
        out += fmt::format("plan: clicks{} | predicted safe {}/{} | branches {} | known deaths {}\n",
            clickText(s.plan), planLife, horizon(), s.sims, fails.size());

        out += "ticks, oldest first. k = tick of the plan in use | REAL x y yvel ground flip hold | SIM x y yvel ground flip\n";
        bool marked = false;
        for (auto const& h : hist) {
            out += fmt::format("{} | {:.2f} {:.2f} {:.3f} {}{}{}", h.k, h.x, h.y, h.vy, +h.ground, +h.flip, +h.hold);
            if (h.pstate < 0) { out += " | -\n"; continue; }
            out += fmt::format(" | {:.2f} {:.2f} {:.3f} {}{}", h.px, h.py, h.pvy, h.pstate & 1, (h.pstate >> 1) & 1);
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
            out += fmt::format("  {} safe {} endY {:.1f} yvel {:.2f} '{}' clicks{}\n",
                br.flight ? "F" : "C", br.safe, br.y, br.vy, br.why, clickText(br.flips));
        }

        out += "search behind the last jump: " + (takeoffText.empty() ? std::string("none\n") : takeoffText);
        out += "nearby objects (id type dx dy width height):\n";
        int listed = 0;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || obj->m_objectType == GameObjectType::Decoration) continue;
            float dx = obj->getPositionX() - p->getPositionX(), dy = obj->getPositionY() - p->getPositionY();
            if (std::abs(dx) > 150.f || std::abs(dy) > 200.f) continue;
            auto r = obj->getObjectRect();
            out += fmt::format("  {} {} {:.0f} {:.0f} {:.0f} {:.0f}\n", obj->m_objectID,
                static_cast<int>(obj->m_objectType), dx, dy, r.size.width, r.size.height);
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
        prevLife = planLife; // for the death log
        prevAfter = s.off;
        q.active = false;
        // only give up on a portal once it is too close to reach. Farther
        // ones get another try at the next check
        if (q.missed && q.skipped && q.missTick < 60 * stepsPer240()) predictIgnore(q.skipped);
        if (swarm) drawPath(bestPath, ccc4f(1.f, 0.9f, 0.1f, 1.f), 1.f);
        searchText = summary();
        s.plan = q.best;
        s.life = q.life;
        s.blind = q.blind;
        s.sims = q.sims + q.flySims;
        s.off = 0;
        s.pos = 0;
        // run the chosen plan once more and keep its positions
        if (auto pl = PlayLayer::get()) {
            planLife = predictPlan(pl, horizon(), s.plan);
            planX = predictXs();
            planY = predictYs();
            planVy = predictVys();
            planState = predictStates();
            planY2 = predictYs2();
            planFlips.clear();
            for (int t : s.plan) planFlips += fmt::format(" {}", t);
            realY.clear();
            realY2.clear();
        }
    }

    // stop at once for a grounded or flying safe path. A cube or robot
    // path ending mid-air gets up to 30 branches to find a better one
    bool enough() {
        // portal out of reach or optional: don't search forever
        if (q.missed && q.sims >= 600) return true;
        // tight part: nothing better for a while and there is room to replan
        if (q.commit) return true;
        // only in flying modes: a cube in mid-air can't fix a bad jump later
        auto o = PlayLayer::get()->m_player1;
        bool steers = o->m_isShip || o->m_isBird || o->m_isDart || o->m_isSwing;
        if (steers && !q.fly && !q.missed && q.life >= 72 * stepsPer240() && q.sims - q.lastGain >= STALL) return true;
        if (!goodEnough(q.score)) return false;
        if (q.score != 3 * horizon()) return true;
        auto p = PlayLayer::get()->m_player1;
        bool jumper = !(p->m_isShip || p->m_isBird || p->m_isBall || p->m_isDart || p->m_isSpider || p->m_isSwing);
        return !jumper || q.sims >= 30;
    }

    // works for about `slice` milliseconds, then returns
    void step(PlayLayer* pl, double slice) {
        using clock = std::chrono::steady_clock;
        auto t0 = clock::now();
        auto used = [&] { return std::chrono::duration<double, std::milli>(clock::now() - t0).count(); };
        bool finished = false;
        while (!finished && used() < slice) {
            if (enough() || q.sims >= q.limit || q.spent + used() >= q.budget ||
                (q.blind && q.sims >= BLIND_SIMS)) {
                finished = true;
                break;
            }
            // click search struggling (a mode portal ahead, say): try the
            // hold/release spread search too, whatever mode we are in now
            if (!q.fly && !q.triedFly && !goodEnough(q.score) && (q.sims >= 120 || q.spent + used() >= q.budget * 0.3)) {
                q.fly = q.triedFly = true;
                flyReset(12, 24);
            }
            if (q.fly) {
                flyStep(pl);
                continue;
            }
            if (q.todo.empty()) {
                if (q.gap == 1) { finished = true; break; }
                // nothing worked: go again with every tick
                q.gap = 1;
                q.seen.clear();
                pushRoots();
                continue;
            }
            auto flips = q.todo.top().flips;
            q.todo.pop();
            // never simulate the same path twice
            auto hit = q.cache.find(flips);
            if (hit == q.cache.end()) {
                Result r{0, 0, 0.f, 0.f, false, {}, -1, nullptr, {}, 0.f};
                path.clear();
                r.got = predictPlan(pl, horizon(), flips, &r.y, &r.vy, &r.flags, &r.stopped);
                r.rings = predictRings();
                r.y2 = predictOther().x;
                r.miss = predictMissed();
                r.portal = predictMissedPortal();
                r.live = predictLive();
                r.why = predictWhy();
                // the real game already proved these clicks die
                int known = knownDeath(flips, predictXs(), s.held);
                if (known >= 0 && known < r.got) { r.got = known; r.stopped = false; }
                if (branches.size() < MAX_BRANCHES) branches.push_back({flips, r.got, r.y, r.vy, r.why, false});
                q.sims++;
                showBranch(r.got < horizon() && !r.stopped);
                int score = pathScore(r.got, r.stopped);
                // cube and robot: a safe path that ends on the ground beats one still in the air
                int m = r.flags >> 2;
                if (r.got >= horizon() && !r.stopped && (m == 0 || m == 5) && (r.flags & 2)) score++;
                // skipping a portal ranks just above dying where it was skipped
                if (r.miss >= 0) score = (std::min(r.miss, r.got) + r.got / 8) * 2;
                if (score > q.score) { if (r.got > q.life + 4) q.lastGain = q.sims; q.score = score; q.missed = r.miss >= 0 && r.got >= horizon(); q.skipped = r.portal; q.missTick = r.miss; q.life = r.got; q.best = flips; q.blind = r.stopped; bestPath = path; }
                hit = q.cache.emplace(flips, r).first;
            }
            Result const& r = hit->second; // no copy
            // a skipped portal is treated like a death there, so it tries jumping in
            int const got = r.miss >= 0 ? std::min(r.miss, r.got) : r.got;
            if (r.miss < 0 && (got >= horizon() || r.stopped)) continue;

            std::vector<int> kept;
            for (int t : flips) if (t < got) kept.push_back(t);
            int last = kept.empty() ? -1 : kept.back();
            int clicks = static_cast<int>(kept.size());
            // same death with the same click history as an earlier path: its alternatives are already queued
            if (!q.seen.emplace(got, std::lround(r.y * 4.f), std::lround(r.vy * 20.f), r.flags,
                                last, clicks, std::lround(r.y2 * 4.f)).second) continue;
            // several hold lengths for ship, robot, wave, swing
            // how long the press lasts (0 = stays). Hold length matters in ship, robot, wave and swing
            int mode = r.flags >> 2;
            bool analog = mode == 1 || mode == 4 || mode == 5 || mode == 7 || !r.rings.empty(); // dash length
            static std::vector<int> const longModes = {4, 12, 24, 0}, shortModes = {4, 0};
            auto const& lengths = analog ? longModes : shortModes;
            // try clicking on each orb this path passed through, before anything else
            for (int rt : r.rings) {
                if (rt <= last + 1 || rt >= got) continue;
                for (int late : {-2, 0, 1, 7}) { // also press on or just before the touch
                    auto next = kept;
                    bool down = s.held != (clicks % 2 == 1);
                    if (rt + late <= last + 1) continue;
                    if (down) next.push_back(rt + late - 1); // let go first
                    next.push_back(rt + late);
                    next.push_back(rt + late + 4);
                    auto kept_down = next; // dash orbs: also try staying held
                    kept_down.pop_back();
                    q.push(got * 2 + 199 - late - clicks * 4, std::move(kept_down));
                    // stacked or close orbs: a 1 tick tap, and tap twice in a row
                    auto swift = next;
                    swift.back() = rt + late + 1;
                    auto twice = swift;
                    twice.push_back(rt + late + 2);
                    twice.push_back(rt + late + 3);
                    q.push(got * 2 + 198 - late - clicks * 4, std::move(swift));
                    q.push(got * 2 + 197 - late - clicks * 4, std::move(twice));
                    q.push(got * 2 + 200 - late - clicks * 4, std::move(next));
                }
            }
            // each more path dying around here lowers the priority of its children,
            // so the search goes back and tries changing an earlier click
            int const crowd = q.visits[got / 4]++ * 16;
            // every tick close to the death, wider steps farther back
            static std::vector<int> const tight = {1, 2, 3, 4, 6, 9, 14, 24, 0};
            // a falling cube ignores presses, so measure the window from the last
            // tick where one still did something, not only from the death
            int usable = std::min(got, static_cast<int>(r.live.size())) - 1;
            while (usable > last && !r.live[usable]) usable--;
            int const low = std::min(got, usable + 1) - q.back;
            // includes the fatal tick itself: a press there is applied before that step,
            // which matters for instant moves (spider), and is the only option when got is 0
            for (int t = std::min(got, horizon() - 1); t > last && t >= low;) {
                int const dist = got - t;
                int const rank = got * 2 - dist - clicks * 2 - crowd;
                // short, exact hold lengths only where they matter
                auto const& use = analog && dist <= FINE ? tight : lengths;
                for (size_t k = 0; k < use.size(); k++) {
                    // skip presses a cube in mid-air would ignore
                    bool pressing = s.held == (clicks % 2 == 1);
                    if (pressing && !useful(r.live, t, use[k], q.gap)) continue;
                    auto next = kept;
                    next.push_back(t);
                    if (use[k]) next.push_back(t + use[k]);
                    q.push(rank - static_cast<int>(k), std::move(next));
                }
                t -= dist < FINE ? 1 : q.gap;
            }
        }
        q.spent += used();
        // out of budget in the middle of a flight search: keep its best attempt
        if (finished && q.fly) flyEnd(false);
        if (finished || enough()) finish();
    }

    // runs inside the player 1 update, before the physics step
    void tick(PlayLayer* pl) {
        while (s.pos < s.plan.size() && s.plan[s.pos] <= s.off) {
            s.held = !s.held;
            clicksMade.push_back({planStart + s.off * tickSec(), s.held});
            if (s.held && pl->m_player1->m_isOnGround)
                takeoffText = fmt::format("x {:.2f} tick {} | ", pl->m_player1->getPositionX(), s.off) + searchText;
            jumpinput::setHold(pl, s.held);
            s.pos++;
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
    bool isMover(GameObject* obj) { return movingSet.count(obj) > 0; }
    CCPoint shift(Mover const& m, float, int ticks) {
        CCPoint then;
        if (recorded(m.obj, nowKey + static_cast<int>(std::lround(ticks * stepDt * 4.f)), then)) {
            auto at = m.obj->getPosition();
            return {then.x - at.x, then.y - at.y};
        }
        float sec = std::min(ticks * stepDt / 60.f, 0.4f); // unknown: assume it keeps its speed for a bit
        return {m.vel.x * sec, m.vel.y * sec};
    }
    bool known(Mover const& m, int ticks) {
        CCPoint p;
        return ticks * stepDt / 60.f <= 0.4f ||
            recorded(m.obj, nowKey + static_cast<int>(std::lround(ticks * stepDt * 4.f)), p);
    }
    std::vector<GameObject*> const& triggers() { return trig; }
    std::vector<CCPoint>* trace() { return swarm && q.active ? &path : nullptr; }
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
    bool isOn() { return s.on || brute::isOn(); }
    char const* text() { return s.on || brute::isOn() ? "Live Bot: ON" : "Live Bot: OFF"; }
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
        if (trialOn() || brute::isOn()) return brute::toggle();
        q.active = false;
        forgetMovers();
        auto pl = PlayLayer::get();
        if (s.on) {
            s.on = false;
            if (pl) jumpinput::setHold(pl, false);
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
        tracks.clear();
        trackCount = 0;
        clicksMade.clear();
        fails.clear();
        spot = 0.0;
        same = 0;
        mine.clear();
        lastSave = 0.f;
        startAt = pl->m_startPosObject;
        s.held = jumpinput::holding(pl->m_player1);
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
        if (logged < MAX_LOGGED && m_objects && std::abs(x - lastLoggedX) > 1.f) {
            deathLog += recon(this, player, obj);
            lastLoggedX = x;
            logged++;
        }
        if (fails.size() >= 300) fails.erase(fails.begin());
        fails.push_back({clicksMade, died});
        if (died > spot + 0.1) { spot = died; same = 0; }
        // stuck: the mistake is probably before the last checkpoint
        // back up even if the newest checkpoint isn't one the bot placed
        auto points = m_checkpointArray;
        if (++same >= 3 && points && points->count() > 0) {
            if (!mine.empty() && points->lastObject() == static_cast<cocos2d::CCObject*>(mine.back())) mine.pop_back();
            this->removeCheckpoint(false);
            spot = 0.0; // count progress afresh from the older checkpoint
            same = 0;
            lastSave = 0.f;
        }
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
            clicksMade.clear();
            fails.clear();
            mine.clear();
            spot = 0.0;
            same = 0;
            lastSave = 0.f;
        }
        // clicks after the respawn point never happened
        double const now = m_gameState.m_levelTime - tickSec() * 0.5;
        while (!clicksMade.empty() && clicksMade.back().t >= now) clicksMade.pop_back();
        if (!clicksMade.empty() && clicksMade.back().down) clicksMade.push_back({now - tickSec(), false}); // the respawn lets go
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
        s.held = false;
        s.plan.clear();
        s.blind = false;
        s.off = REPLAN * stepsPer240();
        s.pos = 0;
    }

    void onQuit() {
        swarm = nullptr;
        s.on = false;
        q.active = false;
        forgetMovers();
        tracks.clear();
        trackCount = 0;
        mine.clear();
        if (!deathLog.empty()) {
            (void)utils::file::writeString(Mod::get()->getSaveDir() / "bot-log.txt", deathLog);
            utils::clipboard::write(deathLog);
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
        }
        if (s.on && !q.active) findMovers(this);
        // check much more often when something nearby is moving
        int const replan = REPLAN * stepsPer240();
        int due = anyHot ? replan / 4 : s.life < horizon() ? replan / 2 : replan;
        // a path that dies soon must be rechecked well before it does
        if (s.life < horizon()) due = std::min(due, std::max(4, s.life / 3));
        // unknown ahead: look again once we reach it, but never more than every 12 ticks
        if (s.blind) due = std::min(due, std::max(replan / 4, s.life));
        if (s.on && m_isPracticeMode && !m_player1->m_isDead && !q.active && s.off >= due) {
            begin(this);
        }
        // checkpoint after a stretch the bot can see is safe
        if (s.on && !q.active && m_isPracticeMode && !m_player1->m_isDead && s.life >= horizon() && !s.blind) {
            float x = m_player1->getPositionX();
            if (lastSave == 0.f || std::abs(x - lastSave) > 1200.f) lastSave = x;
            if (std::abs(x - lastSave) > 600.f && m_player1->m_isOnGround) {
                mine.push_back(this->markCheckpoint());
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
        if (s.on) label->setString(fmt::format("Bot: {} branches, safe for {}/{} ticks, {} deaths known", s.sims, s.life, horizon(), fails.size()).c_str());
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
        // spread on: the level waits while the search runs a bit each frame,
        // so the screen and menu stay responsive
        auto pl = PlayLayer::get();
        if (s.on && q.active && pl && !pl->m_isPaused) {
            // 12 ms of search per frame (was 6)
            // spread off: bigger slices, so it finishes sooner but never hangs
            step(pl, spreadOn() ? 12.0 : 100.0);
            CCScheduler::update(dt); // menus and animations (BotHold skips the level)
            return;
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
