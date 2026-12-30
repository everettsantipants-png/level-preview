#pragma once

// Everything in this file is plain C++: no cocos2d, no Geode, no game calls.
// That keeps it safe to run on a background thread and easy to test on its own.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace preview {

// One editor grid square.
inline constexpr float GRID = 30.f;

// Special color channel IDs used by the game.
namespace channel {
    inline constexpr int Background = 1000;
    inline constexpr int Ground = 1001;
    inline constexpr int Line = 1002;
    inline constexpr int Line3D = 1003;
    inline constexpr int Object = 1004;
    inline constexpr int Player1 = 1005;
    inline constexpr int Player2 = 1006;
    inline constexpr int LightBackground = 1007;
    inline constexpr int Ground2 = 1009;
    inline constexpr int Black = 1010;
    inline constexpr int White = 1011;
    inline constexpr int Lighter = 1012;
    inline constexpr int Count = 1102;
}

struct Color {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    bool operator==(Color const&) const = default;
};

// Matches the game's "hue a saturation a value a addS a addV" strings.
struct HSV {
    float hue = 0.f;
    float saturation = 1.f;
    float value = 1.f;
    bool addSaturation = false;
    bool addValue = false;
};

Color applyHSV(Color color, HSV const& hsv);
Color mix(Color from, Color to, float amount);

struct ColorState {
    Color color;
    float opacity = 1.f;
    bool blending = false;
    int playerColor = 0;  // 1 or 2 when the channel follows the player's icon color
    int copyChannel = 0;  // nonzero when the channel copies another one
    HSV copyHSV{};
};

struct ColorTrigger {
    float x = 0.f;
    int channel = 0;
    float duration = 0.f;
    ColorState target;
};

struct ObjectData {
    int id = 0;
    float x = 0.f;
    float y = 0.f;
    // Two rotations because 2.2 objects can be skewed. They are equal otherwise.
    float rotationX = 0.f;
    float rotationY = 0.f;
    float scaleX = 1.f;
    float scaleY = 1.f;
    int zLayer = 0;       // 0 = use the object's default
    int zOrder = 0;       // 0 = use the object's default
    int mainColor = 0;    // 0 = use the object's default
    int detailColor = 0;  // 0 = use the object's default
    int legacyColor = 0;  // pre-2.0 levels only had one color slot
    int mainHSV = -1;     // index into LevelData::hsvs
    int detailHSV = -1;
    int text = -1;        // index into LevelData::texts
    bool flipX = false;
    bool flipY = false;
    bool hidden = false;
};

// Converts between x position and seconds, taking speed portals into account.
class SpeedMap {
public:
    struct Portal {
        float x;
        float speed;  // units per second
    };

    // Speeds indexed the way the level header stores them.
    static float speedForIndex(int index);
    // Returns 0 if the object is not a speed portal.
    static float speedForObject(int id);

    void build(float startSpeed, std::vector<Portal> portals);
    double timeAt(float x) const;
    float xAt(double time) const;

private:
    struct Segment {
        float x;
        double time;
        float speed;
    };
    std::vector<Segment> m_segments{{0.f, 0.0, 311.58f}};
};

// Knows the color of every channel at any point in the level.
class ColorTimeline {
public:
    void setInitial(int channel, ColorState state);
    void addTrigger(ColorTrigger trigger);
    void build(SpeedMap const& speed);
    void setPlayerColors(Color player1, Color player2);

    ColorState evaluate(int channel, double time) const;

private:
    struct Key {
        double time;
        float duration;
        ColorState from;
        ColorState to;
    };

    ColorState evaluate(int channel, double time, int depth) const;
    ColorState resolve(ColorState state, double time, int depth) const;

    std::unordered_map<int, ColorState> m_initial;
    std::unordered_map<int, std::vector<Key>> m_keys;
    std::vector<ColorTrigger> m_pending;
    Color m_player1{125, 255, 0};
    Color m_player2{0, 255, 255};
};

// The height the camera should be centered on, sampled at fixed steps.
class CameraPath {
public:
    struct Point {
        float x;
        float y;
        bool interactive;  // orbs, pads and portals say more about the route than blocks
    };
    struct ModeChange {
        float x;
        bool locked;    // flying modes lock the camera in place
        float centerY;
    };

    void build(float length, std::vector<Point> points, std::vector<ModeChange> modes);
    float centerAt(float x) const;

private:
    static constexpr float STEP = GRID;
    std::vector<float> m_samples;
};

struct LevelData {
    std::vector<ObjectData> objects;  // sorted by x
    std::vector<HSV> hsvs;
    std::vector<std::string> texts;
    ColorTimeline colors;
    SpeedMap speed;
    CameraPath camera;
    float length = 0.f;
    int background = 1;
    int ground = 1;
    int font = 0;
    bool platformer = false;
};

// Takes the decompressed level string. Returns null if there is nothing to show.
std::shared_ptr<LevelData> parseLevel(std::string_view raw);

// Result of placing one sprite of an object at the object's position.
struct Placement {
    float x = 0.f;
    float y = 0.f;
    float rotationX = 0.f;
    float rotationY = 0.f;
    float scaleX = 1.f;
    float scaleY = 1.f;
};
Placement place(ObjectData const& object, Placement const& part);

}
