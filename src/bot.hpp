#pragma once
#include <Geode/Geode.hpp>
#include <string>
#include <vector>

namespace bot {
    bool isOn();
    std::vector<GameObject*> const& movers(); // moving objects near the player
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
