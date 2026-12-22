// ===== NEW FILE: src/input.hpp =====
#pragma once
#include <Geode/Geode.hpp>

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
