
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <cmath>

using namespace geode::prelude;

// Recon logger. Labeled entries with game state and the code to check.
// While in a level it is also written to recon-live.txt, so a crash
// still leaves a trail behind.

std::vector<int> const& predictRings();
char const* predictWhy();

namespace {
    constexpr int WINDOW = 24;
    constexpr float LIMIT = 2.f;           // height error worth logging
    constexpr size_t MAX_BYTES = 60000;    // oldest entries are dropped first

    struct Probe {
        bool active = false, held = false;
        int tick = 0, simLife = 0;
        float simY = 0.f, startX = 0.f, startY = 0.f;
        double startVy = 0.0;
        int orbs = 0;
    } pr;

    std::string g_head, g_body, g_crash, g_lastMode, g_lastBlind;
    bool g_session = false, g_botWas = false, g_dirty = false;
    float g_flushIn = 0.f;
    int g_attempt = 0;

    bool enabled() { return Mod::get()->getSettingValue<bool>("drift-logger"); }
    auto path(char const* name) { return (Mod::get()->getSaveDir() / name).string(); }

    bool holdingJump(PlayerObject* p) {
        return p->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
    }

    char const* modeName(PlayerObject* p) {
        return p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball"
            : p->m_isDart ? "wave" : p->m_isRobot ? "robot" : p->m_isSpider ? "spider"
            : p->m_isSwing ? "swing" : "cube";
    }

    std::string state(PlayLayer* pl) {
        auto p = pl->m_player1;
        if (!p) return "no player";
        return fmt::format("t {:.3f} | x {:.1f} y {:.1f} vy {:.2f} | {} speed {} | ground {} flip {} mini {} dual {} hold {}",
            static_cast<double>(pl->m_gameState.m_levelTime), p->getPositionX(), p->getPositionY(),
            static_cast<double>(p->m_yVelocity), modeName(p), p->m_playerSpeed,
            +p->m_isOnGround, +p->m_isUpsideDown, p->m_vehicleSize < 1.f ? 1 : 0,
            +pl->m_gameState.m_isDualMode, +holdingJump(p));
    }

    std::string nearby(PlayLayer* pl) {
        std::string out;
        auto p = pl->m_player1;
        if (!p || !pl->m_objects) return out;
        int listed = 0;
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || obj->m_objectType == GameObjectType::Decoration) continue;
            float dx = obj->getPositionX() - p->getPositionX();
            float dy = obj->getPositionY() - p->getPositionY();
            if (std::abs(dx) > 90.f || std::abs(dy) > 90.f) continue;
            out += fmt::format("    obj id {} type {} dx {:.0f} dy {:.0f}{}\n", obj->m_objectID,
                static_cast<int>(obj->m_objectType), dx, dy, bot::isMover(obj) ? " MOVING" : "");
            if (++listed >= 8) break;
        }
        return out;
    }

    void add(char const* label, std::string const& text) {
        if (!g_session) return;
        g_body += fmt::format("[{}] #{} {}\n", label, g_attempt, text);
        while (g_body.size() > MAX_BYTES) {
            auto cut = g_body.find("\n[");
            if (cut == std::string::npos) break;
            g_body.erase(0, cut + 1);
        }
        g_dirty = true;
    }

    void flush() {
        if (!g_session || !g_dirty) return;
        (void)utils::file::writeString(path("recon-live.txt"), g_head + g_body);
        g_dirty = false;
    }

    void compare(PlayLayer* pl, char const* label, char const* check) {
        auto p = pl->m_player1;
        pr.active = false;
        add(label, fmt::format(
            "CHECK: {}\n    start x {:.1f} y {:.1f} vy {:.2f} hold {}\n    sim y {:.1f} ticks {}/{} orbs {}\n    real {}\n{}",
            check, pr.startX, pr.startY, pr.startVy, +pr.held, pr.simY, pr.simLife, WINDOW, pr.orbs,
            state(pl), nearby(pl)));
        flush();
    }
}

$on_mod(Loaded) {
    // a leftover live file means the last session never left its level properly
    g_crash = utils::file::readString(path("recon-live.txt")).unwrapOr("");
    auto const tree = utils::file::readString(path("tree-live.txt")).unwrapOr("");
    auto const hang = utils::file::readString(path("tree-hang.txt")).unwrapOr("");
    if (!tree.empty() || !hang.empty()) g_crash += "\n=== TREE LOG (unsaved) ===\n" + tree + hang;
    (void)utils::file::writeString(path("tree-live.txt"), "");
    (void)utils::file::writeString(path("tree-hang.txt"), "");
    if (g_crash.empty()) return;
    (void)utils::file::writeString(path("recon-crash.txt"), g_crash);
    (void)utils::file::writeString(path("recon-live.txt"), "");
}

class $modify(ReconMenu, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        if (!g_crash.empty()) {
            utils::clipboard::write("[CRASH OR FORCE CLOSE] last trail:\n" + g_crash);
            Notification::create("Crash trail copied", NotificationIcon::Warning, 3.f)->show();
            g_crash.clear();
        }
        return true;
    }
};

class $modify(DriftPlayer, PlayerObject) {
    void update(float dt) {
        PlayerObject::update(dt);
        auto pl = PlayLayer::get();
        if (!pr.active || !pl || pl->m_player1 != this || dt <= 0.f || m_isDead) return;
        // the player pressed or released: this prediction no longer applies
        if (holdingJump(this) != pr.held) { pr.active = false; return; }
        pr.tick++;
    }
};

class $modify(DriftPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        g_session = false;
        pr.active = false;
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (!enabled()) return true;
        auto mod = Mod::get();
        g_head = fmt::format(
            "=== RECON ===\nmod {} | geode {} | gd {} | {}\nlevel \"{}\" id {} | objects {}\n"
            "native-orbs {} | trajectory {} | bot method {} | deep {}\n\n",
            mod->getVersion().toVString(), Loader::get()->getVersion().toVString(),
            Loader::get()->getGameVersion(), GEODE_PLATFORM_NAME,
            std::string(level->m_levelName), level->m_levelID.value(),
            m_objects ? m_objects->count() : 0,
            +mod->getSettingValue<bool>("native-orbs"), +mod->getSavedValue<bool>("traj-on", false),
            mod->getSavedValue<bool>("bot-trial", false) ? "trial" : "simulate",
            +mod->getSavedValue<bool>("bot-boost", false));
        g_body.clear();
        g_lastMode.clear();
        g_lastBlind.clear();
        g_botWas = false;
        g_attempt = 1;
        g_session = true;
        g_dirty = true;
        flush();
        return true;
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        bool alive = player && !player->m_isDead;
        PlayLayer::destroyPlayer(player, obj);
        if (!alive || !player->m_isDead || (player != m_player1 && player != m_player2)) return;
        if (pr.active && player == m_player1 && pr.simLife >= WINDOW)
            compare(this, "MISSED DEATH", "main.cpp predict() / collideFake()");
        pr.active = false;
        add("DEATH", fmt::format("p{} killer id {} | {}", player == m_player1 ? 1 : 2,
            obj ? obj->m_objectID : 0, state(this)));
        flush();
    }

    void resetLevel() {
        pr.active = false;
        PlayLayer::resetLevel();
        g_attempt++;
        add("RESET", fmt::format("practice {} | {}", +m_isPracticeMode, state(this)));
    }

    void togglePracticeMode(bool practice) {
        add("PRACTICE", practice ? "on" : "off");
        flush();
        PlayLayer::togglePracticeMode(practice);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!g_session || !m_player1) return;

        if (bot::isOn() != g_botWas) {
            g_botWas = !g_botWas;
            add("BOT", fmt::format("{} | {}", g_botWas ? "on" : "off", state(this)));
            flush();
        }
        std::string mode = modeName(m_player1);
        if (mode != g_lastMode) {
            g_lastMode = mode;
            add("MODE", state(this));
            flush();
        }
        // heartbeat: the last position known before a crash
        g_flushIn += dt;
        if (g_flushIn >= 2.f) {
            g_flushIn = 0.f;
            add("ALIVE", state(this));
            flush();
        }

        if (!enabled() || bot::isOn() || tree::isOn() || m_player1->m_isDead || m_gameState.m_isDualMode) {
            pr.active = false;
            return;
        }
        if (pr.active) {
            if (pr.tick < WINDOW) return;
            if (pr.simLife < WINDOW)
                compare(this, "FALSE DEATH", "main.cpp predict() hazard and mover checks");
            else if (pr.tick <= WINDOW + 1 && std::abs(m_player1->getPositionY() - pr.simY) > LIMIT)
                compare(this, "DRIFT", "main.cpp trajStart() state copy, then usePortal()/applyBoost()");
        }
        pr.held = holdingJump(m_player1);
        pr.startX = m_player1->getPositionX();
        pr.startY = m_player1->getPositionY();
        pr.startVy = m_player1->m_yVelocity;
        pr.tick = 0;
        float vy = 0.f;
        bool stopped = false;
        pr.simLife = predictPlan(this, WINDOW, {}, &pr.simY, &vy, nullptr, &stopped);
        pr.orbs = static_cast<int>(predictRings().size());
        pr.active = !stopped;
        // log each kind of blind spot once per change, not every frame
        std::string why = stopped ? predictWhy() : "";
        if (!why.empty() && why != g_lastBlind)
            add("BLIND", fmt::format("sim stopped: {} | CHECK: main.cpp search \"{}\"\n    {}", why, why, state(this)));
        g_lastBlind = why;
    }

    void onQuit() {
        pr.active = false;
        if (g_session) {
            add("QUIT", state(this));
            auto all = g_head + g_body;
            (void)utils::file::writeString(path("recon-log.txt"), all);
            (void)utils::file::writeString(path("recon-live.txt"), "");
            copyOnQuit(all);
            Notification::create("Recon log copied", NotificationIcon::Success, 2.f)->show();
            g_session = false;
        }
        PlayLayer::onQuit();
    }
};
