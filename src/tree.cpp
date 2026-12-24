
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
#include <set>
#include <tuple>

using namespace geode::prelude;

// defined in main.cpp
int predictMissed();
cocos2d::CCPoint predictOther();

namespace {
    constexpr int CHUNK = 480;       // ticks searched ahead
    constexpr int COMMIT = 240;      // ticks played before the next search
    constexpr int MAX_SIMS = 20000;  // per chunk and step size
    constexpr int MAX_LINES = 1500;

    using Key = std::tuple<int, long, long, long, int, bool>;
    struct Node { std::vector<int> flips; int tick; bool held; int next = 0; };
    struct Chunk {
        std::vector<Node> todo;
        std::set<Key> seen;          // twin branches are only searched once
        Ref<CheckpointObject> cp;
        bool startHeld = false;
        int dec = 12, sims = 0;      // ticks between splits
    };

    enum Phase { OFF, SEARCH, PLAY, DEAD };
    Phase phase = OFF;
    std::vector<Chunk> chunks;
    std::vector<int> plan;
    std::vector<CCPoint> points;
    Ref<CCDrawNode> treeDraw;
    int tickNo = 0, commit = COMMIT, lines = 0, total = 0;
    size_t pos = 0;
    bool held = false, simulating = false;

    void say(char const* text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    void setHold(PlayLayer* pl, bool want) {
        held = want;
        jumpinput::setHold(pl, want, true);
    }

    void stop(PlayLayer* pl, char const* why) {
        phase = OFF;
        if (pl) setHold(pl, false);
        if (why) say(why);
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

    void found(std::vector<int> const& flips, int upTo) {
        plan = flips;
        commit = upTo;
        tickNo = 0;
        pos = 0;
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
        auto& c = chunks.back();
        if (c.dec > 4) { // try again with finer timing
            c.dec = 4;
            c.sims = 0;
            c.seen.clear();
            c.todo = {root(c.startHeld)};
            return;
        }
        if (chunks.size() == 1) return stop(pl, "Tree: no route found");
        // the mistake is earlier: drop this checkpoint and keep searching the last chunk
        trim(pl);
        auto list = pl->m_checkpointArray;
        if (list && list->count() > 0) pl->removeCheckpoint(false);
        chunks.pop_back();
        phase = DEAD;
        pl->resetLevel();
    }

    // grow one branch
    void advance(PlayLayer* pl) {
        auto& c = chunks.back();
        if (c.todo.empty() || c.sims >= MAX_SIMS) return exhausted(pl);
        auto& n = c.todo.back();
        if (n.next > 1) { c.todo.pop_back(); return; }
        bool const flip = n.next++ == 1;
        auto flips = n.flips;
        if (flip) flips.push_back(n.tick);
        bool const down = n.held != flip;
        int const from = n.tick;
        int const end = std::min(from + c.dec, CHUNK);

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
        if (miss >= 0 && miss < got) { got = miss; stopped = false; }

        if (got < end && !stopped) return drawFrom(from, ccc4f(1.f, 0.2f, 0.2f, 0.35f), 0.3f);
        drawFrom(from, ccc4f(0.2f, 1.f, 0.3f, 0.35f), 0.3f);
        // unknown ahead: walk up to it for real and look again
        if (stopped) return found(flips, std::clamp(got, 1, COMMIT));
        if (end >= CHUNK) return found(flips, COMMIT);
        Key key{end, std::lround(y * 2.f), std::lround(vy * 2.f),
                std::lround(predictOther().x * 2.f), flags, down};
        if (c.seen.insert(key).second) c.todo.push_back(Node{std::move(flips), end, down});
    }
}

namespace tree {
    bool isOn() { return phase != OFF; }
    std::vector<CCPoint>* trace() { return simulating ? &points : nullptr; }
    char const* text() { return isOn() ? "Tree Search: ON" : "Tree Search: OFF"; }

    void toggle() {
        auto pl = PlayLayer::get();
        if (isOn()) return stop(pl, nullptr);
        if (recorder::busy()) return say("Stop recording first");
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        if (pl->m_level && pl->m_level->isPlatformer()) return say("Platformer levels are not supported");
        if (bot::split(pl)) return say("2-player dual is not supported yet");
        if (bot::isOn()) bot::toggle();

        if (treeDraw) treeDraw->removeFromParent();
        treeDraw = CCDrawNode::create();
        pl->m_objectLayer->addChild(treeDraw, 999);
        lines = total = 0;

        chunks = {Chunk{}};
        chunks.back().todo = {root(false)};
        chunks.back().cp = pl->markCheckpoint();
        phase = DEAD;
        pl->resetLevel();
    }
}

class $modify(TreePlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (phase == PLAY && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            while (pos < plan.size() && plan[pos] <= tickNo) {
                setHold(pl, !held);
                pos++;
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
        phase = DEAD;
        auto& todo = chunks.back().todo;
        while (todo.size() > 1 && todo.back().tick >= tickNo) todo.pop_back();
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
        setHold(this, chunks.back().startHeld);
        phase = SEARCH;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (phase == OFF) return;
        if (!m_isPracticeMode) return stop(this, nullptr);
        if (phase != PLAY || tickNo < commit) return;
        // survived: lock it in and search from here
        Chunk next;
        next.startHeld = held;
        next.todo = {root(held)};
        next.cp = markCheckpoint();
        chunks.push_back(std::move(next));
        phase = SEARCH;
    }

    void levelComplete() {
        if (phase != OFF) stop(this, "Tree: level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        phase = OFF;
        chunks.clear();
        treeDraw = nullptr;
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
        if (phase == SEARCH && pl && !pl->m_isPaused) {
            auto const t0 = std::chrono::steady_clock::now();
            while (phase == SEARCH && std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(12))
                advance(pl);
        }
        CCScheduler::update(dt);
    }
};
