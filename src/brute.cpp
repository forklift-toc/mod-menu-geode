#include "brute.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int SEG = 120;       // ticks per checkpoint (0.5 s)
    constexpr int BACK = 96;       // how far before a death new clicks are tried
    constexpr int MAX_TRIES = 250; // per checkpoint, then go back one

    using Plan = std::vector<int>; // ticks where jump flips
    struct Segment {
        std::vector<Plan> todo;    // depth first: the back is tried next
        Plan plan;
        bool startHeld = false;
        int step = 4, tries = 0;
    };

    bool on = false, dead = false;
    int tickNo = 0;
    size_t pos = 0;
    bool held = false;
    std::vector<Segment> stack;

    bool holdingJump(PlayerObject* p) {
        auto it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
        return it != p->m_holdingButtons.end() && it->second;
    }

    void setHold(PlayLayer* pl, bool want) {
        held = want;
        // player 1 goes through the game's own input handler, like a real click
        pl->handleButton(want, static_cast<int>(PlayerButton::Jump), true);
        // dual mode: make sure player 2 ends up the same, however the game routed it
        auto p2 = pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr;
        if (p2 && holdingJump(p2) != want) {
            if (want) p2->pushButton(PlayerButton::Jump);
            else p2->releaseButton(PlayerButton::Jump);
        }
    }

    void say(char const* text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    // the current plan died: choose what to try next
    void fail(PlayLayer* pl) {
        auto* seg = &stack.back();
        seg->tries++;
        int last = seg->plan.empty() ? -1 : seg->plan.back();
        // latest click times go on last, so they are tried first
        // pushed earliest first, so the time just before the death is tried first,
        // and at each time a quick tap before a press that stays held
        std::vector<int> times;
        for (int t = tickNo - 3; t > last && t >= tickNo - BACK; t -= seg->step) times.push_back(t);
        for (auto it = times.rbegin(); it != times.rend(); ++it) {
            Plan hold = seg->plan;
            hold.push_back(*it);
            Plan tap = hold;
            tap.push_back(*it + 4);
            seg->todo.push_back(std::move(hold));
            seg->todo.push_back(std::move(tap));
        }
        while (seg->todo.empty() || seg->tries >= MAX_TRIES) {
            if (seg->step > 1) {
                // nothing worked: start this part again, trying every tick
                seg->step = 1;
                seg->tries = 0;
                seg->todo = {Plan{}};
                break;
            }
            if (stack.size() == 1) {
                on = false;
                setHold(pl, false); // [BUG4]
                say("Trial and error: no route found");
                return;
            }
            stack.pop_back();
            pl->removeCheckpoint(false);
            seg = &stack.back();
        }
        seg->plan = std::move(seg->todo.back());
        seg->todo.pop_back();
    }
}

namespace brute {
    bool isOn() { return on; }

    void toggle() {
        auto pl = PlayLayer::get();
        if (on) {
            on = false;
            if (pl) setHold(pl, false);
            return;
        }
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        stack = {Segment{}};
        on = true;
        dead = false;
        pl->markCheckpoint();
        pl->resetLevel();
    }
}

class $modify(BrutePlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (on && !dead && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            auto const& plan = stack.back().plan;
            while (pos < plan.size() && plan[pos] <= tickNo) {
                setHold(pl, !held);
                pos++;
            }
            tickNo++;
        }
        PlayerObject::update(dt);
    }
};

class $modify(BrutePlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (on && !dead && (player == m_player1 || player == m_player2) && player->m_isDead) {
            dead = true;
            fail(this);
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (!on) return;
        dead = false;
        tickNo = 0;
        pos = 0;
        setHold(this, stack.back().startHeld);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!on || dead || !m_isPracticeMode || tickNo < SEG) return;
        // survived this part: lock it in with a checkpoint
        markCheckpoint();
        Segment next;
        next.startHeld = held;
        stack.push_back(next);
        tickNo = 0;
        pos = 0;
    }

    void levelComplete() {
        if (on) say("Trial and error: level complete");
        on = false;
        PlayLayer::levelComplete();
    }

    void onQuit() {
        on = false;
        stack.clear();
        PlayLayer::onQuit();
    }
};
