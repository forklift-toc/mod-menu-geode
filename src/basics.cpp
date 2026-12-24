// The "Basics" tab: No Mirror, No Hide Trigger, Show Triggers
#include "shared.hpp"
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/PlayLayer.hpp>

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
        auto const col = ccc4f(0.2f, 0.9f, 1.f, 0.9f);
        for (unsigned int i = 0; i < m_objects->count(); i++) {
            auto obj = static_cast<GameObject*>(m_objects->objectAtIndex(i));
            if (!obj || !obj->m_isTrigger) continue;
            auto const p = obj->getPosition();
            CCPoint const c[4] = {{p.x - 10.f, p.y - 10.f}, {p.x + 10.f, p.y - 10.f},
                                  {p.x + 10.f, p.y + 10.f}, {p.x - 10.f, p.y + 10.f}};
            for (int k = 0; k < 4; k++) draw->drawSegment(c[k], c[(k + 1) % 4], 0.7f, col);
            auto label = CCLabelBMFont::create(std::to_string(obj->m_objectID).c_str(), "chatFont.fnt");
            label->setScale(0.35f);
            label->setPosition(p);
            draw->addChild(label);
        }
        draw->setVisible(hbGet("show-triggers"));
        m_objectLayer->addChild(draw, 998);
        m_fields->marks = draw;
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (m_fields->marks) m_fields->marks->setVisible(hbGet("show-triggers"));
    }
};
