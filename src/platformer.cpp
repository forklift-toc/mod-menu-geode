// Platformer search: like tree search, probes with the hidden player while the
// level is frozen, then plays the route it found with the real one
#include "bot.hpp"
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <vector>

using namespace geode::prelude;

// from trajectory.cpp
void predictResume(int from, int save);
void predictHeld(int held);
std::vector<float> const& predictXs();

namespace {
    constexpr int SLOTS = bot::LIVE_SLOT_FIRST + bot::LIVE_SLOTS; // saved states
    constexpr size_t MAX_KEPT = 3000;
    constexpr int END_TRIGGER = 3600;

    struct Input { int dir = 0; bool jump = false; bool fresh = false; };
    struct Node {
        std::vector<int> flips;                // jump press/release ticks
        std::vector<std::pair<int, int>> walk; // direction changes
        std::vector<Input> todo;
        Input held;
        int tick = 0, slot = -1, len = 24;
        unsigned stamp = 0;
        float dist = 0.f;
        CCPoint at;
        std::vector<CCPoint> trail;            // for drawing the best route so far
    };
    using Key = std::tuple<int, int, int, int, int>;
    enum Phase { OFF, SEARCH, PLAY };

    Phase phase = OFF;
    std::multimap<float, Node> frontier; // lowest score is expanded next
    Node current;
    std::set<Key> seen;
    std::map<std::pair<int, int>, int> visits;       // how crowded an area is
    std::map<std::pair<int, int>, int> field;        // blocks to the end, around walls
    unsigned stamps[SLOTS] = {}, used = 0;
    std::vector<int> routeJump;
    std::vector<std::pair<int, int>> routeWalk;
    size_t jumpAt = 0, walkAt = 0;
    int tickNo = 0, tried = 0, lastTick = 0;
    bool jumping = false;
    float nearest = 1e9f;
    CCRect goal;
    Ref<CCDrawNode> lines;

    void say(std::string const& text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    void walk(PlayLayer* pl, int dir) {
        pl->handleButton(false, static_cast<int>(PlayerButton::Left), true);
        pl->handleButton(false, static_cast<int>(PlayerButton::Right), true);
        if (dir) pl->handleButton(true, static_cast<int>(dir < 0 ? PlayerButton::Left : PlayerButton::Right), true);
    }

    void stop(PlayLayer* pl, std::string const& why) {
        phase = OFF;
        frontier.clear();
        current = {};
        seen.clear();
        visits.clear();
        field.clear();
        if (lines) lines->removeFromParent();
        lines = nullptr;
        if (pl) {
            walk(pl, 0);
            jumpinput::setHold(pl, false, true);
        }
        if (!why.empty()) say(why);
    }

    std::vector<Input> moves(Input held, float x) {
        int const to = goal.getMidX() >= x ? 1 : -1;
        std::vector<Input> list = {{held.dir, held.jump}};
        for (int dir : {to, -to, 0})
            for (bool jump : {held.jump, !held.jump})
                if (dir != held.dir || jump != held.jump) list.push_back({dir, jump});
        if (held.jump)
            for (int dir : {to, -to, 0}) list.push_back({dir, true, true});
        std::reverse(list.begin(), list.end());
        return list;
    }

    std::pair<int, int> cell(float x, float y) {
        return {static_cast<int>(std::floor(x / 30.f)), static_cast<int>(std::floor(y / 30.f))};
    }

    // flood fill back from the end trigger through everything that isn't solid,
    // so the search heads around walls instead of into them
    void buildField(PlayLayer* pl) {
        std::set<std::pair<int, int>> solid;
        int maxX = 0, maxY = 0;
        for (auto o : CCArrayExt<GameObject*>(pl->m_objects)) {
            auto const r = o->getObjectRect();
            auto const hi = cell(r.getMaxX(), r.getMaxY());
            maxX = std::max(maxX, hi.first + 10);
            maxY = std::max(maxY, hi.second + 10);
            // grouped blocks may be doors: don't count them as walls
            if (o->m_objectType != GameObjectType::Solid || o->m_isNoTouch || o->m_groupCount > 0) continue;
            auto const lo = cell(r.getMinX() + 8.f, r.getMinY() + 8.f);
            auto const top = cell(r.getMaxX() - 8.f, r.getMaxY() - 8.f);
            for (int x = lo.first; x <= top.first; x++)
                for (int y = lo.second; y <= top.second; y++) solid.insert({x, y});
        }
        std::queue<std::pair<int, int>> todo;
        auto const a = cell(goal.getMinX(), goal.getMinY()), b = cell(goal.getMaxX(), goal.getMaxY());
        for (int x = a.first; x <= b.first; x++)
            for (int y = std::max(0, a.second); y <= std::min(b.second, maxY); y++)
                if (field.emplace(std::make_pair(x, y), 0).second) todo.push({x, y});
        while (!todo.empty() && field.size() < 400000) {
            auto const c = todo.front();
            todo.pop();
            int const d = field[c] + 1;
            for (auto n : {std::make_pair(c.first + 1, c.second), std::make_pair(c.first - 1, c.second),
                           std::make_pair(c.first, c.second + 1), std::make_pair(c.first, c.second - 1)}) {
                if (n.first < 0 || n.second < 0 || n.first > maxX || n.second > maxY || solid.count(n)) continue;
                if (field.emplace(n, d).second) todo.push(n);
            }
        }
    }

    float blocksLeft(float x, float y) {
        auto const found = field.find(cell(x, y));
        if (found != field.end()) return static_cast<float>(found->second);
        // walled off (a door, or only a teleport leads there): straight line
        return 1000.f + std::hypot(goal.getMidX() - x, goal.getMidY() - y) / 30.f;
    }

    // one move, simulated by the hidden player
    void advance(PlayLayer* pl) {
        if (current.todo.empty()) {
            if (frontier.empty()) return stop(pl, "Platformer search: no route found");
            current = std::move(frontier.begin()->second);
            frontier.erase(frontier.begin());
        }
        Node const& parent = current;
        Input const in = current.todo.back();
        current.todo.pop_back();
        Node child;
        child.flips = parent.flips;
        child.walk = parent.walk;
        child.tick = parent.tick + parent.len * bot::tickScale();
        if (in.dir != parent.held.dir) child.walk.push_back({parent.tick, in.dir});
        if (in.fresh) { // let go, then press again a tick later
            child.flips.push_back(parent.tick);
            child.flips.push_back(parent.tick + 1);
        }
        else if (in.jump != parent.held.jump) child.flips.push_back(parent.tick);
        child.held = {in.dir, in.jump};

        // resume from the parent's saved state if nothing has overwritten it
        int const from = parent.slot >= 0 && stamps[parent.slot] == parent.stamp ? parent.slot : -1;
        int save = used++ % SLOTS;
        if (save == from) save = used++ % SLOTS;
        child.slot = save;
        child.stamp = ++stamps[save];
        float y = 0.f, vy = 0.f;
        int flags = 0;
        bool stopped = false;
        predictHeld(0);
        predictWalk(&child.walk);
        predictResume(from, save);
        int const got = predictPlan(pl, child.tick, child.flips, &y, &vy, &flags, &stopped);
        predictWalk(nullptr);
        predictHeld(-1);
        tried++;
        if (predictXs().empty()) return;
        float const x = predictXs().back();
        child.at = CCPoint(x, y);

        if (goal.intersectsRect(CCRect(x - 15.f, y - 15.f, 30.f, 30.f))) {
            routeJump = child.flips;
            routeWalk = child.walk;
            lastTick = got;
            jumpAt = walkAt = 0;
            tickNo = 0;
            jumping = false;
            phase = PLAY;
            return say(fmt::format("Route found after {} tries, playing", tried));
        }
        if (got < child.tick || stopped) { used--; return; } // died: reuse its save slot

        int const mode = flags >> 2;
        Key const key{static_cast<int>(x / (mode ? 10.f : 15.f)), static_cast<int>(y / (mode ? 6.f : 15.f)),
            static_cast<int>(std::lround(vy * (mode ? 1.f : 0.34f))), flags,
            (in.dir + 1) * 2 + in.jump};
        if (!seen.insert(key).second) { used--; return; }
        child.dist = blocksLeft(x, y);
        child.len = mode ? 8 : 24;
        child.todo = moves(child.held, x);
        child.trail = parent.trail;
        child.trail.push_back(child.at);
        // draw only the closest route so far: drawing every probe lags the game
        if (child.dist < nearest) {
            nearest = child.dist;
            if (lines) {
                lines->clear();
                for (size_t i = 1; i < child.trail.size(); i++)
                    lines->drawSegment(child.trail[i - 1], child.trail[i], 1.f, ccc4f(0.3f, 1.f, 0.4f, 0.9f));
            }
        }
        // closest first, but areas already full of probes count as farther
        float const score = child.dist + visits[cell(x, y)]++ * 1.5f;
        frontier.emplace(score, std::move(child));
        if (frontier.size() > MAX_KEPT) frontier.erase(std::prev(frontier.end()));
        if (tried % 2000 < 6) say(fmt::format("{} tries, {:.0f} blocks left", tried, nearest));
    }
}

namespace platformer {
    bool isOn() { return phase != OFF; }

    void toggle() {
        auto pl = PlayLayer::get();
        if (phase != OFF) return stop(pl, "Platformer search stopped");
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        GameObject* end = nullptr;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects))
            if (obj->m_objectID == END_TRIGGER && (!end || obj->getPositionX() > end->getPositionX())) end = obj;
        if (!end) return say("No end trigger in this level");
        if (bot::isOn()) bot::toggle();
        if (tree::isOn()) tree::toggle();
        walk(pl, 0);
        jumpinput::setHold(pl, false, true);
        goal = end->getObjectRect();
        nearest = 1e9f;
        tried = 0;
        used = 0;
        Node root;
        root.at = pl->m_player1->getPosition();
        root.todo = moves(root.held, root.at.x);
        root.trail = {root.at};
        buildField(pl);
        current = root;
        lines = CCDrawNode::create();
        pl->m_objectLayer->addChild(lines, 1000);
        phase = SEARCH;
        say("Platformer search started. Close the menu");
    }
}

// the level stands still while the hidden player searches
class $modify(PlatformerGame, GJBaseGameLayer) {
    void update(float dt) {
        if (phase != SEARCH) GJBaseGameLayer::update(dt);
    }
};

class $modify(PlatformerScheduler, cocos2d::CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (phase == SEARCH && pl && !pl->m_isPaused) {
            auto const begin = std::chrono::steady_clock::now();
            while (phase == SEARCH && std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(50)) // the level is frozen anyway
                advance(pl);
        }
        CCScheduler::update(dt);
    }
};

class $modify(PlatformerPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (phase == PLAY && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            while (walkAt < routeWalk.size() && routeWalk[walkAt].first <= tickNo)
                walk(pl, routeWalk[walkAt++].second);
            while (jumpAt < routeJump.size() && routeJump[jumpAt] <= tickNo) {
                jumping = !jumping;
                jumpinput::setHold(pl, jumping, true);
                jumpAt++;
            }
            tickNo++;
        }
        PlayerObject::update(dt);
    }
};

class $modify(PlatformerLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (phase == PLAY && player == m_player1 && player->m_isDead)
            stop(this, "The real player left the simulated route and died");
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (phase == OFF) return;
        if (!m_isPracticeMode) return stop(this, "");
        if (phase == PLAY && tickNo > lastTick + 120) stop(this, "Route finished without completing the level");
    }

    void levelComplete() {
        if (phase != OFF) stop(this, "Platformer level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        stop(nullptr, "");
        PlayLayer::onQuit();
    }
};
