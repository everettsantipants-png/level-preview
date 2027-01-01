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
    TriggerOrb,      // only runs a trigger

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

    // Blocks that change the rules for whoever touches them.
    SlideBlock,      // waves can slide along solid blocks (D)
    HeadBlock,       // bumping into a ceiling isn't deadly (H)
    NoHoldBlock,     // holding the button doesn't jump again (J)
    StopDashBlock,   // (S)

    Switch,          // turns a group on or off when touched: value = the group, negative for off
};

// Where a moving object is by the time the player gets to a certain position.
struct Waypoint {
    float player = 0.f;
    float x = 0.f;
    float y = 0.f;
    float rotation = 0.f;
    bool enabled = true;
};

struct Object {
    Kind kind = Kind::Solid;
    float x = 0.f;
    float y = 0.f;
    // Half of its size before turning it.
    float width = 0.f;
    float height = 0.f;
    float rotation = 0.f;  // in degrees, clockwise
    float radius = 0.f;    // nonzero for round hazards
    float value = 0.f;     // see Kind
    // Where the right angle of a slope is before turning it: +1 = right / top,
    // -1 = left / bottom.
    int8_t flipX = 1;
    int8_t flipY = -1;
    std::vector<int16_t> groups;
    int16_t switchedBy = 0;  // the group a switch turns on and off, see applyTriggers()
    int32_t id = -1;       // tells the pilot which object in the game this is
    float homeX = 0.f;     // where it was before any triggers
    float homeY = 0.f;
    bool reusable = false; // orbs, pads and portals that work more than once

    // Triggers can make objects travel along with the player. Between these
    // two positions of the player, x and y are how far away from it this is.
    float stickFrom = 0.f;
    float stickTo = 0.f;
    bool stickX = false;
    bool stickY = false;

    // For objects that move while the player is next to them, sorted.
    std::vector<Waypoint> path;

    // The rest follows from the above, see shape().
    float halfWidth = 0.f;   // of the box around it
    float halfHeight = 0.f;
    float cosine = 1.f;      // of what's left after quarter turns
    float sine = 0.f;
    float innerWidth = 0.f;  // half of its size after quarter turns
    float innerHeight = 0.f;
    int8_t cornerX = 0;
    int8_t cornerY = 0;

    // Call this after changing the size or the rotation.
    void shape();
    bool sticks() const { return stickX || stickY; }
};

// The triggers that decide where obstacles are by the time the player arrives.
struct Trigger {
    enum class Type : uint8_t { Move, Rotate, Toggle, Spawn, FollowY, Stop };

    Type type = Type::Move;
    float x = 0.f;
    int target = 0;          // the group it affects, or whose triggers it stops
    int center = 0;          // the group to turn around
    float moveX = 0.f;
    float moveY = 0.f;
    float lockX = 0.f;       // moves as far as the player does, times this
    float degrees = 0.f;
    bool keepRotation = false;  // only move the objects around the center
    float duration = 0.f;    // for spawn triggers, the delay
    int easing = 0;          // in the game's order
    float easingRate = 2.f;
    bool enable = false;     // for toggle triggers
    bool waits = false;      // only runs when a spawn trigger tells it to
    bool repeats = false;    // can run more than once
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
    // The objects other ones turn around. Their id is the group they stand for.
    std::vector<Object> centers;
    Start start;
    // When the player gets where, if that's known from an earlier run: x and
    // seconds, sorted.
    std::vector<std::pair<float, float>> timing;
    float ground = 0.f;  // height of the floor
    float length = 0.f;
};

// The second icon in dual mode.
struct Twin {
    float y = 0.f;
    float velocity = 0.f;
    Mode mode = Mode::Cube;
    bool mini = false;
    bool flipped = false;
    bool grounded = false;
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
    uint8_t inputs = 0;     // the button in each of the ticks that led here, first one lowest
    Twin twin;              // only means something in dual mode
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
    float patience = 30.f;
    // How many to keep from then on.
    int hurriedWidth = 250;
    // How many processor cores to use.
    int threads = 1;
};

// Shared between the search and whoever is waiting for it.
struct Control {
    std::atomic<bool> cancelled = false;
    std::atomic<float> progress = 0.f;  // 0 to 1
    // Which part of the progress is up next. Only for the search itself.
    float before = 0.f;
    float share = 1.f;
};

// Speeds in units per second: 0.5x, 1x, 2x, 3x, 4x.
float speedValue(int index);

// Moves obstacles to where they will be when the player gets to them, and
// removes the ones that will be turned off. Call this before solving.
void applyTriggers(Level& level);

// Returns an empty run if it was cancelled.
Run solve(Level const& level, Options const& options, Control& control);

// Does both. Where things are depends on when the player gets there, which is
// only known for sure afterwards. So this tries again if it turns out that the
// first guess was off. The level ends up the way the run needs it.
Run applyAndSolve(Level& level, Options const& options, Control& control);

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
        float twinY = 0.f;
        float twinVelocity = 0.f;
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
