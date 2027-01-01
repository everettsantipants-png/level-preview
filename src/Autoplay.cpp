#include "Autoplay.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <iterator>
#include <map>
#include <mutex>
#include <numeric>
#include <queue>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace autoplay {

namespace {

// ---------------------------------------------------------------- constants

// The game runs its physics 240 times a second.
constexpr float TICK = 1.f / 240.f;
// The search moves on by this many ticks at once. The button can still change
// on any of them.
constexpr int TICKS_PER_STEP = 4;
constexpr uint8_t ALL_TICKS = (1u << TICKS_PER_STEP) - 1u;

constexpr float GRID = 30.f;
constexpr float TO_RADIANS = 3.14159265f / 180.f;
constexpr float NO_CEILING = 1.0e9f;
constexpr float MAX_FALL = 810.f;

// These depend on the speed the player moves at.
constexpr std::array<float, 5> SPEEDS{251.16f, 311.58f, 387.42f, 468.f, 576.f};
constexpr std::array<float, 5> JUMPS{573.48f, 603.72f, 616.68f, 606.42f, 606.42f};

// The game measures vertical speed in its own unit, and rounds how much it
// changes every tick to three digits.
constexpr float UNIT = 54.f;
constexpr std::array<float, 5> CUBE_FALL{0.212f * UNIT, 0.216f * UNIT, 0.215f * UNIT, 0.216f * UNIT, 0.216f * UNIT};
constexpr std::array<float, 5> ROBOT_FALL{0.190f * UNIT, 0.194f * UNIT, 0.194f * UNIT, 0.195f * UNIT, 0.195f * UNIT};
constexpr float ROLL_FALL = 0.129f * UNIT;

// How far the player can be inside of a surface and still land on it.
constexpr float LANDING_CLIP = 10.f;
constexpr float FLYING_CLIP = 6.f;
// Marks players that just reached the end of a slope.
constexpr uint8_t LEFT_SLOPE = 255;

// The search charges for button presses so that runs don't fidget, for keeping
// the button down so that every jump is its own press, and a lot for passing
// through obstacles.
constexpr uint32_t PRESS_COST = 8;
constexpr uint32_t STEER_COST = 3;
constexpr uint32_t HOLD_COST = 1;
constexpr uint32_t SLIDE_COST = 1;
constexpr uint32_t CLIP_COST = 100000;

// Runs that squeeze past things only work on paper. Anything closer than this
// costs extra, more the closer it gets.
constexpr float COMFORT = 16.f;
constexpr float CLOSE_COST = 12.f;

// Levels are built around their portals. Getting past one without it is the
// start of a completely different route, which is worse than passing through
// a few obstacles. Orbs and pads are only a hint.
constexpr uint32_t MISSED_PORTAL_COST = 250000;
constexpr uint32_t MISSED_SPEED_COST = 150000;
constexpr uint32_t MISSED_ORB_COST = 24;

// How far the pilot plans ahead, in steps, and when it makes a new plan.
constexpr int PLAN_STEPS = 100;
constexpr int PLAN_RESERVE = 45;
constexpr float DRIFT_TOLERANCE = 2.f;
// How much worse than planned the run's own inputs may turn out.
constexpr uint32_t PLAN_TOLERANCE = 60;
// Being this far away from the run, or in a different mode, for this many
// steps means that the player lost its way and has to be pulled back.
constexpr float LOST_DISTANCE = 240.f;
constexpr int LOST_STEPS = 45;
constexpr float PULL_SPEED = 3.f;  // per physics step
// How long to stay on the run after getting back to it, in steps.
constexpr int PULL_STEPS = 24;

// How long a run may ignore collisions once it gave up on one, in steps.
constexpr int CLIP_STEPS = 8;
// How far to go back when trying again with a wider search.
constexpr int RETRY_STEPS = 150;
constexpr int SNAPSHOT_STEPS = 30;

// ---------------------------------------------------------------- state

// One icon. There are two of them in dual mode.
struct Body {
    float y = 0.f;
    // Away from the surface gravity pulls towards, so jumping is always
    // positive no matter which way is down.
    float v = 0.f;
    float boost = 0.f;      // time left in a robot jump
    float dashSlope = 0.f;
    float slope = 0.f;      // how steep the ground under it is, if it's on a slope
    float angle = 0.f;      // how far a cube has turned, in degrees clockwise
    // Leaving a slope launches the player, more the longer it was on it.
    float launch = 0.f;
    // The last few things that only work once.
    std::array<int32_t, 6> used{-1, -1, -1, -1, -1, -1};
    Mode mode = Mode::Cube;
    bool mini = false;
    bool flipped = false;
    bool grounded = false;
    bool fresh = false;     // the current press hasn't done anything yet
    bool waiting = false;   // the current press gets another chance on the ground
    bool ringing = false;   // an orb used the current press in this very tick
    bool dashing = false;
    bool boosted = false;   // faster than the mode allows, thanks to an orb or pad
    bool onSlope = false;
    uint8_t slopeTicks = 0;
    uint8_t zones = 0;      // the special blocks it's touching

    float side() const { return flipped ? -1.f : 1.f; }
    float half() const {
        if (mode == Mode::Wave) return mini ? 3.f : 5.f;
        return mini ? 9.f : 15.f;
    }
    void leaveSlope() {
        launch = 0.f;
        slopeTicks = 0;
    }
    bool wasUsed(int32_t index) const {
        return std::find(used.begin(), used.end(), index) != used.end();
    }
    void use(int32_t index) {
        std::copy_backward(used.begin(), used.end() - 1, used.end());
        used[0] = index;
    }
};

struct State : Body {
    double x = 0.0;
    float floor = 0.f;
    float ceiling = NO_CEILING;
    int32_t nextGate = 0;   // the first gate that isn't behind the player yet
    uint32_t gates = 0;     // which of the ones from there on were touched
    uint32_t cost = 0;
    uint16_t missed = 0;    // portals it should have touched
    uint8_t speed = 1;
    uint8_t immune = 0;
    bool holding = false;
    bool dual = false;
    Body twin;              // only means something in dual mode
    // The last switches that were touched: a group, negative if it was turned off.
    std::array<int16_t, 4> switches{};

    void swap() { std::swap(static_cast<Body&>(*this), twin); }
};

constexpr uint8_t zoneOf(Kind kind) {
    return static_cast<uint8_t>(1u << (static_cast<int>(kind) - static_cast<int>(Kind::SlideBlock)));
}

// Whether holding the button steers, instead of a press doing one thing.
bool isSteered(Mode mode) {
    return mode == Mode::Ship || mode == Mode::Wave;
}

bool isFlying(Mode mode) {
    return mode == Mode::Ship || mode == Mode::Ufo || mode == Mode::Wave || mode == Mode::Swing;
}

bool isGroundMode(Mode mode) {
    return mode == Mode::Cube || mode == Mode::Robot;
}

float modeHeight(Mode mode, bool dual) {
    switch (mode) {
        case Mode::Cube: return 9.f * GRID;
        case Mode::Ball: return (dual ? 9.f : 8.f) * GRID;
        case Mode::Spider: return 9.f * GRID;
        default: return 10.f * GRID;
    }
}

// ---------------------------------------------------------------- physics

class World {
public:
    explicit World(Level const& level) : m_level(level) {
        float last = std::max(level.length, 0.f);
        for (auto const& object : level.objects) {
            if (!object.sticks()) last = std::max(last, object.x + object.halfWidth);
            if (!object.path.empty()) last = std::max(last, object.path.back().player);
        }
        m_columns.resize(static_cast<size_t>(last / GRID) + 3);
        std::vector<float> tops(m_columns.size(), level.ground);
        m_moving.assign(level.objects.size(), -1);
        for (size_t i = 0; i < level.objects.size(); i++) {
            auto const& object = level.objects[i];
            if (object.sticks()) {
                m_companions.push_back(static_cast<int32_t>(i));
                continue;
            }
            float reachX = std::max(object.halfWidth, object.radius);
            float left = object.x - reachX;
            float right = object.x + reachX;
            float reachY = std::max(object.halfHeight, object.radius);
            float bottom = object.y - reachY;
            float top = object.y + reachY;
            if (!object.path.empty()) {
                left = object.path.front().player;
                right = object.path.back().player;
                // It might be turning, too.
                reachY = std::max(std::hypot(object.width, object.height), object.radius);
                for (auto const& point : object.path) {
                    bottom = std::min(bottom, point.y - reachY);
                    top = std::max(top, point.y + reachY);
                }
                m_moving[i] = static_cast<int32_t>(m_bases.size());
                m_bases.push_back(object);
                m_bases.back().path.clear();
                m_bases.back().groups.clear();
            }
            auto from = this->columnAt(left);
            auto to = this->columnAt(right);
            for (auto column = from; column <= to; column++) {
                m_columns[column].push_back({left, right, bottom, top, static_cast<int32_t>(i), static_cast<int32_t>(from)});
                tops[column] = std::max(tops[column], top);
            }
        }

        // Nothing brings a player back from far above everything ahead.
        constexpr size_t behind = 5;
        constexpr size_t ahead = 40;
        m_limits.resize(tops.size());
        for (size_t i = 0; i < tops.size(); i++) {
            auto from = tops.begin() + static_cast<std::ptrdiff_t>(i >= behind ? i - behind : 0);
            auto to = tops.begin() + static_cast<std::ptrdiff_t>(std::min(i + ahead, tops.size()));
            m_limits[i] = std::max(*std::max_element(from, to) + 8.f * GRID, level.ground + 20.f * GRID);
        }
        this->findGates();
    }

    enum class Result { Alive, Died, Lost };

    // With `forgive`, hitting something costs a lot instead of being the end.
    Result step(State& state, uint8_t inputs, bool forgive) const {
        for (int i = 0; i < TICKS_PER_STEP; i++) {
            if (this->tick(state, (inputs >> i & 1u) != 0) || state.immune > 0) continue;
            if (!forgive) return Result::Died;
            state.immune = CLIP_STEPS;
            state.cost += CLIP_COST;
        }
        if (state.immune > 0) state.immune--;
        else {
            state.cost += this->discomfort(state);
            if (state.dual) {
                state.swap();
                state.cost += this->discomfort(state);
                state.swap();
            }
        }
        if (!this->passGates(state) && !forgive) return Result::Died;
        bool open = state.ceiling >= NO_CEILING;
        float limit = m_limits[this->columnAt(state.x)];
        if (open && (state.y > limit || (state.dual && state.twin.y > limit))) return Result::Lost;
        return Result::Alive;
    }

    // The last portal that got missed, or -1.
    int32_t lastMissed() const { return m_lastMissed; }
    void forgetMissed() const { m_lastMissed = -1; }
    // From here on, it's fine to miss this one.
    void giveUp(int32_t gate) const { m_gates[static_cast<size_t>(gate)].decoy = true; }

    int32_t gateAt(double x) const {
        auto gate = std::lower_bound(m_gates.begin(), m_gates.end(), static_cast<float>(x), [](Gate const& gate, float x) {
            return gate.edge < x;
        });
        return static_cast<int32_t>(gate - m_gates.begin());
    }

private:
    // A portal, orb or pad the player should touch on the way.
    struct Gate {
        float x;
        float edge;  // it's too late for this one from here on
        Kind kind;
        float value;
        bool decoy = false;  // turned out to be out of reach
    };

    static bool isGate(Kind kind) {
        return kind >= Kind::YellowOrb && kind <= Kind::TeleportPortal && kind != Kind::ToggleGravity;
    }

    void findGates() {
        std::vector<int32_t> order;
        for (size_t i = 0; i < m_level.objects.size(); i++) {
            if (isGate(m_level.objects[i].kind) && !m_level.objects[i].sticks()) order.push_back(static_cast<int32_t>(i));
        }
        std::sort(order.begin(), order.end(), [this](int32_t a, int32_t b) {
            return m_level.objects[a].x < m_level.objects[b].x;
        });

        // Equal portals next to each other are for different routes, or to
        // cover more space. Any of them will do.
        std::vector<Gate> gates;
        std::vector<size_t> gateOf(order.size());
        for (size_t i = 0; i < order.size(); i++) {
            auto const& object = m_level.objects[order[i]];
            float edge = object.x + object.halfWidth;
            size_t found = gates.size();
            for (size_t back = 1; back <= std::min<size_t>(gates.size(), 12); back++) {
                auto const& gate = gates[gates.size() - back];
                bool same = gate.kind == object.kind && (gate.value == object.value || gate.kind == Kind::ModePortal || gate.kind == Kind::TeleportPortal);
                bool touching = object.kind >= Kind::NormalGravity && object.x - object.halfWidth <= gate.edge;
                if (same && (touching || object.x - gate.x < GRID / 2.f)) {
                    found = gates.size() - back;
                    break;
                }
            }
            if (found == gates.size()) gates.push_back({object.x, edge, object.kind, object.value, false});
            gates[found].edge = std::max(gates[found].edge, edge);
            gateOf[i] = found;
        }

        std::vector<int32_t> byEdge(gates.size());
        for (size_t i = 0; i < byEdge.size(); i++) byEdge[i] = static_cast<int32_t>(i);
        std::sort(byEdge.begin(), byEdge.end(), [&](int32_t a, int32_t b) { return gates[a].edge < gates[b].edge; });
        std::vector<int32_t> position(gates.size());
        for (size_t i = 0; i < byEdge.size(); i++) {
            position[byEdge[i]] = static_cast<int32_t>(i);
            m_gates.push_back(gates[byEdge[i]]);
        }
        m_gateOf.assign(m_level.objects.size(), -1);
        for (size_t i = 0; i < order.size(); i++) m_gateOf[order[i]] = position[gateOf[i]];
    }

    void touchGate(State& state, int32_t index) const {
        auto gate = m_gateOf[static_cast<size_t>(index)];
        if (gate < 0) return;
        auto ahead = gate - state.nextGate;
        if (ahead >= 0 && ahead < 32) state.gates |= 1u << ahead;
    }

    // What it costs to get past something without touching it. Portals don't
    // matter if they wouldn't have changed anything.
    static uint32_t missedCost(State const& state, Gate const& gate) {
        switch (gate.kind) {
            case Kind::NormalGravity: return state.flipped ? MISSED_PORTAL_COST : 0;
            case Kind::InverseGravity: return state.flipped ? 0 : MISSED_PORTAL_COST;
            case Kind::ModePortal: return static_cast<float>(state.mode) == gate.value ? 0 : MISSED_PORTAL_COST;
            case Kind::MiniPortal: return state.mini ? 0 : MISSED_PORTAL_COST;
            case Kind::RegularPortal: return state.mini ? MISSED_PORTAL_COST : 0;
            case Kind::DualPortal: return state.dual ? 0 : MISSED_PORTAL_COST;
            case Kind::SoloPortal: return state.dual ? MISSED_PORTAL_COST : 0;
            case Kind::SpeedPortal: return static_cast<float>(state.speed) == gate.value ? 0 : MISSED_SPEED_COST;
            case Kind::TeleportPortal: return MISSED_PORTAL_COST;
            // The level usually opens a way through with these.
            case Kind::TriggerOrb: return MISSED_PORTAL_COST;
            default: return MISSED_ORB_COST;
        }
    }

    // Returns false if this is the start of a wrong route.
    bool passGates(State& state) const {
        bool good = true;
        float back = static_cast<float>(state.x) - state.half();
        while (state.nextGate < static_cast<int32_t>(m_gates.size()) && m_gates[static_cast<size_t>(state.nextGate)].edge < back) {
            if ((state.gates & 1u) == 0) {
                auto const& gate = m_gates[static_cast<size_t>(state.nextGate)];
                auto cost = missedCost(state, gate);
                if (cost > MISSED_ORB_COST) {
                    state.missed++;
                    if (gate.decoy) {
                        cost = 0;
                    }
                    else {
                        good = false;
                        m_lastMissed = state.nextGate;
                    }
                }
                state.cost += cost;
            }
            state.gates >>= 1;
            state.nextGate++;
        }
        return good;
    }

    // Goes through everything that could be within reach of the player.
    template <typename Function>
    void around(State const& state, float reachX, float reachY, Function const& found) const {
        auto function = [&](Object const& object, int32_t index) {
            if (object.switchedBy != 0 && isSwitchedOff(state, object.switchedBy)) return;
            found(object, index);
        };
        auto x = static_cast<float>(state.x);
        float left = x - reachX;
        float right = x + reachX;
        float bottom = state.y - reachY;
        float top = state.y + reachY;
        auto from = this->columnAt(left);
        auto to = this->columnAt(right);
        for (auto column = from; column <= to; column++) {
            for (auto const& box : m_columns[column]) {
                if (box.left > right || box.right < left || box.bottom > top || box.top < bottom) continue;
                // Big ones are in more than one column.
                if (column != std::max(static_cast<size_t>(box.column), from)) continue;
                auto index = static_cast<size_t>(box.index);
                if (m_moving[index] < 0) {
                    function(m_level.objects[index], box.index);
                    continue;
                }
                auto object = this->moved(index, x);
                if (!object || std::abs(object->x - x) > reachX + std::max(object->halfWidth, object->radius)) continue;
                if (std::abs(object->y - state.y) > reachY + std::max(object->halfHeight, object->radius)) continue;
                function(*object, box.index);
            }
        }
        for (auto index : m_companions) {
            auto const& object = m_level.objects[static_cast<size_t>(index)];
            if (state.x < object.stickFrom || state.x > object.stickTo) continue;
            auto copy = object;
            if (object.stickX) copy.x += static_cast<float>(state.x);
            if (object.stickY) copy.y += state.y;
            function(copy, index);
        }
    }

    static bool isSwitchedOff(State const& state, int16_t group) {
        for (auto touched : state.switches) {
            if (touched == group) return false;
            if (touched == -group) return true;
        }
        return false;
    }

    // Where a moving object is when the player is at x, or null if it's off.
    // Runs that are compared with each other are mostly at the same x, so it
    // pays off to remember the last few.
    Object const* moved(size_t index, float x) const {
        auto scene = std::find_if(m_scenes.begin(), m_scenes.end(), [x](Scene const& scene) { return scene.x == x; });
        if (scene == m_scenes.end()) {
            scene = m_scenes.begin() + m_nextScene;
            m_nextScene = (m_nextScene + 1) % static_cast<int>(m_scenes.size());
            scene->x = x;
            if (scene->objects.empty()) scene->objects = m_bases;
            scene->found.assign(m_bases.size(), Scene::Unknown);
        }
        auto slot = static_cast<size_t>(m_moving[index]);
        auto& object = scene->objects[slot];
        auto& found = scene->found[slot];
        if (found == Scene::Unknown) {
            found = move(object, m_level.objects[index].path, x) ? Scene::There : Scene::Gone;
        }
        return found == Scene::There ? &object : nullptr;
    }

    // Puts an object to where it is when the player is at x.
    static bool move(Object& object, std::vector<Waypoint> const& path, float x) {
        auto after = std::upper_bound(path.begin(), path.end(), x, [](float value, Waypoint const& point) {
            return value < point.player;
        });
        if (after == path.begin() || after == path.end()) return false;
        auto const& from = *std::prev(after);
        if (!from.enabled) return false;
        float amount = (x - from.player) / (after->player - from.player);
        object.x = from.x + (after->x - from.x) * amount;
        object.y = from.y + (after->y - from.y) * amount;
        float rotation = from.rotation + (after->rotation - from.rotation) * amount;
        if (rotation != object.rotation) {
            object.rotation = rotation;
            object.shape();
        }
        return true;
    }

    // How uncomfortably close the player is to something deadly.
    uint32_t discomfort(State const& state) const {
        float half = state.half();
        auto x = static_cast<float>(state.x);
        bool flying = state.mode == Mode::Ship || state.mode == Mode::Ufo || state.mode == Mode::Wave || state.mode == Mode::Swing;
        float gap = COMFORT;

        this->around(state, half + COMFORT, half + COMFORT, [&](Object const& object, int32_t) {
                if (object.kind != Kind::Hazard && !(flying && object.kind <= Kind::Slope)) return;
                float dx = std::abs(x - object.x);
                float dy = std::abs(state.y - object.y);
                float distance;
                if (object.radius > 0.f) {
                    distance = std::hypot(std::max(dx - half, 0.f), std::max(dy - half, 0.f)) - object.radius;
                }
                else {
                    distance = std::max(dx - object.halfWidth, dy - object.halfHeight) - half;
                }
                if (object.kind == Kind::Slope && dx < object.halfWidth) {
                    // The box around a slope is half empty.
                    float t = (x - object.x + object.halfWidth) / (2.f * object.halfWidth);
                    float filled = 2.f * object.halfHeight * (object.cornerX > 0 ? t : 1.f - t);
                    float surface = object.y - static_cast<float>(-object.cornerY) * (object.halfHeight - filled);
                    distance = std::max(distance, (state.y - surface) * static_cast<float>(-object.cornerY) - half);
                }
                gap = std::min(gap, distance);
        });
        float closeness = 1.f - std::max(gap, 0.f) / COMFORT;
        return static_cast<uint32_t>(CLOSE_COST * closeness * closeness);
    }

    size_t columnAt(double x) const {
        auto column = static_cast<int64_t>(std::floor(x / GRID)) + 1;
        return static_cast<size_t>(std::clamp<int64_t>(column, 0, static_cast<int64_t>(m_columns.size()) - 1));
    }

    static void flip(Body& state, bool flipped) {
        if (state.flipped == flipped) return;
        state.flipped = flipped;
        // The player keeps moving the same way, just slower.
        state.v *= -0.5f;
        state.grounded = false;
    }

    void setMode(State& state, Mode mode, float portalY) const {
        if (state.mode != mode) {
            // Taking off and landing both slow the player down.
            if (isFlying(state.mode)) state.v *= 0.5f;
            if (isFlying(mode)) state.v *= 0.5f;
            state.boost = 0.f;
            state.dashing = false;
        }
        state.mode = mode;
        // Dual mode has one room for everything that happens in it.
        if (!state.dual) this->setRoom(state, portalY);
    }

    // Everything but the walking modes is kept between a floor and a ceiling.
    void setRoom(State& state, float portalY) const {
        auto mode = state.mode;
        if (isGroundMode(mode) && !state.dual) {
            state.floor = m_level.ground;
            state.ceiling = NO_CEILING;
        }
        else {
            // The room is centered on the portal and lined up with the grid.
            float height = modeHeight(mode, state.dual);
            float floor = std::floor((portalY - m_level.ground - height / 2.f) / GRID) * GRID;
            state.floor = std::max(floor, 0.f) + m_level.ground;
            state.ceiling = state.floor + height;
        }
    }

    // Puts a spider on the surface on the other side.
    void jumpAcross(State& state) const {
        float side = state.side();
        float from = side * state.y;
        float best = side > 0.f ? state.ceiling : -state.floor;

        this->around(state, state.half(), NO_CEILING, [&](Object const& object, int32_t) {
            if (object.kind != Kind::Solid && object.kind != Kind::Breakable) return;
            if (std::abs(static_cast<float>(state.x) - object.x) >= object.halfWidth + state.half() * 0.5f) return;
            float bottom = side * object.y - object.halfHeight;
            if (bottom >= from && bottom < best) best = bottom;
        });
        if (best < NO_CEILING * 0.5f) {
            state.y = side * (best - state.half());
        }
        state.flipped = !state.flipped;
        state.v = 0.f;
        state.grounded = true;
    }

    static void limitSpeed(State& state, float before) {
        float up = (state.mini ? 9.412f : 8.f) * UNIT;
        float down = (state.mini ? 7.529f : 6.4f) * UNIT;
        float slowdown = (state.mini ? 0.081f : 0.069f) * UNIT;
        if (state.v > up) {
            state.v = !state.boosted ? up : state.holding ? before - slowdown : state.v;
        }
        else if (state.v < -down) {
            state.v = !state.boosted ? -down : state.holding ? state.v : before + slowdown;
        }
        else {
            state.boosted = false;
        }
    }

    void accelerate(State& state) const {
        float jump = JUMPS[state.speed] * (state.mini ? 0.8f : 1.f);
        // Small flying modes are a bit more nimble.
        auto nimble = [&state](float regular, float mini) { return (state.mini ? mini : regular) * UNIT; };
        bool grounded = state.grounded;
        float before = state.v;
        state.grounded = false;
        // The game always compares with the same speed, even upside down, except
        // in dual mode where both icons have to do the same.
        float threshold = 1.916f * UNIT * (state.dual ? -1.f : state.side());
        bool acted = false;
        bool jumps = state.holding && (state.fresh || (state.zones & zoneOf(Kind::NoHoldBlock)) == 0);

        switch (state.mode) {
            case Mode::Cube:
                if (grounded && jumps) {
                    state.v = jump + std::max(state.launch, 0.f) * 0.25f;
                    state.fresh = false;
                    state.leaveSlope();
                    acted = true;
                }
                state.v = std::max(state.v - CUBE_FALL[state.speed], -MAX_FALL);
                break;

            case Mode::Ship:
                if (state.holding) state.v += state.v <= threshold ? nimble(0.108f, 0.127f) : nimble(0.086f, 0.101f);
                else state.v -= state.v >= threshold ? nimble(0.103f, 0.122f) : nimble(0.069f, 0.081f);
                this->limitSpeed(state, before);
                break;

            case Mode::Ball:
                if (grounded && (state.fresh || state.waiting)) {
                    state.flipped = !state.flipped;
                    state.v = -0.3f * jump;
                    acted = true;
                    state.fresh = false;
                    state.waiting = false;
                }
                state.v = std::max(state.v - ROLL_FALL, -MAX_FALL);
                break;

            case Mode::Ufo:
                if (state.fresh) {
                    state.v = std::max(state.v, state.mini ? 358.99f : 371.03f);
                    state.fresh = false;
                    state.leaveSlope();
                }
                else {
                    state.v -= state.v > threshold ? nimble(0.129f, 0.152f) : nimble(0.086f, 0.101f);
                }
                this->limitSpeed(state, before);
                break;

            case Mode::Wave:
                state.v = SPEEDS[state.speed] * (state.mini ? 2.f : 1.f) * (state.holding ? 1.f : -1.f);
                break;

            case Mode::Robot:
                if (grounded && jumps) {
                    state.v = jump * 0.5f;
                    state.boost = 0.25f;
                    acted = true;
                    state.fresh = false;
                }
                else if (state.boost > 0.f && state.holding) {
                    state.boost -= TICK;
                }
                else {
                    state.boost = 0.f;
                    state.v = std::max(state.v - ROBOT_FALL[state.speed], -MAX_FALL);
                }
                break;

            case Mode::Spider:
                if (grounded && (state.fresh || state.waiting)) {
                    this->jumpAcross(state);
                    acted = true;
                    state.fresh = false;
                    state.waiting = false;
                }
                else {
                    state.v = std::max(state.v - ROLL_FALL, -MAX_FALL);
                }
                break;

            case Mode::Swing:
                if (state.fresh) {
                    flip(state, !state.flipped);
                    state.fresh = false;
                }
                state.v = std::max(state.v - nimble(0.108f, 0.127f), -nimble(8.f, 9.412f));
                break;
        }

        // Upside down it takes a moment until it counts as falling, so jumping
        // still works right after rolling off an edge.
        bool lenient = state.flipped || state.dual;
        if (grounded && !acted && lenient && !isFlying(state.mode) && state.v > -1.916f * UNIT) state.grounded = true;
    }

    bool tick(State& state, bool hold) const {
        bool pressed = hold && !state.holding;
        bool dual = state.dual;
        double before = state.x;
        state.holding = hold;
        bool alive = this->tickBody(state, hold, pressed);
        // The second one doesn't do anything yet in the tick it shows up in.
        if (!dual || !state.dual) return alive;

        double after = state.x;
        state.x = before;
        state.swap();
        alive = this->tickBody(state, hold, pressed) && alive;
        state.x = after;
        // Whoever leaves dual mode is the one that stays.
        if (state.dual) state.swap();
        return alive;
    }

    bool tickBody(State& state, bool hold, bool pressed) const {
        state.ringing = false;
        if (pressed) {
            state.fresh = true;
            // Pressing on top of an orb works right away.
            this->pressOrbs(state);
            this->pressTriggers(state);
            if (state.mode == Mode::Ship) state.fresh = false;
        }
        if (!hold) {
            state.fresh = false;
            state.waiting = false;
            state.dashing = false;
        }

        float speed = SPEEDS[state.speed];
        if (state.dashing) {
            state.v = 0.f;
            state.grounded = false;
            state.y += state.dashSlope * speed * TICK;
        }
        else {
            this->accelerate(state);
            state.y += state.side() * state.v * TICK;
        }
        state.x += speed * TICK;

        this->collideBounds(state);
        bool alive = this->collideObjects(state);
        roll(state);
        return alive;
    }

    // One click can use an orb and run the triggers behind it.
    void pressTriggers(State& state) const {
        if (!state.fresh && !state.ringing) return;
        this->around(state, state.half(), state.half(), [&](Object const& object, int32_t index) {
            if (object.kind != Kind::TriggerOrb || state.wasUsed(index) || !overlaps(state, object, state.half())) return;
            state.use(index);
            state.fresh = false;
            this->touchGate(state, index);
        });
    }

    void pressOrbs(State& state) const {
        this->around(state, state.half(), state.half(), [&](Object const& object, int32_t index) {
            if (object.kind < Kind::YellowOrb || object.kind > Kind::SpiderOrb) return;
            if (!state.fresh || !overlaps(state, object, state.half())) return;
            this->touch(state, object, index);
            if (state.used[0] == index) this->touchGate(state, index);
        });
    }

    static void collideBounds(State& state) {
        // Waves keep their distance.
        float half = state.half() * (state.mode == Mode::Wave ? 2.f : 1.f);
        float up = state.side() * state.v;
        if (state.y - half <= state.floor && up <= 0.f) {
            state.y = state.floor + half;
            state.v = 0.f;
            state.grounded = !state.flipped;
        }
        else if (state.y + half >= state.ceiling && up >= 0.f) {
            state.y = state.ceiling - half;
            state.v = 0.f;
            state.grounded = state.flipped;
        }
    }

    // How far the player is turned counterclockwise.
    static float tiltOf(State const& state) {
        if (state.dashing) return std::atan(state.dashSlope);
        if (state.mode == Mode::Ship) return std::atan(state.side() * state.v / SPEEDS[state.speed]);
        if (state.mode == Mode::Cube) return -state.angle * TO_RADIANS;
        return std::atan(state.slope);
    }

    // Cubes roll through the air and lie down flat on the ground.
    static void roll(State& state) {
        if (state.mode != Mode::Cube) {
            state.angle = 0.f;
            return;
        }
        if (state.dashing) {
            state.angle = -std::atan(state.dashSlope) / TO_RADIANS;
        }
        else if (!state.grounded && !state.onSlope) {
            state.angle += (state.mini ? 540.f : 415.f) * TICK * state.side();
        }
        else {
            float flat = -std::atan(state.slope) / TO_RADIANS;
            float rest = std::remainder(state.angle - flat, 90.f);
            state.angle = flat + rest * 0.88f;
        }
    }

    static bool overlaps(State const& state, Object const& object, float half) {
        float dx = std::abs(static_cast<float>(state.x) - object.x);
        float dy = std::abs(state.y - object.y);
        if (object.radius > 0.f) {
            dx = std::max(dx - half, 0.f);
            dy = std::max(dy - half, 0.f);
            return dx * dx + dy * dy < object.radius * object.radius;
        }
        if (dx >= object.halfWidth + half || dy >= object.halfHeight + half) return false;
        if (object.sine == 0.f) return true;
        // Look at it from the object's point of view.
        dx = static_cast<float>(state.x) - object.x;
        dy = state.y - object.y;
        float cosine = object.cosine;
        float sine = object.sine;
        // The player's own box turns as well.
        if (float tilt = tiltOf(state); tilt != 0.f) {
            float turned = std::cos(tilt);
            float lifted = std::sin(tilt);
            cosine = object.cosine * turned - object.sine * lifted;
            sine = object.sine * turned + object.cosine * lifted;
        }
        float reach = half * (std::abs(cosine) + std::abs(sine));
        return std::abs(dx * object.cosine - dy * object.sine) < object.innerWidth + reach
            && std::abs(dx * object.sine + dy * object.cosine) < object.innerHeight + reach;
    }

    bool collideObjects(State& state) const {
        // Anything that changes how the player moves comes first, then the
        // things that can stop it.
        state.zones = 0;
        bool triggers = false;
        this->around(state, state.half(), state.half(), [&](Object const& object, int32_t index) {
            if (object.kind == Kind::TriggerOrb) triggers = true;
            if (object.kind < Kind::YellowOrb || object.kind == Kind::TriggerOrb || !overlaps(state, object, state.half())) return;
            if (object.kind == Kind::Switch) {
                auto group = static_cast<int16_t>(object.value);
                if (state.switches[0] == group) return;
                std::copy_backward(state.switches.begin(), state.switches.end() - 1, state.switches.end());
                state.switches[0] = group;
                return;
            }
            if (object.kind >= Kind::SlideBlock) {
                state.zones |= zoneOf(object.kind);
                if (object.kind == Kind::StopDashBlock) state.dashing = false;
                return;
            }
            this->touch(state, object, index);
            // Orbs only count if they were actually hit.
            if (object.kind > Kind::TriggerOrb || state.used[0] == index) this->touchGate(state, index);
        });
        if (triggers) this->pressTriggers(state);

        bool alive = true;
        float slopeEnd = NO_CEILING;
        bool wasOnSlope = state.onSlope;
        state.onSlope = false;
        this->around(state, state.half(), state.half(), [&](Object const& object, int32_t) {
            switch (object.kind) {
                case Kind::Solid:
                case Kind::Breakable:
                    if (!collideSolid(state, object)) alive = false;
                    break;
                case Kind::Slope:
                    if (!collideSlope(state, object, slopeEnd)) alive = false;
                    break;
                case Kind::Hazard:
                    if (overlaps(state, object, state.half())) alive = false;
                    break;
                default: break;
            }
        });

        if (!state.onSlope && !wasOnSlope) state.slope = 0.f;
        if (state.onSlope) return alive;
        if (slopeEnd < NO_CEILING) {
            // Stop at the edge for a moment before taking off.
            state.y = slopeEnd;
            state.v = 0.f;
            state.grounded = state.launch > 0.f;
            state.slopeTicks = LEFT_SLOPE;
        }
        else if (state.slopeTicks > 0) {
            state.v = state.launch;
            state.grounded = false;
            state.leaveSlope();
        }
        return alive;
    }

    static bool collideSolid(State& state, Object const& object) {
        float half = state.half();
        if (!overlaps(state, object, half)) return true;
        // A wave can't touch anything, except where the level allows it.
        bool sliding = (state.zones & zoneOf(Kind::SlideBlock)) != 0;
        if (state.mode == Mode::Wave && !sliding) return object.kind == Kind::Breakable;

        float side = state.side();
        float y = side * state.y;
        float top = side * object.y + object.halfHeight;
        float bottom = side * object.y - object.halfHeight;
        float clip = isGroundMode(state.mode) || state.mode == Mode::Ball ? LANDING_CLIP : FLYING_CLIP;

        if (state.v <= 0.f && y - half >= top - clip) {
            state.y = side * (top + half);
            state.v = 0.f;
            state.grounded = true;
            state.dashing = false;
            return true;
        }
        bool safeHead = !isGroundMode(state.mode) || (state.zones & zoneOf(Kind::HeadBlock)) != 0;
        if (safeHead && state.v >= 0.f && y + half <= bottom + clip) {
            state.y = side * (bottom - half);
            state.v = 0.f;
            return true;
        }
        if (object.kind == Kind::Breakable) return true;

        // Only a small box in the middle of the player is deadly to run into
        // blocks with.
        float inner = state.mini ? 2.7f : 4.5f;
        return !overlaps(state, object, inner);
    }

    static bool collideSlope(State& state, Object const& object, float& end) {
        float half = state.half();
        if (!overlaps(state, object, half)) return true;

        float side = state.side();
        float y = side * state.y;
        float top = side * object.y + object.halfHeight;
        float bottom = side * object.y - object.halfHeight;
        bool isFloor = side * static_cast<float>(object.cornerY) < 0.f;
        bool ground = isGroundMode(state.mode);
        bool wave = state.mode == Mode::Wave;
        if (wave && (state.zones & zoneOf(Kind::SlideBlock)) == 0) {
            // A wave can't touch anything.
            float t = (static_cast<float>(state.x) - object.x) * static_cast<float>(object.cornerX) + object.halfWidth;
            float thickness = std::clamp(t, 0.f, 2.f * object.halfWidth) * object.halfHeight / object.halfWidth;
            return isFloor ? y - half > bottom + thickness : y + half < top - thickness;
        }

        // The slanted side only touches a corner of the player.
        float steepness = object.halfHeight / object.halfWidth;
        float offset = half * std::sqrt(1.f + steepness * steepness);
        float fromThinEnd = (static_cast<float>(state.x) - object.x) * static_cast<float>(object.cornerX) + object.halfWidth;
        float slopeVelocity = steepness * SPEEDS[state.speed] * static_cast<float>(object.cornerX);
        float inner = state.mini ? 2.7f : 4.5f;

        // Ceilings are floors for someone standing on their head. Their
        // slanted side has to be the one below for that.
        float up = isFloor ? 1.f : -1.f;
        float flat = isFloor ? bottom : -top;     // the side it lies on
        float high = isFloor ? top : -bottom;     // where the thick end stops
        float height = up * y;
        float velocity = up * state.v;
        float target = flat + fromThinEnd * steepness + offset;

        auto place = [&](float at, float speed) {
            state.y = side * up * at;
            state.v = up * speed;
            state.dashing = false;
            if (isFloor) state.grounded = true;
        };

        if (height + half <= flat + LANDING_CLIP) {
            // Coming from its flat side.
            if (velocity >= 0.f && (!isFloor || !ground || (state.zones & zoneOf(Kind::HeadBlock)) != 0)) {
                state.y = side * up * (flat - half);
                state.v = 0.f;
                if (!isFloor) {
                    state.grounded = true;
                    state.dashing = false;
                }
            }
            return true;
        }
        if (target <= flat + half || height >= target) return true;

        if (target >= high + half) {
            // Past the slanted part.
            if (state.slopeTicks > 0 && state.slopeTicks < LEFT_SLOPE) {
                end = side * up * (high + half);
                return true;
            }
            if (height - half >= high - LANDING_CLIP && velocity <= 0.f) {
                if (isFloor || !ground) place(high + half, 0.f);
                return true;
            }
            return !overlaps(state, object, inner);
        }
        if (velocity > slopeVelocity + 1.f) return true;
        if (ground && !isFloor && (state.zones & zoneOf(Kind::HeadBlock)) == 0) {
            // Ceilings are only deadly for the middle of the player.
            return height > target - offset;
        }
        if (target - height > 2.f * LANDING_CLIP + half) return !overlaps(state, object, inner);

        place(target, slopeVelocity);
        state.onSlope = true;
        state.slope = side * up * slopeVelocity / SPEEDS[state.speed];
        if (slopeVelocity > 0.f) {
            state.slopeTicks = std::min<uint8_t>(state.slopeTicks == LEFT_SLOPE ? 1 : state.slopeTicks + 1, LEFT_SLOPE - 1);
            float strength = 0.9f * std::min(1.12f / std::atan(steepness), 1.54f);
            strength *= std::clamp(10.f * TICK * static_cast<float>(state.slopeTicks), 0.4f, 1.f);
            if (!ground && state.mode != Mode::Spider) strength *= 0.75f;
            state.launch = up * slopeVelocity * strength;
        }
        else {
            state.leaveSlope();
        }
        return true;
    }

    void touch(State& state, Object const& object, int32_t index) const {
        float jump = JUMPS[state.speed] * (state.mini ? 0.8f : 1.f);
        bool rolling = state.mode == Mode::Ball || state.mode == Mode::Spider;

        // In dual mode both icons fall in opposite directions, unless they are
        // too different.
        auto turn = [&](bool flipped) {
            bool turned = state.flipped != flipped;
            flip(state, flipped);
            if (turned && state.dual && state.mode == state.twin.mode) flip(state.twin, !flipped);
        };
        auto pressed = [&] {
            if (!state.fresh || (!object.reusable && state.wasUsed(index))) return false;
            state.fresh = false;
            state.use(index);
            state.ringing = true;
            state.grounded = false;
            state.boost = 0.f;
            state.leaveSlope();
            return true;
        };
        auto stepped = [&] {
            if (state.wasUsed(index)) return false;
            state.use(index);
            state.grounded = false;
            state.boost = 0.f;
            state.dashing = false;
            state.boosted = true;
            state.leaveSlope();
            return true;
        };
        auto ring = [&](float cube, float ship, float ufo, float ball, float robot) {
            float factor = cube;
            if (state.mode == Mode::Ship || state.mode == Mode::Swing) factor = ship;
            else if (state.mode == Mode::Ufo) factor = ufo;
            else if (rolling) factor = ball * 0.7f;
            else if (state.mode == Mode::Robot) factor = robot;
            return jump * factor;
        };
        bool flying = isFlying(state.mode);
        auto pad = [&](float strength) {
            return 864.f * strength * (state.mini ? 0.8f : 1.f);
        };

        switch (object.kind) {
            case Kind::YellowOrb:
                if (pressed()) state.v = ring(1.f, 1.f, 1.f, 1.f, 0.9f);
                break;
            case Kind::PinkOrb:
                if (pressed()) state.v = ring(0.72f, 0.37f, 0.42f, 0.77f, 0.72f);
                break;
            case Kind::RedOrb:
                if (pressed()) {
                    state.v = ring(1.38f, state.mini ? 1.4f : 1.f, 1.02f, 1.34f, 1.28f);
                    state.boosted = true;
                }
                break;
            case Kind::BlueOrb:
                if (pressed()) {
                    state.v = ring(0.8f, 0.8f, 0.8f, 0.8f, 0.8f);
                    turn(!state.flipped);
                }
                break;
            case Kind::GreenOrb:
                if (pressed()) {
                    turn(!state.flipped);
                    state.v = ring(1.f, 0.7f, 1.f, 1.f, 1.f);
                }
                break;
            case Kind::BlackOrb:
                if (pressed()) {
                    state.v = state.mode == Mode::Ufo ? -604.8f : flying ? -756.f : -MAX_FALL;
                    state.boosted = true;
                    // Holding on still counts as a click once it lands.
                    state.waiting = rolling;
                }
                break;
            case Kind::DashOrb:
            case Kind::GravityDashOrb:
                if (pressed()) {
                    if (object.kind == Kind::GravityDashOrb) turn(!state.flipped);
                    state.dashing = true;
                    state.dashSlope = object.value;
                }
                break;
            case Kind::SpiderOrb:
                if (pressed()) this->jumpAcross(state);
                break;

            case Kind::YellowPad:
                if (stepped()) {
                    state.v = pad(rolling ? 0.6f : 1.f);
                    // Pads never make flying players faster than usual, except
                    // for the red ones.
                    if (flying) state.boosted = false;
                }
                break;
            case Kind::PinkPad:
                if (stepped()) state.v = pad(rolling ? 0.42f : flying ? 0.35f : 0.65f);
                break;
            case Kind::RedPad:
                if (stepped()) state.v = pad(rolling ? 0.75f : flying ? 0.95f : 1.25f);
                break;
            case Kind::BluePad:
                // Only works for players that are falling onto it.
                if ((object.cornerY < 0) == state.flipped && stepped()) {
                    state.v = pad(rolling ? 0.48f : 0.8f);
                    turn(!state.flipped);
                }
                break;
            case Kind::SpiderPad:
                if (stepped()) this->jumpAcross(state);
                break;

            case Kind::NormalGravity:
            case Kind::InverseGravity:
            case Kind::ToggleGravity:
                if (!state.wasUsed(index)) {
                    state.use(index);
                    turn(object.kind == Kind::ToggleGravity ? !state.flipped : object.kind == Kind::InverseGravity);
                }
                break;
            case Kind::ModePortal:
                if (!state.wasUsed(index)) {
                    state.use(index);
                    this->setMode(state, static_cast<Mode>(static_cast<int>(object.value)), object.y);
                }
                break;
            case Kind::MiniPortal: state.mini = true; break;
            case Kind::RegularPortal: state.mini = false; break;
            case Kind::DualPortal:
                if (!state.wasUsed(index)) {
                    state.use(index);
                    if (!state.dual) {
                        // The second one starts out as a mirrored copy.
                        state.dual = true;
                        state.twin = state;
                        state.twin.flipped = !state.flipped;
                    }
                    this->setRoom(state, object.y);
                }
                break;
            case Kind::SoloPortal:
                state.dual = false;
                if (isGroundMode(state.mode)) this->setRoom(state, object.y);
                break;
            case Kind::SpeedPortal: state.speed = static_cast<uint8_t>(object.value); break;
            case Kind::TeleportPortal:
                if (stepped()) state.y = object.value;
                break;
            default: break;
        }
    }

    Level const& m_level;
    // The space an object can be in, to rule most of them out quickly.
    struct Box {
        float left;
        float right;
        float bottom;
        float top;
        int32_t index;
        int32_t column;  // the first one it's in
    };
    std::vector<std::vector<Box>> m_columns;
    std::vector<int32_t> m_companions;  // objects that travel along with the player
    std::vector<int32_t> m_moving;      // for every object, its place in the next one, or -1
    std::vector<Object> m_bases;        // moving objects without their paths
    struct Scene {
        enum : uint8_t { Unknown, There, Gone };
        float x = -NO_CEILING;
        std::vector<Object> objects;
        std::vector<uint8_t> found;
    };
    mutable std::array<Scene, 8> m_scenes;
    mutable int m_nextScene = 0;
    std::vector<float> m_limits;
    mutable std::vector<Gate> m_gates;  // sorted by edge
    mutable int32_t m_lastMissed = -1;  // the last one that was the end of a run
    std::vector<int32_t> m_gateOf;   // for every object, or -1

    friend State startState(World const&, Start const&);
    friend void enterMode(World const&, State&, Mode, float);
};

void enterMode(World const& world, State& state, Mode mode, float portalY) {
    world.setMode(state, mode, portalY);
}

State startState(World const& world, Start const& start) {
    State state;
    state.x = start.x;
    state.mini = start.mini;
    state.flipped = start.flipped;
    state.dual = start.dual;
    state.speed = static_cast<uint8_t>(std::clamp(start.speed, 0, 4));
    world.setMode(state, start.mode, world.m_level.ground);
    state.y = std::max(start.y, state.floor + state.half());
    state.grounded = true;
    if (state.dual) {
        state.twin = state;
        state.twin.flipped = !state.flipped;
    }
    state.nextGate = world.gateAt(state.x);
    return state;
}

// ---------------------------------------------------------------- search

struct Node {
    float x;
    float y;
    float v;
    int32_t parent;
    uint32_t cost;
    uint16_t missed;
    Mode mode;
    uint8_t speed;
    uint8_t flags;
    uint8_t inputs;
    Twin twin;
};

enum Flags : uint8_t {
    Holding = 1,
    Mini = 2,
    Flipped = 4,
    Dual = 8,
    Grounded = 16,
    Clipping = 32,
};

Twin toTwin(Body const& body) {
    return {body.y, body.side() * body.v, body.mode, body.mini, body.flipped, body.grounded};
}

Node toNode(State const& state, int32_t parent, uint8_t inputs) {
    uint8_t flags = 0;
    if (state.holding) flags |= Holding;
    if (state.mini) flags |= Mini;
    if (state.flipped) flags |= Flipped;
    if (state.dual) flags |= Dual;
    if (state.grounded) flags |= Grounded;
    if (state.immune > 0) flags |= Clipping;
    return {static_cast<float>(state.x), state.y, state.side() * state.v, parent, state.cost, state.missed, state.mode, state.speed, flags, inputs, toTwin(state.twin)};
}

Frame toFrame(Node const& node) {
    return {
        .x = node.x,
        .y = node.y,
        .velocity = node.v,
        .mode = node.mode,
        .speed = node.speed,
        .holding = (node.flags & Holding) != 0,
        .mini = (node.flags & Mini) != 0,
        .flipped = (node.flags & Flipped) != 0,
        .dual = (node.flags & Dual) != 0,
        .grounded = (node.flags & Grounded) != 0,
        .clipping = (node.flags & Clipping) != 0,
        .cost = node.cost,
        .missed = node.missed,
        .inputs = node.inputs,
        .twin = node.twin,
    };
}

uint64_t combine(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

uint64_t bucket(double value, double size) {
    return static_cast<uint64_t>(static_cast<int64_t>(std::floor(value / size)));
}

// Two states with the same key will do almost exactly the same things.
uint64_t fineKey(State const& s) {
    uint64_t bits = static_cast<uint64_t>(s.mode) | static_cast<uint64_t>(s.speed) << 4
        | static_cast<uint64_t>(s.mini) << 8 | static_cast<uint64_t>(s.flipped) << 9
        | static_cast<uint64_t>(s.grounded) << 10 | static_cast<uint64_t>(s.holding) << 11
        | static_cast<uint64_t>(s.fresh) << 12 | static_cast<uint64_t>(s.dashing) << 13
        | static_cast<uint64_t>(s.immune) << 16 | static_cast<uint64_t>(s.zones) << 24;
    auto key = combine(bits, bucket(s.x, 1.5));
    key = combine(key, bucket(s.y, 1.5));
    key = combine(key, bucket(s.v, 15.0));
    key = combine(key, bucket(s.boost, 0.03));
    if (s.switches[0] != 0) key = combine(key, static_cast<uint64_t>(s.switches[0]) << 32 | static_cast<uint64_t>(static_cast<uint16_t>(s.switches[1])));
    if (!s.dual) return key;
    auto const& t = s.twin;
    key = combine(key, static_cast<uint64_t>(t.mode) | static_cast<uint64_t>(t.mini) << 8 | static_cast<uint64_t>(t.flipped) << 9
        | static_cast<uint64_t>(t.grounded) << 10 | static_cast<uint64_t>(t.fresh) << 11 | static_cast<uint64_t>(t.dashing) << 12);
    key = combine(key, bucket(t.y, 3.0));
    return combine(key, bucket(t.v, 30.0));
}

// States with the same key are roughly in the same situation.
uint64_t coarseKey(State const& s) {
    uint64_t bits = static_cast<uint64_t>(s.mode) | static_cast<uint64_t>(s.mini) << 8 | static_cast<uint64_t>(s.flipped) << 9;
    auto key = combine(bits, bucket(s.y, 20.0));
    key = combine(key, bucket(s.v, 150.0));
    return s.dual ? combine(key, bucket(s.twin.y, 40.0) << 1 | static_cast<uint64_t>(s.twin.flipped)) : key;
}

// A few threads that share the work of every step.
class Crew {
public:
    explicit Crew(int size) {
        for (int i = 1; i < size; i++) m_threads.emplace_back([this, i] { this->work(i); });
    }
    ~Crew() {
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_started.notify_all();
        for (auto& thread : m_threads) thread.join();
    }
    Crew(Crew const&) = delete;
    Crew& operator=(Crew const&) = delete;

    int size() const { return static_cast<int>(m_threads.size()) + 1; }

    // Calls this once on every thread, with a number for each, and waits.
    void run(std::function<void(int)> const& job) {
        if (!m_threads.empty()) {
            std::lock_guard lock(m_mutex);
            m_job = &job;
            m_round++;
            m_busy = m_threads.size();
        }
        m_started.notify_all();
        job(0);
        std::unique_lock lock(m_mutex);
        m_finished.wait(lock, [this] { return m_busy == 0; });
    }

private:
    void work(int number) {
        uint64_t round = 0;
        std::unique_lock lock(m_mutex);
        while (true) {
            m_started.wait(lock, [&] { return m_stopping || m_round != round; });
            if (m_stopping) return;
            round = m_round;
            auto job = m_job;
            lock.unlock();
            (*job)(number);
            lock.lock();
            if (--m_busy == 0) m_finished.notify_one();
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_started;
    std::condition_variable m_finished;
    std::function<void(int)> const* m_job = nullptr;
    uint64_t m_round = 0;
    size_t m_busy = 0;
    bool m_stopping = false;
    std::vector<std::thread> m_threads;
};

class Search {
public:
    Search(Level const& level, World const& world, State const& start, Options const& options, Control& control, Run const* guide = nullptr)
        : m_level(level), m_world(world), m_guide(guide), m_options(options), m_control(control)
        , m_crew(options.threads), m_worlds(static_cast<size_t>(m_crew.size()) - 1, world)
        , m_found(static_cast<size_t>(m_crew.size())), m_states{start} {}

    Run run() {
        m_history.push_back({toNode(m_states.front(), -1, 0)});

        // How hard to look, and until which step.
        auto effort = Effort::Normal;
        int until = -1;
        auto start = std::chrono::steady_clock::now();

        while (!m_control.cancelled) {
            auto step = static_cast<int>(m_history.size()) - 1;
            if (step % SNAPSHOT_STEPS == 0) {
                this->saveSnapshot(step);
                auto done = std::clamp(static_cast<float>(m_states.front().x) / m_level.length, 0.f, 1.f);
                m_control.progress = m_control.before + done * m_control.share;
            }
            if (this->finished()) break;
            m_hurrying = m_hurrying || std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() > m_options.patience;
            if (effort != Effort::Normal && step > until) effort = Effort::Normal;

            if (this->advance(effort)) continue;
            // If the only thing wrong is a portal nobody can get to, go on.
            if (effort == Effort::Wide && this->giveUpMissed()) continue;

            // Every run died. Go back a bit and look harder. If that doesn't
            // help either, allow passing through things.
            if (m_hurrying && effort != Effort::Forgiving) {
                effort = Effort::Forgiving;
                until = step + SNAPSHOT_STEPS;
                this->rewind(step - SNAPSHOT_STEPS);
            }
            else if (effort == Effort::Normal) {
                effort = Effort::Wide;
                until = step + SNAPSHOT_STEPS;
                this->rewind(step - RETRY_STEPS);
            }
            else if (effort == Effort::Wide) {
                effort = Effort::Forgiving;
                until = std::max(until, step + SNAPSHOT_STEPS);
                this->rewind(step - RETRY_STEPS);
            }
            else {
                this->rescue();
            }
        }

        if (m_control.cancelled) return {};
        this->collect();
        return std::move(m_run);
    }

private:
    enum class Effort { Normal, Wide, Forgiving };

    struct Candidate {
        State state;
        uint64_t key;
        int32_t parent;
        uint32_t rank;
        uint8_t inputs;
    };
    struct Snapshot {
        int step;
        std::vector<State> states;
    };

    bool finished() const {
        return std::all_of(m_states.begin(), m_states.end(), [this](State const& state) {
            return state.x >= m_level.length;
        });
    }

    void saveSnapshot(int step) {
        while (!m_snapshots.empty() && m_snapshots.back().step >= step) m_snapshots.pop_back();
        m_snapshots.push_back({step, m_states});
        // Nothing ever goes back further than this.
        if (m_snapshots.size() > RETRY_STEPS / SNAPSHOT_STEPS + 2) m_snapshots.erase(m_snapshots.begin());
    }

    void rewind(int step) {
        while (m_snapshots.size() > 1 && m_snapshots.back().step > step) m_snapshots.pop_back();
        m_states = m_snapshots.back().states;
        m_history.resize(static_cast<size_t>(m_snapshots.back().step) + 1);
    }

    // For runs that flew off to where nothing can stop them.
    void rescue() {
        for (auto& state : m_states) {
            state.flipped = false;
            state.v = 0.f;
            state.y = std::min(state.y, m_level.ground + 10.f * GRID);
            state.twin.v = 0.f;
            state.twin.y = std::min(state.twin.y, m_level.ground + 10.f * GRID);
            state.immune = CLIP_STEPS;
            state.cost += CLIP_COST;
        }
    }

    // One thread's share of finding out where every state can go from here.
    void explore(int number, Effort effort, Frame const& target) {
        auto const& world = this->worldOf(number);
        auto& found = m_found[static_cast<size_t>(number)];
        found.clear();
        world.forgetMissed();

        auto count = m_states.size();
        auto size = static_cast<size_t>(m_crew.size());
        auto from = count * static_cast<size_t>(number) / size;
        auto to = count * (static_cast<size_t>(number) + 1) / size;
        for (size_t i = from; i < to; i++) {
            // Either leave the button alone, or change it on one of the ticks.
            // The odd ones are only for the hard parts.
            for (int change = TICKS_PER_STEP; change >= 0; change -= effort == Effort::Normal ? 2 : 1) {
                auto state = m_states[i];
                auto before = state.holding ? ALL_TICKS : uint8_t{0};
                auto inputs = static_cast<uint8_t>(before ^ (ALL_TICKS << change & ALL_TICKS));
                bool changed = change < TICKS_PER_STEP;
                bool hold = state.holding != changed;
                if (hold && changed) {
                    state.cost += isSteered(state.mode) ? STEER_COST : PRESS_COST;
                }
                else if (hold && !state.fresh && !state.dashing && state.boost <= 0.f && !isSteered(state.mode)) {
                    state.cost += HOLD_COST;
                }
                if (world.step(state, inputs, effort == Effort::Forgiving) != World::Result::Alive) continue;
                // Flying looks better than sliding along the floor.
                if (state.mode == Mode::Ship && state.v == 0.f) state.cost += SLIDE_COST;
                if (m_guide && target.mode == state.mode) {
                    // Stay with the plan, but don't fidget over tiny differences.
                    float distance = std::max(std::abs(state.y - target.y) - 4.f, 0.f);
                    state.cost += static_cast<uint32_t>(std::min(distance, 90.f) / 5.f);
                }
                found.push_back({state, fineKey(state), static_cast<int32_t>(i), 0, inputs});
            }
        }
    }

    World const& worldOf(int number) const {
        return number == 0 ? m_world : m_worlds[static_cast<size_t>(number) - 1];
    }

    // Some portals are only there for show, or for another route. Once it's
    // clear that nothing gets to one, there's no point in insisting on it.
    bool giveUpMissed() {
        int32_t missed = -1;
        for (int i = 0; i < m_crew.size(); i++) {
            if (auto last = this->worldOf(i).lastMissed(); last >= 0) missed = last;
        }
        if (missed < 0) return false;
        for (int i = 0; i < m_crew.size(); i++) this->worldOf(i).giveUp(missed);
        return true;
    }

    bool advance(Effort effort) {
        auto width = static_cast<size_t>(m_hurrying ? m_options.hurriedWidth : effort == Effort::Normal ? m_options.width : m_options.retryWidth);

        // All states are at about the same x, so they share one target.
        Frame target;
        if (m_guide) target = m_guide->at(static_cast<float>(m_states.front().x) + SPEEDS[m_states.front().speed] * TICK * TICKS_PER_STEP);

        m_crew.run([&](int number) { this->explore(number, effort, target); });

        m_candidates.clear();
        m_seen.clear();
        for (auto const& found : m_found) {
            for (auto const& candidate : found) {
                auto [same, added] = m_seen.try_emplace(candidate.key, m_candidates.size());
                if (added) m_candidates.push_back(candidate);
                else if (auto& other = m_candidates[same->second]; candidate.state.cost < other.state.cost) other = candidate;
            }
        }
        if (m_candidates.empty()) return false;
        if (effort != Effort::Forgiving) {
            // Runs that went wrong earlier can end up where nothing stops them.
            // They must not win only because all the better ones just died.
            auto cheapest = [](uint32_t lowest, auto const& entry) { return std::min(lowest, entry.cost); };
            auto before = std::accumulate(m_states.begin(), m_states.end(), UINT32_MAX, cheapest);
            auto after = std::accumulate(m_candidates.begin(), m_candidates.end(), UINT32_MAX, [](uint32_t lowest, Candidate const& entry) {
                return std::min(lowest, entry.state.cost);
            });
            if (after > before + CLIP_COST / 2) return false;
        }

        if (m_candidates.size() > width) {
            // Keep the cheapest states, but spread over different situations.
            std::sort(m_candidates.begin(), m_candidates.end(), [](auto const& a, auto const& b) {
                return a.state.cost < b.state.cost;
            });
            m_ranks.clear();
            for (auto& candidate : m_candidates) candidate.rank = m_ranks[coarseKey(candidate.state)]++;
            std::stable_sort(m_candidates.begin(), m_candidates.end(), [](auto const& a, auto const& b) {
                return a.rank < b.rank;
            });
            m_candidates.resize(width);
        }

        m_states.clear();
        std::vector<Node> nodes;
        nodes.reserve(m_candidates.size());
        for (auto const& candidate : m_candidates) {
            m_states.push_back(candidate.state);
            nodes.push_back(toNode(candidate.state, candidate.parent, candidate.inputs));
        }
        m_history.push_back(std::move(nodes));
        return true;
    }

    // Follows the cheapest run back to the start.
    void collect() {
        auto best = std::min_element(m_states.begin(), m_states.end(), [](State const& a, State const& b) {
            return a.cost < b.cost;
        });
        auto index = static_cast<int32_t>(best - m_states.begin());

        m_run.frames.reserve(m_history.size());
        for (auto step = m_history.rbegin(); step != m_history.rend(); ++step) {
            auto const& node = (*step)[static_cast<size_t>(index)];
            m_run.frames.push_back(toFrame(node));
            index = node.parent;
        }
        std::reverse(m_run.frames.begin(), m_run.frames.end());

        bool clipping = false;
        for (auto const& frame : m_run.frames) {
            if (frame.clipping && !clipping) m_run.clips++;
            clipping = frame.clipping;
        }
    }

    Level const& m_level;
    World const& m_world;
    Run const* m_guide;
    Options m_options;
    Control& m_control;
    Run m_run;
    bool m_hurrying = false;

    Crew m_crew;
    std::vector<World> m_worlds;  // for everyone but the first thread
    std::vector<std::vector<Candidate>> m_found;

    std::vector<State> m_states;
    std::vector<std::vector<Node>> m_history;
    std::vector<Snapshot> m_snapshots;
    std::vector<Candidate> m_candidates;
    std::unordered_map<uint64_t, size_t> m_seen;
    std::unordered_map<uint64_t, uint32_t> m_ranks;
};

// ---------------------------------------------------------------- triggers

// The curves triggers move along.
float ease(int type, float rate, float t) {
    constexpr float pi = 3.14159265f;
    if (type <= 0 || t <= 0.f || t >= 1.f) return std::clamp(t, 0.f, 1.f);

    auto bounceOut = [](float t) {
        if (t < 1.f / 2.75f) return 7.5625f * t * t;
        if (t < 2.f / 2.75f) return t -= 1.5f / 2.75f, 7.5625f * t * t + 0.75f;
        if (t < 2.5f / 2.75f) return t -= 2.25f / 2.75f, 7.5625f * t * t + 0.9375f;
        return t -= 2.625f / 2.75f, 7.5625f * t * t + 0.984375f;
    };
    auto elasticOut = [rate](float t) {
        float period = std::max(rate, 0.1f);
        return std::pow(2.f, -10.f * t) * std::sin((t - period / 4.f) * 2.f * pi / period) + 1.f;
    };
    auto backOut = [](float t) {
        constexpr float overshoot = 1.70158f;
        t -= 1.f;
        return t * t * ((overshoot + 1.f) * t + overshoot) + 1.f;
    };
    auto out = [&](int family, float t) {
        switch (family) {
            case 0: return std::pow(t, 1.f / std::max(rate, 0.1f));
            case 1: return elasticOut(t);
            case 2: return bounceOut(t);
            case 3: return 1.f - std::pow(2.f, -10.f * t);
            case 4: return std::sin(t * pi / 2.f);
            default: return backOut(t);
        }
    };
    auto in = [&](int family, float t) {
        if (family == 0) return std::pow(t, std::max(rate, 0.1f));
        return 1.f - out(family, 1.f - t);
    };

    // The game lists them in threes: both ends, start, end.
    int family = (type - 1) / 3;
    switch ((type - 1) % 3) {
        case 1: return in(family, t);
        case 2: return out(family, t);
        default:
            if (t < 0.5f) return in(family, t * 2.f) / 2.f;
            // Unlike the others, the plain curve mirrors its start.
            if (family == 0) return 1.f - in(family, 2.f - t * 2.f) / 2.f;
            return 0.5f + out(family, t * 2.f - 1.f) / 2.f;
    }
}

// Turns positions into times, using the speed portals along the way.
class Clock {
public:
    explicit Clock(Level const& level) {
        for (size_t i = 0; i + 1 < level.timing.size(); i++) {
            auto [x, time] = level.timing[i];
            auto [nextX, nextTime] = level.timing[i + 1];
            if (nextX > x && nextTime > time) m_points.push_back({x, time, (nextX - x) / (nextTime - time)});
        }
        if (!m_points.empty()) return;

        std::vector<Object const*> portals;
        for (auto const& object : level.objects) {
            if (object.kind == Kind::SpeedPortal) portals.push_back(&object);
        }
        std::stable_sort(portals.begin(), portals.end(), [](auto a, auto b) { return a->x < b->x; });

        m_points.push_back({level.start.x, 0.f, speedValue(level.start.speed)});
        for (auto portal : portals) {
            auto const& last = m_points.back();
            // It works as soon as the front of the player touches it.
            float edge = portal->x - portal->halfWidth - 12.f;
            if (edge <= last.x) continue;
            m_points.push_back({edge, last.time + (edge - last.x) / last.speed, speedValue(static_cast<int>(portal->value))});
        }
    }

    float at(float x) const {
        auto after = std::upper_bound(m_points.begin(), m_points.end(), x, [](float value, Point const& point) {
            return value < point.x;
        });
        auto const& point = after == m_points.begin() ? *after : *std::prev(after);
        return point.time + (x - point.x) / point.speed;
    }

    // The other way around.
    float position(float time) const {
        auto after = std::upper_bound(m_points.begin(), m_points.end(), time, [](float value, Point const& point) {
            return value < point.time;
        });
        auto const& point = after == m_points.begin() ? *after : *std::prev(after);
        return point.x + (time - point.time) * point.speed;
    }

private:
    struct Point {
        float x;
        float time;
        float speed;
    };
    std::vector<Point> m_points;
};

// A trigger at the moment it runs.
struct Event {
    float time;
    size_t order;
    Trigger const* trigger;
    float stop = 1.0e9f;              // when another trigger stops this one
    Trigger const* source = nullptr;  // the spawn trigger behind it
    float sent = 0.f;

    bool operator>(Event const& other) const {
        return time != other.time ? time > other.time : order > other.order;
    }
    float finish() const { return std::min(time + trigger->duration, stop); }
};
using Events = std::unordered_map<int, std::vector<Event>>;

// Knows where everything is at any time. Objects in the same groups always
// move together, so this only works it out once for all of them.
class Stage {
public:
    Stage(Events const& events, std::vector<Object> const& centers, Clock const& clock, float end)
        : m_events(events), m_clock(clock), m_end(end) {
        for (auto const& center : centers) m_centers.try_emplace(center.id, &center);
    }

    std::pair<Object, bool> place(Object const& home, float now) {
        auto& track = this->trackOf(home);
        auto pose = this->poseAt(track, now);
        auto object = home;
        std::tie(object.x, object.y) = pose.apply(home);
        object.rotation += pose.turned;
        return {std::move(object), track.enabled(now)};
    }

private:
    // Where the triggers moved a group to, as a turn around the origin and a
    // distance.
    struct Pose {
        float time = -1.0e9f;
        double cosine = 1.0;
        double sine = 0.0;
        double x = 0.0;
        double y = 0.0;
        float turned = 0.f;

        std::pair<float, float> apply(Object const& object) const {
            return {
                static_cast<float>(object.x * cosine + object.y * sine + x),
                static_cast<float>(object.y * cosine - object.x * sine + y),
            };
        }
        void turn(float degrees, double centerX, double centerY) {
            double c = std::cos(degrees * TO_RADIANS);
            double s = std::sin(degrees * TO_RADIANS);
            double dx = x - centerX;
            double dy = y - centerY;
            x = centerX + dx * c + dy * s;
            y = centerY - dx * s + dy * c;
            double old = cosine;
            cosine = old * c - sine * s;
            sine = sine * c + old * s;
        }
    };

    // What runs from one point in time to the next.
    struct Section {
        float time = -1.0e9f;
        Pose start;                         // without the turns
        std::vector<Event const*> moves;
        std::vector<Event const*> turns;    // in the order they started
    };

    struct Track {
        std::vector<Section> sections;
        std::vector<std::vector<Event const*>> toggles;  // for every group
        bool ready = false;

        bool enabled(float now) const {
            return std::all_of(toggles.begin(), toggles.end(), [now](auto const& list) {
                auto after = std::upper_bound(list.begin(), list.end(), now, [](float time, Event const* event) {
                    return time < event->time;
                });
                return after == list.begin() || (*std::prev(after))->trigger->enable;
            });
        }
    };

    Track& trackOf(Object const& object) {
        std::vector<int16_t> key;
        for (auto group : object.groups) {
            if (m_events.contains(group)) key.push_back(group);
        }
        auto [found, added] = m_tracks.try_emplace(std::move(key));
        if (added) this->build(found->first, found->second);
        return found->second;
    }

    void build(std::vector<int16_t> const& groups, Track& track) {
        std::vector<Event const*> events;
        for (auto group : groups) {
            std::vector<Event const*> toggles;
            for (auto const& event : m_events.at(group)) {
                if (event.trigger->type == Trigger::Type::Toggle) toggles.push_back(&event);
                else if (event.trigger->type != Trigger::Type::FollowY) events.push_back(&event);
            }
            if (!toggles.empty()) track.toggles.push_back(std::move(toggles));
        }
        std::sort(events.begin(), events.end(), [](auto a, auto b) { return *b > *a; });

        std::vector<float> times;
        for (auto event : events) {
            times.push_back(event->time);
            if (event->finish() > event->time) times.push_back(event->finish());
        }
        std::sort(times.begin(), times.end());
        times.erase(std::unique(times.begin(), times.end()), times.end());

        track.sections.push_back({});
        auto next = events.begin();
        // Loops can pile up more than anyone could ever keep track of.
        constexpr size_t maxStored = 4000000;
        for (size_t i = 0; i < times.size() && times[i] <= m_end && m_stored < maxStored; i++) {
            float now = times[i];
            auto section = track.sections.back();
            this->runMoves(section, section.start, now);
            std::erase_if(section.moves, [now](Event const* event) { return event->finish() <= now; });
            // A turn is only over once the ones before it are.
            while (!section.turns.empty() && section.turns.front()->finish() <= now) {
                this->runTurn(*section.turns.front(), section.start, now);
                section.turns.erase(section.turns.begin());
            }
            for (; next != events.end() && (*next)->time <= now; ++next) {
                auto event = *next;
                if (event->trigger->type == Trigger::Type::Rotate) {
                    if (event->finish() > now || !section.turns.empty()) section.turns.push_back(event);
                    else if (event->trigger->duration <= 0.f) this->runTurn(*event, section.start, now);
                }
                else if (event->finish() > now) {
                    section.moves.push_back(event);
                }
                else if (event->trigger->duration <= 0.f) {
                    // Some don't take any time at all.
                    section.start.x += event->trigger->lockX != 0.f ? 0.f : event->trigger->moveX;
                    section.start.y += event->trigger->moveY;
                }
            }
            section.time = now;
            m_stored += section.moves.size() + section.turns.size();
            track.sections.push_back(std::move(section));
        }
        track.ready = true;
    }

    Pose poseAt(Track const& track, float now) {
        auto after = std::upper_bound(track.sections.begin(), track.sections.end(), now, [](float time, Section const& section) {
            return time < section.time;
        });
        auto const& section = after == track.sections.begin() ? *after : *std::prev(after);
        auto pose = section.start;
        this->runMoves(section, pose, now);
        for (auto event : section.turns) this->runTurn(*event, pose, now);
        return pose;
    }

    static float progress(Event const& event, float now) {
        auto const& trigger = *event.trigger;
        float amount = trigger.duration > 0.f ? std::clamp((std::min(now, event.stop) - event.time) / trigger.duration, 0.f, 1.f) : 1.f;
        return ease(trigger.easing, trigger.easingRate, amount);
    }

    void runMoves(Section const& section, Pose& pose, float now) const {
        for (auto event : section.moves) {
            auto const& trigger = *event->trigger;
            float amount = progress(*event, now) - progress(*event, section.time);
            pose.y += trigger.moveY * amount;
            if (trigger.lockX == 0.f) {
                pose.x += trigger.moveX * amount;
                continue;
            }
            float until = event->finish();
            pose.x += (m_clock.position(std::min(now, until)) - m_clock.position(std::min(section.time, until))) * trigger.lockX;
        }
    }

    // Everything turns from where it started, but around where the center is
    // right now.
    void runTurn(Event const& event, Pose& pose, float now) {
        auto const& trigger = *event.trigger;
        float degrees = trigger.degrees * progress(event, now);
        if (!trigger.keepRotation) pose.turned += degrees;
        auto found = m_centers.find(trigger.center);
        if (found == m_centers.end()) return;

        auto const& center = *found->second;
        auto& track = this->trackOf(center);
        std::pair<float, float> position{center.x, center.y};
        // Groups can also turn around something in themselves, or around each
        // other.
        if (!track.ready) {
            if (!track.sections.empty()) {
                auto moved = track.sections.back().start;
                this->runMoves(track.sections.back(), moved, std::min(now, event.finish()));
                position = moved.apply(center);
            }
        }
        else if (m_depth < 4) {
            m_depth++;
            position = this->poseAt(track, std::min(now, event.finish())).apply(center);
            m_depth--;
        }
        pose.turn(degrees, position.first, position.second);
    }

    Events const& m_events;
    Clock const& m_clock;
    float m_end;
    std::unordered_map<int, Object const*> m_centers;
    std::map<std::vector<int16_t>, Track> m_tracks;
    int m_depth = 0;
    size_t m_stored = 0;
};

}

void applyTriggers(Level& level) {
    // Spawn loops are common, so there has to be an end to them.
    constexpr size_t maxEvents = 100000;

    std::unordered_map<int, bool> switched;
    for (auto const& object : level.objects) {
        if (object.kind == Kind::Switch) switched[std::abs(static_cast<int>(object.value))] = true;
    }
    for (auto& object : level.objects) {
        for (auto group : object.groups) {
            if (switched.contains(group)) object.switchedBy = group;
        }
    }

    Clock clock(level);
    std::unordered_map<int, std::vector<Trigger const*>> waiting;
    Events events;
    std::unordered_map<int, bool> enabledGroups;
    std::unordered_map<int, std::vector<std::pair<int, size_t>>> running;  // by the group of the trigger
    std::unordered_map<int, float> stopped;
    std::unordered_set<Trigger const*> done;
    std::priority_queue<Event, std::vector<Event>, std::greater<>> queue;
    size_t order = 0;
    for (auto const& trigger : level.triggers) {
        if (!trigger.waits) queue.push({.time = clock.at(trigger.x), .order = order++, .trigger = &trigger});
        else for (auto group : trigger.groups) waiting[group].push_back(&trigger);
    }

    float end = clock.at(level.length);
    while (!queue.empty()) {
        auto event = queue.top();
        queue.pop();
        auto trigger = event.trigger;
        if (event.time > end) break;
        // Triggers can be turned off by other triggers.
        bool off = std::any_of(trigger->groups.begin(), trigger->groups.end(), [&](int16_t group) {
            auto found = enabledGroups.find(group);
            return found != enabledGroups.end() && !found->second;
        });
        if (off || (!trigger->repeats && !done.insert(trigger).second)) continue;

        if (trigger->type == Trigger::Type::Stop) {
            stopped[trigger->target] = event.time;
            for (auto [target, index] : running[trigger->target]) {
                auto& other = events[target][index];
                other.stop = std::min(other.stop, event.time);
            }
            continue;
        }
        // Spawn triggers that were stopped in the meantime.
        if (event.source && std::any_of(event.source->groups.begin(), event.source->groups.end(), [&](int16_t group) {
            auto found = stopped.find(group);
            return found != stopped.end() && found->second >= event.sent;
        })) continue;

        if (trigger->type != Trigger::Type::Spawn) {
            for (auto group : trigger->groups) running[group].emplace_back(trigger->target, events[trigger->target].size());
            if (trigger->type == Trigger::Type::Toggle) enabledGroups[trigger->target] = trigger->enable;
            auto& list = events[trigger->target];
            list.push_back(event);
            continue;
        }
        if (auto found = waiting.find(trigger->target); found != waiting.end()) {
            // Without a delay a loop would never get anywhere.
            float delay = std::max(trigger->duration, 0.001f);
            for (auto next : found->second) {
                if (order >= maxEvents) break;
                queue.push({.time = event.time + delay, .order = order++, .trigger = next, .source = trigger, .sent = event.time});
            }
        }
    }

    Stage stage(events, level.centers, clock, end);
    // Where something is at some point in time, and whether it's turned on.
    auto place = [&](Object const& home, float now) { return stage.place(home, now); };

    // Follows something around for as long as the player is next to it. Empty
    // if it doesn't do anything during that time.
    auto follow = [&](Object const& object, float x) {
        constexpr float interval = 1.f / 60.f;
        constexpr int maxPoints = 60;  // in each direction
        std::vector<Waypoint> path;
        float met = clock.at(x);
        float reach = std::max({object.width, object.height, object.radius}) * 1.5f + 2.f * GRID;
        float first = clock.at(x - reach);
        float last = clock.at(x + reach);
        bool busy = false;
        for (auto group : object.groups) {
            auto found = events.find(group);
            if (found == events.end() || busy) continue;
            busy = std::any_of(found->second.begin(), found->second.end(), [&](Event const& event) {
                return event.time < last && std::min(event.time + event.trigger->duration, event.stop) >= first;
            });
        }
        if (!busy) return path;

        auto look = [&](float time) {
            auto [moved, enabled] = place(object, time);
            return Waypoint{clock.position(time), moved.x, moved.y, moved.rotation, enabled};
        };
        for (int i = 0; i <= maxPoints; i++) {
            path.push_back(look(met - interval * static_cast<float>(i)));
            if (std::abs(path.back().x - path.back().player) > reach) break;
        }
        std::reverse(path.begin(), path.end());
        for (int i = 1; i <= maxPoints; i++) {
            path.push_back(look(met + interval * static_cast<float>(i)));
            if (std::abs(path.back().x - path.back().player) > reach) break;
        }
        auto const& start = path.front();
        bool still = std::all_of(path.begin(), path.end(), [&](Waypoint const& point) {
            return std::abs(point.x - start.x) < 0.1f && std::abs(point.y - start.y) < 0.1f
                && std::abs(point.rotation - start.rotation) < 0.1f && point.enabled == start.enabled;
        });
        if (still) path.clear();
        return path;
    };

    // Some objects stay next to the player for a while. Moving sideways with it
    // is the same as being very long, which is all this has to turn them into.
    // Only the ones that follow it up and down are special.
    std::vector<Object> companions;
    auto stick = [&](Object const& object) {
        struct Span {
            float from = 0.f;
            float to = 0.f;
            float offset = 0.f;
        };
        Span sideways;
        Span upright;
        std::vector<float> breaks;
        std::vector<Span> moves;
        for (auto group : object.groups) {
            auto found = events.find(group);
            if (found == events.end()) continue;
            for (auto const& event : found->second) {
                auto const& trigger = *event.trigger;
                float until = std::min(event.time + trigger.duration, event.stop);
                if (trigger.type == Trigger::Type::FollowY) {
                    if (until > upright.to) upright = {event.time, until, trigger.moveY};
                    continue;
                }
                if (trigger.lockX != 0.f) {
                    if (std::abs(trigger.lockX - 1.f) < 0.01f && until > sideways.to) sideways = {event.time, until};
                    continue;
                }
                breaks.push_back(event.time);
                if (trigger.duration > 0.f && trigger.type != Trigger::Type::Toggle) {
                    breaks.push_back(until);
                    moves.push_back({event.time, until});
                }
            }
        }
        bool locked = sideways.to > sideways.from;
        bool follows = upright.to > upright.from;
        if (!locked && !follows) return false;
        if (!locked) {
            float met = clock.at(object.x);
            if (met < upright.from || met > upright.to) return false;
        }
        auto span = locked ? sideways : upright;
        breaks.push_back(span.from);
        breaks.push_back(std::min(span.to, end));
        if (locked && follows) {
            breaks.push_back(upright.from);
            breaks.push_back(upright.to);
        }
        std::sort(breaks.begin(), breaks.end());

        // Collects the parts where it's close enough to matter.
        std::vector<Waypoint> path;
        float reach = std::max({object.width, object.height, object.radius}) * 1.5f + 2.f * GRID;
        auto isNear = [reach](Waypoint const& point) { return std::abs(point.x - point.player) < reach; };
        auto finish = [&] {
            if (path.size() > 1) {
                auto copy = object;
                copy.x = path.front().x;
                copy.y = path.front().y;
                copy.rotation = path.front().rotation;
                copy.path = std::move(path);
                copy.shape();
                companions.push_back(std::move(copy));
            }
            path.clear();
        };
        auto add = [&](Waypoint const& from, Waypoint const& to) {
            if (!isNear(from) && !isNear(to)) return finish();
            // It can jump or switch between two parts.
            if (path.empty() || path.back().player < from.player) path.push_back(from);
            path.push_back(to);
        };
        auto look = [&](float time) {
            auto [moved, enabled] = place(object, time);
            return Waypoint{clock.position(time), moved.x, moved.y, moved.rotation, enabled};
        };
        // Straight parts don't need any points in between.
        auto split = [&](Waypoint const& from, float start, Waypoint const& to, float stop, auto& self) -> void {
            float middle = (start + stop) / 2.f;
            auto between = look(middle);
            float amount = (between.player - from.player) / std::max(to.player - from.player, 0.001f);
            bool straight = std::abs(from.x + (to.x - from.x) * amount - between.x) < 0.3f
                && std::abs(from.y + (to.y - from.y) * amount - between.y) < 0.3f
                && std::abs(from.rotation + (to.rotation - from.rotation) * amount - between.rotation) < 1.f;
            if (straight || stop - start < 1.f / 100.f) return add(from, to);
            self(from, start, between, middle, self);
            self(between, middle, to, stop, self);
        };

        for (size_t i = 0; i + 1 < breaks.size(); i++) {
            float from = breaks[i];
            float to = breaks[i + 1];
            if (from < span.from || to > span.to || to - from < 0.001f) continue;
            float middle = (from + to) / 2.f;
            if (follows && middle >= upright.from && middle <= upright.to) {
                finish();
                auto [copy, enabled] = place(object, middle);
                if (!enabled) continue;
                float ahead = copy.x - clock.position(middle);
                if (locked && std::abs(ahead) > copy.width + 2.f * GRID) continue;
                copy.shape();
                copy.stickX = locked;
                copy.stickY = true;
                if (locked) copy.x = ahead;
                copy.y = upright.offset;
                copy.stickFrom = clock.position(from);
                copy.stickTo = clock.position(to);
                companions.push_back(std::move(copy));
                continue;
            }
            bool moving = std::any_of(moves.begin(), moves.end(), [&](Span const& move) { return move.from < to && move.to > from; });
            int pieces = moving ? static_cast<int>(std::ceil((to - from) / 0.25f)) : 1;
            // Things that switch at a break already belong to what comes after.
            constexpr float hair = 0.001f;
            auto previous = look(from + hair);
            for (int n = 0; n < pieces; n++) {
                float start = from + (to - from) * static_cast<float>(n) / static_cast<float>(pieces);
                float stop = from + (to - from) * static_cast<float>(n + 1) / static_cast<float>(pieces);
                auto next = look(n + 1 == pieces ? to - hair : stop);
                if (isNear(previous) || isNear(next)) split(previous, start, next, stop, split);
                else finish();
                previous = next;
            }
        }
        finish();
        // It's a normal object again where the player lets go of it.
        return !locked;
    };

    std::erase_if(level.objects, [&](Object& object) {
        if (object.groups.empty()) return false;
        if (stick(object)) return true;

        // Objects that move sideways are met at a different time than they
        // would have been, so work it out a few times.
        float x = object.x;
        bool locked = false;
        for (auto group : object.groups) {
            if (auto found = events.find(group); found != events.end()) {
                locked = locked || std::any_of(found->second.begin(), found->second.end(), [](Event const& event) {
                    return event.trigger->lockX != 0.f;
                });
            }
        }
        if (locked) {
            // These can run away from the player for a long time.
            constexpr float interval = 0.1f;
            for (float time = clock.at(x); time < end; time += interval) {
                x = clock.position(time);
                if (place(object, time).first.x <= x) break;
            }
        }
        for (int pass = 0; pass < 3; pass++) {
            auto [moved, enabled] = place(object, clock.at(x));
            x = moved.x;
            if (pass < 2) continue;
            auto path = follow(object, x);
            bool everEnabled = std::any_of(path.begin(), path.end(), [](Waypoint const& point) { return point.enabled; });
            if (path.empty() ? !enabled : !everEnabled) return true;
            if (object.kind == Kind::TeleportPortal) moved.value += moved.y - object.y;
            object = std::move(moved);
            object.path = std::move(path);
            object.shape();
        }
        return false;
    });
    std::move(companions.begin(), companions.end(), std::back_inserter(level.objects));
}

// ---------------------------------------------------------------- interface

void Object::shape() {
    // Quarter turns only swap things around.
    int turns = static_cast<int>(std::lround(rotation / 90.f));
    float rest = (rotation - static_cast<float>(turns) * 90.f) * TO_RADIANS;
    if (std::abs(rest) < 0.001f) rest = 0.f;
    turns = ((turns % 4) + 4) % 4;
    innerWidth = turns % 2 == 0 ? width : height;
    innerHeight = turns % 2 == 0 ? height : width;
    cosine = std::cos(rest);
    sine = std::sin(rest);
    halfWidth = innerWidth * std::abs(cosine) + innerHeight * std::abs(sine);
    halfHeight = innerWidth * std::abs(sine) + innerHeight * std::abs(cosine);

    cornerX = flipX;
    cornerY = flipY;
    for (int i = 0; i < turns; i++) {
        auto old = cornerX;
        cornerX = cornerY;
        cornerY = static_cast<int8_t>(-old);
    }
}

float speedValue(int index) {
    return SPEEDS[static_cast<size_t>(std::clamp(index, 0, 4))];
}

Frame Run::at(float x) const {
    if (frames.empty()) return {};
    auto after = std::upper_bound(frames.begin(), frames.end(), x, [](float value, Frame const& frame) {
        return value < frame.x;
    });
    if (after == frames.begin()) return frames.front();
    auto frame = *std::prev(after);
    if (after == frames.end()) return frame;

    float distance = after->x - frame.x;
    float amount = distance > 0.f ? (x - frame.x) / distance : 0.f;
    // Don't slide through a teleport.
    if (std::abs(after->y - frame.y) < 2.f * GRID) {
        frame.y += (after->y - frame.y) * amount;
    }
    // Inputs belong to the frame they lead to.
    int tick = std::clamp(static_cast<int>(amount * TICKS_PER_STEP + 0.05f), 0, TICKS_PER_STEP - 1);
    frame.holding = (after->inputs >> tick & 1u) != 0;
    frame.inputs = after->inputs;
    frame.clipping = after->clipping;
    frame.x = x;
    return frame;
}

Run solve(Level const& level, Options const& options, Control& control) {
    if (level.length <= level.start.x) return {};
    World world(level);
    return Search(level, world, startState(world, level.start), options, control).run();
}

Run applyAndSolve(Level& level, Options const& options, Control& control) {
    constexpr int maxPasses = 3;
    constexpr float tolerance = 0.02f;  // in seconds

    auto original = level;
    // Nobody knows yet how often it takes, so keep some progress for later.
    control.before = 0.f;
    control.share = original.triggers.empty() ? 1.f : 0.5f;
    applyTriggers(level);
    auto best = solve(level, options, control);
    for (int pass = 1; pass < maxPasses && !best.empty() && !original.triggers.empty(); pass++) {
        // Every frame is one step.
        std::vector<std::pair<float, float>> timing;
        constexpr float stepTime = TICK * TICKS_PER_STEP;
        for (size_t i = 0; i < best.frames.size(); i += 5) {
            timing.emplace_back(best.frames[i].x, static_cast<float>(i) * stepTime);
        }
        Clock guess(original);
        bool right = std::all_of(timing.begin(), timing.end(), [&](auto const& point) {
            return std::abs(guess.at(point.first) - point.second) < tolerance;
        });
        if (right) break;

        original.timing = std::move(timing);
        auto next = original;
        control.before += control.share;
        control.share /= 2.f;
        applyTriggers(next);
        auto run = solve(next, options, control);
        if (run.empty()) return run;
        // The first one only looked better if it relied on the wrong times.
        best = std::move(run);
        level = std::move(next);
    }
    return best;
}

// ---------------------------------------------------------------- pilot

struct Pilot::Impl {
    // What should be true before a step, and what to do in it.
    struct Planned {
        State state;
        uint8_t inputs;
    };

    Level level;
    Run const& run;
    Refresh refresh;

    std::vector<Object> movers;
    Level nearby;                   // the part of the level the plan is about
    std::vector<Planned> plan;
    size_t tick = 0;

    bool pulling = false;
    bool detached = false;   // the player was teleported to where the run never was
    int lostTicks = 0;
    int rejoinedTicks = 0;
    uint16_t knownMissed = 0;
    float lastX = 0.f;
    float lastY = 0.f;

    Impl(Level level, Run const& run, Refresh refresh)
        : level(std::move(level)), run(run), refresh(std::move(refresh)) {
        for (auto& object : this->level.objects) object.groups.clear();
        // The ones that move are needed for longer than their position says.
        auto& objects = this->level.objects;
        auto moving = std::stable_partition(objects.begin(), objects.end(), [](Object const& object) {
            return !object.sticks() && object.path.empty();
        });
        movers.assign(std::make_move_iterator(moving), std::make_move_iterator(objects.end()));
        objects.erase(moving, objects.end());
        std::sort(this->level.objects.begin(), this->level.objects.end(), [](auto const& a, auto const& b) { return a.x < b.x; });
    }

    static bool sameForm(Frame const& a, Frame const& b) {
        return a.mode == b.mode && a.flipped == b.flipped && a.mini == b.mini && a.speed == b.speed && a.dual == b.dual;
    }

    static bool differs(State const& expected, Frame const& player) {
        if (expected.dual != player.dual) return true;
        if (player.dual) {
            auto const& body = expected.twin;
            auto const& twin = player.twin;
            if (body.mode != twin.mode || body.flipped != twin.flipped || std::abs(body.y - twin.y) > DRIFT_TOLERANCE) return true;
        }
        return expected.mode != player.mode || expected.flipped != player.flipped
            || expected.mini != player.mini || expected.speed != player.speed
            || std::abs(static_cast<float>(expected.x) - player.x) > DRIFT_TOLERANCE * 2.f
            || std::abs(expected.y - player.y) > DRIFT_TOLERANCE;
    }

    // Keeps track of whether the player and the run are still on the same route.
    void compare(Frame const& player) {
        auto target = run.at(player.x);
        bool away = std::abs(target.y - player.y) > LOST_DISTANCE;
        bool jumped = std::abs(player.y - lastY) > GRID;
        if (player.x < lastX || player.x - lastX > GRID) {
            // Someone moved the slider, so start over.
            plan.clear();
            tick = 0;
            pulling = detached = jumped = false;
            lostTicks = 0;
        }
        lastX = player.x;
        lastY = player.y;
        if (!away) detached = false;
        else if (jumped) detached = true;

        if (sameForm(target, player)) knownMissed = target.missed;
        bool lost = away || !sameForm(target, player);
        // If the run itself missed a portal, the player is the one to trust.
        if (!lost || detached || target.missed != knownMissed) lostTicks = 0;
        else if (++lostTicks > LOST_STEPS * TICKS_PER_STEP) {
            pulling = true;
            rejoinedTicks = 0;
        }
        if (detached || target.missed != knownMissed) pulling = false;
    }

    void lookAround(Frame const& player, float distance) {
        nearby.ground = level.ground;
        nearby.length = player.x + distance;
        nearby.objects.clear();
        // Objects can have moved, so look further than strictly needed.
        auto object = std::lower_bound(level.objects.begin(), level.objects.end(), player.x - 600.f, [](Object const& object, float x) {
            return object.x < x;
        });
        for (; object != level.objects.end() && object->x < nearby.length + 600.f; ++object) {
            auto copy = *object;
            if (refresh && !refresh(copy)) continue;
            if (copy.x + copy.halfWidth < player.x - 100.f || copy.x - copy.halfWidth > nearby.length + 100.f) continue;
            nearby.objects.push_back(std::move(copy));
        }
        for (auto const& mover : movers) {
            float from = mover.sticks() ? mover.stickFrom : mover.path.front().player;
            float to = mover.sticks() ? mover.stickTo : mover.path.back().player;
            if (to < player.x - 100.f || from > nearby.length + 100.f) continue;
            auto copy = mover;
            if (mover.sticks() || !refresh || refresh(copy)) nearby.objects.push_back(std::move(copy));
        }
    }

    // The height of the portal that put the player into its current mode.
    float portalHeight(Frame const& player) const {
        float best = level.ground;
        float bestDistance = NO_CEILING;
        for (auto const& object : level.objects) {
            if (object.x > player.x + 60.f) break;
            if (object.kind != Kind::ModePortal || static_cast<Mode>(static_cast<int>(object.value)) != player.mode) continue;
            // The last one counts, and of the ones next to each other the one
            // on the way.
            float distance = (player.x - object.x) * 4.f + std::abs(run.at(object.x).y - object.y);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = object.y;
            }
        }
        return best;
    }

    void replan(Frame const& player) {
        // Remember what the game doesn't tell, like how high the room is.
        State state;
        bool known = tick / TICKS_PER_STEP < plan.size();
        if (known) state = plan[tick / TICKS_PER_STEP].state;
        auto idsOf = [&](Body const& body) {
            auto ids = body.used;
            for (auto& id : ids) {
                if (id >= 0) id = nearby.objects[static_cast<size_t>(id)].id;
            }
            return ids;
        };
        auto used = idsOf(state);
        auto twinUsed = idsOf(state.twin);

        auto now = run.at(player.x);
        float distance = SPEEDS[player.speed] * TICK * TICKS_PER_STEP * PLAN_STEPS;
        this->lookAround(player, distance);
        World world(nearby);

        if (!known || state.mode != player.mode) {
            state.mode = player.mode;
            enterMode(world, state, player.mode, this->portalHeight(player));
            state.boost = 0.f;
            state.dashing = false;
        }
        state.x = player.x;
        state.y = player.y;
        state.flipped = player.flipped;
        state.v = player.velocity * state.side();
        state.mini = player.mini;
        state.speed = player.speed;
        if (player.dual) {
            if (!known || !state.dual) {
                state.twin = state;
                twinUsed = Body().used;
            }
            state.twin.y = player.twin.y;
            state.twin.mode = player.twin.mode;
            state.twin.mini = player.twin.mini;
            state.twin.flipped = player.twin.flipped;
            state.twin.v = player.twin.velocity * state.twin.side();
            state.twin.grounded = player.twin.grounded;
            state.twin.fresh = state.twin.fresh && player.holding;
        }
        state.dual = player.dual;
        state.grounded = player.grounded;
        state.fresh = state.fresh && player.holding;
        state.holding = player.holding;
        // Keep going if the run is on its way through something right now.
        state.immune = now.clipping ? CLIP_STEPS : 0;
        state.cost = 0;
        state.missed = 0;
        state.gates = 0;
        state.nextGate = world.gateAt(state.x - state.half());
        state.used = state.twin.used = Body().used;
        for (size_t i = 0; i < nearby.objects.size(); i++) {
            auto id = nearby.objects[i].id;
            if (id < 0) continue;
            for (size_t n = 0; n < used.size(); n++) {
                if (used[n] == id) state.used[n] = static_cast<int32_t>(i);
                if (twinUsed[n] == id) state.twin.used[n] = static_cast<int32_t>(i);
            }
        }

        // The run's own inputs usually still work.
        plan.clear();
        tick = 0;
        auto end = state;
        while (end.x < nearby.length) {
            uint8_t inputs = 0;
            for (int i = 0; i < TICKS_PER_STEP; i++) {
                float x = static_cast<float>(end.x) + SPEEDS[end.speed] * TICK * static_cast<float>(i);
                if (run.at(x).holding) inputs |= static_cast<uint8_t>(1u << i);
            }
            plan.push_back({end, inputs});
            world.step(end, inputs, true);
        }
        auto target = run.at(static_cast<float>(end.x));
        auto planned = target.cost - std::min(target.cost, now.cost);
        bool good = end.cost <= planned + PLAN_TOLERANCE && target.mode == end.mode && target.flipped == end.flipped
            && std::abs(end.y - target.y) < DRIFT_TOLERANCE * 5.f;

        if (!good) {
            Control control;
            Options options{.width = 120, .retryWidth = 240, .patience = 0.012f, .hurriedWidth = 24};
            auto inputs = Search(nearby, world, state, options, control, &run).run();
            std::vector<Planned> other;
            for (size_t i = 1; i < inputs.frames.size(); i++) {
                other.push_back({state, inputs.frames[i].inputs});
                world.step(state, inputs.frames[i].inputs, true);
            }
            auto badness = [&](State const& state) {
                return state.cost + static_cast<uint32_t>(std::min(std::abs(state.y - target.y), 300.f));
            };
            if (badness(state) < badness(end)) {
                plan = std::move(other);
                end = state;
            }
        }
        // Better a small correction now than the wrong mode for a minute.
        bool worse = now.missed + end.missed > target.missed || end.cost / CLIP_COST > planned / CLIP_COST;
        if (worse && !detached && now.missed == knownMissed) pulling = true;
        rejoinedTicks = 0;
    }
};

Pilot::Pilot(Level level, Run const& run, Refresh refresh)
    : m_impl(std::make_unique<Impl>(std::move(level), run, std::move(refresh))) {}

Pilot::~Pilot() = default;

Pilot::Move Pilot::decide(Frame const& player) {
    auto& pilot = *m_impl;
    pilot.compare(player);
    if (pilot.pulling) {
        auto target = pilot.run.at(player.x);
        float distance = target.y - player.y;
        bool rejoined = Impl::sameForm(target, player) && std::abs(distance) < DRIFT_TOLERANCE * 2.f;
        pilot.rejoinedTicks = rejoined ? pilot.rejoinedTicks + 1 : 0;
        if (pilot.rejoinedTicks < PULL_STEPS * TICKS_PER_STEP) {
            pilot.plan.clear();
            pilot.tick = 0;
            float y = player.y + std::clamp(distance, -PULL_SPEED, PULL_SPEED);
            float twinY = player.twin.y + std::clamp(target.twin.y - player.twin.y, -PULL_SPEED, PULL_SPEED);
            return {
                .hold = target.holding,
                .pulled = true,
                .y = y,
                .velocity = target.velocity,
                .twinY = target.dual ? twinY : player.twin.y,
                .twinVelocity = target.dual ? target.twin.velocity : player.twin.velocity,
            };
        }
        pilot.pulling = false;
    }

    auto step = pilot.tick / TICKS_PER_STEP;
    if (pilot.tick % TICKS_PER_STEP == 0) {
        bool ending = step + PLAN_RESERVE >= pilot.plan.size();
        // Right after a new plan there is nothing to gain from another one.
        bool drifted = step >= 2 && step < pilot.plan.size() && Impl::differs(pilot.plan[step].state, player);
        if (ending || drifted) pilot.replan(player);
    }
    step = pilot.tick / TICKS_PER_STEP;
    auto tick = pilot.tick++ % TICKS_PER_STEP;
    return {.hold = step < pilot.plan.size() && (pilot.plan[step].inputs >> tick & 1u) != 0};
}

Run tour(Level const& level) {
    Run run;
    std::vector<Object const*> landmarks;
    for (auto const& object : level.objects) {
        if (object.kind != Kind::Hazard) landmarks.push_back(&object);
    }
    std::sort(landmarks.begin(), landmarks.end(), [](auto a, auto b) { return a->x < b->x; });

    // The middle height of whatever is ahead, averaged so it glides.
    std::vector<float> targets;
    std::vector<float> heights;
    float current = std::max(level.start.y, level.ground + GRID / 2.f);
    size_t first = 0;
    size_t last = 0;
    for (float x = level.start.x; x < level.length + GRID; x += GRID) {
        while (first < landmarks.size() && landmarks[first]->x < x - 3.f * GRID) first++;
        last = std::max(last, first);
        while (last < landmarks.size() && landmarks[last]->x <= x + 8.f * GRID) last++;
        heights.clear();
        for (auto i = first; i < last; i++) heights.push_back(landmarks[i]->y);
        if (!heights.empty()) {
            auto middle = heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 2);
            std::nth_element(heights.begin(), middle, heights.end());
            current = std::max(*middle, level.ground + GRID / 2.f);
        }
        targets.push_back(current);
    }

    constexpr size_t radius = 8;
    for (size_t i = 0; i < targets.size(); i++) {
        size_t from = i >= radius ? i - radius : 0;
        size_t to = std::min(i + radius, targets.size() - 1);
        float sum = 0.f;
        for (auto n = from; n <= to; n++) sum += targets[n];
        run.frames.push_back({
            .x = level.start.x + static_cast<float>(i) * GRID,
            .y = sum / static_cast<float>(to - from + 1),
        });
    }
    return run;
}

}
