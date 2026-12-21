
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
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
    } s;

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

    void replan(PlayLayer* pl) {
        bool deep = Mod::get()->getSavedValue<bool>("bot-boost", false);
        int chunk = deep ? 8 : 12;
        size_t width = deep ? 48 : 24;
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deep ? 1500 : 500);

        // keep the rest of the old plan if it is still safe
        std::vector<int> old;
        for (size_t i = s.pos; i < s.plan.size(); i++) old.push_back(std::max(0, s.plan[i] - s.off));
        int life = predictPlan(pl, HORIZON, old);
        int sims = 1, best = life;
        std::vector<int> bestFlips = old;

        std::vector<Branch> beam{{{}, s.held}};
        for (int t = 0; best < HORIZON && t < HORIZON && !beam.empty(); t += chunk) {
            std::vector<Branch> next;
            std::set<std::tuple<int, int, bool>> seen;
            int len = std::min(t + chunk, HORIZON);
            for (auto const& b : beam) {
                for (bool hold : {b.held, !b.held}) {
                    if (best >= HORIZON || std::chrono::steady_clock::now() > end) break;
                    Branch c = b;
                    if (hold != c.held) c.flips.push_back(t);
                    c.held = hold;
                    int got = predictPlan(pl, len, c.flips, &c.y, &c.vy);
                    sims++;
                    bool alive = got >= len;
                    int score = alive ? len : got;
                    if (score > best) { best = score; bestFlips = c.flips; }
                    if (!alive) continue;
                    if (seen.emplace(std::lround(c.y / 3.f), std::lround(c.vy * 2.f), c.held).second)
                        next.push_back(std::move(c));
                }
            }
            if (std::chrono::steady_clock::now() > end) break;
            // too many: keep an even spread from lowest to highest
            if (next.size() > width) {
                std::sort(next.begin(), next.end(), [](Branch const& a, Branch const& b) { return a.y < b.y; });
                std::vector<Branch> kept;
                for (size_t i = 0; i < width; i++) kept.push_back(next[i * (next.size() - 1) / (width - 1)]);
                next = std::move(kept);
            }
            beam = std::move(next);
        }
        s.plan = bestFlips;
        s.life = best;
        s.sims = sims;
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
