// Remembers the farthest route per level, so both searches try it first.
#include "shared.hpp"

namespace {
    using Route = std::vector<macro::Click>;
    // paste "bake" lines from Copy Learned in here
    std::map<std::string, Route> const BAKED = {
    };
    std::string key;
    Route best;
    Route session; // inputs watched since the game started. Never written to disk

    std::filesystem::path routeFile() {
        return std::filesystem::path(Mod::get()->getSaveDir().string()) / "routes" / (key + ".txt");
    }
    double lastTime(Route const& r) { // a route with no presses is worth nothing
        for (auto const& c : r)
            if (c.down) return r.back().t;
        return -1.0;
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
        best.clear();
        session.clear();
        std::istringstream in(utils::file::readString(routeFile().string()).unwrapOr(""));
        double t;
        int code;
        while (in >> t >> code) best.push_back({t, (code & 1) != 0, (code & 2) != 0});
        auto it = BAKED.find(key);
        if (it != BAKED.end() && lastTime(it->second) > lastTime(best)) best = it->second;
    }
}

namespace recorder {
    bool tainted(); // defined in recorder.cpp
}

namespace learned {
    void watch(PlayLayer* pl) {
        // the bots' own clicks aren't something to learn from
        if (!pl || tree::isOn() || bot::isOn() || recorder::busy() || recorder::tainted()) return;
        if (pl->m_startPosObject) return;
        load(pl);
        if (lastTime(macro::run) > lastTime(session)) session = macro::run;
    }

    double watched(PlayLayer* pl, double start) {
        if (!pl || pl->m_startPosObject) return 0.0;
        load(pl);
        return std::max(0.0, lastTime(session) - start);
    }

    void keep(PlayLayer* pl) {
        if (!pl || recorder::busy() || recorder::tainted()) return; // noclip passes prove nothing
        if (pl->m_startPosObject) return; // StartPos times don't match a full run
        load(pl);
        if (lastTime(macro::run) <= lastTime(best)) return;
        best = macro::run;
        std::string out;
        for (auto const& c : best) out += fmt::format("{:.6f} {}\n", c.t, (c.down ? 1 : 0) + (c.p2 ? 2 : 0));
        (void)utils::file::createDirectoryAll(routeFile().parent_path().string());
        (void)utils::file::writeString(routeFile().string(), out);
    }

    bool flips(PlayLayer* pl, int side, bool held, double start, double tickSec, int ticks, std::vector<int>& out) {
        out.clear();
        if (!pl || pl->m_startPosObject) return false;
        load(pl);
        // what was watched this session comes before the route saved on disk
        Route const& use = lastTime(session) > start ? session : best;
        if (lastTime(use) <= start) return false;
        bool want = false;
        for (auto const& c : use)
            if (c.p2 == (side == 1) && c.t < start - tickSec * 0.5) want = c.down;
        if (want != held) out.push_back(0);
        bool down = want;
        for (auto const& c : use) {
            if (c.p2 != (side == 1) || c.t < start - tickSec * 0.5 || c.down == down) continue;
            int const tick = std::max(0, static_cast<int>(std::lround((c.t - start) / tickSec)));
            if (tick >= ticks) break;
            out.push_back(tick);
            down = c.down;
        }
        return true;
    }

    std::string bakeText(PlayLayer* pl) {
        load(pl);
        if (!pl || lastTime(best) < 0.0) return "";
        std::string out = fmt::format("\n--- bake: paste into BAKED in learned.cpp ---\n    {{\"{}\", {{", key);
        for (auto const& c : best) out += fmt::format("{{{:.6f},{},{}}},", c.t, c.down, c.p2);
        return out + "}},\n";
    }
}
 