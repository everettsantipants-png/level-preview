#pragma once

// Works out how to play a level: a small copy of the game's physics, and a
// search that looks for inputs that survive.
//
// Plain C++ without any game code, so it can run on a background thread.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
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
    int32_t id = -1;     // tells the pilot which object in the game this is
    float homeX = 0.f;   // where it was before any triggers
    float homeY = 0.f;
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
    uint32_t cost = 0;      // how bad the run is up to here
    uint16_t missed = 0;    // how many portals it went past without touching them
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
    // How many to keep from then on.
    int hurriedWidth = 250;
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

// Plays the level for real. The run is only the plan: before every step this
// compares the player in the game with what should have happened, and works
// out new inputs from the real situation as soon as the two drift apart.
class Pilot {
public:
    // Moves an object to where the player will meet it. Returns false if it's
    // turned off.
    using Refresh = std::function<bool(Object& object)>;

    struct Move {
        bool hold = false;
        // Only when no inputs would get the player back on the route: where to
        // pull it instead.
        bool pulled = false;
        float y = 0.f;
        float velocity = 0.f;
    };

    // The level has to be the one the run was made for.
    Pilot(Level level, Run const& run, Refresh refresh);
    ~Pilot();

    // Call before every physics step.
    Move decide(Frame const& player);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// A gentle path past the interesting parts of the level, for levels that can't
// be played by only pressing one button.
Run tour(Level const& level);

}
