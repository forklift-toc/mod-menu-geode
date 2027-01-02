#pragma once
#include <Geode/Geode.hpp>
#include <string>
#include <vector>

// both logs can be copied on the same quit: join them instead of overwriting
inline void copyOnQuit(std::string const& text) {
    static std::string buffer;
    if (buffer.empty()) geode::queueInMainThread([] { buffer.clear(); });
    else buffer += "\n\n";
    buffer += text;
    geode::utils::clipboard::write(buffer);
}

namespace recorder {
    bool busy(); // recording, or about to
    void taint(); // this attempt cheated (noclip etc.): don't learn from it
    // a finished recording: does this object ever move or toggle, and where is
    // it at level time t (1/240 s)
    bool changes(GameObject* obj);
    bool at(GameObject* obj, int t, float& x, float& y, bool& off);
    int movingCount();
    std::vector<std::string> const& mismatches(); // for the tree log
    bool differsAfter(GameObject* obj, int t, float x, float y, bool off);
}

namespace bot {
    // saved sim states: the tree search owns the first 96, the live bot the rest
    constexpr int LIVE_SLOT_FIRST = 96, LIVE_SLOTS = 384;
    bool isOn();
    int side(); // 2-player dual: which player is being searched (0 or 1)
    // 2-player level in dual mode: each player has its own button
    inline bool split(PlayLayer* pl) {
        return pl && pl->m_levelSettings->m_twoPlayerMode && pl->m_gameState.m_isDualMode && pl->m_player2;
    }
    // the floor under p moved where the sim had it still: start tracking it
    std::string learnFloor(PlayerObject* p);
    struct Mover {
        GameObject* obj;
        cocos2d::CCPoint vel; // units per second, measured from how it moved lately
    };
    // how far a mover will have shifted from where it is now, once the player
    // is at atX ("ticks" from now)
    cocos2d::CCPoint shift(Mover const& m, float atX, int ticks);
    bool known(Mover const& m, int ticks); // is its position that far ahead trustworthy?
    std::vector<Mover> const& movers();               // moving objects near the player
    bool isMover(GameObject* obj);
    bool offAt(GameObject* obj, int ticks); // toggled off that far ahead?
    void lookForMovers(PlayLayer* pl); // for callers other than the live bot
    std::vector<GameObject*> const& triggers();       // move/toggle/... triggers ahead the sim can't follow
    void toggle();                  // needs practice mode to switch on
    // did the search find only one safe tick for the press made at this level time?
    bool framePerfect(double time, bool player2);
    char const* text();
    char const* boostText();
    void toggleBoost();
    char const* spreadText();
    void toggleSpread();
    char const* methodText();
    void toggleMethod();
    char const* swarmText();
    void toggleSwarm();
    std::vector<cocos2d::CCPoint>* trace(); // predictPlan writes its path here
    int speed();
    int tickScale(); // physics steps per 1/240 s (4 at 960 TPS)
    double stepSeconds(); // exact length of one physics step
    void resume(PlayLayer* pl); // take over again after a tree search rescue
    void setSpeed(int v);
}

// provided by main.cpp: ticks the hidden player survives when jump
// flips at the given ticks (counted from now). "stopped" is set when the
// prediction hit something it can't simulate: unknown from there, not safe
std::vector<cocos2d::CCPoint> const& predictPath2(); // shared dual: player 2's line
// platformer: {tick, -1 left / 0 idle / 1 right} changes; nullptr = classic
void predictWalk(std::vector<std::pair<int, int>> const* walk);
int predictPlan(PlayLayer* pl, int ticks, std::vector<int> const& flips,
                float* y = nullptr, float* vy = nullptr,
                int* flags = nullptr, bool* stopped = nullptr);


namespace jumpinput {
    inline int jump() { return static_cast<int>(PlayerButton::Jump); }

    inline bool holding(PlayerObject* p) {
        auto it = p->m_holdingButtons.find(jump());
        return it != p->m_holdingButtons.end() && it->second;
    }

    // always: send player 1's input even if it already looks right
    inline void setHold(PlayLayer* pl, bool want, bool always = false) {
        // player 1 goes through the game's own input handler, like a real click
        if (always || holding(pl->m_player1) != want) pl->handleButton(want, jump(), true);
        // dual mode: make sure player 2 ends up the same, however the game routed it
        auto p2 = pl->m_gameState.m_isDualMode ? pl->m_player2 : nullptr;
        if (p2 && holding(p2) != want) {
            if (want) p2->pushButton(PlayerButton::Jump);
            else p2->releaseButton(PlayerButton::Jump);
        }
    }
}

namespace jumpinput {
    // 2-player dual: press or release one player only
    inline void setSide(PlayLayer* pl, int side, bool want) {
        auto p = side ? pl->m_player2 : pl->m_player1;
        pl->handleButton(want, jump(), side == 0);
        if (p && holding(p) != want) {
            if (want) p->pushButton(PlayerButton::Jump);
            else p->releaseButton(PlayerButton::Jump);
        }
    }
}

// spots where the simulation was wrong, saved per level (lessons.cpp)
namespace lessons {
    void add(PlayLayer* pl, PlayerObject* p, GameObject* killer);
    int hit(PlayLayer* pl); // index in the last prediction that reaches one, or -1
}

// farthest route per level (learned.cpp)
namespace learned {
    void keep(PlayLayer* pl);
    void watch(PlayLayer* pl);                   // remember these inputs, in memory only
    double watched(PlayLayer* pl, double start); // seconds of watched inputs past start
    bool flips(PlayLayer* pl, int side, bool held, double start, double tickSec, int ticks, std::vector<int>& out);
    std::string bakeText(PlayLayer* pl);
}

// Tree search: branches over the whole level
namespace tree {
    int side(); // 2-player dual: which player is being searched
    bool isOn();
    void toggle(); // needs practice mode to switch on
    char const* text();
    std::vector<cocos2d::CCPoint>* trace();
    // the live bot is stuck: get it past this spot. effort grows on repeat visits
    void rescue(PlayLayer* pl, double diedAt, int effort);
    bool rescuing();
}

// Trial and error: plays the real game in practice mode, no simulation
namespace platformer {
    bool isOn();
    void toggle();
}

namespace brute {
    bool isOn();
    void toggle(); // needs practice mode to switch on
}