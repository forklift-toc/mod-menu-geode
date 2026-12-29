// The "Basics" tab: No Mirror, No Hide Trigger, Show Triggers, Copy Level, Noclip
#include "shared.hpp"
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>

namespace autotest { void upload(std::string const& text); } // autotest.cpp

// what would have killed a noclip player, once per object, sent on leave or restart
static std::set<std::pair<GameObject*, bool>> s_touched; // once per object as wave, once otherwise
static int s_mode = -1; // 1 wave, 0 not, on the last step
static std::string s_hits;

static void noteHit(PlayerObject* p, int who, GameObject* obj) {
    if (!obj || s_touched.size() >= 300 || !s_touched.insert({obj, p->m_isDart}).second) return;
    auto const a = p->getObjectRect();
    auto const b = obj->getObjectRect();
    s_hits += fmt::format("P{} x {:.2f} y {:.2f} vy {:.3f} dart {} mini {} dashing {} box {:.1f} {:.1f} {:.1f} {:.1f}"
        " | id {} at {:.1f} {:.1f} box {:.1f} {:.1f} {:.1f} {:.1f} groups {}\n",
        who, p->getPositionX(), p->getPositionY(), p->m_yVelocity, +p->m_isDart, +(p->m_vehicleSize < 1.f),
        +p->m_isDashing, a.getMinX(), a.getMinY(), a.size.width, a.size.height, obj->m_objectID,
        obj->getPositionX(), obj->getPositionY(), b.getMinX(), b.getMinY(), b.size.width, b.size.height,
        static_cast<int>(obj->m_groupCount));
}

static void sendHits() {
    if (!s_hits.empty()) autotest::upload("=== NOCLIP HITS ===\n" + s_hits);
    s_hits.clear();
    s_touched.clear();
    s_mode = -1;
}

class $modify(BasicsNoclip, PlayLayer) {
    // runs before the other death hooks, so a blocked death is never logged
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PlayLayer::destroyPlayer", Priority::First);
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        int const who = player && player == m_player1 ? 1 : player && player == m_player2 ? 2 : 0;
        // the anticheat object must still go through; bots need real deaths
        if ((noclipMode() & who) && obj != m_anticheatSpike &&
            !bot::isOn() && !tree::isOn() && !brute::isOn() && !platformer::isOn()) {
            recorder::taint();
            noteHit(player, who, obj);
            return;
        }
        PlayLayer::destroyPlayer(player, obj);
    }

    // where player 1 switches between wave and the other modes, and its height after
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (!(noclipMode() & 1) || !m_player1 || bot::isOn() || tree::isOn()) return;
        static int left = 0; // steps still to write after a switch
        int const mode = m_player1->m_isDart ? 1 : 0;
        if (s_mode != -1 && mode != s_mode) left = 12;
        s_mode = mode;
        if (left > 0 && s_hits.size() < 100000) {
            left--;
            s_hits += fmt::format("SWITCH frame x {:.2f} y {:.2f} vy {:.3f} dart {}\n",
                m_player1->getPositionX(), m_player1->getPositionY(), m_player1->m_yVelocity, mode);
        }
    }

    void resetLevel() {
        sendHits();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        sendHits();
        PlayLayer::onQuit();
    }
};

// Copy Level: password 1 means "free to copy" to the game. The real password is
// kept (also on disk, the game saves levels) so switching off puts it back
static std::vector<Ref<GJGameLevel>> s_unlocked;

static std::string passKey(GJGameLevel* level) {
    return fmt::format("pass-{}", static_cast<int>(level->m_levelID));
}

static void freeCopy(GJGameLevel* level) {
    if (!level) return;
    int const now = level->m_password;
    int const saved = Mod::get()->getSavedValue<int>(passKey(level), -1);
    if (hbGet("copy-level")) {
        if (now == 1) return;
        Mod::get()->setSavedValue<int>(passKey(level), now);
        level->m_password = 1;
        s_unlocked.push_back(level);
    }
    else if (saved >= 0 && now == 1) level->m_password = saved;
}

void restoreCopyPasswords() {
    for (auto& level : s_unlocked) {
        int const saved = Mod::get()->getSavedValue<int>(passKey(level), -1);
        if (saved >= 0) level->m_password = saved;
    }
    s_unlocked.clear();
}

class $modify(BasicsCopy, LevelInfoLayer) {
    bool init(GJGameLevel* level, bool challenge) {
        freeCopy(level);
        return LevelInfoLayer::init(level, challenge);
    }
    void levelDownloadFinished(GJGameLevel* level) {
        // a fresh download carries the real password again
        freeCopy(level);
        LevelInfoLayer::levelDownloadFinished(level);
    }
    void tryCloneLevel(CCObject* sender) {
        freeCopy(m_level);
        LevelInfoLayer::tryCloneLevel(sender);
    }
};

class $modify(BasicsMirror, GJBaseGameLayer) {
    // block turning the mirror on; turning it off still works
    void toggleFlipped(bool flip, bool noEffects) {
        if (flip && hbGet("no-mirror")) return;
        GJBaseGameLayer::toggleFlipped(flip, noEffects);
    }
};

class $modify(BasicsHide, EffectGameObject) {
    void triggerObject(GJBaseGameLayer* layer, int uniqueID, std::vector<int> const* remapKeys) {
        if (m_objectID == 1612 && hbGet("no-hide")) return; // 1612 = hide player
        EffectGameObject::triggerObject(layer, uniqueID, remapKeys);
    }
};

// triggers are invisible while playing, so draw a marker where each one is
class $modify(BasicsTriggers, PlayLayer) {
    struct Fields {
        CCDrawNode* marks = nullptr;
    };

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        if (!m_objects || !m_objectLayer) return;
        auto draw = CCDrawNode::create();
        for (unsigned int i = 0; i < m_objects->count(); i++) {
            auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (!isRealTrigger(obj)) continue;
            auto const p = obj->getPosition();
            // the same icon the editor shows for this trigger
            auto frame = ObjectToolbox::sharedState()->intKeyToFrame(obj->m_objectID);
            auto icon = frame ? CCSprite::createWithSpriteFrameName(frame) : nullptr;
            if (icon) {
                icon->setPosition(p);
                icon->setRotation(obj->getRotation());
                draw->addChild(icon);
            }
            else {
                auto label = CCLabelBMFont::create(std::to_string(obj->m_objectID).c_str(), "chatFont.fnt");
                label->setScale(0.35f);
                label->setPosition(p);
                draw->addChild(label);
            }
        }
        draw->setVisible(hbGet("show-triggers"));
        m_objectLayer->addChild(draw, 998);
        m_fields->marks = draw;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        // undo a mirror that got past the hook (or was on before No Mirror was)
        if (hbGet("no-mirror") && m_gameState.m_isFlipped) this->toggleFlipped(false, true);
        if (m_fields->marks) m_fields->marks->setVisible(hbGet("show-triggers"));
    }
};
