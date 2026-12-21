#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <chrono>

using namespace geode::prelude;

// Branch tree bot. It simulates the hidden player ahead. When a branch dies,
// child branches add one jump change shortly before that death (latest
// first). The first branch that survives the whole horizon is played.

namespace {
    constexpr int HORIZON = 240;  // ticks looked ahead (240 = 1 second)
    constexpr int REPLAN = 24;    // ticks between checks
    constexpr int STEP = 2;       // spacing between branches
    constexpr int TAP = 4;        // ticks a tap lasts
    constexpr int WIDTH = 60;     // branches per node

    struct State {
        bool on = false;
        std::vector<int> plan;    // flip ticks, counted from the last check
        int off = REPLAN;
        size_t pos = 0;
        bool held = false;
        int sims = 0, life = 0;
    } s;

    struct Search {
        PlayLayer* pl;
        int limit, sims = 0, best = -1;
        std::chrono::steady_clock::time_point end;
        std::vector<int> flips, bestFlips;

        int run() {
            sims++;
            int life = predictPlan(pl, HORIZON, flips);
            if (life > best) { best = life; bestFlips = flips; }
            return life;
        }

        void branch(int life) {
            int lo = flips.empty() ? 0 : flips.back() + 1;
            for (int k = 0; k < WIDTH && best < HORIZON; k++) {
                int at = life - 1 - k * STEP;
                if (at < lo) return;
                // two moves: a short tap (change and change back), or a lasting change
                for (int len : {TAP, 0}) {
                    if (sims >= limit || std::chrono::steady_clock::now() > end) return;
                    size_t old = flips.size();
                    flips.push_back(at);
                    if (len) flips.push_back(at + len);
                    int child = run();
                    if (child > life && child < HORIZON) branch(child);
                    flips.resize(old);
                }
            }
        }
    };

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

    void replan(PlayLayer* pl) {
        bool deep = Mod::get()->getSavedValue<bool>("bot-boost", false);
        Search q{pl, deep ? 1500 : 500};
        q.end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deep ? 1000 : 300);
        // try what is left of the old plan first
        for (size_t i = s.pos; i < s.plan.size(); i++) q.flips.push_back(std::max(0, s.plan[i] - s.off));
        int life = q.run();
        if (life < HORIZON) {
            q.flips.clear();
            life = q.run();
            if (life < HORIZON) q.branch(life);
            // holding: also search from letting go right now
            if (s.held && q.best < HORIZON) {
                q.flips = {0};
                life = q.run();
                if (life < HORIZON) q.branch(life);
            }
        }
        s.plan = q.bestFlips;
        s.life = q.best;
        s.sims = q.sims;
        s.off = 0;
        s.pos = 0;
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
    bool isOn() { return s.on; }
    char const* text() { return s.on ? "Live Bot: ON" : "Live Bot: OFF"; }
    char const* boostText() {
        return Mod::get()->getSavedValue<bool>("bot-boost", false) ? "Deep Search: ON" : "Deep Search: OFF";
    }
    void toggleBoost() {
        Mod::get()->setSavedValue<bool>("bot-boost", !Mod::get()->getSavedValue<bool>("bot-boost", false));
    }
    int speed() { return std::clamp(Mod::get()->getSavedValue<int>("speed", 1), 1, 20); }
    void setSpeed(int v) { Mod::get()->setSavedValue<int>("speed", std::clamp(v, 1, 20)); }

    void toggle() {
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
        if (!s.on) return;
        setHold(this, false);
        s.held = false;
        s.plan.clear();
        s.off = REPLAN;
        s.pos = 0;
    }

    void onQuit() {
        s.on = false;
        PlayLayer::onQuit();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& label = m_fields->label;
        if (s.on && m_isPracticeMode && !m_player1->m_isDead && s.off >= REPLAN) replan(this);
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
            if (updatesPerFrame() <= 1 || (botRun && !s.on)) break;
            if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(60)) break;
        }
    }
};
