#pragma once
#include <Geode/Geode.hpp>
#include <string>

namespace bot {
    bool isOn();
    void toggle();                  // needs practice mode to switch on
    char const* text();
    char const* boostText();
    void toggleBoost();
    int speed();
    void setSpeed(int v);
}

// provided by main.cpp: how many ticks the player survives if jump is
// held from tick `from` up to (not including) tick `to`
int predictSurvival(PlayLayer* pl, int ticks, int from, int to);
