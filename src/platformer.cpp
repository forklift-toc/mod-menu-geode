// Platformer search: runs the real game from checkpoints, so every gamemode,
// portal, orb and trigger behaves exactly as the game does it. Best-first:
// expands whatever is closest to the end trigger in the least visited area
#include "bot.hpp"
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int STEP = 24;           // ticks per move (0.1 s at 240)
    constexpr size_t MAX_OPEN = 600;   // checkpoints kept, for phone memory
    constexpr int END_TRIGGER = 3600;

    struct Input { int dir = 0; bool jump = false; }; // dir: -1 left, 0 idle, 1 right
    struct Move { Input in; int ticks = 0; std::shared_ptr<Move> prev; };
    struct Node { Ref<CheckpointObject> cp; std::shared_ptr<Move> path; Input held; };
    using Key = std::tuple<int, int, int, int, int, int>;

    enum Phase { OFF, SEARCH, REPLAY };
    Phase phase = OFF;
    std::multimap<float, Node> open;   // lowest score first
    std::set<Key> seen;
    std::map<std::pair<int, int>, int> visits; // 3x3 block areas
    Node current, root;
    std::vector<std::pair<Input, int>> route;
    Input now;
    int action = 0, tickNo = 0, tried = 0;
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
        open.clear();
        seen.clear();
        visits.clear();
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

    void push(PlayLayer* pl, Node node) {
        auto p = pl->m_player1;
        float const x = p->getPositionX(), y = p->getPositionY();
        int const flags = modeOf(p) | (p->m_isUpsideDown ? 8 : 0) | (p->m_isOnGround ? 16 : 0)
            | (p->m_vehicleSize < 1.f ? 32 : 0) | (node.held.jump ? 64 : 0) | (p->m_isDashing ? 128 : 0);
        Key const key{static_cast<int>(x / 10.f), static_cast<int>(y / 10.f),
            static_cast<int>(std::lround(p->m_yVelocity)),
            static_cast<int>(std::lround(p->m_platformerXVelocity)), flags,
            static_cast<int>(p->m_playerSpeed * 10.f)};
        if (!seen.insert(key).second) return;
        int const crowd = visits[{static_cast<int>(x / 90.f), static_cast<int>(y / 90.f)}]++;
        float const score = std::hypot(goal.x - x, goal.y - y) + crowd * 60.f;
        node.cp = save(pl);
        open.emplace(score, std::move(node));
        if (open.size() > MAX_OPEN) open.erase(std::prev(open.end()));
    }

    // start the next move: 6 per node, then take the best open node
    void next(PlayLayer* pl) {
        if (action >= 6 || !current.cp) {
            if (open.empty()) return stop(pl, "Platformer search: no route found");
            current = std::move(open.begin()->second);
            open.erase(open.begin());
            action = 0;
        }
        int const dirs[] = {1, -1, 0};
        now = {dirs[action % 3], action >= 3};
        action++;
        load(pl, current);
        apply(pl, now, current.held, true);
        if (++tried % 500 == 0) say(fmt::format("{} moves tried, {} open", tried, open.size()));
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
        root = {save(pl), nullptr, {}};
        current = {};
        route.clear();
        tried = action = 0;
        solved = false;
        phase = SEARCH;
        push(pl, root);
        pendingLoad = true;
        say("Platformer search started. Close the menu");
    }
}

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
        if (tickNo < STEP) return;
        push(this, {nullptr, std::make_shared<Move>(Move{now, tickNo, current.path}), now});
        next(this);
    }

    void levelComplete() {
        if (phase == SEARCH) { // keep the route and prove it from the start
            if (solved) return;
            route = {{now, tickNo + STEP}};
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
