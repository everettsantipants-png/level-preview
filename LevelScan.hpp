#pragma once

#include "Autoplay.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PlayLayer.hpp>

// Collects everything the autoplayer needs to know from a loaded level.
struct LevelScan {
    autoplay::Level level;
    // Levels with these can't be described by a single left-to-right path.
    bool platformer = false;
};

LevelScan scanLevel(PlayLayer* layer);
