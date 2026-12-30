#pragma once

// Works out how to play a level: a small copy of the game's physics, and a
// search that looks for inputs that survive.
//
// Plain C++ without any game code, so it can run on a background thread.

#include <atomic>
#include <cstdint>
#include <vector>

namespace autoplay {

// In the order the level settings store them.
enum class Mode : uint8_t {
    Cube,
    Ship,
    Ball,
    Ufo,
    Wave,
    Robot,
    Spider,
    Swing,
};

enum class Kind : uint8_t {
    Solid,
    Breakable,
    Hazard,
    Slope,

    YellowOrb,
    PinkOrb,
    RedOrb,
    BlueOrb,
    GreenOrb,
    BlackOrb,
    DashOrb,
    GravityDashOrb,
    SpiderOrb,

    YellowPad,
    PinkPad,
    RedPad,
    BluePad,
    SpiderPad,

    NormalGravity,
    InverseGravity,
    ToggleGravity,
    ModePortal,      // value = the mode
    MiniPortal,
    RegularPortal,
    DualPortal,
    SoloPortal,
    SpeedPortal,     // value = index into the speeds
    TeleportPortal,  // value = the height it leads to
};

struct Object {
    Kind kind = Kind::Solid;
    float x = 0.f;
    float y = 0.f;
    float halfWidth = 0.f;
    float halfHeight = 0.f;
    float radius = 0.f;  // nonzero for round hazards
    float value = 0.f;   // see Kind. For dash orbs it's the slope of the dash
    // Where the right angle of a slope is: +1 = right / top, -1 = left / bottom.
    int8_t cornerX = 0;
    int8_t cornerY = 0;
    std::vector<int16_t> groups;
};

// The triggers that decide where obstacles are by the time the player arrives.
struct Trigger {
    enum class Type : uint8_t { Move, Toggle, Spawn };

    Type type = Type::Move;
    float x = 0.f;
    int target = 0;          // the group it affects
    float moveX = 0.f;
    float moveY = 0.f;
    float duration = 0.f;    // for spawn triggers, the delay
    bool enable = false;     // for toggle triggers
    bool waits = false;      // only runs when a spawn trigger tells it to
    std::vector<int16_t> groups;
};

struct Start {
    float x = 0.f;
    float y = 0.f;
    Mode mode = Mode::Cube;
    int speed = 1;
    bool mini = false;
    bool flipped = false;
    bool dual = false;
};

struct Level {
    std::vector<Object> objects;
    std::vector<Trigger> triggers;
    Start start;
    float ground = 0.f;  // height of the floor
    float length = 0.f;
};

// What the player is doing at one moment of the run.
struct Frame {
    float x = 0.f;
    float y = 0.f;
    float velocity = 0.f;  // units per second, positive = up
    Mode mode = Mode::Cube;
    uint8_t speed = 1;
    bool holding = false;
    bool mini = false;
    bool flipped = false;
    bool dual = false;
    bool grounded = false;
    bool clipping = false;  // passing through something the search couldn't get around
};

struct Run {
    std::vector<Frame> frames;  // sorted by x
    int clips = 0;              // how many obstacles it had to pass through

    bool empty() const { return frames.empty(); }
    // The state at a position, blended between the two nearest frames.
    Frame at(float x) const;
};

struct Options {
    // How many possible runs to keep alive at once.
    int width = 250;
    // Used to try again around the spots where all of those died.
    int retryWidth = 1500;
    // Stop trying so hard after this many seconds. Some levels depend on
    // things the search doesn't know about, and can't be solved at all.
    float patience = 15.f;
};

// Shared between the search and whoever is waiting for it.
struct Control {
    std::atomic<bool> cancelled = false;
    std::atomic<float> progress = 0.f;  // 0 to 1
};

// Speeds in units per second: 0.5x, 1x, 2x, 3x, 4x.
float speedValue(int index);

// Moves obstacles to where they will be when the player gets to them, and
// removes the ones that will be turned off. Call this before solving.
void applyTriggers(Level& level);

// Returns an empty run if it was cancelled.
Run solve(Level const& level, Options const& options, Control& control);

// A gentle path past the interesting parts of the level, for levels that can't
// be played by only pressing one button.
Run tour(Level const& level);

}
