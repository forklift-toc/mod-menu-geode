#include "shared.hpp"

$on_mod(Loaded) {
    g_stepCount = std::max(1, Mod::get()->getSavedValue<int>("step-count", 1));
    g_holdRate = std::clamp(Mod::get()->getSavedValue<int>("hold-rate", 10), 1, 1000);
    g_speed = static_cast<float>(Mod::get()->getSavedValue<double>("speedhack", 1.0));
    if (!(g_speed > 0.f)) g_speed = 1.f;
    g_trajOn = Mod::get()->getSavedValue<bool>("traj-on", false);
    g_trajLen = std::clamp(Mod::get()->getSavedValue<int>("traj-len", 600), 30, 1200);
}

// ---------- object paths (playing and editor) and the editor hitbox trail ----------

// Draws where objects in groups have moved. Only those can be moved by triggers.
struct PathTracer {
    Ref<CCDrawNode> node;
    std::vector<std::pair<GameObject*, CCPoint>> objects; // last seen position
    bool scanned = false;
    int segments = 0;

    void clear() {
        if (node) node->clear();
        objects.clear();
        scanned = false;
        segments = 0;
    }
    void update(GJBaseGameLayer* game) {
        if (!hbGet("hb-paths")) return this->clear();
        if (!game->m_objectLayer || !game->m_objects) return;
        if (!node) {
            node = CCDrawNode::create();
            game->m_objectLayer->addChild(node, 1000);
        }
        if (!scanned) {
            scanned = true;
            for (auto obj : CCArrayExt<GameObject*>(game->m_objects))
                if (obj && !obj->m_isTrigger && obj->m_groupCount > 0)
                    objects.push_back({obj, obj->getRealPosition()});
            return;
        }
        for (auto& [obj, last] : objects) {
            CCPoint const now = obj->getRealPosition();
            if (ccpDistanceSQ(now, last) < 1.f) continue;
            if (segments >= 12000) { node->clear(); segments = 0; } // keep the lag bounded
            node->drawSegment(last, now, 0.5f, ccc4f(1.f, 0.9f, 0.1f, 0.8f));
            segments++;
            last = now;
        }
    }
};

class $modify(PathTracePlayLayer, PlayLayer) {
    struct Fields { PathTracer paths; };
    void resetLevel() {
        PlayLayer::resetLevel();
        m_fields->paths.clear();
        g_steps.clear();
    }
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        m_fields->paths.update(this);
    }
};

class $modify(TraceEditor, LevelEditorLayer) {
    struct Fields {
        PathTracer paths;
        Ref<CCDrawNode> trail;
        Ref<CCDrawNode> preview;
        std::deque<TrailBox> boxes;
        CCRect last[2];
        bool hasLast[2] = {false, false};
        int drawn = 0;
    };

    void clearTraces(bool keepPaths = false) {
        if (!keepPaths) m_fields->paths.clear();
        if (m_fields->trail) m_fields->trail->clear();
        m_fields->boxes.clear();
        m_fields->hasLast[0] = m_fields->hasLast[1] = false;
        m_fields->drawn = 0;
        g_steps.clear();
    }
    bool init(GJGameLevel* level, bool noUI) {
        g_editorTest = false;
        g_steps.clear();
        if (!LevelEditorLayer::init(level, noUI)) return false;
        this->schedule(schedule_selector(TraceEditor::previewTick), 0.25f);
        return true;
    }
    // Object Paths without playtesting: worked out from the Move triggers
    void previewTick(float) {
        auto& node = m_fields->preview;
        if (node) node->clear();
        if (!hbGet("hb-paths")) return m_fields->paths.clear();
        // real paths from the last playtest replace the estimate
        if (g_editorTest || m_fields->paths.segments > 0 || !m_objectLayer || !m_objects) return;
        if (!node) {
            node = CCDrawNode::create();
            m_objectLayer->addChild(node, 1000);
        }

        std::unordered_map<int, std::vector<GameObject*>> groups;
        std::vector<EffectGameObject*> moves;
        for (auto obj : CCArrayExt<GameObject*>(m_objects)) {
            if (!obj) continue;
            if (obj->m_objectID == 901) {
                if (auto e = typeinfo_cast<EffectGameObject*>(obj)) moves.push_back(e);
            }
            if (obj->m_isTrigger) continue;
            forEachGroup(obj, [&](int g) { groups[g].push_back(obj); });
        }
        // left to right, so several moves on one object chain together
        std::sort(moves.begin(), moves.end(), [](auto a, auto b) {
            return a->getPositionX() < b->getPositionX();
        });

        std::unordered_map<GameObject*, CCPoint> at; // where each object has got to
        auto where = [&](GameObject* o) {
            auto it = at.find(o);
            return it != at.end() ? it->second : o->getPosition();
        };
        int segments = 0;
        for (auto t : moves) {
            // these follow the player or camera, so there is no fixed path
            if (t->m_lockToPlayerX || t->m_lockToPlayerY || t->m_lockToCameraX || t->m_lockToCameraY) continue;
            auto members = groups.find(t->m_targetGroupID);
            if (members == groups.end()) continue;

            // 10 in the trigger = 1 block (30 units); small step: 30 = 1 block
            CCPoint offset = t->m_moveOffset * (t->m_smallStep ? 1.f : 3.f);
            if (t->m_useMoveTarget) {
                auto target = groups.find(t->m_centerGroupID);
                if (target == groups.end()) continue;
                auto center = groups.find(t->m_targetModCenterID);
                auto anchor = center != groups.end() ? center->second.front() : members->second.front();
                offset = where(target->second.front()) - where(anchor);
                if (t->m_moveTargetMode == MoveTargetType::XOnly) offset.y = 0.f;
                if (t->m_moveTargetMode == MoveTargetType::YOnly) offset.x = 0.f;
            }
            if (offset.x == 0.f && offset.y == 0.f) continue;

            for (auto obj : members->second) {
                if (segments >= 4000) return; // keep the editor smooth
                // only triggers that fire while this object is on screen
                float const dx = t->getPositionX() - obj->getPositionX();
                if (dx < -450.f || dx > 150.f) continue;
                CCPoint const from = where(obj), to = from + offset;
                node->drawSegment(from, to, 0.5f, ccc4f(0.2f, 0.9f, 1.f, 0.8f));
                node->drawDot(to, 2.f, ccc4f(0.2f, 0.9f, 1.f, 0.9f));
                at[obj] = to;
                segments++;
            }
        }
    }
    void onPlaytest() {
        if (m_fields->preview) m_fields->preview->clear();
        this->clearTraces();
        LevelEditorLayer::onPlaytest();
        g_editorTest = true;
    }
    void onStopPlaytest() {
        g_editorTest = false;
        LevelEditorLayer::onStopPlaytest();
        this->clearTraces(true); // keep the recorded paths until the next playtest
    }
    void postUpdate(float dt) {
        LevelEditorLayer::postUpdate(dt);
        if (!g_editorTest) return;
        m_fields->paths.update(this);
        this->drawTrail();
    }
    void drawTrail() {
        std::vector<TrailBox> steps;
        steps.swap(g_steps);
        auto& f = *m_fields.self();
        if (!hbGet("hb-trail")) {
            if (f.trail) f.trail->clear();
            f.boxes.clear();
            return;
        }
        if (!m_objectLayer) return;
        if (!f.trail) {
            f.trail = CCDrawNode::create();
            m_objectLayer->addChild(f.trail, 1001);
        }
        bool const inf = hbGet("hb-inf"), opt = hbGet("hb-opt");
        auto const color = ccc4f(1.f, 0.6f, 0.f, 0.5f);
        for (auto const& t : steps) {
            if (opt && f.hasLast[t.who] && !movedEnough(t.r, f.last[t.who])) continue;
            f.last[t.who] = t.r;
            f.hasLast[t.who] = true;
            if (!inf) f.boxes.push_back(t);
            else if (f.drawn < 20000) { drawBox(f.trail.data(), t.r, color); f.drawn++; }
        }
        if (inf) return;
        size_t const cap = static_cast<size_t>(hbTrailLen()) * 4 * (m_gameState.m_isDualMode ? 2 : 1);
        while (f.boxes.size() > cap) f.boxes.pop_front();
        f.trail->clear();
        for (auto const& t : f.boxes) drawBox(f.trail.data(), t.r, color);
    }
};
