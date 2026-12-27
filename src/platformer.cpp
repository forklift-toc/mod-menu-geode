// Platformer search: runs the real game from checkpoints, so every gamemode,
// portal, orb and trigger behaves exactly as the game does it. Searches like
// tree search: depth first, jumps back when stuck, finer steps if that fails
#include "bot.hpp"
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <chrono>
#include <Geode/ui/Notification.hpp>
#include <cmath>
#include <algorithm>
#include <deque>
#include <memory>
#include <set>
#include <tuple>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int STALL = 400;         // moves without progress before jumping back
    constexpr size_t MAX_OPEN = 600;   // checkpoints kept, for phone memory
    constexpr int END_TRIGGER = 3600;

    // dir: -1 left, 0 idle, 1 right. fresh: let go and press again (for orbs)
    struct Input { int dir = 0; bool jump = false; bool fresh = false; };
    struct Move { Input in; int ticks = 0; std::shared_ptr<Move> prev; };
    struct Node {
        Ref<CheckpointObject> cp; std::shared_ptr<Move> path; Input held;
        std::vector<Input> todo; // moves left to try, next one at the back
        int len = 24;            // ticks per move from here
        float dist = 0.f;        // to the end trigger
    };
    using Key = std::tuple<int, int, int, int, int, int>;

    enum Phase { OFF, SEARCH, REPLAY };
    Phase phase = OFF;
    std::vector<Node> stack;           // the branch being searched
    std::deque<Node> shelf;            // set aside by a jump back, searched later
    std::set<Key> seen;
    std::set<std::pair<int, int>> areas; // 3x3 block areas reached
    int stale = 0, dry = 0, fine = 0;
    float nearest = 0.f;
    Node current, root;
    std::vector<std::pair<Input, int>> route;
    Input now;
    int tickNo = 0, tried = 0;
    size_t step = 0, baseCount = 0;
    bool pendingLoad = false, died = false, solved = false;
    CCPoint goal;

    void say(std::string const& text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    void press(PlayLayer* pl, PlayerButton b, bool down) {
        pl->handleButton(down, static_cast<int>(b), true);
    }

    // prev = what was held going into this tick
    void apply(PlayLayer* pl, Input want, Input prev, bool loaded) {
        if (loaded || want.dir != prev.dir) {
            press(pl, PlayerButton::Left, false);
            press(pl, PlayerButton::Right, false);
            if (want.dir < 0) press(pl, PlayerButton::Left, true);
            if (want.dir > 0) press(pl, PlayerButton::Right, true);
        }
        if (loaded && want.jump && prev.jump) {
            // still holding: a new press would fire orbs or flip swing again
            int const j = static_cast<int>(PlayerButton::Jump);
            pl->m_player1->m_holdingButtons[j] = true;
            if (pl->m_gameState.m_isDualMode && pl->m_player2) pl->m_player2->m_holdingButtons[j] = true;
        }
        else if (want.fresh) {
            jumpinput::setHold(pl, false, true);
            jumpinput::setHold(pl, true, true);
        }
        else if (loaded || want.jump != prev.jump) jumpinput::setHold(pl, want.jump, true);
    }

    void releaseAll(PlayLayer* pl) {
        press(pl, PlayerButton::Left, false);
        press(pl, PlayerButton::Right, false);
        jumpinput::setHold(pl, false, true);
    }

    void stop(PlayLayer* pl, std::string const& why) {
        phase = OFF;
        pendingLoad = false;
        if (pl) releaseAll(pl);
        stack.clear();
        shelf.clear();
        seen.clear();
        areas.clear();
        current = {};
        root = {};
        if (!why.empty()) say(why);
    }

    // respawn at a saved node
    void load(PlayLayer* pl, Node const& n) {
        auto list = pl->m_checkpointArray;
        while (list->count() > baseCount) pl->removeCheckpoint(false);
        list->addObject(n.cp);
        for (auto p : {pl->m_player1, pl->m_player2})
            if (p) p->m_pendingCheckpoint = nullptr;
        pl->resetLevel();
        list->removeLastObject();
        tickNo = 0;
        died = false;
    }

    Ref<CheckpointObject> save(PlayLayer* pl) {
        Ref<CheckpointObject> cp = pl->markCheckpoint();
        pl->removeCheckpoint(false);
        return cp;
    }

    int modeOf(PlayerObject* p) {
        return p->m_isShip ? 1 : p->m_isBird ? 2 : p->m_isBall ? 3 : p->m_isDart ? 4
            : p->m_isRobot ? 5 : p->m_isSpider ? 6 : p->m_isSwing ? 7 : 0;
    }

    // same decision timing idea as tree search: flying and ball need more of it
    int stepFor(PlayerObject* p) {
        int const base = p->m_isDart ? 4 : p->m_isBall ? 8
            : p->m_isShip || p->m_isBird || p->m_isSwing || p->m_isSpider ? 12 : 24;
        return std::max(4, base >> fine);
    }

    // keep doing the same thing first, then head toward the end
    std::vector<Input> moves(Input held, float x) {
        int const toward = goal.x >= x ? 1 : -1;
        std::vector<Input> list = {{held.dir, held.jump, false}};
        for (int dir : {toward, -toward, 0})
            for (bool jump : {held.jump, !held.jump})
                if (dir != held.dir || jump != held.jump) list.push_back({dir, jump, false});
        if (held.jump)
            for (int dir : {toward, -toward, 0}) list.push_back({dir, true, true});
        std::reverse(list.begin(), list.end());
        return list;
    }

    void push(PlayLayer* pl, Node node) {
        auto p = pl->m_player1;
        float const x = p->getPositionX(), y = p->getPositionY();
        int const mode = modeOf(p);
        int const flags = mode | (p->m_isUpsideDown ? 8 : 0) | (p->m_isOnGround ? 16 : 0)
            | (p->m_vehicleSize < 1.f ? 32 : 0) | (node.held.jump ? 64 : 0) | (p->m_isDashing ? 128 : 0);
        // ship and wave: small differences decide the next gap
        bool const flies = mode == 1 || mode == 2 || mode == 4 || mode == 7;
        Key const key{static_cast<int>(x / (flies ? 5.f : 10.f)), static_cast<int>(y / (flies ? 3.f : 10.f)),
            static_cast<int>(std::lround(p->m_yVelocity * (flies ? 4 : 1))),
            static_cast<int>(std::lround(p->m_platformerXVelocity)), flags,
            static_cast<int>(p->m_playerSpeed * 10.f)};
        if (!seen.insert(key).second) return;
        node.dist = std::hypot(goal.x - x, goal.y - y);
        bool const newArea = areas.insert({static_cast<int>(x / 90.f), static_cast<int>(y / 90.f)}).second;
        if (newArea || node.dist < nearest - 15.f) {
            nearest = std::min(nearest, node.dist);
            stale = dry = 0;
        }
        node.len = stepFor(p);
        node.todo = moves(node.held, x);
        node.cp = save(pl);
        stack.push_back(std::move(node));
        if (stack.size() + shelf.size() > MAX_OPEN) {
            if (!shelf.empty()) shelf.pop_front();
            else stack.erase(stack.begin());
        }
    }

    void takeShelved() {
        auto best = std::min_element(shelf.begin(), shelf.end(),
            [](Node const& a, Node const& b) { return a.dist < b.dist; });
        stack.push_back(std::move(*best));
        shelf.erase(best);
    }

    void next(PlayLayer* pl) {
        while (!stack.empty() && stack.back().todo.empty()) stack.pop_back();
        // stuck: set the newest branches aside and try from farther back
        if (++stale >= STALL && stack.size() > 1) {
            for (size_t n = std::min<size_t>(stack.size() / 2, 40); n > 0; n--) {
                shelf.push_back(std::move(stack.back()));
                stack.pop_back();
            }
            stale = 0;
            if (++dry >= 3) {
                takeShelved();
                dry = 0;
            }
        }
        if (stack.empty() && !shelf.empty()) takeShelved();
        if (stack.empty()) {
            if (fine >= 2) return stop(pl, "Platformer search: no route found");
            fine++; // nothing worked: start again with finer timing
            seen.clear();
            areas.clear();
            Node again = root;
            again.len = std::max(4, root.len / 2);
            root = again;
            stack.push_back(again);
            say("Trying finer timing");
        }
        current = stack.back();
        now = stack.back().todo.back();
        stack.back().todo.pop_back();
        load(pl, current);
        apply(pl, now, current.held, true);
        if (++tried % 500 == 0)
            say(fmt::format("{} moves, {:.0f} blocks from end", tried, nearest / 30.f));
    }

    void startReplay(PlayLayer* pl) {
        phase = REPLAY;
        step = 0;
        solved = false;
        load(pl, root);
        if (route.empty()) return stop(pl, "Route is empty");
        apply(pl, route[0].first, root.held, true);
        say("Route found, replaying");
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
        goal = end->getPosition();
        baseCount = pl->m_checkpointArray->count();
        releaseAll(pl);
        root = {};
        root.cp = save(pl);
        current = {};
        route.clear();
        tried = stale = dry = fine = 0;
        nearest = 1e9f;
        solved = false;
        phase = SEARCH;
        push(pl, root);
        root = stack.back();
        pendingLoad = true;
        say("Platformer search started. Close the menu");
    }
}

// while searching, run whole game frames back to back and only draw the last
// one. Same physics per frame, just many more of them per second
class $modify(PlatformerScheduler, cocos2d::CCScheduler) {
    void update(float dt) {
        auto const begin = std::chrono::steady_clock::now();
        CCScheduler::update(dt);
        for (int i = 1; i < 32 && phase == SEARCH; i++) {
            auto pl = PlayLayer::get();
            if (!pl || pl->m_isPaused) break;
            // leave time to draw, so the screen and buttons still respond
            if (std::chrono::steady_clock::now() - begin > std::chrono::milliseconds(30)) break;
            CCScheduler::update(dt);
        }
    }
};

class $modify(PlatformerPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (phase != OFF && !pendingLoad && !died && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            if (phase == REPLAY) {
                while (step < route.size() && tickNo >= route[step].second) {
                    Input const prev = route[step].first;
                    tickNo = 0;
                    if (++step < route.size()) apply(pl, route[step].first, prev, false);
                }
            }
            tickNo++;
        }
        PlayerObject::update(dt);
    }
};

class $modify(PlatformerLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (phase != OFF && (player == m_player1 || player == m_player2) && player->m_isDead) died = true;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (phase == OFF) return;
        if (!m_isPracticeMode) return stop(this, "");
        if (phase == REPLAY) {
            if (died) stop(this, "Replay drifted from the search and died");
            else if (step >= route.size()) releaseAll(this);
            return;
        }
        if (solved) return startReplay(this);
        if (pendingLoad) { // first move
            pendingLoad = false;
            return next(this);
        }
        if (died) return next(this);
        if (tickNo < current.len) return;
        Node child;
        child.path = std::make_shared<Move>(Move{now, tickNo, current.path});
        child.held = {now.dir, now.jump, false};
        push(this, std::move(child));
        next(this);
    }

    void levelComplete() {
        if (phase == SEARCH) { // keep the route and prove it from the start
            if (solved) return;
            route = {{now, tickNo + current.len}};
            for (auto m = current.path; m; m = m->prev) route.insert(route.begin(), {m->in, m->ticks});
            solved = true;
            return;
        }
        if (phase == REPLAY) stop(this, "Platformer level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        stop(nullptr, "");
        PlayLayer::onQuit();
    }
};
