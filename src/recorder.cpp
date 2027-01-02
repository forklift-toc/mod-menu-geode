// Records where objects are over a noclip pass, then plays a second noclip pass to
// check it. Only objects that did the same thing both times are used by the bot and
// Tree Search, and one that later disagrees with a real run is dropped too.
#include "bot.hpp"
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

using namespace geode::prelude;

namespace {
    struct Sample { int t; float x, y, rot; bool off; }; // t = level time in 1/240 s

    std::unordered_map<GameObject*, std::vector<Sample>> timeline;
    std::unordered_map<GameObject*, bool> changed; // cache for changes()
    bool pending = false, recording = false, finished = false;
    bool verifying = false; // second pass (recording stays true for it)
    std::unordered_set<GameObject*> seen, bad; // checked against the record, failed
    // this attempt used noclip, so it proves nothing, even after Stop
    bool noclipped = false;
    int lastTime = 0, checked = 0, wrong = 0;
    float worst = 0.f;
    std::vector<std::string> misses; // first mismatch of up to 20 objects
    std::unordered_map<GameObject*, bool> missed;
    std::unordered_map<GameObject*, int> strikes; // times a replay disagreed

    void say(char const* text) { Notification::create(text, NotificationIcon::Info, 2.f)->show(); }

    void forget() {
        timeline.clear();
        changed.clear();
        pending = recording = finished = verifying = false;
        seen.clear();
        bad.clear();
        lastTime = checked = wrong = 0;
        worst = 0.f;
        misses.clear();
        missed.clear();
        strikes.clear();
    }

    void resetCounts() {
        checked = wrong = 0;
        worst = 0.f;
        misses.clear();
        missed.clear();
        strikes.clear();
    }

    int timeNow(PlayLayer* pl) { return static_cast<int>(std::lround(pl->m_gameState.m_levelTime * 240.0)); }

    Sample look(GameObject* obj, int t) {
        auto pos = obj->getPosition();
        return {t, pos.x, pos.y, obj->getRotation(), obj->m_isGroupDisabled};
    }

    // only objects around the player: the game keeps those up to date
    template <class F>
    void nearby(PlayLayer* pl, F each) {
        float const px = pl->m_player1->getPositionX();
        for (auto obj : CCArrayExt<GameObject*>(pl->m_objects)) {
            if (!obj || obj->m_isTrigger || obj->m_objectType == GameObjectType::Decoration) continue;
            if (std::abs(obj->getPositionX() - px) < 800.f) each(obj);
        }
    }

    void record(PlayLayer* pl) {
        int const t = timeNow(pl);
        // the first frame is not settled yet: objects sit a few units off
        if (t <= 0) return;
        lastTime = t;
        nearby(pl, [t](GameObject* obj) {
            auto s = look(obj, t);
            auto& list = timeline[obj];
            // store only changes, so still objects cost one entry
            if (!list.empty()) {
                auto const& last = list.back();
                if (std::abs(last.x - s.x) < 0.05f && std::abs(last.y - s.y) < 0.05f &&
                    std::abs(last.rot - s.rot) < 0.5f && last.off == s.off) return;
            }
            list.push_back(s);
        });
    }

    // where the recording says the object was at time t
    bool recorded(GameObject* obj, int t, Sample& out) {
        auto it = timeline.find(obj);
        if (it == timeline.end()) return false;
        auto const& list = it->second;
        auto hi = std::upper_bound(list.begin(), list.end(), t, [](int v, Sample const& s) { return v < s.t; });
        if (hi == list.begin()) return false;
        out = *std::prev(hi);
        // smooth between two close samples of a moving object
        if (hi != list.end() && hi->t - out.t <= 12) {
            float const k = static_cast<float>(t - out.t) / (hi->t - out.t);
            out.x += (hi->x - out.x) * k;
            out.y += (hi->y - out.y) * k;
        }
        return true;
    }

    void compare(PlayLayer* pl) {
        int const t = timeNow(pl);
        if (t <= 0 || t > lastTime) return;
        nearby(pl, [t, pl](GameObject* obj) {
            Sample was;
            if (!recorded(obj, t, was)) return;
            auto pos = obj->getPosition();
            float const diff = std::hypot(pos.x - was.x, pos.y - was.y);
            checked++;
            seen.insert(obj);
            if (diff > 3.f || was.off != obj->m_isGroupDisabled) {
                wrong++;
                // it doesn't repeat itself (follows the player, touch or random
                // trigger): never trust the recording for this one
                if (++strikes[obj] >= 3) bad.insert(obj);
            }
            worst = std::max(worst, diff);
            if ((diff > 3.f || was.off != obj->m_isGroupDisabled) && misses.size() < 20 && !missed.count(obj)) {
                missed[obj] = true;
                misses.push_back(fmt::format(
                    "OFF id {} groups {} t {} player x {:.5f} | recorded {:.5f} {:.5f} off {} | real {:.5f} {:.5f} off {}",
                    obj->m_objectID, static_cast<int>(obj->m_groupCount), t, pl->m_player1->getPositionX(),
                    was.x, was.y, +was.off, pos.x, pos.y, +obj->m_isGroupDisabled));
            }
        });
    }

    void stopRecording(PlayLayer* pl) {
        recording = false;
        if (!verifying) { // first pass done: play it again and compare
            verifying = pending = true;
            resetCounts();
            say("Now checking it. Let this second pass run");
            return;
        }
        verifying = false;
        finished = true;
        resetCounts(); // from here the numbers are about real runs
        if (pl->m_player1) pl->m_player1->setVisible(true);
        if (pl->m_player2) pl->m_player2->setVisible(true);
        say("Recording saved. Restart and play to check it");
    }
}

namespace recorder {
    bool busy() { return pending || recording; }
    bool tainted() { return noclipped; }
    void taint() { noclipped = true; }
    bool changes(GameObject* obj) {
        if (!finished || recording || pending || !seen.count(obj) || bad.count(obj)) return false;
        if (auto c = changed.find(obj); c != changed.end()) return c->second;
        bool moves = false;
        // rotation alone doesn't count, or every spinning saw would
        if (auto it = timeline.find(obj); it != timeline.end())
            for (auto const& s : it->second)
                moves = moves || std::abs(s.x - it->second.front().x) > 1.f
                    || std::abs(s.y - it->second.front().y) > 1.f || s.off != it->second.front().off;
        return changed[obj] = moves;
    }
    bool at(GameObject* obj, int t, float& x, float& y, bool& off) {
        Sample s;
        if (!changes(obj) || !recorded(obj, t, s)) return false;
        x = s.x;
        y = s.y;
        off = s.off;
        return true;
    }
    // does the recording move or toggle it within 2.5 s of t?
    bool differsAfter(GameObject* obj, int t, float x, float y, bool off) {
        if (!changes(obj)) return false;
        auto const& list = timeline[obj];
        auto it = std::upper_bound(list.begin(), list.end(), t,
            [](int v, Sample const& s) { return v < s.t; });
        if (it != list.begin()) --it;
        for (; it != list.end() && it->t <= t + 600; ++it)
            if (std::abs(it->x - x) > 1.f || std::abs(it->y - y) > 1.f || it->off != off) return true;
        return false;
    }
    std::vector<std::string> const& mismatches() { return misses; }
    int movingCount() {
        int n = 0;
        for (auto const& entry : timeline) n += changes(entry.first);
        return n;
    }
}

class $modify(RecPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto sprite = ButtonSprite::create(recording ? "Stop Recording" : "Record Level");
        sprite->setScale(0.6f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(RecPause::onRecord));
        auto menu = CCMenu::create();
        menu->addChild(button);
        menu->setPosition({CCDirector::get()->getWinSize().width / 2, 22.f});
        this->addChild(menu, 100);
    }

    void onRecord(CCObject*) {
        auto pl = PlayLayer::get();
        if (!pl) return;
        if (recording) return stopRecording(pl);
        if (!pl->m_isPracticeMode) return say("Start practice mode first");
        if (bot::isOn()) return say("Turn the bot off first");
        forget();
        pending = true;
        say("Resume to start recording");
    }
};

class $modify(RecPlayLayer, PlayLayer) {
    struct Fields { CCLabelBMFont* label = nullptr; };

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        // noclip while recording (the game's anticheat object still goes through)
        if (recording && obj != m_anticheatSpike) return;
        PlayLayer::destroyPlayer(player, obj);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        if (pending) {
            pending = false;
            recording = true;
            noclipped = true;
            this->resetLevelFromStart();
            return;
        }
        if (recording && !m_isPracticeMode) {
            forget();
            m_player1->setVisible(true);
            if (m_player2) m_player2->setVisible(true);
            return;
        }
        if (recording) {
            m_player1->setVisible(false);
            if (m_player2) m_player2->setVisible(false);
            if (!verifying) record(this);
            else {
                compare(this);
                if (timeNow(this) >= lastTime) ::stopRecording(this);
            }
        } else if (finished && !m_player1->m_isDead) {
            compare(this);
        }

        auto& label = m_fields->label;
        if (!label && (recording || finished)) {
            label = CCLabelBMFont::create("", "chatFont.fnt");
            label->setScale(0.6f);
            auto win = CCDirector::get()->getWinSize();
            label->setPosition({win.width / 2, win.height - 80.f}); // the search label sits at -60
            this->addChild(label, 1000);
        }
        if (!label) return;
        label->setVisible(recording || finished);
        if (verifying) label->setString(fmt::format("Checking pass: {} off, {} dropped", wrong, bad.size()).c_str());
        else if (recording) label->setString(fmt::format("Recording: {} objects", timeline.size()).c_str());
        else if (finished) label->setString(fmt::format("Check: {} compared, {} off, worst {:.1f}, {} dropped", checked, wrong, worst, bad.size()).c_str());
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        // only a restart with no checkpoints left is a clean attempt again
        if (!pending && !recording && (!m_checkpointArray || m_checkpointArray->count() == 0))
            noclipped = false;
    }

    void levelComplete() {
        if (recording) {
            bool const first = !verifying;
            ::stopRecording(this);
            if (first) return; // restart for the checking pass, no end screen
        }
        PlayLayer::levelComplete();
    }

    void onQuit() {
        forget();
        PlayLayer::onQuit();
        noclipped = false; // cleared last, so the route saver still sees it
    }
};
