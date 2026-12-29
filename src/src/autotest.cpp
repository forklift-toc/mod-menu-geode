// Auto test: starts Tree Search when a level opens and uploads its logs to a
// GitHub repo. Repo and token come from the mod settings, never from the code
#include "shared.hpp"
#include "bot.hpp"
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <ctime>

using namespace geode::prelude;

namespace {
    std::string base64(std::string const& in) {
        static char const* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((in.size() + 2) / 3 * 4);
        for (size_t i = 0; i < in.size(); i += 3) {
            unsigned v = static_cast<unsigned char>(in[i]) << 16;
            if (i + 1 < in.size()) v |= static_cast<unsigned char>(in[i + 1]) << 8;
            if (i + 2 < in.size()) v |= static_cast<unsigned char>(in[i + 2]);
            out += abc[v >> 18 & 63];
            out += abc[v >> 12 & 63];
            out += i + 1 < in.size() ? abc[v >> 6 & 63] : '=';
            out += i + 2 < in.size() ? abc[v & 63] : '=';
        }
        return out;
    }
    bool enabled() { return Mod::get()->getSettingValue<bool>("auto-test"); }
}

namespace autotest {
    void upload(std::string const& text) {
        if (!enabled() || text.empty()) return;
        auto const repo = Mod::get()->getSettingValue<std::string>("log-repo");
        auto const token = Mod::get()->getSettingValue<std::string>("log-token");
        if (repo.empty() || token.empty()) return;
        auto pl = PlayLayer::get();
        int const level = pl && pl->m_level ? static_cast<int>(pl->m_level->m_levelID.value()) : 0;
        static int count = 0; // two logs in the same second must not collide
        auto const url = fmt::format("https://api.github.com/repos/{}/contents/logs/{}-{}-{}.txt",
            repo, static_cast<long long>(std::time(nullptr)), level, ++count);
        // the end of a log says the most: keep the last 900 KB
        size_t const max = 900000;
        matjson::Value body;
        body["message"] = fmt::format("log for level {}", level);
        body["content"] = base64(text.size() > max ? text.substr(text.size() - max) : text);
        web::WebRequest req;
        req.header("Authorization", "Bearer " + token);
        req.header("Accept", "application/vnd.github+json");
        req.userAgent("forklift-qol");
        req.bodyJSON(body);
        async::spawn(req.put(url), [](web::WebResponse res) {
            Notification::create(res.ok() ? std::string("Log uploaded")
                : fmt::format("Log upload failed ({})", res.code()))->show();
        });
    }
}

class $modify(AutoTestLayer, PlayLayer) {
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        if (!enabled()) return;
        // a crash or freeze never reaches the normal save: send what it left
        std::string left;
        for (auto name : {"tree-hang.txt", "tree-live.txt"}) {
            auto const file = Mod::get()->getSaveDir() / name;
            auto const read = utils::file::readString(file);
            if (!read || read.unwrap().empty()) continue;
            left += fmt::format("=== {} (last session) ===\n{}\n", name, read.unwrap());
            (void)utils::file::writeString(file, "");
        }
        autotest::upload(left);
        this->scheduleOnce(schedule_selector(AutoTestLayer::autoStart), 2.f);
    }

    void autoStart(float) {
        if (m_level && m_level->isPlatformer()) return;
        if (!m_isPracticeMode) this->togglePracticeMode(true);
        if (!tree::isOn()) tree::toggle();
    }
};
