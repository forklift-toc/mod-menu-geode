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
}

namespace bot {
    bool isOn();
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
    std::vector<GameObject*> const& triggers();       // move/toggle/... triggers ahead the sim can't follow
    void toggle();                  // needs practice mode to switch on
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
    void setSpeed(int v);
}

// provided by main.cpp: ticks the hidden player survives when jump
// flips at the given ticks (counted from now). "stopped" is set when the
// prediction hit something it can't simulate: unknown from there, not safe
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


// Trial and error: plays the real game in practice mode, no simulation
namespace brute {
    bool isOn();
    void toggle(); // needs practice mode to switch on
}
