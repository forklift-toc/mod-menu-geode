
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

// Checkpoint search bot (practice mode only).
//
// The level is played in short segments. Before each segment the bot has a
// list of input plans (which ticks to flip jump). It runs one plan on the real
// game. If it lives to the end of the segment it places a practice checkpoint
// there (an "anchor") and starts the next segment from it. If it dies, the game
// loads the last checkpoint and the bot tries the next plan. When every plan of
// an anchor fails, that anchor's checkpoint is removed and the plan before it
// is changed instead (depth first search with undo).
//
// The real engine is the simulator, so triggers, orbs, portals and moving
// objects are all handled exactly like in a normal run.
//
// bot.hpp stays the same. predictSurvival() in main.cpp is no longer used.

namespace {
    using Plan = std::vector<int>;               // tick offsets where jump flips

    enum class Form { Ground, Fly, Wave };       // cube/ball/robot/spider, ship/ufo/swing, wave

    struct Tune {
        int seg;         // ticks per segment (240 ticks = 1 second)
        int step;        // flips are allowed every `step` ticks
        int maxToggles;  // systematic plans use up to this many flips
        int randMin;     // random plans use randMin..randMax flips
        int randMax;
        int randomTries; // how many random plans follow the systematic ones
    };

    Tune tuneFor(Form f) {
        switch (f) {
            case Form::Wave: return {24, 2, 3, 4, 12, 150};
            case Form::Fly:  return {36, 3, 3, 3, 10, 150};
            default:         return {48, 4, 2, 3, 7, 120};
        }
    }

    constexpr int MAX_DEPTH = 16;     // anchors kept = how far back it can undo
    constexpr int STUCK_LIMIT = 2000; // deaths without progress before a fresh start
    constexpr size_t TRIES_PER_ANCHOR = 80; // then the checkpoint is deleted
    constexpr float EPS = 0.05f;      // percent that counts as progress

    struct Anchor {
        bool held = false;            // jump held when this anchor was made
        Form form = Form::Ground;
        Tune tune{};
        std::vector<Plan> plans;
        size_t next = 0;              // next plan to try
        Plan cur;                     // plan being tried or committed
        int ticks = 0;                // length of the committed segment
    };

    struct Segment { Plan plan; int ticks; bool held; };

    struct State {
        bool on = false, died = false, needBase = false, pendingReset = false;
        bool baseHasCp = false;       // does anchors[0] own a checkpoint?
        GJGameLevel* level = nullptr;
        std::vector<Anchor> anchors;  // anchors[i+1] owns the i-th checkpoint (+1 if baseHasCp)
        std::vector<Segment> frozen;  // committed segments that can't be undone any more
        int off = 0;                  // ticks since the current attempt started
        size_t togglePos = 0;         // next flip in the current plan
        bool held = false;            // what the bot wants right now
        int attempts = 0, sinceProgress = 0, backtracks = 0, restarts = 0;
        float best = 0.f, record = 0.f;
        std::mt19937 rng{20261221u};
    } s;

    Form formOf(PlayerObject* p) {
        if (!p) return Form::Ground;
        if (p->m_isDart) return Form::Wave;
        if (p->m_isShip || p->m_isBird || p->m_isSwing) return Form::Fly;
        return Form::Ground;
    }

    void stopBot(char const* why) {
        s.on = false;
        log::warn("Live bot stopped: {}", why);
        Notification::create(why, NotificationIcon::Error, 2.5f)->show();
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

    // ---- plans ------------------------------------------------------------

    void addRandom(Anchor& a) {
        int slots = a.tune.seg / a.tune.step;
        int span = a.tune.randMax - a.tune.randMin + 1;
        for (int n = 0; n < a.tune.randomTries; n++) {
            int k = std::min(slots, a.tune.randMin + static_cast<int>(s.rng() % static_cast<unsigned>(span)));
            std::vector<int> pool(slots);
            for (int i = 0; i < slots; i++) pool[i] = i;
            std::shuffle(pool.begin(), pool.end(), s.rng);
            Plan plan;
            for (int i = 0; i < k; i++) plan.push_back(pool[i] * a.tune.step);
            std::sort(plan.begin(), plan.end());
            a.plans.push_back(std::move(plan));
        }
    }

    // simplest plans first: no flip, one flip, two flips (three for fly/wave), then random ones
    void makePlans(Anchor& a) {
        int slots = a.tune.seg / a.tune.step;
        auto at = [&](int i) { return i * a.tune.step; };
        a.plans.clear();
        a.plans.push_back(Plan{});
        for (int i = 0; i < slots; i++) a.plans.push_back(Plan{at(i)});
        if (a.tune.maxToggles >= 2)
            for (int i = 0; i < slots; i++)
                for (int j = i + 1; j < slots; j++)
                    a.plans.push_back(Plan{at(i), at(j)});
        if (a.tune.maxToggles >= 3)
            for (int i = 0; i < slots; i++)
                for (int j = i + 1; j < slots; j++)
                    for (int k = j + 1; k < slots; k++)
                        a.plans.push_back(Plan{at(i), at(j), at(k)});
        // after a fresh start the order is shuffled so it doesn't repeat the same dead end
        if (s.restarts > 0) std::shuffle(a.plans.begin() + 1, a.plans.end(), s.rng);
        addRandom(a);
        a.next = 0;
    }

    Anchor makeAnchor(PlayLayer* pl) {
        Anchor a;
        a.held = s.held;
        a.form = formOf(pl->m_player1);
        a.tune = tuneFor(a.form);
        makePlans(a);
        a.cur = a.plans[a.next++];
        return a;
    }

    // ---- checkpoints ------------------------------------------------------

    // removes the newest (oldest = false) or oldest checkpoint and checks the
    // right one went, so a different GD version can't silently corrupt the search
    bool dropCheckpoint(PlayLayer* pl, bool oldest) {
        auto arr = pl->m_checkpointArray;
        if (!arr || arr->count() == 0) {
            stopBot("Bot: no checkpoint to remove");
            return false;
        }
        auto target = oldest ? arr->objectAtIndex(0) : arr->lastObject();
        pl->removeCheckpoint(oldest);
        if (arr->containsObject(target)) {
            stopBot("Bot: checkpoint removal differs on this GD version");
            return false;
        }
        return true;
    }

    // survived a whole segment: keep this state as the new anchor
    void commit(PlayLayer* pl) {
        auto arr = pl->m_checkpointArray;
        if (!arr) {
            stopBot("Bot: no checkpoint list");
            return;
        }
        unsigned before = arr->count();
        auto cp = pl->markCheckpoint();
        if (arr->count() == before && cp) pl->storeCheckpoint(cp);
        if (arr->count() != before + 1) {
            stopBot("Bot: could not place a checkpoint");
            return;
        }

        s.anchors.back().ticks = s.off;
        s.anchors.push_back(makeAnchor(pl));
        s.off = 0;
        s.togglePos = 0;

        // memory cap: the oldest anchor can't be undone any more
        if (static_cast<int>(s.anchors.size()) > MAX_DEPTH) {
            if (s.baseHasCp && !dropCheckpoint(pl, true)) return;
            auto const& old = s.anchors.front();
            s.frozen.push_back(Segment{old.cur, old.ticks, old.held});
            s.anchors.erase(s.anchors.begin());
            s.baseHasCp = true;
        }
    }

    // ---- attempts ---------------------------------------------------------

    void beginAttempt(PlayLayer* pl) {
        s.died = false;
        s.off = 0;
        s.togglePos = 0;
        setHold(pl, false);                 // known starting point: nothing held
        s.held = s.anchors.back().held;
        if (s.held) setHold(pl, true);
    }

    // runs inside the player 1 update, before the physics step
    void tick(PlayLayer* pl) {
        auto& a = s.anchors.back();
        while (s.togglePos < a.cur.size() && a.cur[s.togglePos] <= s.off) {
            s.held = !s.held;
            setHold(pl, s.held);
            s.togglePos++;
        }
        s.off++;
    }

    void onDeath(PlayLayer* pl) {
        s.attempts++;
        float pct = pl->getCurrentPercent();
        s.record = std::max(s.record, pct);
        if (pct > s.best + EPS) {
            s.best = pct;
            s.sinceProgress = 0;
        } else {
            s.sinceProgress++;
        }

        if (s.sinceProgress >= STUCK_LIMIT) {
            // undoing the recent history didn't help: start over with another search order
            s.restarts++;
            s.sinceProgress = 0;
            s.best = 0.f;
            s.held = false;
            s.needBase = true;
            s.anchors.clear();
            s.frozen.clear();
            s.baseHasCp = false;
            pl->removeAllCheckpoints();
            pl->resetLevel();
            return;
        }

        while (true) {
            auto& a = s.anchors.back();
            if (a.next < a.plans.size() && (s.anchors.size() == 1 || a.next < TRIES_PER_ANCHOR)) {
                a.cur = a.plans[a.next++];
                break;
            }
            if (s.anchors.size() > 1) {
                // too many plans from this anchor died: undo it, the plan before it was wrong
                if (!dropCheckpoint(pl, false)) return;
                s.anchors.pop_back();
                s.backtracks++;
                continue;
            }
            addRandom(a);                    // oldest anchor: nothing to undo, keep trying new plans
        }
        pl->resetLevel();
    }

    // writes the committed inputs as "tick down/up" lines (240 ticks per second)
    void saveMacro() {
        std::vector<Segment> all = s.frozen;
        for (size_t i = 0; i < s.anchors.size(); i++) {
            auto const& a = s.anchors[i];
            all.push_back(Segment{a.cur, i + 1 < s.anchors.size() ? a.ticks : s.off, a.held});
        }
        std::string out = "# tick action, 240 ticks per second\n";
        int base = 0;
        bool held = false;
        for (auto const& g : all) {
            if (g.held != held) {
                held = g.held;
                out += fmt::format("{} {}\n", base, held ? "down" : "up");
            }
            for (int t : g.plan) {
                held = !held;
                out += fmt::format("{} {}\n", base + t, held ? "down" : "up");
            }
            base += g.ticks;
        }
        auto res = utils::file::writeString(Mod::get()->getSaveDir() / "bot-macro.txt", out);
        if (res.isOk()) {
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
            // first tap warns, a second tap within 5 seconds clears them and starts
            static std::chrono::steady_clock::time_point warned{};
            auto now = std::chrono::steady_clock::now();
            if (now - warned > std::chrono::seconds(5)) {
                warned = now;
                Notification::create("Tap again to delete all checkpoints and start", NotificationIcon::Info, 3.f)->show();
                return;
            }
            warned = {};
            pl->removeAllCheckpoints();
        }
        s = State();
        s.rng.seed(std::random_device{}());
        s.on = true;
        s.level = pl->m_level;
        s.needBase = true;       // the first anchor is made right after the level restarts
        s.pendingReset = true;   // restart on the next frame, not inside the button callback
    }
}

class $modify(BotPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        if (s.on && !s.died && !s.anchors.empty() && pl && pl->m_player1 == this && dt > 0.f && !m_isDead) tick(pl);
        PlayerObject::update(dt);
    }
};

class $modify(BotPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        // only real players; the hidden predictor in main.cpp is ignored
        if (s.on && (player == m_player1 || player == m_player2) && player->m_isDead) s.died = true;
    }

    // the game loads the last checkpoint (or the start) in here
    void resetLevel() {
        PlayLayer::resetLevel();
        if (!s.on) return;
        if (!m_isPracticeMode || m_level != s.level) {
            s.on = false;
            return;
        }
        if (s.needBase) {
            s.needBase = false;
            s.anchors.clear();
            s.anchors.push_back(makeAnchor(this));
        }
        if (s.anchors.empty()) return;
        beginAttempt(this);
    }

    // leaving the level must switch the bot off
    void onQuit() {
        s.on = false;
        PlayLayer::onQuit();
    }

    void levelComplete() {
        if (s.on && !s.anchors.empty()) {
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
            label->setPosition({win.width / 2, win.height - 30.f});
            this->addChild(label, 1000);
        }
        label->setVisible(s.on);
        if (!s.on) return;
        label->setString(fmt::format("Bot: try {}, best {:.1f}%, depth {}, undos {}, fresh starts {}, {}x",
            s.attempts + 1, s.record, s.anchors.size(), s.backtracks, s.restarts, updatesPerFrame()).c_str());

        if (s.pendingReset) {
            s.pendingReset = false;
            this->resetLevel();
            return;
        }
        if (s.anchors.empty()) return;
        if (s.died) {
            onDeath(this);
            return;
        }
        if (s.off >= s.anchors.back().tune.seg) commit(this);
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
