
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <algorithm>
#include <chrono>
#include <random>
#include <string>
#include <vector>

using namespace geode::prelude;

// Replay search bot (practice mode, no checkpoints).
//
// Every attempt starts at the beginning and replays the inputs found so far.
// After a death it adds one input shortly before the death, latest first.
// If the player then gets further, that input is kept. If nothing near the
// death helps, the previous input is moved earlier (backtracking).

namespace {
    constexpr int STEP = 2;    // ticks between tried positions (240 = 1 second)
    constexpr int GAIN = 4;    // ticks further that counts as progress
    constexpr int TAP = 4;     // length of a tap in ticks

    struct Node {
        int death;             // where the run died before this input
        size_t base;           // number of flips before this input
        int k = 0;             // how far back from the death
        int variant = 0;       // 0 = tap, 1 = press or release and keep it
    };

    struct State {
        bool on = false, died = false, pendingReset = false;
        GJGameLevel* level = nullptr;
        std::vector<int> flips; // ticks where jump changes
        std::vector<Node> stack;
        int window = 240;       // how far before a death to search
        int off = 0;
        size_t pos = 0;
        bool held = false;
        int attempts = 0, sinceProgress = 0, backtracks = 0;
        float record = 0.f;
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

    // ---- search -----------------------------------------------------------

    // puts the top node's input into the flip list, backtracking if used up
    void applyTop() {
        while (!s.stack.empty()) {
            auto& n = s.stack.back();
            s.flips.resize(n.base);
            int lo = n.base ? s.flips.back() + 1 : 1;
            int at = n.death - 1 - n.k * STEP;
            if (at >= lo && n.death - at <= s.window) {
                s.flips.push_back(at);
                if (n.variant == 0) s.flips.push_back(at + TAP);
                return;
            }
            s.stack.pop_back();
            s.backtracks++;
            if (!s.stack.empty()) {
                auto& prev = s.stack.back();
                if (++prev.variant > 1) { prev.variant = 0; prev.k++; }
            }
        }
        // everything failed: search further back before each death
        s.flips.clear();
        s.window *= 2;
    }

    void onDeath(PlayLayer* pl) {
        s.attempts++;
        s.record = std::max(s.record, pl->getCurrentPercent());
        if (s.stack.empty() || s.off > s.stack.back().death + GAIN) {
            s.stack.push_back(Node{s.off, s.flips.size()});
            s.sinceProgress = 0;
        } else {
            auto& n = s.stack.back();
            if (++n.variant > 1) { n.variant = 0; n.k++; }
            s.sinceProgress++;
        }
        applyTop();
        pl->resetLevel();
    }

    // runs inside the player 1 update, before the physics step
    void tick(PlayLayer* pl) {
        while (s.pos < s.flips.size() && s.flips[s.pos] <= s.off) {
            s.held = !s.held;
            setHold(pl, s.held);
            s.pos++;
        }
        s.off++;
    }

    void saveMacro() {
        std::string out = "# tick action, 240 ticks per second\n";
        bool held = false;
        for (size_t i = 0; i < s.pos; i++) {
            held = !held;
            out += fmt::format("{} {}\n", s.flips[i], held ? "down" : "up");
        }
        if (utils::file::writeString(Mod::get()->getSaveDir() / "bot-macro.txt", out).isOk()) {
            Notification::create("Bot macro saved", NotificationIcon::Success, 2.f)->show();
        }
    }

    // how many game updates to run per frame
    int updatesPerFrame() {
        auto pl = PlayLayer::get();
        if (!pl || !pl->m_isPracticeMode || pl->m_isPaused) return 1;
        int v = bot::speed();
        if (s.on && Mod::get()->getSavedValue<bool>("bot-boost", false)) {
            if (s.sinceProgress >= 90) v *= 4;
            else if (s.sinceProgress >= 30) v *= 2;
        }
        return std::clamp(v, 1, 20);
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
            if (pl) setHold(pl, false);
            return;
        }
        if (!pl || !pl->m_isPracticeMode) {
            Notification::create("Start practice mode first", NotificationIcon::Info, 1.5f)->show();
            return;
        }
        if (pl->m_checkpointArray && pl->m_checkpointArray->count() > 0) {
            static std::chrono::steady_clock::time_point warned{};
            auto now = std::chrono::steady_clock::now();
            if (now - warned > std::chrono::seconds(5)) {
                warned = now;
                Notification::create("Tap again to delete all checkpoints and start", NotificationIcon::Info, 3.f)->show();
                return;
            }
            warned = {};
        }
        pl->removeAllCheckpoints();
        s = State();
        s.on = true;
        s.level = pl->m_level;
        s.pendingReset = true;
    }
}

class $modify(BotPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (s.on && !s.died && !s.pendingReset && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) tick(pl);
        PlayerObject::update(dt);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    // no checkpoints while the bot runs (including auto checkpoints)
    void storeCheckpoint(CheckpointObject* cp) {
        if (!s.on) PlayLayer::storeCheckpoint(cp);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (s.on && (player == m_player1 || player == m_player2) && player->m_isDead) s.died = true;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        if (!s.on) return;
        if (!m_isPracticeMode || m_level != s.level) {
            s.on = false;
            return;
        }
        setHold(this, false);
        s.held = false;
        s.died = false;
        s.off = 0;
        s.pos = 0;
    }

    void onQuit() {
        s.on = false;
        PlayLayer::onQuit();
    }

    void levelComplete() {
        if (s.on) {
            saveMacro();
            s.on = false;
        }
        PlayLayer::levelComplete();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto& label = m_fields->label;
        if (!label) {
            if (!s.on) return;
            label = CCLabelBMFont::create("", "chatFont.fnt");
            label->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            label->setPosition({win.width / 2, win.height - 45.f});
            this->addChild(label, 1000);
        }
        label->setVisible(s.on);
        if (!s.on) return;
        label->setString(fmt::format("Bot: try {}, best {:.1f}%, inputs {}, undos {}, {}x",
            s.attempts + 1, s.record, s.stack.size(), s.backtracks, updatesPerFrame()).c_str());
        if (s.pendingReset) {
            s.pendingReset = false;
            this->resetLevel();
            return;
        }
        if (s.died) onDeath(this);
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
