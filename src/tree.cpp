// Tree search over the whole level, one chunk at a time:
// search from a checkpoint, play the route for real, checkpoint, repeat.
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
#include <set>
#include <tuple>

using namespace geode::prelude;

// defined in main.cpp
int predictMissed();
GameObject* predictMissedPortal();
GameObject* predictKiller();
cocos2d::CCPoint predictOther();
std::vector<char> const& predictLive();
void predictResume(int from, int save);
int predictResumeTick();
int predictClick();
std::vector<int> const& predictRings();
bool predictSaved();
char const* predictWhy();
std::vector<float> const& predictXs();
std::vector<float> const& predictYs();

namespace {
    constexpr int CHUNK = 360;       // searched ahead, in 1/240 s (1.5 s)
    constexpr int COMMIT = 180;      // played before the next search (0.75 s)
    constexpr int SLOTS = 96;        // same as SIM_SLOTS in main.cpp
    constexpr int MAX_SIMS = 20000;  // per chunk and step size
    constexpr int MAX_LINES = 1500;
    constexpr size_t MAX_ORB_PLANS = 800; // per chunk and step size
    constexpr int STALL = 600;       // tries without getting farther before jumping back

    using Key = std::tuple<int, long, long, long, long, int, bool, long>;
    struct Node { std::vector<int> flips; int tick; bool held; int next = 0; int slot = -1; Key key{}; };
    // a real death: the clicks that led to it, and when it happened
    struct Fail { std::vector<int> flips; int tick; };
    struct Lane { // one player's search. Lane 1 is only used in 2-player dual
        std::vector<Node> todo;
        std::set<Key> seen;          // twin branches are only searched once
        bool startHeld = false;
        int dec = 0, sims = 0;       // ticks between splits (0 = not set yet)
        int best = 0, stale = 0;     // farthest tick reached, tries since then
        int jumps = 0;               // jumps back since the last progress
        std::vector<int> plan;
        std::vector<Fail> fails;     // kept through step changes and jumps back
        std::deque<std::vector<int>> orbs; // presses aimed at orbs, tried first
        std::set<std::vector<int>> orbSeen;
        int commit = 0;              // 0 = no route yet
        bool tried = false;          // remembered route already tried
        bool replayOnly = false;     // saved states proved wrong here
        std::vector<int> bestFlips;  // clicks of the farthest branch
        bool playedBest = false, playedPart = false; // each tried once
        bool anyPortal = false;      // dead end: stop treating a passed portal as death
        int missed = 0, missedId = 0; // branches cut for passing a portal, and which
        float missedX = 0.f, missedY = 0.f;
        int killTick = 0, killId = 0; // the farthest simulated death
        float killX = 0.f, killY = 0.f, deadX = 0.f, deadY = 0.f;
    };
    // a branch dropped before it was fully searched must be allowed back
    void drop(Lane& l) {
        l.seen.erase(l.todo.back().key);
        l.todo.pop_back();
    }
    // clicks this close to a death can't save it, so they don't count
    int margin() { return 4 * bot::tickScale(); }

    // tick where this route repeats a real death (-1 = it doesn't)
    int repeats(std::vector<Fail> const& fails, std::vector<int> const& flips, int reach) {
        int hit = -1;
        for (auto const& f : fails) {
            int const cut = f.tick - margin();
            if (cut <= 0 || reach < f.tick || (hit >= 0 && f.tick >= hit)) continue;
            auto const a = std::lower_bound(flips.begin(), flips.end(), cut);
            auto const b = std::lower_bound(f.flips.begin(), f.flips.end(), cut);
            if (std::equal(flips.begin(), a, f.flips.begin(), b)) hit = f.tick;
        }
        return hit;
    }
    struct Chunk {
        Lane lane[2];
        Ref<CheckpointObject> cp;
        bool split = false;
    };

    enum Phase { OFF, SEARCH, PLAY, DEAD, ARM, MARK }; // ARM, MARK: rescue starting
    constexpr int RESCUE_TRIES = 5000;
    bool helping = false;            // rescuing the live bot
    double goal = 0.0;               // level time to reach before handing back
    Phase phase = OFF;
    // respawn at a new checkpoint before searching it. A respawned player is not
    // quite the live one, and every retry starts from the respawned one
    bool reload = false;
    std::vector<Chunk> chunks;
    std::vector<CCPoint> points;
    Ref<CCDrawNode> treeDraw;
    Ref<CCLabelBMFont> treeLabel;
    int tickNo = 0, commit = 0, lines = 0, total = 0;
    size_t pos[2] = {0, 0};
    bool held[2] = {false, false}, simulating = false;
    int cur = 0; // lane being searched

    // places where walking into something the sim can't see killed the real player
    struct Exit { float x = 0.f, y = 0.f; };
    bool blind = false; // the route being played ends somewhere unsimulated
    std::vector<Exit> bad;

    bool isBad(float x, float y) {
        for (auto const& b : bad)
            if (std::abs(b.x - x) < 30.f && std::abs(b.y - y) < 20.f) return true;
        return false;
    }

    void say(char const* text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    // ---- log, only with Recon Logger on ----
    constexpr size_t MAX_LOG = 40000; // oldest lines are dropped first
    std::string treeLog;
    std::vector<float> simX, simY;    // what the sim expects for the route being played
    bool mismatched = false;
    std::map<std::string, int> fates; // why branches ended, since the last chunk event
    int farthest = 0;

    bool logging() { return Mod::get()->getSettingValue<bool>("drift-logger"); }

    void note(std::string const& line) {
        if (!logging()) return;
        treeLog += line + "\n";
        while (treeLog.size() > MAX_LOG) treeLog.erase(0, treeLog.find('\n') + 1);
    }

    std::string where(PlayLayer* pl) {
        auto p = pl->m_player1;
        char const* mode = p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball" : p->m_isDart ? "wave"
            : p->m_isRobot ? "robot" : p->m_isSpider ? "spider" : p->m_isSwing ? "swing" : "cube";
        return fmt::format("x {:.1f} y {:.1f} vy {:.2f} {} speed {} ground {} flip {} mini {} hold {}",
            p->getPositionX(), p->getPositionY(), static_cast<double>(p->m_yVelocity), mode, p->m_playerSpeed,
            +p->m_isOnGround, +p->m_isUpsideDown, p->m_vehicleSize < 1.f ? 1 : 0, +jumpinput::holding(p));
    }


    std::string fateText() {
        std::string out = fmt::format("farthest {} |", farthest);
        for (auto const& [why, n] : fates) out += fmt::format(" {}={}", why, n);
        fates.clear();
        farthest = 0;
        return out;
    }

    void saveLog() {
        if (treeLog.empty()) return;
        auto const all = "=== TREE LOG ===\n" + treeLog;
        (void)utils::file::writeString((Mod::get()->getSaveDir() / "tree-log.txt").string(), all);
        copyOnQuit(all);
        say("Tree log copied");
        treeLog.clear();
    }

    void setHold(PlayLayer* pl, int side, bool want) {
        held[side] = want;
        if (bot::split(pl)) jumpinput::setSide(pl, side, want);
        else if (side == 0) jumpinput::setHold(pl, want, true);
    }

    Chunk newChunk(PlayLayer* pl, bool h0, bool h1) {
        Chunk c;
        c.split = bot::split(pl);
        c.lane[0].startHeld = h0;
        c.lane[0].todo = {Node{{}, 0, h0}};
        c.lane[1].startHeld = h1;
        c.lane[1].todo = {Node{{}, 0, h1}};
        return c;
    }

    void stop(PlayLayer* pl, char const* why) {
        phase = OFF;
        helping = false;
        reload = false;
        if (treeLabel) treeLabel->setVisible(false);
        if (pl) {
            setHold(pl, 0, false);
            setHold(pl, 1, false);
        }
        if (why) say(why);
        note(fmt::format("STOP {} | total tries {} | {}", why ? why : "off", total, fateText()));
        saveLog();
    }

    // one point is recorded every 6 ticks: draw only the new part of a branch
    void drawFrom(int tick, ccColor4F col, float width) {
        if (!treeDraw || points.size() < 2) return;
        for (size_t i = std::max(1, tick / 6); i < points.size(); i++) {
            if (++lines > MAX_LINES) { treeDraw->clear(); lines = 0; }
            treeDraw->drawSegment(points[i - 1], points[i], width, col);
        }
    }

    Node root(bool down) { return Node{{}, 0, down}; }

    // saved states belong to one search: after anything else, replay instead
    void forget(Chunk& c) {
        for (auto& l : c.lane)
            for (auto& n : l.todo) n.slot = -1;
    }

    void found(PlayLayer* pl, std::vector<int> const& flips, int upTo, int end) {
        // replay the whole route once without saved states before trusting it
        bool stopped = false;
        points.clear();
        simulating = true;
        int const got = predictPlan(pl, end, flips, nullptr, nullptr, nullptr, &stopped);
        simulating = false;
        if (got < end && !stopped) {
            note(fmt::format("REJECTED on replay: {}/{} ticks '{}'", got, end, predictWhy()));
            if (logging()) { // same clicks again: a different number means state leaks
                simulating = true;
                int const again = predictPlan(pl, end, flips);
                simulating = false;
                note(fmt::format("REPLAY again: {}/{}", again, end));
            }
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
        // these clicks already killed the real player: never play them again
        if (repeats(chunks.back().lane[cur].fails, flips, std::max(got, upTo)) >= 0) return;
        // died there before: find another way in
        if (stopped && predictYs().size() > 1 && isBad(predictXs().back(), predictYs().back())) return;
        blind = stopped || upTo > end; // walking past what was checked
        // unknown ahead: don't play far past what was checked
        if (stopped && got < end) upTo = std::min(upTo, std::max(got, 24 * bot::tickScale()));
        if (cur == 0) { // the mismatch check follows player 1
            simX = predictXs();
            simY = predictYs();
            mismatched = false;
        }
        std::string clicks;
        for (int t : flips) if (t < upTo) clicks += fmt::format(" {}", t);
        note(fmt::format("ROUTE chunk {} play {} of {} ticks, stopped '{}', total tries {}, clicks{}",
            chunks.size(), upTo, end, stopped ? predictWhy() : "", total, clicks));
        auto& ch = chunks.back();
        ch.lane[cur].plan = flips;
        ch.lane[cur].commit = upTo;
        // 2-player dual: the other player needs a route too before playing
        if (ch.split && !ch.lane[1 - cur].commit) {
            cur = 1 - cur;
            return;
        }
        commit = ch.split ? std::min(ch.lane[0].commit, ch.lane[1].commit) : upTo;
        tickNo = 0;
        pos[0] = pos[1] = 0;
        drawFrom(0, ccc4f(1.f, 0.9f, 0.1f, 0.9f), 0.8f);
        phase = PLAY;
    }

    void trim(PlayLayer* pl) {
        auto list = pl->m_checkpointArray;
        CCObject* mine = chunks.back().cp.data();
        if (!list || !mine || !list->containsObject(mine)) return;
        while (list->lastObject() != mine) pl->removeCheckpoint(false);
    }

    // nothing left in this chunk
    void exhausted(PlayLayer* pl) {
        auto& c = chunks.back().lane[cur];
        int const k = bot::tickScale();
        note(fmt::format("DEAD END chunk {} step {} tries {} | {}", chunks.size(), c.dec, c.sims, fateText()));
        if (c.killTick) note(fmt::format("KILLER id {} at x {:.1f} y {:.1f} | cube at x {:.1f} y {:.1f} tick {}",
            c.killId, c.killX, c.killY, c.deadX, c.deadY, c.killTick));
        // the portal rule may be what blocks every branch: search again without it
        if (c.missed && !c.anyPortal) {
            note(fmt::format("RETRY ignoring portal id {} at x {:.1f} y {:.1f} ({} cuts)",
                c.missedId, c.missedX, c.missedY, c.missed));
            c.anyPortal = true;
            c.dec = 12 * k;
            c.sims = 0;
            c.best = c.stale = c.jumps = 0;
            c.seen.clear();
            c.orbs.clear();
            c.orbSeen.clear();
            c.todo = {root(c.startHeld)};
            return;
        }
        if (c.dec > k) { // try again with finer timing, down to 1/240 s
            c.dec = c.dec > 4 * k ? 4 * k : k;
            c.sims = 0;
            c.best = c.stale = c.jumps = 0;
            c.seen.clear();
            c.orbs.clear();
            c.orbSeen.clear();
            c.todo = {root(c.startHeld)};
            return;
        }
        if (chunks.size() == 1) {
            if (!helping) return stop(pl, "Tree: no route found");
            stop(pl, nullptr);
            return bot::resume(pl);
        }
        // the mistake is earlier: drop this checkpoint and keep searching the last chunk
        trim(pl);
        auto list = pl->m_checkpointArray;
        if (list && list->count() > 0) pl->removeCheckpoint(false);
        chunks.pop_back();
        // another route that ends almost the same way hits the same dead end:
        // drop the last second of this chunk's choices too (more each time)
        auto& prev = chunks.back();
        cur = 0;
        for (auto& l : prev.lane) {
            l.commit = 0;
            l.orbs.clear();
            if (l.todo.empty()) continue;
            int const target = l.todo.back().tick - 90 * k * ++l.jumps;
            while (l.todo.size() > 1 && l.todo.back().tick > target) drop(l);
            l.stale = 0;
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
        bad.clear();
        blind = false;
        if (treeLabel) treeLabel->removeFromParent();
        treeLabel = CCLabelBMFont::create("", "chatFont.fnt");
        treeLabel->setScale(0.6f);
        auto const win = CCDirector::get()->getWinSize();
        treeLabel->setPosition({win.width / 2, win.height - 60.f});
        pl->addChild(treeLabel, 1000);
    }

    Key makeKey(int end, float y, float vy, float cell, int flags, bool down) {
        // a fresh press and a used up one look alike until the next orb: keep both
        flags |= predictClick() << 8;
        return Key{end, std::lround(y / cell), std::lround(vy * (cell > 1.f ? 1.f : 2.f)),
            std::lround(predictOther().x * 2.f), std::lround(predictOther().y * 2.f), flags, down,
            // same tick and height but a different x is a different speed alignment
            predictXs().empty() ? 0L : std::lround(predictXs().back() * 4.f)};
    }

    // for each orb the last simulation touched, queue a press at every tick across it
    void queueOrbs(Lane& l, std::vector<int> const& flips) {
        int const k = bot::tickScale();
        for (int ring : predictRings()) {
            for (int t = ring - 3 * k; t <= ring + 24 * k; t += k) {
                if (t < 0 || l.orbSeen.size() >= MAX_ORB_PLANS) continue;
                std::vector<int> f;
                for (int x : flips) if (x < t - k) f.push_back(x);
                if (l.startHeld != (f.size() % 2 == 1)) { // holding: let go first
                    if (t < k) continue;
                    f.push_back(t - k);
                }
                f.push_back(t);
                f.push_back(t + 4 * k);
                if (l.orbSeen.insert(f).second) l.orbs.push_back(std::move(f));
            }
        }
    }

    // one queued orb press, simulated from the checkpoint
    void tryOrb(PlayLayer* pl, Lane& c) {
        int const k = bot::tickScale();
        int const chunk = CHUNK * k, ahead = COMMIT * k;
        auto flips = std::move(c.orbs.front());
        c.orbs.pop_front();
        int const press = flips[flips.size() - 2];
        int const deepest = c.todo.empty() ? 0 : c.todo.back().tick;
        int const end = std::min(std::max(press + 48 * k, deepest), chunk);

        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        points.clear();
        simulating = true;
        int got = predictPlan(pl, end, flips, &y, &vy, &flags, &stopped);
        simulating = false;
        c.sims++;
        total++;
        int const miss = predictMissed();
        if (!c.anyPortal && miss >= 0 && miss < got) { got = miss; stopped = false; }
        int const dies = repeats(c.fails, flips, got);
        if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }

        if (got < end && !stopped) return drawFrom(0, ccc4f(1.f, 0.2f, 0.2f, 0.35f), 0.3f);
        drawFrom(0, ccc4f(0.2f, 1.f, 0.3f, 0.35f), 0.3f);
        if (stopped) return found(pl, flips, std::clamp(got, 24 * k, ahead), got);
        if (end >= chunk) return found(pl, flips, ahead, end);
        if (end <= deepest) return; // nothing new reached
        bool const down = c.startHeld != (flips.size() % 2 == 1);
        Key const key = makeKey(end, y, vy, 0.5f, flags, down);
        if (!c.seen.insert(key).second) return;
        if (end > c.best) {
            c.best = end;
            c.bestFlips = flips;
            c.stale = c.jumps = 0;
        }
        c.todo.push_back(Node{std::move(flips), end, down, 0, -1, key});
    }

    // The sim can call a live player dead on the spot. Searching from there is
    // pointless, so play a short stretch for real: first as is, then clicking
    bool tryBlind(PlayLayer* pl, Lane& c) {
        if (chunks.back().split) return false;
        int const k = bot::tickScale();
        int const len = 24 * k;
        for (auto const& flips : {std::vector<int>{}, std::vector<int>{0}}) {
            bool stopped = false;
            points.clear();
            simulating = true;
            int const got = predictPlan(pl, len, flips, nullptr, nullptr, nullptr, &stopped);
            simulating = false;
            if (stopped || got >= 3 * k) return false; // the sim can work from here
        }
        std::vector<int> flips;
        if (repeats(c.fails, flips, len) >= 0) flips = {0};
        if (repeats(c.fails, flips, len) >= 0) return false; // both really die
        c.plan = flips;
        c.commit = commit = len;
        tickNo = 0;
        pos[0] = pos[1] = 0;
        simX.clear();
        simY.clear();
        mismatched = false;
        blind = true;
        note(fmt::format("BLIND try, {} | {}", flips.empty() ? "no click" : "click", where(pl)));
        phase = PLAY;
        return true;
    }

    // grow one branch
    void advance(PlayLayer* pl) {
        auto& c = chunks.back().lane[cur];
        int const k = bot::tickScale();
        int const chunk = CHUNK * k, ahead = COMMIT * k;
        if (!c.dec) {
            c.dec = 12 * k;
            note(fmt::format("SEARCH chunk {} from {}", chunks.size(), where(pl)));
        }
        if (c.sims == 0 && c.todo.size() == 1 && tryBlind(pl, c)) return;
        if (!c.tried) { // the remembered route first
            c.tried = true;
            std::vector<int> known;
            bool const h = jumpinput::holding(cur ? pl->m_player2 : pl->m_player1);
            if (learned::flips(pl, cur, h, pl->m_gameState.m_levelTime, 0.25 / k / 60.0, ahead, known)) {
                found(pl, known, ahead, ahead);
                return;
            }
        }
        // long search: stop waiting for a full route and play half of the best one
        if (!c.playedBest && c.sims >= 80 && c.best >= 120 * k) {
            c.playedBest = true;
            auto const route = c.bestFlips;
            return found(pl, route, c.best / 2, c.best);
        }
        if (!c.orbs.empty() && c.sims < MAX_SIMS) return tryOrb(pl, c);
        if (c.todo.empty() || c.sims >= MAX_SIMS) return exhausted(pl);
        // Depth first keeps changing only the latest decisions. If that gets no
        // farther, drop the last second (more each time) to change earlier ones
        if (c.stale >= STALL) {
            c.stale = 0;
            // never back past halfway: in short stretches this emptied the whole tree
            int const target = std::max(c.best / 2, c.best - 90 * k * ++c.jumps);
            while (c.todo.size() > 1 && c.todo.back().tick > target) drop(c);
        }
        auto& n = c.todo.back();
        if (n.next > 1) { c.todo.pop_back(); return; }
        bool const flip = n.next++ == 1;
        auto flips = n.flips;
        if (flip) flips.push_back(n.tick);
        bool const down = n.held != flip;
        int const from = n.tick;
        int const end = std::min(from + c.dec, chunk);

        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        points.clear();
        simulating = true;
        // always replay from the checkpoint: resumed saved states didn't match a
        // full replay, so good branches were thrown away as deaths
        int const slot = -1;
        predictResume(-1, -1);
        int got = predictPlan(pl, end, flips, &y, &vy, &flags, &stopped);
        simulating = false;
        int const drawAt = std::max(0, from - predictResumeTick());
        c.sims++;
        c.stale++;
        total++;
        int const miss = predictMissed();
        bool cut = false;
        if (!c.anyPortal && miss >= 0 && miss < got) {
            got = miss;
            stopped = false;
            cut = true;
            c.missed++;
            if (auto o = predictMissedPortal()) {
                c.missedId = o->m_objectID;
                c.missedX = o->getPositionX();
                c.missedY = o->getPositionY();
            }
        }
        // the game already proved these clicks die, whatever the sim says
        int const dies = repeats(c.fails, flips, got);
        if (dies >= 0) { got = std::min(got, dies - 1); stopped = false; }

        if (got < end && !stopped && got > c.killTick) {
            if (auto o = predictKiller()) {
                c.killTick = got;
                c.killId = o->m_objectID;
                c.killX = o->getPositionX();
                c.killY = o->getPositionY();
                if (!predictXs().empty() && !predictYs().empty()) {
                    c.deadX = predictXs().back();
                    c.deadY = predictYs().back();
                }
            }
        }

        if (got < chunk) queueOrbs(c, flips);

        if (logging()) {
            farthest = std::max(farthest, got);
            char const* why = predictWhy();
            fates[got >= end && !stopped ? "survived" : cut ? "missed portal" : why[0] ? why : "died"]++;
        }

        // nothing in this stretch reacts to a press, so don't split here
        if (!flip && !n.held) {
            auto const& live = predictLive();
            bool useless = true;
            for (int i = std::max(0, from - 1); i < end && i < static_cast<int>(live.size()); i++)
                if (live[i]) useless = false;
            if (useless) n.next = 2;
        }

        if (got < end && !stopped) return drawFrom(drawAt, ccc4f(1.f, 0.2f, 0.2f, 0.35f), 0.3f);
        drawFrom(drawAt, ccc4f(0.2f, 1.f, 0.3f, 0.35f), 0.3f);
        // unknown ahead: walk up to it for real and look again
        // play at least 0.1 s: committing a tick at a time left checkpoints nothing could survive
        if (stopped) return found(pl, flips, std::clamp(got, 24 * k, ahead), got);
        if (end >= chunk) return found(pl, flips, ahead, end);
        int const mode = flags >> 2; // 1 ship, 2 ufo, 4 wave, 7 swing
        bool const flies = mode == 1 || mode == 2 || mode == 4 || mode == 7;
        // flying: 1 s of safety is enough to move on
        if (flies && end >= 240 * k) return found(pl, flips, 120 * k, end);
        // flying states rarely repeat exactly, so merge near ones (less so on the finest pass)
        float const cell = flies && c.dec > k ? 4.f : 0.5f;
        Key const key = makeKey(end, y, vy, cell, flags, down);
        if (c.seen.insert(key).second) {
            if (end > c.best) {
                c.best = end;
                c.bestFlips = flips;
                c.stale = c.jumps = 0;
            }
            c.todo.push_back(Node{std::move(flips), end, down, 0, slot, key});
        }
    }
}

namespace tree {
    bool isOn() { return phase != OFF; }
    std::vector<CCPoint>* trace() { return simulating ? &points : nullptr; }
    char const* text() { return isOn() ? "Tree Search: ON" : "Tree Search: OFF"; }
    bool rescuing() { return helping; }
    int side() { return cur; }

    void rescue(PlayLayer* pl, double diedAt) {
        makeDrawing(pl);
        chunks.clear();
        helping = true;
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
        if (bot::isOn()) bot::toggle();

        makeDrawing(pl);
        note("BUILD killer-4");

        cur = 0;
        chunks = {newChunk(pl, false, false)};
        chunks.back().cp = pl->markCheckpoint();
        phase = DEAD;
        pl->resetLevel();
    }
}

class $modify(TreePlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (phase == PLAY && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            // the first place the real player leaves the simulated route
            size_t const i = static_cast<size_t>(tickNo);
            if (!mismatched && i < simX.size() && i < simY.size() &&
                (std::abs(getPositionX() - simX[i]) > 2.f || std::abs(getPositionY() - simY[i]) > 2.f)) {
                mismatched = true;
                note(fmt::format("MISMATCH tick {} sim x {:.1f} y {:.1f} | real {}", tickNo, simX[i], simY[i], where(pl)));
            }
            auto& ch = chunks.back();
            // the button can be lost after a respawn: match what the sim assumed
            if (tickNo == 0) {
                if (jumpinput::holding(pl->m_player1) != held[0]) setHold(pl, 0, held[0]);
                if (bot::split(pl) && jumpinput::holding(pl->m_player2) != held[1]) setHold(pl, 1, held[1]);
            }
            for (int side = 0; side < (ch.split && bot::split(pl) ? 2 : 1); side++) {
                auto const& plan = ch.lane[side].plan;
                while (pos[side] < plan.size() && plan[pos[side]] <= tickNo) {
                    setHold(pl, side, !held[side]);
                    pos[side]++;
                }
            }
            tickNo++;
        }
        PlayerObject::update(dt);
    }
};

class $modify(TreePlayLayer, PlayLayer) {
    // the real game died: the simulation was wrong, so try the next branch
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (phase != PLAY || (player != m_player1 && player != m_player2) || !player->m_isDead) return;
        note(fmt::format("DIED tick {} killer id {} | {}", tickNo, obj ? obj->m_objectID : 0, where(this)));
        phase = DEAD;
        float const x = m_player1->getPositionX(), y = m_player1->getPositionY();
        if (blind && !isBad(x, y)) {
            bad.push_back({x, y});
            note(fmt::format("BANNED entry x {:.1f} y {:.1f}", x, y));
        }
        auto& ch = chunks.back();
        cur = ch.split && player == m_player2 ? 1 : 0;
        ch.lane[cur].commit = 0; // the other player's route is kept
        auto& lane = ch.lane[cur];
        Fail fail{{}, tickNo};
        for (int f : lane.plan)
            if (f < tickNo) fail.flips.push_back(f);
        lane.fails.push_back(std::move(fail));
        while (lane.todo.size() > 1 && lane.todo.back().tick >= tickNo) drop(lane);
        forget(chunks.back());
        trim(this);
    }

    void resetLevel() {
        if (phase != OFF) { // crash guard, see bot.cpp
            for (auto p : {m_player1, m_player2}) {
                if (p) p->m_pendingCheckpoint = nullptr;
            }
        }
        PlayLayer::resetLevel();
        if (phase == OFF) return;
        if (phase == ARM || chunks.empty()) { phase = MARK; return; }
        // a full restart removed our checkpoint: the saved route no longer lines up
        CCObject* mine = chunks.back().cp.data();
        if (mine && (!m_checkpointArray || !m_checkpointArray->containsObject(mine)))
            return stop(this, "Tree: level restarted, search stopped");
        setHold(this, 0, chunks.back().lane[0].startHeld);
        setHold(this, 1, chunks.back().lane[1].startHeld);
        phase = SEARCH;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (phase == OFF) return;
        if (!m_isPracticeMode) return stop(this, nullptr);
        if (phase == MARK) {
            if (m_player1->m_isDead) return;
            held[0] = jumpinput::holding(m_player1);
            held[1] = bot::split(this) && jumpinput::holding(m_player2);
            auto first = newChunk(this, held[0], held[1]);
            first.cp = markCheckpoint();
            chunks.push_back(std::move(first));
            phase = SEARCH;
            return;
        }
        if (phase != PLAY) return;
        bot::lookForMovers(this); // learn how things move as we play past them
        if (tickNo < commit) return;
        if (helping && m_gameState.m_levelTime >= goal) return handBack(this);
        // survived: lock it in and search from here
        note(fmt::format("COMMIT tick {} | {}", tickNo, where(this)));
        fates.clear();
        farthest = 0;
        learned::keep(this);
        cur = 0;
        auto next = newChunk(this, held[0], held[1]);
        next.cp = markCheckpoint();
        chunks.push_back(std::move(next));
        phase = SEARCH;
        reload = true; // done by the scheduler, outside this update
    }

    void levelComplete() {
        if (phase != OFF) stop(this, "Tree: level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        phase = OFF;
        reload = false;
        helping = false;
        saveLog();
        chunks.clear();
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
        if (reload && phase == SEARCH && pl && !pl->m_isPaused) {
            reload = false;
            phase = DEAD;
            pl->resetLevel(); // switches back to SEARCH
        }
        if (phase == SEARCH && pl && !pl->m_isPaused) {
            bot::lookForMovers(pl); // recorded movements, also right after a respawn
            auto const t0 = std::chrono::steady_clock::now();
            while (phase == SEARCH && std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(12))
                advance(pl);
            // don't grind forever during a rescue: give the live bot another go
            if (helping && phase == SEARCH && total >= RESCUE_TRIES) handBack(pl);
        }
        // show progress, so a long search doesn't look like a freeze
        if (pl && treeLabel) {
            treeLabel->setVisible(phase == SEARCH);
            if (phase == SEARCH) treeLabel->setString(fmt::format("Tree: searching, {} tries", total).c_str());
        }
        CCScheduler::update(dt);
    }
};
