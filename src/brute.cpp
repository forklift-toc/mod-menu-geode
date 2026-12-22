// ===== REPLACE THIS FILE IN REPO: src/brute.cpp =====
#include "brute.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <queue>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int SEG = 120;       // ticks per checkpoint (0.5 s)
    constexpr int BACK = 96;       // how far before a death new clicks are tried
    constexpr int MAX_TRIES = 1500; // per checkpoint, then go back one

    using Plan = std::vector<int>; // ticks where jump flips
    struct Segment {
        // best first: plans that got farthest are tried first
        std::priority_queue<std::pair<int, Plan>> todo;
        std::map<int, int> visits; // deaths per spot, so one dead end can't eat the budget
        Plan plan;
        bool startHeld = false;
        int step = 4, tries = 0;
    };

    bool on = false, dead = false;
    int k = 1; // physics steps per 1/240 s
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
        int const crowd = seg->visits[tickNo / (4 * k)]++ * 16;
        // every tick just before the death, wider steps farther back
        for (int t = tickNo - 1; t > last && t >= tickNo - BACK * k;) {
            int const dist = tickNo - t;
            int const rank = (tickNo * 2 - dist) / k - static_cast<int>(seg->plan.size()) - crowd;
            for (int len : {0, 1, 4 * k, 12 * k}) {
                Plan next = seg->plan;
                next.push_back(t);
                if (len) next.push_back(t + len);
                seg->todo.push({rank, std::move(next)});
            }
            t -= dist < 12 ? 1 : seg->step * k;
        }
        while (seg->todo.empty() || seg->tries >= MAX_TRIES) {
            if (seg->step > 1) {
                // nothing worked: start this part again, trying every tick
                seg->step = 1;
                seg->tries = 0;
                seg->todo = {};
                seg->visits.clear();
                seg->todo.push({0, Plan{}});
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
        seg->plan = seg->todo.top().second;
        seg->todo.pop();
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
        if (on && !dead && pl && pl->m_isPracticeMode && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            auto const& plan = stack.back().plan;
            while (pos < plan.size() && plan[pos] <= tickNo) {
                setHold(pl, !held);
                pos++;
            }
            tickNo++;
            k = std::clamp(static_cast<int>(std::lround(0.25f / dt)), 1, 16);
        }
        PlayerObject::update(dt);
    }
};

class $modify(BrutePlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (on && !dead && m_isPracticeMode && (player == m_player1 || player == m_player2) && player->m_isDead) {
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
        // left practice mode: stop instead of pressing in a normal run
        if (on && !m_isPracticeMode) {
            on = false;
            setHold(this, false);
        }
        if (!on || dead || tickNo < SEG * k) return;
        // survived this part: lock it in with a checkpoint
        markCheckpoint();
        // only keep the best few fallbacks of a finished part, to save memory
        std::priority_queue<std::pair<int, Plan>> keep;
        auto& old = stack.back().todo;
        while (!old.empty() && keep.size() < 200) { keep.push(old.top()); old.pop(); }
        old = std::move(keep);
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
