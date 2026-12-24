// Lessons: places where the simulation said "safe" but the real player died.
// Saved per level and used by both the live bot and Tree Search.
#include "bot.hpp"
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>

using namespace geode::prelude;

// defined in trajectory.cpp: positions of the last prediction
std::vector<float> const& predictXs();
std::vector<float> const& predictYs();
std::vector<float> const& predictVys();
std::vector<int> const& predictStates();

namespace recorder {
    bool tainted(); // defined in recorder.cpp
}

namespace {
    struct Lesson { float x, y, vy; int flipped, killer, count; std::string mode; };
    constexpr size_t MAX_LESSONS = 500; // oldest are dropped first

    std::vector<Lesson> list;
    std::string key;
    size_t stamp = 0; // fingerprint of the level the lessons belong to
    std::vector<std::pair<float, float>> testing; // spots the real player is going through
    int forgotten = 0;
    int fresh = 0, repeated = 0, avoided = 0; // this visit, for the recon log

    std::filesystem::path file() {
        return std::filesystem::path(Mod::get()->getSaveDir().string()) / "lessons" / (key + ".txt");
    }

    void load(PlayLayer* pl) {
        if (!pl || !pl->m_level) return;
        int const id = pl->m_level->m_levelID.value();
        std::string now = std::to_string(id);
        if (id == 0) { // local levels have no id: use the name
            now = "local-";
            for (char c : std::string(pl->m_level->m_levelName))
                if (std::isalnum(static_cast<unsigned char>(c))) now += c;
        }
        if (now == key) return;
        key = now;
        list.clear();
        testing.clear();
        stamp = std::hash<std::string>{}(std::string(pl->m_level->m_levelString));
        std::istringstream in(utils::file::readString(file().string()).unwrapOr(""));
        std::string tag;
        size_t saved = 0;
        // the level was edited since: its old lessons no longer apply
        if (!(in >> tag >> saved) || tag != "level" || saved != stamp) return;
        Lesson l;
        while (in >> l.x >> l.y >> l.vy >> l.flipped >> l.killer >> l.count >> l.mode) list.push_back(l);
    }

    std::string line(Lesson const& l) {
        return fmt::format("{:.2f} {:.2f} {:.3f} {} {} {} {}\n", l.x, l.y, l.vy, l.flipped, l.killer, l.count, l.mode);
    }

    void save() {
        std::string out = fmt::format("level {}\n", stamp);
        for (auto const& l : list) out += line(l);
        (void)utils::file::createDirectoryAll(file().parent_path().string());
        (void)utils::file::writeString(file().string(), out);
    }
}

namespace lessons {
    void add(PlayLayer* pl, PlayerObject* p, GameObject* killer) {
        if (!pl || !p || recorder::busy()) return;
        // a moving killer won't be in the same place next time
        if (killer && (killer == pl->m_anticheatSpike || bot::isMover(killer))) return;
        load(pl);
        testing.clear(); // died: nothing on the way here was proven safe
        float const x = p->getPositionX(), y = p->getPositionY();
        float const vy = static_cast<float>(p->m_yVelocity);
        int const flipped = p->m_isUpsideDown ? 1 : 0;
        for (auto& l : list) {
            if (l.flipped == flipped && std::abs(l.x - x) < 6.f && std::abs(l.y - y) < 6.f && std::abs(l.vy - vy) < 1.5f) {
                l.count++;
                repeated++;
                return save();
            }
        }
        char const* mode = p->m_isShip ? "ship" : p->m_isBird ? "ufo" : p->m_isBall ? "ball" : p->m_isDart ? "wave"
            : p->m_isRobot ? "robot" : p->m_isSpider ? "spider" : p->m_isSwing ? "swing" : "cube";
        if (list.size() >= MAX_LESSONS) list.erase(list.begin());
        list.push_back({x, y, vy, flipped, killer ? killer->m_objectID : 0, 1, mode});
        fresh++;
        save();
    }

    int hit(PlayLayer* pl) {
        load(pl);
        auto const& xs = predictXs();
        auto const& ys = predictYs();
        auto const& vys = predictVys();
        auto const& states = predictStates();
        size_t const n = std::min({xs.size(), ys.size(), vys.size(), states.size()});
        if (!n || list.empty()) return -1;
        auto const [lo, hi] = std::minmax_element(xs.begin(), xs.begin() + n);
        std::vector<Lesson const*> near;
        for (auto const& l : list)
            if (l.x > *lo - 6.f && l.x < *hi + 6.f) near.push_back(&l);
        if (near.empty()) return -1;
        for (size_t i = 0; i < n; i++) {
            int const flipped = (states[i] & 2) ? 1 : 0;
            for (auto l : near) {
                if (l->flipped == flipped && std::abs(l->x - xs[i]) < 6.f && std::abs(l->y - ys[i]) < 6.f
                    && std::abs(l->vy - vys[i]) < 1.5f) {
                    avoided++;
                    return static_cast<int>(i);
                }
            }
        }
        return -1;
    }
}

// The real player is the test: getting through a lesson's spot and living on
// for two more blocks counts against it, until it is forgotten
class $modify(LessonPlayer, PlayerObject) {
    void update(float dt) {
        PlayerObject::update(dt);
        auto pl = PlayLayer::get();
        if (!pl || pl->m_player1 != this || dt <= 0.f || m_isDead || recorder::busy() || recorder::tainted()) return;
        load(pl);
        float const x = getPositionX(), y = getPositionY(), vy = static_cast<float>(m_yVelocity);
        int const flipped = m_isUpsideDown ? 1 : 0;
        for (auto const& l : list) {
            if (l.flipped != flipped || std::abs(l.x - x) >= 6.f || std::abs(l.y - y) >= 6.f || std::abs(l.vy - vy) >= 1.5f) continue;
            std::pair<float, float> const spot{l.x, l.y};
            if (std::find(testing.begin(), testing.end(), spot) == testing.end()) testing.push_back(spot);
        }
        float const dir = m_isGoingLeft ? -1.f : 1.f;
        bool changed = false;
        std::erase_if(testing, [&](std::pair<float, float> const& spot) {
            if ((x - spot.first) * dir < 60.f) return false;
            for (auto it = list.begin(); it != list.end(); ++it) {
                if (it->x != spot.first || it->y != spot.second) continue;
                if (--it->count <= 0) { list.erase(it); forgotten++; }
                changed = true;
                break;
            }
            return true;
        });
        if (changed) save();
    }
};

class $modify(LessonLayer, PlayLayer) {
    void resetLevel() {
        testing.clear();
        PlayLayer::resetLevel();
    }

    void onQuit() {
        if (Mod::get()->getSettingValue<bool>("drift-logger") && (fresh || repeated || avoided || forgotten)) {
            std::string out = fmt::format(
                "=== LESSONS level {} | {} saved | new {} | repeated {} | paths avoided {} | forgotten {} ===\n"
                "x y yvel flipped killer times mode\n", key, list.size(), fresh, repeated, avoided, forgotten);
            for (auto const& l : list) out += line(l);
            copyOnQuit(out);
        }
        fresh = repeated = avoided = forgotten = 0;
        key.clear(); // read the file again next time
        list.clear();
        testing.clear();
        PlayLayer::onQuit();
    }
};
