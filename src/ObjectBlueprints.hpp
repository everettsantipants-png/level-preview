#pragma once

#include "LevelData.hpp"

#include <Geode/Geode.hpp>
#include <unordered_map>
#include <vector>

namespace preview {

// Which of the object's color slots a sprite is tinted with.
enum class ColorRole {
    Main,
    Detail,
    Black,
};

// One sprite of an object, placed relative to the object's center.
struct BlueprintPart {
    geode::Ref<cocos2d::CCSpriteFrame> frame;
    Placement placement;
    ColorRole role = ColorRole::Main;
    float opacity = 1.f;
    int zOrder = 0;
};

// Everything needed to draw copies of an object without creating a real
// GameObject for each one.
struct Blueprint {
    std::vector<BlueprintPart> parts;
    int mainColor = 0;    // 0 = never tinted
    int detailColor = 0;
    int zLayer = 0;
    int zOrder = 0;
    bool decoration = false;
};

class BlueprintCache {
public:
    // Returns null for things that are invisible while playing.
    Blueprint const* get(int objectID);

private:
    static Blueprint build(int objectID);

    std::unordered_map<int, Blueprint> m_blueprints;
};

}
