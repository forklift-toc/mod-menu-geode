// "Edit Level": change the level you're playing, only for yourself. The edits
// live in a temporary copy that is never saved, so they are gone when the game
// closes or another level is opened, and the real level is never touched
#include "shared.hpp"
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

namespace {
    Ref<GJGameLevel> s_original, s_copy;
    bool s_useEdits = true;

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
        s_useEdits = true;
    }

    bool makeCopy(GJGameLevel* level) {
        std::string data = level->m_levelString;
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

namespace editmode {
    bool useEdits() { return s_useEdits; }

    bool toggleUse() {
        if (!s_copy) return false;
        s_useEdits = !s_useEdits;
        return true;
    }

    // from inside a level into the editor; false if this level can't be copied
    bool open(PlayLayer* pl) {
        auto level = pl->m_level;
        if (level != s_copy.data() && !(isOriginal(level) && s_copy)) {
            if (!makeCopy(level)) return false;
        }
        if (bot::isOn()) bot::toggle();
        if (tree::isOn()) tree::toggle();
        if (brute::isOn()) brute::toggle();
        macro::recording = macro::replaying = false;
        macro::run.clear();
        g_frozen = false;
        g_stepsLeft = 0;
        s_useEdits = true;

        // leave the way the game's own "Edit" button does, from the pause menu
        auto scene = CCDirector::get()->getRunningScene();
        auto pause = scene->getChildByType<PauseLayer>(0);
        if (!pause) {
            pl->pauseGame(false);
            pause = scene->getChildByType<PauseLayer>(0);
        }
        if (!pause) return false;
        if (pl->m_level != s_copy.data()) {
            s_copy->retain(); // the closing level lets go of the one it holds
            pl->m_level = s_copy;
        }
        pause->goEdit();
        return true;
    }
}

class $modify(EditModeLevel, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        if (s_copy && level != s_copy.data()) {
            if (!isOriginal(level)) forget(); // another level: edits are gone
            else if (s_useEdits) level = s_copy;
        }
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
    void onSaveAndExit(CCObject* sender) {
        if (this->editingCopy()) return this->onSaveAndPlay(sender);
        EditorPauseLayer::onSaveAndExit(sender);
    }
    void onExitEditor(CCObject* sender) {
        if (!this->editingCopy()) return EditorPauseLayer::onExitEditor(sender);
        CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, PlayLayer::scene(s_copy, false)));
    }
};
