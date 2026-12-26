// "Edit Level": while on, the pause menu has the game's own edit button for any
// level, to change it only for yourself. The edits live in a temporary copy, the
// real level is never touched. "Permanent Edits" also keeps them in a file, so
// they survive closing the game. Switching "Edit Level" off throws them away
#include "shared.hpp"
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

namespace {
    Ref<GJGameLevel> s_original, s_copy;
    bool s_discarded = false; // thrown away, but the copy is still being played

    bool isOriginal(GJGameLevel* level) {
        if (!level || !s_original) return false;
        if (level == s_original.data()) return true;
        int const id = level->m_levelID;
        return id > 0 && id == static_cast<int>(s_original->m_levelID) &&
            level->m_levelType == s_original->m_levelType;
    }

    void forget() {
        s_original = nullptr;
        s_copy = nullptr;
        s_discarded = false;
    }

    // where a level's permanent edits are kept
    std::filesystem::path editFile(GJGameLevel* level) {
        return std::filesystem::path(Mod::get()->getSaveDir().string()) / "edits" /
            fmt::format("{}-{}.txt", static_cast<int>(level->m_levelType),
                static_cast<int>(level->m_levelID));
    }

    std::string savedEdits(GJGameLevel* level) {
        if (!hbGet("edit-permanent") || static_cast<int>(level->m_levelID) <= 0) return "";
        auto data = utils::file::readString(editFile(level).string());
        return data ? data.unwrap() : "";
    }

    void persist() {
        if (!hbGet("edit-permanent") || s_discarded || !s_copy || !s_original ||
            static_cast<int>(s_original->m_levelID) <= 0) return;
        auto const file = editFile(s_original);
        (void)utils::file::createDirectoryAll(file.parent_path().string());
        (void)utils::file::writeString(file.string(), std::string(s_copy->m_levelString));
    }

    bool makeCopy(GJGameLevel* level) {
        std::string data = savedEdits(level);
        if (data.empty()) data = std::string(level->m_levelString);
        // the official levels keep their objects in the game files
        if (data.empty() && level->m_levelType == GJLevelType::Main)
            data = LocalLevelManager::sharedState()->getMainLevelString(level->m_levelID);
        if (data.empty()) return false;
        auto copy = GJGameLevel::create();
        copy->copyLevelInfo(level);
        copy->m_levelString = data;
        copy->m_levelName = level->m_levelName;
        copy->m_audioTrack = level->m_audioTrack;
        copy->m_songID = level->m_songID;
        copy->m_songIDs = level->m_songIDs;
        copy->m_sfxIDs = level->m_sfxIDs;
        copy->m_levelType = GJLevelType::Editor; // playing it earns no progress
        copy->m_levelID = 0;
        s_original = level;
        s_copy = copy;
        s_discarded = false;
        return true;
    }

    // where leaving the edited level should end up
    CCScene* originalPage() {
        if (s_original->m_levelType == GJLevelType::Editor) return EditLevelLayer::scene(s_original);
        if (s_original->m_levelType == GJLevelType::Main) {
            int const id = s_original->m_levelID;
            return LevelSelectLayer::scene(id >= 1 && id <= 22 ? id - 1 : 0);
        }
        return LevelInfoLayer::scene(s_original, false);
    }
}

namespace {
    // hands the level being played over to the temporary copy, ready to edit
    bool switchToCopy(PlayLayer* pl) {
        auto level = pl->m_level;
        if (s_discarded) forget();
        if (!(isOriginal(level) && s_copy) && !makeCopy(level)) return false;
        if (bot::isOn()) bot::toggle();
        if (tree::isOn()) tree::toggle();
        if (brute::isOn()) brute::toggle();
        macro::recording = macro::replaying = false;
        macro::run.clear();
        g_frozen = false;
        g_stepsLeft = 0;
        s_copy->retain(); // the closing level lets go of the one it holds
        pl->m_level = s_copy;
        return true;
    }
}

namespace editmode {
    bool on() { return hbGet("edit-level"); }

    // switching off throws away the edits of this level (or the last one edited)
    void toggle(GJGameLevel* current) {
        bool const enable = !on();
        Mod::get()->setSavedValue<bool>("edit-level", enable);
        if (enable) return;
        GJGameLevel* level = current;
        if (!level || level == s_copy.data()) level = s_original;
        if (level && static_cast<int>(level->m_levelID) > 0) {
            std::error_code ec;
            std::filesystem::remove(editFile(level), ec);
        }
        auto pl = PlayLayer::get();
        if (pl && s_copy && pl->m_level == s_copy.data()) s_discarded = true;
        else forget();
    }

    void togglePermanent() {
        Mod::get()->setSavedValue<bool>("edit-permanent", !hbGet("edit-permanent"));
        persist(); // keep what has been edited so far
    }
}

class $modify(EditModeMenu, PauseLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriorityPre("PauseLayer::customSetup", Priority::First);
    }

    // the game only adds its edit button to your own levels, so while the pause
    // menu is being built, say this is one
    void customSetup() {
        auto pl = PlayLayer::get();
        Ref<GJGameLevel> level = pl ? pl->m_level : nullptr;
        if (!editmode::on() || !level) return PauseLayer::customSetup();
        auto const type = level->m_levelType;
        level->m_levelType = GJLevelType::Editor;
        PauseLayer::customSetup();
        level->m_levelType = type;
    }

    void onEdit(CCObject* sender) {
        auto pl = PlayLayer::get();
        // your own levels and the copy already work the normal way
        if (s_copy && pl && pl->m_level == s_copy.data()) s_discarded = false;
        if (!editmode::on() || !pl || pl->m_level->m_levelType == GJLevelType::Editor)
            return PauseLayer::onEdit(sender);
        if (!switchToCopy(pl)) return macro::say("This level can't be edited");
        this->goEdit();
    }
};

class $modify(EditModeLevel, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (level != s_copy.data()) {
            // another level, or switched off: the temporary edits are gone
            if (s_copy && (s_discarded || !isOriginal(level))) forget();
            if (editmode::on()) {
                if (!s_copy && !savedEdits(level).empty()) makeCopy(level);
                if (s_copy) level = s_copy;
            }
        }
        else persist(); // just back from the editor
        return PlayLayer::init(level, dontCreateObjects);
    }
    void onQuit() {
        bool const edited = s_copy && m_level == s_copy.data();
        PlayLayer::onQuit();
        // not to the temporary copy's own page, which has upload and delete
        if (edited) CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, originalPage()));
    }
};

// every way out of the editor leads back into the level
class $modify(EditModePause, EditorPauseLayer) {
    bool editingCopy() {
        return s_copy && m_editorLayer && m_editorLayer->m_level == s_copy.data();
    }
    void onSave(CCObject* sender) {
        EditorPauseLayer::onSave(sender);
        if (this->editingCopy()) persist();
    }
    void onSaveAndExit(CCObject* sender) {
        if (this->editingCopy()) return this->onSaveAndPlay(sender);
        EditorPauseLayer::onSaveAndExit(sender);
    }
    void onExitEditor(CCObject* sender) {
        if (!this->editingCopy()) return EditorPauseLayer::onExitEditor(sender);
        CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, PlayLayer::scene(s_copy, false)));
    }
};
