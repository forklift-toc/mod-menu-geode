#include "bot.hpp"
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <set>
#include <vector>

using namespace geode::prelude;

// Every STEP ticks the bot asks the prediction which input survives longest.
// Deaths teach it where the prediction was wrong: it "flips" one decision,
// keeps the flip if that gets further, and undoes old flips at dead ends.
namespace {
    constexpr int STEP = 4;          // ticks per decision
    constexpr int HORIZON = 144;     // how far ahead to predict (0.6s)
    constexpr int MAX_BACK = 120;    // how many decisions back to try

    struct State {
        bool on = false, held = false, died = false;
        GJGameLevel* level = nullptr;
        int tick = 0, best = 0, back = 0, trial = -1, attempts = 0, sinceProgress = 0;
        std::set<int> flips;         // kept corrections
        std::vector<int> order;      // same, oldest first
        float percent = 0.f;
    } s;

    // true = hold jump now
    bool decide(PlayLayer* pl) {
        // one pattern per {from, to}; earlier entries win ties
        std::vector<std::pair<int, int>> options = {
            s.held ? std::pair{0, HORIZON} : std::pair{0, 0},
            s.held ? std::pair{0, 0} : std::pair{0, HORIZON},
        };
        for (int len : {4, 16, 48}) options.push_back({0, len});          // press now
        for (int wait : {4, 12, 28, 56}) options.push_back({wait, HORIZON}); // press later
        for (int wait : {12, 28}) options.push_back({wait, wait + 8});    // tap later

        int bestLife = -1;
        bool hold = s.held;
        for (auto const& [from, to] : options) {
            int life = predictSurvival(pl, HORIZON, from, to);
            if (life > bestLife) {
                bestLife = life;
                hold = from == 0 && to > 0;
            }
            if (life >= HORIZON) break; // safe: no need to look further
        }
        return hold;
    }

    void press(PlayLayer* pl, bool down) {
        for (auto p : {pl->m_player1, pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr}) {
            if (!p) continue;
            if (down) p->pushButton(PlayerButton::Jump);
            else p->releaseButton(PlayerButton::Jump);
        }
    }

    void tick(PlayLayer* pl) {
        if (s.tick % STEP == 0) {
            int i = s.tick / STEP;
            bool want = decide(pl);
            if (s.flips.count(i) || i == s.trial) want = !want;
            if (want != s.held) {
                s.held = want;
                press(pl, want);
            }
        }
        s.tick++;
    }

    // pick the next correction after a death
    void learn() {
        int reached = s.tick / STEP;
        s.attempts++;
        s.sinceProgress++;
        if (reached > s.best + 6) {
            if (s.trial >= 0) {
                s.flips.insert(s.trial);
                s.order.push_back(s.trial);
            }
            s.best = reached;
            s.back = s.sinceProgress = 0;
        }
        s.trial = -1;
        while (s.trial < 0) {
            int i = s.best - (++s.back);
            if (i < 0 || s.back > MAX_BACK) {
                s.back = 0;
                if (s.order.empty()) return; // one plain run, then start over
                // dead end: drop the newest correction
                s.flips.erase(s.order.back());
                s.order.pop_back();
                s.best = std::max(0, s.best - 8);
                continue;
            }
            if (!s.flips.count(i)) s.trial = i;
        }
    }

    float gameSpeed() {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_isPracticeMode || pl->m_isPaused) return 1.f;
        int v = bot::speed();
        if (s.on && Mod::get()->getSavedValue<bool>("bot-boost", false)) {
            if (s.sinceProgress >= 90) v *= 4;
            else if (s.sinceProgress >= 30) v *= 2;
        }
        return static_cast<float>(std::min(v, 20));
    }
}

namespace bot {
    bool isOn() { return s.on; }
    char const* text() { return s.on ? "Live Bot: ON" : "Live Bot: OFF"; }
    char const* boostText() {
        return Mod::get()->getSavedValue<bool>("bot-boost", false) ? "Stuck Boost: ON" : "Stuck Boost: OFF";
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
        } else if (pl && pl->m_isPracticeMode) {
            s = State();
            s.on = s.died = true; // "died" makes the next frame restart
            s.level = pl->m_level;
            s.tick = -1;
        } else {
            Notification::create("Start practice mode first", NotificationIcon::Info, 1.5f)->show();
        }
    }
}

class $modify(BotPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (s.on && !s.died && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) tick(pl);
        PlayerObject::update(dt);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        // only real players; the hidden predictor is ignored
        if (s.on && (player == m_player1 || player == m_player2) && player->m_isDead) s.died = true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        s.tick = 0;
        s.held = s.died = false;
        if (!m_isPracticeMode || m_level != s.level) s.on = false;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& label = m_fields->label;
        if (!label) {
            if (!s.on) return;
            label = CCLabelBMFont::create("", "chatFont.fnt");
            label->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            label->setPosition({win.width / 2, win.height - 30.f});
            this->addChild(label, 1000);
        }
        label->setVisible(s.on);
        if (!s.on) return;
        label->setString(fmt::format("Bot: attempt {}, furthest {:.1f}%, fixes {}, speed {}x",
            s.attempts + 1, s.percent, s.flips.size(), static_cast<int>(gameSpeed())).c_str());
        if (s.died) {
            if (s.tick >= 0) { // -1 = just switched on, nothing to learn
                s.percent = std::max(s.percent, this->getCurrentPercent());
                learn();
            }
            this->removeAllCheckpoints();
            this->resetLevel();
        }
    }
};

class $modify(BotScheduler, CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt * gameSpeed());
    }
};
