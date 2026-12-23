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
