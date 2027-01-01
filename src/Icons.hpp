#pragma once

#include <Geode/binding/PlayerObject.hpp>

// Everything about what a player looks like. Starts out as what the game gives
// everyone at the beginning.
struct IconSet {
    int cube = 1;
    int ship = 1;
    int ball = 1;
    int ufo = 1;
    int wave = 1;
    int robot = 1;
    int spider = 1;
    int swing = 1;
    int jetpack = 1;
    int color1 = 0;
    int color2 = 3;
    int glowColor = 3;
    bool glow = false;
    int trail = 1;
    int shipFire = 1;

    bool operator==(IconSet const&) const = default;

    // What the person at the computer uses.
    static IconSet ofPlayer();

    // Replaces anything this version of the game doesn't have.
    void fix();
    // Makes this the one the game uses.
    void select() const;
    // For players that exist already. The second one has its colors swapped.
    void applyTo(PlayerObject* player, bool second) const;
};

// The game asks for the selected icons all the time, like whenever the player
// turns into a ship. As long as this exists, it gets these. Afterwards
// everything is the way it was.
class IconDisguise {
public:
    explicit IconDisguise(IconSet const& icons) : m_before(IconSet::ofPlayer()) { icons.select(); }
    ~IconDisguise() { m_before.select(); }
    IconDisguise(IconDisguise const&) = delete;
    IconDisguise& operator=(IconDisguise const&) = delete;

private:
    IconSet m_before;
};
