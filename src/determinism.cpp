// Identical-run check: two runs from the start with the same inputs on the same
// physics ticks, compared exactly. Pass 1 = your play or a macro, pass 2 = replay.
#include "shared.hpp"
#include <Geode/modify/PauseLayer.hpp>

namespace {
    enum Phase { OFF, ARMED, ONE, BETWEEN, TWO }; // BETWEEN: restarting for pass 2
    struct Input { int tick; bool down; int button; bool p1; };
    struct State {
        double x[2], y[2], vy[2];
        int flags[2];
        unsigned long long objects; // 0 = not sampled on this tick
        double time;  // the game's own level clock
        float step;   // dt of this physics step
    };

    Phase phase = OFF;
    std::vector<Input> inputs, pending;
    std::vector<State> states;
    int tick = 0;
    size_t next = 0;
    bool sending = false, wasReplaying = false;
    bool diedOne = false; // did pass 1 end in a death?

    void say(std::string const& text) {
        Notification::create(text, NotificationIcon::Info, 4.f)->show();
    }

    void read(PlayerObject* p, State& s, int i) {
        if (!p) return;
        s.x[i] = p->m_position.x;
        s.y[i] = p->m_position.y;
        s.vy[i] = p->m_yVelocity;
        s.flags[i] = (p->m_isOnGround ? 1 : 0) | (p->m_isUpsideDown ? 2 : 0)
            | (p->m_vehicleSize < 1.f ? 4 : 0) | (p->m_isDashing ? 8 : 0);
    }

    // fingerprint of the objects near the player, taken 10 times a second at 240 TPS
    unsigned long long objectsNear(PlayLayer* pl) {
        unsigned long long h = 1469598103934665603ULL;
        float const px = pl->m_player1->getPositionX();
        auto mix = [&h](float v) {
            unsigned bits;
            std::memcpy(&bits, &v, sizeof bits);
            h = (h ^ bits) * 1099511628211ULL;
        };
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || obj->m_objectType == GameObjectType::Decoration) continue;
            if (std::abs(obj->getPositionX() - px) > 600.f) continue;
            mix(obj->getPositionX());
            mix(obj->getPositionY());
            mix(obj->m_isGroupDisabled ? 1.f : 0.f);
        }
        return h;
    }

    void finish(std::string const& result) {
        phase = OFF;
        pending.clear();
        if (wasReplaying) macro::replaying = true;
        auto const text = fmt::format("DETERMINISM {} | {} ticks, {} inputs", result, states.size(), inputs.size());
        (void)utils::file::writeString((Mod::get()->getSaveDir() / "determinism.txt").string(), text);
        utils::clipboard::write(text);
        say(text + " (copied)");
    }

    // first value that differs, or empty
    std::string differs(State const& a, State const& b) {
        // checked first: these tell a counting problem from a physics one
        if (a.step != b.step) return fmt::format("step size {} vs {}", a.step, b.step);
        if (a.time != b.time) return fmt::format("level time {} vs {} (p1 x {} vs {})", a.time, b.time, a.x[0], b.x[0]);
        for (int i = 0; i < 2; i++) {
            char const* who = i ? "p2" : "p1";
            if (a.x[i] != b.x[i]) return fmt::format("{} x {} vs {}", who, a.x[i], b.x[i]);
            if (a.y[i] != b.y[i]) return fmt::format("{} y {} vs {}", who, a.y[i], b.y[i]);
            if (a.vy[i] != b.vy[i]) return fmt::format("{} speed {} vs {}", who, a.vy[i], b.vy[i]);
            if (a.flags[i] != b.flags[i]) return fmt::format("{} flags {} vs {}", who, a.flags[i], b.flags[i]);
        }
        if (a.objects != b.objects) return "nearby objects";
        return "";
    }
}

class $modify(DetInput, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto pl = PlayLayer::get();
        if (sending || (phase != ONE && phase != TWO) || static_cast<GJBaseGameLayer*>(pl) != this)
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        if (phase == TWO) return; // only the recorded inputs count
        if (macro::replaying) {   // the macro already sends on a tick
            inputs.push_back({tick, down, button, isPlayer1});
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
        pending.push_back({tick, down, button, isPlayer1}); // a finger: hold until the next tick
    }
};

class $modify(DetPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        bool const mine = pl && pl->m_player1 == this && dt > 0.f && !m_isDead && (phase == ONE || phase == TWO);
        if (!mine) return PlayerObject::update(dt);

        auto send = [pl](Input const& in) {
            sending = true;
            pl->handleButton(in.down, in.button, in.p1);
            sending = false;
        };
        State now{};
        now.time = pl->m_gameState.m_levelTime;
        now.step = dt;
        read(pl->m_player1, now, 0);
        if (pl->m_gameState.m_isDualMode) read(pl->m_player2, now, 1);
        if (tick % 24 == 0) now.objects = objectsNear(pl);

        if (phase == ONE) {
            states.push_back(now);
            for (auto in : pending) {
                in.tick = tick;
                inputs.push_back(in);
                send(in);
            }
            pending.clear();
        } else {
            if (tick >= static_cast<int>(states.size())) {
                finish(diedOne ? "DIFFERENT: run 2 survived past where run 1 died" : "MATCH");
                return PlayerObject::update(dt);
            }
            auto const diff = differs(states[tick], now);
            if (!diff.empty()) {
                finish(fmt::format("DIFFERENT at tick {}: {}", tick, diff));
                return PlayerObject::update(dt);
            }
            while (next < inputs.size() && inputs[next].tick <= tick) send(inputs[next++]);
        }
        PlayerObject::update(dt);
        tick++;
    }
};

class $modify(DetPlayLayer, PlayLayer) {
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        // both passes start through the same full restart
        if (phase == ARMED || phase == BETWEEN) this->resetLevelFromStart();
    }
    void resetLevel() {
        if (phase == ARMED) {
            phase = ONE;
            inputs.clear();
            states.clear();
            pending.clear();
            tick = 0;
        } else if (phase == BETWEEN) {
            phase = TWO;
            tick = 0;
            next = 0;
        } else if (phase == ONE && tick > 0) {
            phase = BETWEEN;
            diedOne = (m_player1 && m_player1->m_isDead)
                || (m_gameState.m_isDualMode && m_player2 && m_player2->m_isDead);
            wasReplaying = macro::replaying;
            macro::replaying = false;
            say("Pass 2: replaying, don't touch");
        } else if (phase == TWO && tick > 0) {
            // pass 2 ended sooner than pass 1
            finish(tick >= static_cast<int>(states.size()) ? std::string("MATCH")
                : fmt::format("DIFFERENT: run 2 ended at tick {}", tick));
        }
        PlayLayer::resetLevel();
    }
    void levelComplete() {
        if (phase == TWO) finish("MATCH");
        else if (phase == ONE) say("Press replay to run pass 2");
        PlayLayer::levelComplete();
    }
    void onQuit() {
        if ((phase == BETWEEN || phase == TWO) && wasReplaying) macro::replaying = true;
        phase = OFF;
        PlayLayer::onQuit();
    }
};

class $modify(DetPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto sprite = ButtonSprite::create(phase == OFF ? "Run Check" : "Cancel Check");
        sprite->setScale(0.6f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(DetPause::onCheck));
        auto menu = CCMenu::create();
        menu->addChild(button);
        menu->setPosition({CCDirector::get()->getWinSize().width / 2, 52.f});
        this->addChild(menu, 100);
    }
    void onCheck(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        if (phase != OFF) {
            if ((phase == BETWEEN || phase == TWO) && wasReplaying) macro::replaying = true;
            phase = OFF;
            return say("Check cancelled");
        }
        if (pl->m_isPracticeMode) return say("Leave practice mode first");
        if (bot::isOn()) return say("Turn the bot off first");
        wasReplaying = false;
        phase = ARMED;
        say("Resume: pass 1 starts from 0%");
    }
};
