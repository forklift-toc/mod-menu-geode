#include "bot.hpp"
#include "brute.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <tuple>

using namespace geode::prelude;

// Branch tree bot. The tree grows one short chunk at a time, each branch
// either holding or releasing. Branches that die are cut, and branches that
// end up in nearly the same state are merged, so the ones kept are spread out.

namespace {
    constexpr int HORIZON = 240;  // ticks looked ahead (240 = 1 second)
    constexpr int REPLAN = 48;    // ticks between checks

    struct State {
        bool on = false;
        std::vector<int> plan;    // flip ticks, counted from the last check
        int off = REPLAN;
        size_t pos = 0;
        bool held = false;
        int sims = 0, life = 0;
        bool blind = false;       // last search ran into something unknown
    } s;

    // ---- swarm view -------------------------------------------------------

    constexpr int MAX_PATHS = 120;
    Ref<CCDrawNode> swarm;
    std::vector<CCPoint> path, bestPath;
    int drawn = 0;

    bool trialOn() { return Mod::get()->getSavedValue<bool>("bot-trial", false); }
    bool swarmOn() { return Mod::get()->getSavedValue<bool>("bot-swarm", false); }

    void drawPath(std::vector<CCPoint> const& pts, ccColor4F col, float width) {
        for (size_t i = 1; i < pts.size(); i++) swarm->drawSegment(pts[i - 1], pts[i], width, col);
    }

    void clearSwarm(PlayLayer* pl) {
        if (swarm) swarm->removeFromParent();
        swarm = nullptr;
        drawn = 0;
        bestPath.clear();
        if (!pl || !swarmOn() || !pl->m_objectLayer) return;
        swarm = CCDrawNode::create();
        pl->m_objectLayer->addChild(swarm, 999);
    }

    // green survived, red with an X died
    void showBranch(bool died) {
        if (!swarm || path.empty() || drawn >= MAX_PATHS) return;
        drawn++;
        auto col = died ? ccc4f(1.f, 0.2f, 0.2f, 0.35f) : ccc4f(0.2f, 1.f, 0.3f, 0.35f);
        drawPath(path, col, 0.4f);
        if (!died) return;
        auto p = path.back();
        swarm->drawSegment({p.x - 3.f, p.y - 3.f}, {p.x + 3.f, p.y + 3.f}, 0.6f, col);
        swarm->drawSegment({p.x - 3.f, p.y + 3.f}, {p.x + 3.f, p.y - 3.f}, 0.6f, col);
    }

    // ---- moving objects ---------------------------------------------------

    struct Seen { CCPoint pos; int hot = 0; };
    std::vector<GameObject*> close, moving;
    std::map<GameObject*, Seen> watch;
    int rescan = 0;

    void forgetMovers() {
        close.clear();
        moving.clear();
        watch.clear();
        rescan = 0;
    }

    // an object counts as moving for 60 frames after it last changed place
    void findMovers(PlayLayer* pl) {
        float x = pl->m_player1->getPositionX();
        if (rescan-- <= 0 && pl->m_objects) {
            rescan = 9;
            close.clear();
            for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
                if (!obj || obj->m_isTrigger || obj->m_objectType == GameObjectType::Decoration) continue;
                float dx = obj->getPositionX() - x;
                if (dx > -100.f && dx < 600.f) close.push_back(obj);
            }
        }
        moving.clear();
        for (auto obj : close) {
            auto pos = obj->getPosition();
            auto [it, fresh] = watch.try_emplace(obj, Seen{pos});
            auto& w = it->second;
            if (!fresh && (std::abs(pos.x - w.pos.x) > 0.05f || std::abs(pos.y - w.pos.y) > 0.05f)) w.hot = 60;
            else if (w.hot > 0) w.hot--;
            w.pos = pos;
            if (w.hot > 0) moving.push_back(obj);
        }
    }

    // ---- jump input -------------------------------------------------------

    bool holding(PlayerObject* p) {
        auto it = p->m_holdingButtons.find(static_cast<int>(PlayerButton::Jump));
        return it != p->m_holdingButtons.end() && it->second;
    }

    void setHold(PlayLayer* pl, bool want) {
        for (auto p : {pl->m_player1, pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr}) {
            if (!p) continue;
            bool cur = holding(p);
            if (want && !cur) p->pushButton(PlayerButton::Jump);
            else if (!want && cur) p->releaseButton(PlayerButton::Jump);
        }
    }

    struct Branch {
        std::vector<int> flips;
        bool held;
        float y = 0.f, vy = 0.f;
    };

    bool deepOn() { return Mod::get()->getSavedValue<bool>("bot-boost", false); }
    bool spreadOn() { return Mod::get()->getSavedValue<bool>("bot-spread", true); }

    // a search that can stop after any branch and carry on next frame
    struct Search {
        bool active = false;
        std::vector<Branch> beam, next;
        std::set<std::tuple<int, int, bool, int>> seen;
        bool blind = false; // the best path ends in something we can't simulate
        std::vector<int> best;
        int life = 0, sims = 0, t = 0, chunk = 12;
        size_t i = 0, width = 24;
        double spent = 0.0, budget = 500.0; // milliseconds
    } q;

    void restart(int chunk) {
        q.chunk = chunk;
        q.t = 0;
        q.i = 0;
        q.next.clear();
        q.seen.clear();
        q.beam = {Branch{{}, s.held}};
    }

    // before the full search: do nothing, then one tap just before the death
    void trySimple(PlayLayer* pl) {
        if (q.life >= HORIZON) return;
        auto attempt = [&](std::vector<int> const& flips) {
            path.clear();
            bool stopped = false;
            int got = predictPlan(pl, HORIZON, flips, nullptr, nullptr, nullptr, &stopped);
            q.sims++;
            showBranch(got < HORIZON && !stopped);
            if (got > q.life) { q.life = got; q.best = flips; q.blind = stopped; bestPath = path; }
            return got;
        };
        std::vector<int> base;
        if (s.held) base.push_back(0); // let go first
        int death = attempt(base);
        for (int t = death - 6; t > 0 && t >= death - 72 && q.life < HORIZON; t -= 6) {
            auto flips = base;
            flips.push_back(t);
            flips.push_back(t + 4);
            attempt(flips);
        }
    }

    void begin(PlayLayer* pl) {
        q = Search();
        q.active = true;
        q.width = deepOn() ? 48 : 24;
        q.budget = deepOn() ? 1500.0 : 500.0;
        // keep the rest of the old plan if it is still safe
        for (size_t i = s.pos; i < s.plan.size(); i++) q.best.push_back(std::max(0, s.plan[i] - s.off));
        q.life = predictPlan(pl, HORIZON, q.best, nullptr, nullptr, nullptr, &q.blind);
        q.sims = 1;
        clearSwarm(pl);
        restart(deepOn() ? 8 : 12);
        trySimple(pl);
    }

    void finish() {
        q.active = false;
        if (swarm) drawPath(bestPath, ccc4f(1.f, 0.9f, 0.1f, 1.f), 1.f);
        s.plan = q.best;
        s.life = q.life;
        s.blind = q.blind;
        s.sims = q.sims;
        s.off = 0;
        s.pos = 0;
    }

    // works for about `slice` milliseconds, then returns
    void step(PlayLayer* pl, double slice) {
        using clock = std::chrono::steady_clock;
        auto t0 = clock::now();
        auto used = [&] { return std::chrono::duration<double, std::milli>(clock::now() - t0).count(); };
        while (q.life < HORIZON && q.spent + used() < q.budget) {
            if (q.i >= q.beam.size()) {
                // this layer is done: keep an even spread from lowest to highest
                if (q.next.size() > q.width) {
                    std::sort(q.next.begin(), q.next.end(), [](Branch const& a, Branch const& b) { return a.y < b.y; });
                    std::vector<Branch> kept;
                    for (size_t k = 0; k < q.width; k++) kept.push_back(q.next[k * (q.next.size() - 1) / (q.width - 1)]);
                    q.next = std::move(kept);
                }
                q.beam = std::move(q.next);
                q.next.clear();
                q.seen.clear();
                q.i = 0;
                q.t += q.chunk;
                if (q.beam.empty() || q.t >= HORIZON) {
                    // dead end: try again with finer clicks
                    if (q.chunk <= 3 || q.blind) break;
                    restart(q.chunk / 2);
                }
                continue;
            }
            if (used() >= slice) break;
            auto const& b = q.beam[q.i++];
            int len = std::min(q.t + q.chunk, HORIZON);
            for (bool hold : {b.held, !b.held}) {
                Branch c = b;
                if (hold != c.held) c.flips.push_back(q.t);
                c.held = hold;
                int flags = 0;
                bool stopped = false;
                path.clear();
                int got = predictPlan(pl, len, c.flips, &c.y, &c.vy, &flags, &stopped);
                q.sims++;
                showBranch(got < len && !stopped);
                if (got > q.life) { q.life = got; q.best = c.flips; q.blind = stopped; bestPath = path; }
                if (got < len) continue;
                if (q.seen.emplace(std::lround(c.y / 3.f), std::lround(c.vy * 2.f), c.held, flags).second)
                    q.next.push_back(std::move(c));
            }
        }
        q.spent += used();
        if (q.life >= HORIZON || q.spent >= q.budget || ((q.chunk <= 3 || q.blind) && (q.beam.empty() || q.t >= HORIZON)))
            finish();
    }

    // runs inside the player 1 update, before the physics step
    void tick(PlayLayer* pl) {
        while (s.pos < s.plan.size() && s.plan[s.pos] <= s.off) {
            s.held = !s.held;
            setHold(pl, s.held);
            s.pos++;
        }
        s.off++;
    }

    int updatesPerFrame() {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_isPracticeMode || pl->m_isPaused) return 1;
        return bot::speed();
    }
}

namespace bot {
    std::vector<GameObject*> const& movers() { return moving; }
    std::vector<CCPoint>* trace() { return swarm && q.active ? &path : nullptr; }
    char const* methodText() { return trialOn() ? "Method: Trial & Error" : "Method: Simulate"; }
    void toggleMethod() {
        if (s.on || brute::isOn()) toggle(); // switch the running bot off first
        Mod::get()->setSavedValue<bool>("bot-trial", !trialOn());
    }
    char const* swarmText() { return swarmOn() ? "Swarm View: ON" : "Swarm View: OFF"; }
    void toggleSwarm() {
        Mod::get()->setSavedValue<bool>("bot-swarm", !swarmOn());
        clearSwarm(PlayLayer::get());
    }
    bool isOn() { return s.on || brute::isOn(); }
    char const* text() { return s.on || brute::isOn() ? "Live Bot: ON" : "Live Bot: OFF"; }
    char const* boostText() {
        return Mod::get()->getSavedValue<bool>("bot-boost", false) ? "Deep Search: ON" : "Deep Search: OFF";
    }
    void toggleBoost() {
        Mod::get()->setSavedValue<bool>("bot-boost", !Mod::get()->getSavedValue<bool>("bot-boost", false));
    }
    int speed() { return std::clamp(Mod::get()->getSavedValue<int>("speed", 1), 1, 20); }
    void setSpeed(int v) { Mod::get()->setSavedValue<int>("speed", std::clamp(v, 1, 20)); }

    char const* spreadText() { return spreadOn() ? "Spread Search: ON" : "Spread Search: OFF"; }
    void toggleSpread() { Mod::get()->setSavedValue<bool>("bot-spread", !spreadOn()); }

    void toggle() {
        if (trialOn() || brute::isOn()) return brute::toggle();
        q.active = false;
        forgetMovers();
        auto pl = PlayLayer::get();
        if (s.on) {
            s.on = false;
            if (pl) setHold(pl, false);
            return;
        }
        if (!pl || !pl->m_isPracticeMode) {
            Notification::create("Start practice mode first", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        s = State();
        s.held = holding(pl->m_player1);
        s.on = true;
        Notification::create("Bot on", NotificationIcon::Success, 1.f)->show();
    }
}

class $modify(BotPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (s.on && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) tick(pl);
        PlayerObject::update(dt);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    void resetLevel() {
        PlayLayer::resetLevel();
        q.active = false;
        forgetMovers();
        if (swarm) swarm->clear();
        if (!s.on) return;
        setHold(this, false);
        s.held = false;
        s.plan.clear();
        s.blind = false;
        s.off = REPLAN;
        s.pos = 0;
    }

    void onQuit() {
        swarm = nullptr;
        s.on = false;
        q.active = false;
        forgetMovers();
        PlayLayer::onQuit();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& label = m_fields->label;
        if (s.on && !q.active) findMovers(this);
        // check much more often when something nearby is moving
        int due = !moving.empty() ? REPLAN / 4 : s.life < HORIZON ? REPLAN / 2 : REPLAN;
        // unknown ahead: look again as soon as we reach it
        if (s.blind) due = std::min(due, std::max(4, s.life));
        if (s.on && m_isPracticeMode && !m_player1->m_isDead && !q.active && s.off >= due) {
            begin(this);
            // spread off: do the whole search now
            while (q.active && !spreadOn()) step(this, q.budget);
        }
        if (!label) {
            if (!s.on) return;
            label = CCLabelBMFont::create("", "chatFont.fnt");
            label->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            label->setPosition({win.width / 2, win.height - 45.f});
            this->addChild(label, 1000);
        }
        label->setVisible(s.on);
        if (s.on) label->setString(fmt::format("Bot: {} branches, safe for {}/{} ticks", s.sims, s.life, HORIZON).c_str());
    }
};

// Speed: run several normal game updates per frame instead of one huge one, so
// a checkpoint can be placed within a few ticks of the end of a segment.
class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        // spread on: the level waits while the search runs a bit each frame,
        // so the screen and menu stay responsive
        auto pl = PlayLayer::get();
        if (s.on && q.active && pl && !pl->m_isPaused) {
            step(pl, 6.0);
            return;
        }
        int n = updatesPerFrame();
        if (n <= 1) {
            CCScheduler::update(dt);
            return;
        }
        bool botRun = s.on;
        auto t0 = std::chrono::steady_clock::now();
        float d = std::min(dt, 1.f / 30.f);
        for (int i = 0; i < n; i++) {
            CCScheduler::update(d);
            if (updatesPerFrame() <= 1 || (botRun && !s.on) || q.active) break;
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(60)) break;
        }
    }
};
