
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <queue>
#include <set>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr int SEG = 120;       // ticks per checkpoint (0.5 s)
    constexpr int BACK = 96;       // how far before a death new clicks are tried
    constexpr int MAX_TRIES = 1500; // per checkpoint, then go back one

    using Plan = std::vector<int>; // flips, sorted: tick * 2 + player (0 or 1)
    struct Segment {
        // best first: plans that got farthest are tried first
        std::priority_queue<std::pair<int, Plan>> todo;
        std::map<int, int> visits; // deaths per spot, so one dead end can't eat the budget
        std::set<uint64_t> queued; // never replay the same plan twice
        Plan plan;
        bool startHeld[2] = {false, false};
        Ref<CheckpointObject> cp; // where this part starts
        int step = 4, tries = 0;
    };

    bool on = false, dead = false;
    int k = 1; // physics steps per 1/240 s
    int tickNo = 0;
    size_t pos = 0;
    bool held[2] = {false, false};
    int deadSide = 0;
    std::vector<Segment> stack;

    void setHold(PlayLayer* pl, int side, bool want) {
        held[side] = want;
        if (bot::split(pl)) jumpinput::setSide(pl, side, want);
        else if (side == 0) jumpinput::setHold(pl, want, true);
    }
    void releaseAll(PlayLayer* pl) {
        setHold(pl, 0, false);
        setHold(pl, 1, false);
    }

    // FNV-1a: remembering a number per plan is much smaller than the plan
    uint64_t hashPlan(Plan const& p) {
        uint64_t h = 1469598103934665603ull;
        for (int t : p) h = (h ^ static_cast<uint32_t>(t)) * 1099511628211ull;
        return h;
    }

    void say(char const* text) {
        Notification::create(text, NotificationIcon::Info, 2.f)->show();
    }

    // drop checkpoints placed after ours (manual or practice auto), so the
    // respawn is at the start of the current part
    void trim(PlayLayer* pl) {
        auto points = pl->m_checkpointArray;
        CCObject* mine = stack.back().cp.data();
        if (!points || !mine || !points->containsObject(mine)) return;
        while (points->lastObject() != mine) pl->removeCheckpoint(false);
    }

    // the current plan died: choose what to try next
    void fail(PlayLayer* pl) {
        auto* seg = &stack.back();
        seg->tries++;
        int last = -1; // this player's latest flip
        for (int c : seg->plan) if (c % 2 == deadSide) last = c / 2;
        int const crowd = seg->visits[tickNo / (4 * k)]++ * 16;
        // every tick just before the death, wider steps farther back
        for (int t = tickNo - 1; t > last && t >= tickNo - BACK * k;) {
            int const dist = tickNo - t;
            int const rank = (tickNo * 2 - dist) / k - static_cast<int>(seg->plan.size()) - crowd;
            for (int len : {0, 1, 4 * k, 12 * k}) {
                Plan next = seg->plan;
                next.push_back(t * 2 + deadSide);
                if (len) next.push_back((t + len) * 2 + deadSide);
                std::sort(next.begin(), next.end());
                if (seg->queued.insert(hashPlan(next)).second) seg->todo.push({rank, std::move(next)});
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
                seg->queued = {hashPlan(Plan{})};
                seg->todo.push({0, Plan{}});
                break;
            }
            if (stack.size() == 1) {
                on = false;
                releaseAll(pl);
                say("Trial and error: no route found");
                return;
            }
            trim(pl);
            auto points = pl->m_checkpointArray;
            CCObject* mine = seg->cp.data();
            if (points && mine && points->lastObject() == mine) pl->removeCheckpoint(false);
            stack.pop_back();
            seg = &stack.back();
        }
        seg->plan = seg->todo.top().second;
        seg->todo.pop();
        trim(pl);
    }
}

namespace brute {
    bool isOn() { return on; }

    void toggle() {
        auto pl = PlayLayer::get();
        if (on) {
            on = false;
            if (pl) releaseAll(pl);
            return;
        }
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        if (pl && pl->m_level && pl->m_level->isPlatformer()) return say("Platformer levels are not supported");
        stack = {Segment{}};
        stack.back().queued.insert(hashPlan(Plan{}));
        on = true;
        dead = false;
        stack.back().cp = pl->markCheckpoint();
        pl->resetLevel();
    }
}

class $modify(BrutePlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (on && !dead && pl && pl->m_isPracticeMode && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            auto const& plan = stack.back().plan;
            while (pos < plan.size() && plan[pos] / 2 <= tickNo) {
                int const side = plan[pos] % 2;
                setHold(pl, side, !held[side]);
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
            deadSide = bot::split(this) && player == m_player2 ? 1 : 0;
            fail(this);
        }
    }

    void resetLevel() {
        if (on) { // crash guard, see bot.cpp
            for (auto p : {m_player1, m_player2}) {
                if (p) p->m_pendingCheckpoint = nullptr;
            }
        }
        PlayLayer::resetLevel();
        if (!on) return;
        CCObject* mine = stack.back().cp.data();
        if (mine && (!m_checkpointArray || !m_checkpointArray->containsObject(mine))) {
            on = false;
            releaseAll(this);
            return say("Trial and error: level restarted, stopped");
        }
        dead = false;
        tickNo = 0;
        pos = 0;
        setHold(this, 0, stack.back().startHeld[0]);
        setHold(this, 1, stack.back().startHeld[1]);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        // left practice mode: stop instead of pressing in a normal run
        if (on && !m_isPracticeMode) {
            on = false;
            releaseAll(this);
        }
        if (!on || dead || tickNo < SEG * k) return;
        // survived this part: lock it in with a checkpoint
        auto cp = markCheckpoint();
        // only keep the best few fallbacks of a finished part, to save memory
        std::priority_queue<std::pair<int, Plan>> keep;
        auto& old = stack.back().todo;
        while (!old.empty() && keep.size() < 200) { keep.push(old.top()); old.pop(); }
        old = std::move(keep);
        Segment next;
        next.startHeld[0] = held[0];
        next.startHeld[1] = held[1];
        next.cp = cp;
        next.queued.insert(hashPlan(Plan{}));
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
