#include "shared.hpp"

// ---------- macros: save and replay the clicks of a run ----------


// ---------- TPS control ----------
// GD works out the number of physics steps per frame with a fixed 240 inside
// GJBaseGameLayer::update, so that calculation has to be patched (same spot as
// Eclipse Menu's TPS bypass). If the code isn't found, the game stays at 240.

class $modify(TpsLayer, GJBaseGameLayer) {
    struct Fields { double left = 0.0; double extra = 0.0; double exact = -1.0; };

    int wantedTps() {
        auto pl = PlayLayer::get();
        return pl && static_cast<GJBaseGameLayer*>(pl) == this ? tpsctl::get() : 240;
    }

    double getModifiedDelta(float dt) {
        if (!tpsctl::active) return GJBaseGameLayer::getModifiedDelta(dt);
        if (m_resumeTimer > 0) {
            --m_resumeTimer;
            dt = 0.f;
        }
        // update() already chose the step count: a second rounding here could be
        // one step off, which changed the length of every step in that frame
        if (m_fields->exact >= 0.0 && dt > 0.f) return m_fields->exact;
        double const step = std::min(1.f, m_gameState.m_timeWarp) / static_cast<double>(this->wantedTps());
        double const total = dt + m_fields->extra;
        double const used = std::round(total / step) * step;
        m_fields->extra = total - used;
        return used;
    }

    void update(float dt) {
        if (tpsctl::get() != 240) tpsctl::apply(true);
        else if (tpsctl::active) tpsctl::apply(false);
        if (!tpsctl::active) {
            GJBaseGameLayer::update(dt);
            return;
        }
        double const step = std::min(1.f, m_gameState.m_timeWarp) / static_cast<double>(this->wantedTps());
        double& left = m_fields->left;
        left = std::min(left + dt, std::max(std::max(1.f, g_speed) / 30.0, step * 2)); // step can be long at low TPS // after a lag spike, slow down rather than spiral
        auto const count = std::round(left / step);
        left -= count * step;
        if (count < 1) return; // below the frame rate, some frames have no physics step
        tpsctl::ticks = static_cast<float>(count);
        m_fields->exact = static_cast<float>(count * step);
        GJBaseGameLayer::update(static_cast<float>(count * step));
        m_fields->exact = -1.0;
    }
};

// the last clicks playback sent, for the report when it dies
static std::deque<std::string> s_sent;
// how many clicks had been recorded when each checkpoint was saved
static std::unordered_map<CheckpointObject*, size_t> s_marks;
static bool s_respawned = false;

class $modify(MacroInput, GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        auto pl = PlayLayer::get();
        bool const ours = pl && static_cast<GJBaseGameLayer*>(pl) == this;
        // while a macro plays, nothing else may press or release jump
        if (ours && macro::replaying && macro::next < macro::playing.size() && !macro::sending &&
            button == jumpinput::jump()) return;
        if (ours && button == jumpinput::jump() && (isPlayer1 || m_levelSettings->m_twoPlayerMode))
        {
            // a press of a button the macro already holds (re-pressed after a
            // respawn) or a second release is not a new click
            auto& run = macro::run;
            auto const last = std::find_if(run.rbegin(), run.rend(),
                [isPlayer1](auto const& c) { return c.p2 == !isPlayer1; });
            if (last == run.rend() || last->down != down)
                run.push_back({m_gameState.m_levelTime, down, !isPlayer1});
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};


class $modify(MacroPlayer, PlayerObject) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        GJBaseGameLayer* game = pl;
        if (!game && g_editorTest) game = LevelEditorLayer::get();
        if (game && dt > 0.f && !m_isDead && g_steps.size() < 4000 && (game->m_player1 == this || game->m_player2 == this))
            g_steps.push_back({this->getObjectRect(), game->m_player2 == this ? 1 : 0});
        if (pl && pl->m_player1 == this && dt > 0.f && !m_isDead) {
            // level time advances once per physics step, whatever mod sets the TPS
            double const time = pl->m_gameState.m_levelTime;
            double const step = time - macro::lastTime;
            macro::lastTime = time;
            // first step after a respawn: if the macro still holds a button that
            // nothing pressed again, it was let go here
            if (s_respawned) {
                s_respawned = false;
                // the respawn drops the button: press it again if playback was
                // holding it here
                if (macro::replaying) {
                    bool held[2] = {false, false};
                    for (size_t i = 0; i < macro::next && i < macro::playing.size(); i++)
                        held[macro::playing[i].p2] = macro::playing[i].down;
                    macro::sending = true;
                    if (pl->m_levelSettings->m_twoPlayerMode) {
                        for (bool p2 : {false, true}) {
                            auto const player = p2 ? pl->m_player2 : pl->m_player1;
                            if (player && jumpinput::holding(player) != held[p2])
                                pl->handleButton(held[p2], jumpinput::jump(), !p2);
                        }
                    }
                    else jumpinput::setHold(pl, held[0]);
                    macro::sending = false;
                }
                for (bool p2 : {false, true}) {
                    auto const player = p2 ? pl->m_player2 : pl->m_player1;
                    auto const last = std::find_if(macro::run.rbegin(), macro::run.rend(),
                        [p2](auto const& c) { return c.p2 == p2; });
                    if (player && last != macro::run.rend() && last->down && !jumpinput::holding(player))
                        macro::run.push_back({time, false, p2});
                }
            }
            if (step > 0.0 && step < 1.01) macro::tps = static_cast<int>(1.0 / step + 0.5);
            if (macro::replaying) {
                if (macro::wantedTps && step > 0.0 && step < 0.05 &&
                    std::abs(macro::tps - macro::wantedTps) > macro::wantedTps / 50) {
                    macro::say(fmt::format("Macro needs {} TPS, you're at {}", macro::wantedTps, macro::tps));
                    macro::wantedTps = 0; // warn once
                }
                double const now = time + 0.25 / macro::tps;
                while (macro::next < macro::playing.size() && macro::playing[macro::next].t <= now)
                {
                    macro::sending = true;
                    auto const c = macro::playing[macro::next++];
                    // same "at" on two lines = both went into one physics step
                    s_sent.push_back(fmt::format("{:.6f} {} p{} | at {:.6f} x {:.5f} y {:.5f}", c.t,
                        c.down ? "down" : "up", c.p2 ? 2 : 1, time, getPositionX(), getPositionY()));
                    if (s_sent.size() > 40) s_sent.pop_front();
                    // 2-player levels: each side gets only its own presses
                    if (pl->m_levelSettings->m_twoPlayerMode) pl->handleButton(c.down, jumpinput::jump(), !c.p2);
                    else jumpinput::setHold(pl, c.down);
                    // what this one event did, before the physics step runs
                    auto const hit = c.p2 ? pl->m_player2 : pl->m_player1;
                    if (hit) s_sent.back() += fmt::format(" | after vy {:.5f} ringjump {} buffered {}",
                        static_cast<double>(hit->m_yVelocity), +hit->m_stateRingJump, +hit->m_jumpBuffered);
                    macro::sending = false;
                }
            }
        }
        PlayerObject::update(dt);
    }
};

class $modify(MacroLevel, PlayLayer) {
    // trim the inputs before the other mods' respawn code runs: the search presses
    // a held button again there, and trimming afterwards erased that press
    static void onModify(auto& self) {
        (void)self.setHookPriorityPost("PlayLayer::resetLevel", Priority::First);
    }
    void resetLevel() {
        PlayLayer::resetLevel();
        s_sent.clear();
        learned::watch(this); // before the respawn cuts the inputs off
        double const cut = m_gameState.m_levelTime - 0.5 / 240.0;
        auto& run = macro::run;
        // drop only what was clicked after the checkpoint was saved. Cutting by time
        // also erased the clicks just before it, many of them at high TPS
        auto const cp = m_checkpointArray && m_checkpointArray->count() > 0
            ? static_cast<CheckpointObject*>(m_checkpointArray->lastObject()) : nullptr;
        auto const mark = s_marks.find(cp);
        if (cp && mark != s_marks.end()) run.resize(std::min(run.size(), mark->second));
        else { // no checkpoint, or one not seen being saved
            if (!cp) s_marks.clear(); // full restart: the old ones are gone
            double const end = cp ? m_gameState.m_levelTime + 1e-9 : cut;
            while (!run.empty() && run.back().t > end) run.pop_back();
        }
        s_respawned = true;
        macro::next = 0;
        while (macro::next < macro::playing.size() && macro::playing[macro::next].t < cut) macro::next++;
    }
    CheckpointObject* markCheckpoint() {
        auto const cp = PlayLayer::markCheckpoint();
        if (cp) s_marks[cp] = macro::run.size();
        return cp;
    }
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (!Mod::get()->getSettingValue<bool>("macro-death-report")) return;
        if (!macro::replaying || s_sent.empty() || !player || !player->m_isDead) return;
        std::string out = fmt::format("=== MACRO DEATH ===\n{} | tps {} (saved at {}) | time {:.6f} x {:.5f} y {:.5f} killer {}\n",
            macro::name, macro::tps, macro::wantedTps, m_gameState.m_levelTime,
            player->getPositionX(), player->getPositionY(), obj ? obj->m_objectID : 0);
        for (auto const& line : s_sent) out += line + "\n";
        s_sent.clear(); // once per death
        geode::utils::clipboard::write(out);
        macro::say("Macro death report copied");
    }
    void levelComplete() {
        // save now: restarting from the end screen clears the recorded clicks
        if (macro::recording) macro::record();
        learned::keep(this);
        PlayLayer::levelComplete();
    }
    void onQuit() {
        learned::watch(this);
        if (m_player1 && !m_player1->m_isDead) learned::keep(this);
        if (macro::recording) macro::save();
        macro::recording = macro::replaying = false;
        macro::run.clear();
        s_marks.clear();
        PlayLayer::onQuit();
    }
};

// Practice Music: the level's own song in practice mode (the game's "Practice
// Music Sync"), switched on from the Macro tab
class $modify(PracticeMusic, PlayLayer) {
    struct Fields { bool forced = false; bool before = false; };

    void applyMusic() {
        if (hbGet("practice-music")) {
            if (!m_fields->forced) m_fields->before = m_practiceMusicSync;
            m_fields->forced = true;
            m_practiceMusicSync = true;
        } else if (m_fields->forced) { // put the game's own choice back
            m_practiceMusicSync = m_fields->before;
            m_fields->forced = false;
        }
    }
    void togglePracticeMode(bool practice) {
        this->applyMusic();
        PlayLayer::togglePracticeMode(practice);
    }
    void resetLevel() {
        this->applyMusic();
        PlayLayer::resetLevel();
    }
};


// ---------- speedhack and frame stepper ----------
class StepButtons : public CCMenu {
public:
    ButtonSprite* m_toggle = nullptr;
    CCMenuItemSpriteExtra* m_step = nullptr;
    float m_heldFor = 0.f, m_due = 0.f;
    bool m_repeated = false; // this hold already stepped, so letting go must not
    static constexpr float HOLD_DELAY = 0.25f;

    static StepButtons* create() {
        auto ret = new StepButtons();
        if (!ret->init()) { delete ret; return nullptr; }
        ret->autorelease();
        ret->setPosition({0.f, 0.f});
        ret->setTouchPriority(-500); // taps here must not count as jumps
        auto add = [ret](ButtonSprite* spr, float x, SEL_MenuHandler cb) {
            spr->setScale(0.7f);
            auto btn = CCMenuItemSpriteExtra::create(spr, ret, cb);
            btn->setPosition({x, 25.f});
            ret->addChild(btn);
            return btn;
        };
        ret->m_step = add(ButtonSprite::create("Step"), 35.f, menu_selector(StepButtons::onStep));
        ret->m_toggle = ButtonSprite::create("Resume");
        add(ret->m_toggle, 105.f, menu_selector(StepButtons::onResume));
        return ret;
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent* event) override {
        m_heldFor = m_due = 0.f;
        m_repeated = false;
        return CCMenu::ccTouchBegan(touch, event);
    }

    // called every frame with the real (not speedhacked) frame time
    void holdTick(float dt) {
        bool const held = g_stepper && m_eState == kCCMenuStateTrackingTouch &&
            m_pSelectedItem == m_step && m_step->isSelected();
        if (!held) { m_heldFor = m_due = 0.f; return; }
        dt = std::min(dt, 0.1f);
        float const before = m_heldFor;
        m_heldFor += dt;
        if (m_heldFor < HOLD_DELAY) return;
        if (before < HOLD_DELAY) m_due = 1.f;
        else m_due = std::min(m_due + dt * g_holdRate, std::max(1.f, g_holdRate * 0.1f));
        if (m_due < 1.f || g_stepsLeft > 0) return;
        int const taps = static_cast<int>(m_due);
        m_due -= taps;
        g_stepsLeft = static_cast<int>(std::min<long long>(static_cast<long long>(taps) * g_stepCount, 1000000000));
        g_frozen = true;
        m_repeated = true;
    }

    void onStep(CCObject*) {
        if (m_repeated) return;
        if (g_frozen) g_stepsLeft = g_stepCount;
        g_frozen = true; // while running, the first tap only freezes
    }
    void onResume(CCObject*) {
        g_frozen = !g_frozen;
        g_stepsLeft = 0;
    }
};

class $modify(StepLayer, GJBaseGameLayer) {
    // must run before the TPS hook, so one step is exactly one physics tick
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("GJBaseGameLayer::update", Priority::First);
    }

    void update(float dt) {
        auto pl = PlayLayer::get();
        if (!g_stepper || !g_frozen || !pl || static_cast<GJBaseGameLayer*>(pl) != this)
            return GJBaseGameLayer::update(dt);
        if (g_stepsLeft <= 0) {
            refreshTrajectory(pl);
            return;
        }
        // one tick per call; a big count carries on next frame so the game never hangs
        auto const start = std::chrono::steady_clock::now();
        do {
            --g_stepsLeft;
            int const tps = tpsctl::active ? tpsctl::get() : 240;
            GJBaseGameLayer::update(std::min(1.f, m_gameState.m_timeWarp) / static_cast<float>(tps));
        } while (g_stepsLeft > 0 && std::chrono::steady_clock::now() - start < std::chrono::milliseconds(8));
    }
};

class $modify(SpeedScheduler, CCScheduler) {
    void update(float dt) {
        auto pl = PlayLayer::get();
        bool const playing = pl && !pl->m_isPaused;

        if (pl && pl->m_uiLayer) {
            auto menu = static_cast<StepButtons*>(pl->m_uiLayer->getChildByID("step-buttons"_spr));
            if (!menu && g_stepper) {
                menu = StepButtons::create();
                menu->setID("step-buttons"_spr);
                pl->m_uiLayer->addChild(menu, 1000);
            }
            if (menu) {
                if (playing) menu->holdTick(dt);
                menu->setVisible(g_stepper);
                menu->m_toggle->setString(g_frozen ? "Resume" : "Freeze");
            }
        }

        // music follows the speed and stops while frozen
        float const pitch = playing ? g_speed : 1.f;
        bool const mute = playing && g_stepper && g_frozen;
        static float lastPitch = 1.f;
        static bool lastMute = false;
        if (pitch != lastPitch || mute != lastMute) {
            FMOD::ChannelGroup* master = nullptr;
            auto audio = FMODAudioEngine::sharedEngine();
            if (audio && audio->m_system && audio->m_system->getMasterChannelGroup(&master) == FMOD_OK && master) {
                master->setPitch(pitch);
                master->setPaused(mute);
                lastPitch = pitch;
                lastMute = mute;
            }
        }

        CCScheduler::update(dt * pitch);
    }
};
