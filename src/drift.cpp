// ===== REPLACE THIS FILE IN REPO: src/drift.cpp =====
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <cmath>

using namespace geode::prelude;

// Drift logger: predicts 24 ticks ahead, then compares with what really
// happened. Mismatches are saved, and copied to the clipboard on leaving.

std::vector<int> const& predictRings();

namespace {
    constexpr int WINDOW = 24;
    constexpr float LIMIT = 2.f;   // height error worth logging
    constexpr int MAX_LINES = 150;

    struct Probe {
        bool active = false, held = false;
        int tick = 0, simLife = 0;
        float simY = 0.f, startX = 0.f, startY = 0.f;
        double startVy = 0.0;
        int orbs = 0;
    } pr;
    std::string g_log;
    int g_lines = 0;

    bool enabled() { return Mod::get()->getSettingValue<bool>("drift-logger"); }

    bool holdingJump(PlayerObject* p) {
        return p->m_holdingButtons[static_cast<int>(PlayerButton::Jump)];
    }

    char const* modeName(PlayerObject* p) {
        return p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball"
            : p->m_isDart ? "wave" : p->m_isRobot ? "robot" : p->m_isSpider ? "spider"
            : p->m_isSwing ? "swing" : "cube";
    }

    void record(PlayLayer* pl, char const* what) {
        pr.active = false;
        if (g_lines >= MAX_LINES) return;
        auto p = pl->m_player1;
        int id = 0;
        float best = 90.f * 90.f;
        if (pl->m_objects) {
            for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
                if (!obj || obj->m_objectType == GameObjectType::Decoration) continue;
                float dx = obj->getPositionX() - p->getPositionX();
                float dy = obj->getPositionY() - p->getPositionY();
                if (dx * dx + dy * dy < best) { best = dx * dx + dy * dy; id = obj->m_objectID; }
            }
        }
        g_log += fmt::format("{} | {} | x {:.0f}->{:.0f} | real y {:.1f} sim y {:.1f} | sim ticks {} | near id {}{}{}\n",
            what, modeName(p), pr.startX, p->getPositionX(), p->getPositionY(), pr.simY,
            pr.simLife, id, p->m_vehicleSize < 1.f ? " | mini" : "", p->m_isUpsideDown ? " | flipped" : "");
        g_log.pop_back();
        g_log += fmt::format(" | hold {} | start y {:.1f} vy {:.2f} | end vy {:.2f} | sim orbs {}\n",
            pr.held ? 1 : 0, pr.startY, pr.startVy, static_cast<double>(p->m_yVelocity), pr.orbs);
        g_lines++;
    }
}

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
    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        PlayLayer::destroyPlayer(player, obj);
        if (pr.active && player == m_player1 && player->m_isDead) {
            if (pr.simLife >= WINDOW) record(this, "MISSED DEATH");
            pr.active = false;
        }
    }

    void resetLevel() {
        pr.active = false;
        PlayLayer::resetLevel();
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!enabled() || !m_player1 || m_player1->m_isDead || m_gameState.m_isDualMode) {
            pr.active = false;
            return;
        }
        if (pr.active) {
            if (pr.tick < WINDOW) return;
            if (pr.simLife < WINDOW) record(this, "FALSE DEATH");
            // a few extra ticks can pass in one frame, so only compare close ones
            else if (pr.tick <= WINDOW + 1 && std::abs(m_player1->getPositionY() - pr.simY) > LIMIT)
                record(this, "DRIFT");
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
        pr.active = !stopped; // nothing to compare if it couldn't finish
    }

    void onQuit() {
        pr.active = false;
        if (!g_log.empty()) {
            (void)utils::file::writeString(Mod::get()->getSaveDir() / "drift-log.txt", g_log);
            utils::clipboard::write(g_log);
            Notification::create("Drift log copied", NotificationIcon::Success, 2.f)->show();
            g_log.clear();
            g_lines = 0;
        }
        PlayLayer::onQuit();
    }
};
 