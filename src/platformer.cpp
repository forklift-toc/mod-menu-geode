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
#include <deque>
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
    constexpr int STALL = 600; // tries without progress before jumping back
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
    };
    using Key = std::tuple<int, int, int, int, int>;
    enum Phase { OFF, SEARCH, PLAY };

    Phase phase = OFF;
    std::vector<Node> stack;
    std::deque<Node> shelf;
    std::set<Key> seen;
    std::set<std::pair<int, int>> areas;
    unsigned stamps[SLOTS] = {}, used = 0;
    std::vector<int> routeJump;
    std::vector<std::pair<int, int>> routeWalk;
    size_t jumpAt = 0, walkAt = 0;
    int tickNo = 0, tried = 0, stale = 0, dry = 0, lastTick = 0;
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
        stack.clear();
        shelf.clear();
        seen.clear();
        areas.clear();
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

    void takeShelved() {
        auto best = std::min_element(shelf.begin(), shelf.end(),
            [](Node const& a, Node const& b) { return a.dist < b.dist; });
        stack.push_back(std::move(*best));
        shelf.erase(best);
    }

    // one move, simulated by the hidden player
    void advance(PlayLayer* pl) {
        while (!stack.empty() && stack.back().todo.empty()) stack.pop_back();
        if (++stale >= STALL && stack.size() > 1) {
            for (size_t n = std::min<size_t>(stack.size() / 2, 40); n > 0; n--) {
                shelf.push_back(std::move(stack.back()));
                stack.pop_back();
            }
            stale = 0;
            if (++dry >= 3) takeShelved(), dry = 0;
        }
        if (stack.empty() && !shelf.empty()) takeShelved();
        if (stack.empty()) return stop(pl, "Platformer search: no route found");

        Node const& parent = stack.back();
        Input const in = stack.back().todo.back();
        stack.back().todo.pop_back();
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
        if (got < child.tick || stopped) return; // died, or can't be simulated

        int const mode = flags >> 2;
        Key const key{static_cast<int>(x / 6.f), static_cast<int>(y / (mode ? 3.f : 8.f)),
            static_cast<int>(std::lround(vy * (mode ? 4 : 1))), flags,
            (in.dir + 1) * 2 + in.jump};
        if (!seen.insert(key).second) return;
        child.dist = std::hypot(goal.getMidX() - x, goal.getMidY() - y);
        bool const newArea = areas.insert({static_cast<int>(x / 90.f), static_cast<int>(y / 90.f)}).second;
        if (newArea || child.dist < nearest - 15.f) {
            nearest = std::min(nearest, child.dist);
            stale = dry = 0;
        }
        child.len = mode ? 8 : 24;
        child.todo = moves(child.held, x);
        if (lines) lines->drawSegment(parent.at, child.at, 0.6f, ccc4f(0.3f, 1.f, 0.4f, 0.7f));
        stack.push_back(std::move(child));
        if (stack.size() + shelf.size() > 4000) {
            if (!shelf.empty()) shelf.pop_front();
            else stack.erase(stack.begin());
        }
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
        tried = stale = dry = 0;
        used = 0;
        Node root;
        root.at = pl->m_player1->getPosition();
        root.todo = moves(root.held, root.at.x);
        stack = {root};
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
            while (phase == SEARCH && std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(30))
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
