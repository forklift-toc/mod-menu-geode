// Tree search on the game's own physics, using practice checkpoints as save states.
// A front beam pushes ahead. Every few turns a background search expands an
// older untried state, building backup routes for when the front gets stuck.
// The game can only be in one state at a time, so the two take turns.
#include "bot.hpp"
#include "brute.hpp"
#include "input.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <set>
#include <tuple>

using namespace geode::prelude;

namespace {
    constexpr int COARSE = 12;          // ticks per decision normally (50 ms)
    constexpr int FINE = 1;             // ticks per decision where every branch died
    constexpr int REWIND = 48;          // how far back a dead end is redone finely
    constexpr int FINE_PAST = 48;       // stay fine this far beyond the dead end
    constexpr size_t MAX_HISTORY = 96;  // earlier front layers kept for rewinding
    constexpr int SIDE_EVERY = 4;       // front states expanded per background state
    constexpr size_t MAX_STORED = 600;  // untried states kept (raise for more, uses more memory)

    using Key = std::tuple<int, int, bool, bool, int, int>;
    struct Node {
        Ref<CheckpointObject> cp;
        bool held = false;
        float y = 0.f;
        Key key;
    };

    bool on = false, loaded = false, dead = false, loading = false;
    std::vector<Node> beam, children;
    std::map<int, std::vector<Node>> pool;  // untried states by time (ticks)
    std::deque<std::pair<int, std::vector<Node>>> history; // earlier front layers
    std::map<int, std::set<Key>> visited;   // states already found at each time
    Node job;                               // state being expanded now
    bool hasJob = false, side = false;
    int sideTick = -1, sinceSide = 0;
    size_t at = 0;
    int choice = 0, ticks = 0;
    int now = 0, seg = COARSE, jobSeg = COARSE, fineUntil = 0;

    bool flag(char const* name, bool def) { return Mod::get()->getSavedValue<bool>(name, def); }
    void flip(char const* name, bool def) { Mod::get()->setSavedValue<bool>(name, !flag(name, def)); }
    void say(char const* text) { Notification::create(text, NotificationIcon::Info, 2.f)->show(); }

    void clearSearch() {
        beam.clear();
        children.clear();
        pool.clear();
        visited.clear();
        history.clear();
        job = Node();
        at = 0;
        choice = ticks = now = fineUntil = sinceSide = 0;
        seg = jobSeg = COARSE;
        sideTick = -1;
        loaded = dead = hasJob = side = false;
    }

    void stop(PlayLayer* pl, char const* why) {
        on = false;
        clearSearch();
        if (pl) jumpinput::setHold(pl, false);
        if (why) say(why);
    }

    // snapshot the game as it is now, without leaving a checkpoint behind
    bool snapshot(PlayLayer* pl, bool held, Node& out) {
        auto cp = pl->markCheckpoint();
        if (!cp) return false;
        out.cp = cp;
        pl->removeCheckpoint(false);
        auto p = pl->m_player1;
        auto p2 = pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr;
        out.held = held;
        out.y = p->getPositionY();
        out.key = {
            static_cast<int>(std::lround(out.y / (jobSeg == FINE ? 1.f : 3.f))),
            static_cast<int>(std::lround(p->m_yVelocity * 2.0)),
            static_cast<bool>(p->m_isUpsideDown),
            held,
            p2 ? static_cast<int>(std::lround(p2->getPositionY() / 3.f)) : 0,
            p2 ? static_cast<int>(std::lround(p2->m_yVelocity * 2.0)) : 0
        };
        return true;
    }

    // restore the current node and apply the input being tried
    void load(PlayLayer* pl) {
        auto points = pl->m_checkpointArray;
        points->addObject(job.cp.data());
        loading = true;
        pl->resetLevel();
        loading = false;
        points->removeLastObject();
        if (choice == 1 && job.held) {
            // already holding in this state: keep holding without a new click
            pl->m_player1->m_holdingButtons[jumpinput::jump()] = true;
            if (pl->m_gameState.m_isDualMode && pl->m_player2) pl->m_player2->m_holdingButtons[jumpinput::jump()] = true;
        } else {
            jumpinput::setHold(pl, choice == 1, true);
        }
        ticks = 0;
        dead = false;
        loaded = true;
    }

    void store(int d, Node const& node) {
        pool[d].push_back(node);
        size_t total = 0;
        for (auto const& [key, list] : pool) total += list.size();
        if (total <= MAX_STORED) return;
        // full: forget the earliest state, it is the least likely to be needed
        auto first = pool.begin();
        first->second.erase(first->second.begin());
        if (first->second.empty()) pool.erase(first);
    }

    // continue from the furthest saved states
    bool fromPool(size_t width) {
        if (pool.empty()) return false;
        auto last = std::prev(pool.end());
        now = last->first;
        while (!last->second.empty() && beam.size() < width) {
            beam.push_back(last->second.back());
            last->second.pop_back();
        }
        if (last->second.empty()) pool.erase(last);
        seg = now < fineUntil ? FINE : COARSE;
        return true;
    }

    // go back to an earlier front layer and redo the stretch tick by tick
    bool rewind() {
        if (history.empty()) return false;
        int const target = now - REWIND;
        while (history.size() > 1 && history.back().first > target) history.pop_back();
        fineUntil = std::max(fineUntil, now + FINE_PAST);
        now = history.back().first;
        beam = std::move(history.back().second);
        history.pop_back();
        seg = FINE;
        return true;
    }

    // drop duplicate states, keep a spread of heights, save the rest
    void nextLayer(PlayLayer* pl) {
        std::set<Key> seen;
        std::vector<Node> unique;
        for (auto& n : children) {
            if (seen.insert(n.key).second) unique.push_back(n);
        }
        children.clear();
        at = 0;
        size_t const width = flag("bot-boost", false) ? 40 : 14;
        history.push_back({now, std::move(beam)});
        if (history.size() > MAX_HISTORY) history.pop_front();
        beam.clear();

        if (unique.empty()) { // dead end
            // first try finer timing, then other saved states, then further back
            if (seg != FINE && rewind()) return;
            history.pop_back(); // this layer's states all died
            if (fromPool(width) || rewind()) return;
            return stop(pl, "Bot: no route found");
        }

        std::sort(unique.begin(), unique.end(), [](Node const& a, Node const& b) { return a.y < b.y; });
        now += seg;
        if (now >= fineUntil) seg = COARSE;
        size_t taken = 0;
        for (size_t i = 0; i < unique.size(); i++) {
            // evenly spaced picks across the sorted heights
            if (unique.size() <= width || i * width >= taken * unique.size()) {
                beam.push_back(unique[i]);
                taken++;
            } else {
                store(now, unique[i]);
            }
        }
    }

    // choose the next state to expand: usually the front, sometimes an older one
    void pick() {
        side = false;
        if (sinceSide >= SIDE_EVERY && !pool.empty()) {
            // walk through the depths behind the front in turn, over the whole tree
            auto it = pool.upper_bound(sideTick);
            if (it == pool.end() || it->first >= now) it = pool.begin();
            if (it->first < now) {
                sideTick = it->first;
                job = it->second.back();
                it->second.pop_back();
                if (it->second.empty()) pool.erase(it);
                side = true;
                sinceSide = 0;
            }
        }
        if (!side) {
            job = beam[at++];
            sinceSide++;
        }
        jobSeg = side ? COARSE : seg;
        choice = 0;
        hasJob = true;
    }

    // one trial is over: record it and move on
    void finish(PlayLayer* pl) {
        Node child;
        if (!dead && snapshot(pl, choice == 1, child)) {
            int const d = (side ? sideTick : now) + jobSeg;
            bool const fresh = visited[d].insert(child.key).second;
            if (!side) children.push_back(child);
            else if (fresh) store(d, child);
        }
        loaded = false;
        if (++choice < 2) return;
        hasJob = false;
        if (!side && at >= beam.size()) nextLayer(pl);
    }
}

// main.cpp's trajectory preview still asks for these. The real game moves
// objects itself, so the search needs none of them.
namespace bot {
    std::vector<Mover> const& movers() { static std::vector<Mover> none; return none; }
    bool isMover(GameObject*) { return false; }
    CCPoint shift(Mover const&, float, int) { return {0.f, 0.f}; }
    bool known(Mover const&, int) { return true; }
    std::vector<GameObject*> const& triggers() { static std::vector<GameObject*> none; return none; }
    std::vector<CCPoint>* trace() { return nullptr; }

    bool isOn() { return on || brute::isOn(); }
    char const* text() { return isOn() ? "Live Bot: ON" : "Live Bot: OFF"; }
    char const* boostText() { return flag("bot-boost", false) ? "Deep Search: ON" : "Deep Search: OFF"; }
    void toggleBoost() { flip("bot-boost", false); }
    char const* spreadText() { return flag("bot-spread", true) ? "Spread Search: ON" : "Spread Search: OFF"; }
    void toggleSpread() { flip("bot-spread", true); }
    char const* swarmText() { return flag("bot-swarm", false) ? "Swarm View: ON" : "Swarm View: OFF"; }
    void toggleSwarm() { flip("bot-swarm", false); }
    char const* methodText() { return flag("bot-trial", false) ? "Method: Trial & Error" : "Method: Beam Search"; }
    void toggleMethod() {
        if (isOn()) toggle();
        flip("bot-trial", false);
    }
    int speed() { return std::clamp(Mod::get()->getSavedValue<int>("speed", 1), 1, 20); }
    void setSpeed(int v) { Mod::get()->setSavedValue<int>("speed", std::clamp(v, 1, 20)); }

    void toggle() {
        if (brute::isOn() || (!on && flag("bot-trial", false))) return brute::toggle();
        auto pl = PlayLayer::get();
        if (on) return stop(pl, nullptr);
        if (!pl || !pl->m_isPracticeMode) return say("Start practice mode first");
        if (pl->m_level && pl->m_level->isPlatformer()) return say("Platformer levels are not supported");
        clearSearch();
        Node root;
        if (!snapshot(pl, false, root)) return say("Bot: could not save the game state");
        beam.push_back(root);
        on = true;
        say("Bot on");
    }
}

class $modify(BeamPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (on && loaded && pl && pl->m_player1 == this && dt > 0.f) ticks++;
        PlayerObject::update(dt);
    }
};

class $modify(BeamPlayLayer, PlayLayer) {
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (on && (player == m_player1 || player == m_player2) && player->m_isDead) dead = true;
    }

    void resetLevel() {
        if (on) { // crash guard: forget any half-made checkpoint
            for (auto p : {m_player1, m_player2}) {
                if (p) p->m_pendingCheckpoint = nullptr;
            }
        }
        PlayLayer::resetLevel();
        if (on && !loading) loaded = false; // manual restart: redo this trial
    }

    void levelComplete() {
        if (on) stop(nullptr, "Bot: level complete");
        PlayLayer::levelComplete();
    }

    void onQuit() {
        on = false;
        clearSearch();
        PlayLayer::onQuit();
    }
};

class $modify(BeamScheduler, CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (!on || !pl || pl->m_isPaused) return CCScheduler::update(dt);
        if (!pl->m_isPracticeMode) {
            stop(pl, nullptr);
            return CCScheduler::update(dt);
        }
        // spread on: short slices so the screen stays responsive
        auto const budget = std::chrono::milliseconds(flag("bot-spread", true) ? 16 : 80);
        auto const start = std::chrono::steady_clock::now();
        do {
            if (!hasJob) pick();
            if (!loaded) load(pl);
            // a frame is at most 4 steps, fewer when deciding more often
            CCScheduler::update(std::min(jobSeg, 4) / 240.f);
            if (on && loaded && (dead || ticks >= jobSeg)) finish(pl);
        } while (on && !pl->m_isPaused && std::chrono::steady_clock::now() - start < budget);
    }
};
