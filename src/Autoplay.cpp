#include "Autoplay.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <unordered_map>

namespace autoplay {

namespace {

// ---------------------------------------------------------------- constants

// The game runs its physics 240 times a second.
constexpr float TICK = 1.f / 240.f;
// Inputs may change this often. Finer steps make the search much slower.
constexpr int TICKS_PER_STEP = 4;

constexpr float GRID = 30.f;
constexpr float NO_CEILING = 1.0e9f;
constexpr float MAX_FALL = 810.f;

// These depend on the speed the player moves at.
constexpr std::array<float, 5> SPEEDS{251.16f, 311.58f, 387.42f, 468.f, 576.f};
constexpr std::array<float, 5> JUMPS{573.48f, 603.72f, 616.68f, 606.42f, 606.42f};
constexpr std::array<float, 5> GRAVITIES{2747.52f, 2794.11f, 2786.4f, 2799.36f, 2799.36f};

// How far the player can be inside of a surface and still land on it.
constexpr float LANDING_CLIP = 10.f;
constexpr float FLYING_CLIP = 6.f;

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

struct State {
    double x = 0.0;
    float y = 0.f;
    // Away from the surface gravity pulls towards, so jumping is always
    // positive no matter which way is down.
    float v = 0.f;
    float floor = 0.f;
    float ceiling = NO_CEILING;
    float boost = 0.f;      // time left in a robot jump
    float dashSlope = 0.f;
    std::array<int32_t, 3> used{-1, -1, -1};
    int32_t nextGate = 0;   // the first gate that isn't behind the player yet
    uint32_t gates = 0;     // which of the ones from there on were touched
    uint32_t cost = 0;
    uint16_t missed = 0;    // portals it should have touched
    Mode mode = Mode::Cube;
    uint8_t speed = 1;
    uint8_t immune = 0;
    bool mini = false;
    bool flipped = false;
    bool dual = false;
    bool grounded = false;
    bool holding = false;
    bool fresh = false;     // the current press hasn't done anything yet
    bool dashing = false;

    float side() const { return flipped ? -1.f : 1.f; }
    float half() const {
        if (mode == Mode::Wave) return mini ? 3.f : 5.f;
        return mini ? 9.f : 15.f;
    }
    bool wasUsed(int32_t index) const {
        return used[0] == index || used[1] == index || used[2] == index;
    }
    void use(int32_t index) {
        used[2] = used[1];
        used[1] = used[0];
        used[0] = index;
    }
};

// Whether holding the button steers, instead of a press doing one thing.
bool isSteered(Mode mode) {
    return mode == Mode::Ship || mode == Mode::Wave;
}

bool isGroundMode(Mode mode) {
    return mode == Mode::Cube || mode == Mode::Robot;
}

float modeHeight(Mode mode) {
    switch (mode) {
        case Mode::Ball: return 8.f * GRID;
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
            last = std::max(last, object.x + object.halfWidth);
        }
        m_columns.resize(static_cast<size_t>(last / GRID) + 3);
        std::vector<float> tops(m_columns.size(), level.ground);
        for (size_t i = 0; i < level.objects.size(); i++) {
            auto const& object = level.objects[i];
            float reachX = std::max(object.halfWidth, object.radius);
            auto from = this->columnAt(object.x - reachX);
            auto to = this->columnAt(object.x + reachX);
            for (auto column = from; column <= to; column++) {
                m_columns[column].push_back(static_cast<int32_t>(i));
                tops[column] = std::max(tops[column], object.y + object.halfHeight);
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
    Result step(State& state, bool hold, bool forgive) const {
        for (int i = 0; i < TICKS_PER_STEP; i++) {
            if (this->tick(state, hold) || state.immune > 0) continue;
            if (!forgive) return Result::Died;
            state.immune = CLIP_STEPS;
            state.cost += CLIP_COST;
        }
        if (state.immune > 0) state.immune--;
        else state.cost += this->discomfort(state);
        if (!this->passGates(state) && !forgive) return Result::Died;
        bool open = state.ceiling >= NO_CEILING;
        if (open && state.y > m_limits[this->columnAt(state.x)]) return Result::Lost;
        return Result::Alive;
    }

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
    };

    static bool isGate(Kind kind) {
        return kind >= Kind::YellowOrb && kind != Kind::TeleportPortal && kind != Kind::ToggleGravity;
    }

    void findGates() {
        std::vector<int32_t> order;
        for (size_t i = 0; i < m_level.objects.size(); i++) {
            if (isGate(m_level.objects[i].kind)) order.push_back(static_cast<int32_t>(i));
        }
        std::sort(order.begin(), order.end(), [this](int32_t a, int32_t b) {
            return m_level.objects[a].x < m_level.objects[b].x;
        });

        // Portals next to each other are for different routes, or to cover
        // more space. Any of them will do.
        std::vector<Gate> gates;
        std::vector<size_t> gateOf(order.size());
        for (size_t i = 0; i < order.size(); i++) {
            auto const& object = m_level.objects[order[i]];
            float edge = object.x + object.halfWidth;
            size_t found = gates.size();
            for (size_t back = 1; back <= std::min<size_t>(gates.size(), 12); back++) {
                auto const& gate = gates[gates.size() - back];
                bool same = gate.kind == object.kind && (gate.value == object.value || gate.kind == Kind::ModePortal);
                if (same && object.x - gate.x < GRID / 2.f) {
                    found = gates.size() - back;
                    break;
                }
            }
            if (found == gates.size()) gates.push_back({object.x, edge, object.kind, object.value});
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
        auto ahead = m_gateOf[index] - state.nextGate;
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
            default: return MISSED_ORB_COST;
        }
    }

    // Returns false if this is the start of a wrong route.
    bool passGates(State& state) const {
        bool good = true;
        float back = static_cast<float>(state.x) - state.half();
        while (state.nextGate < static_cast<int32_t>(m_gates.size()) && m_gates[static_cast<size_t>(state.nextGate)].edge < back) {
            if ((state.gates & 1u) == 0) {
                auto cost = missedCost(state, m_gates[static_cast<size_t>(state.nextGate)]);
                state.cost += cost;
                if (cost > MISSED_ORB_COST) {
                    state.missed++;
                    good = false;
                }
            }
            state.gates >>= 1;
            state.nextGate++;
        }
        return good;
    }

    // How uncomfortably close the player is to something deadly.
    uint32_t discomfort(State const& state) const {
        float half = state.half();
        auto x = static_cast<float>(state.x);
        bool flying = state.mode == Mode::Ship || state.mode == Mode::Ufo || state.mode == Mode::Wave || state.mode == Mode::Swing;
        float gap = COMFORT;

        auto to = this->columnAt(x + half + COMFORT);
        for (auto column = this->columnAt(x - half - COMFORT); column <= to; column++) {
            for (auto index : m_columns[column]) {
                auto const& object = m_level.objects[index];
                if (object.kind != Kind::Hazard && !(flying && object.kind <= Kind::Slope)) continue;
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
            }
        }
        float closeness = 1.f - std::max(gap, 0.f) / COMFORT;
        return static_cast<uint32_t>(CLOSE_COST * closeness * closeness);
    }

    size_t columnAt(double x) const {
        auto column = static_cast<int64_t>(std::floor(x / GRID)) + 1;
        return static_cast<size_t>(std::clamp<int64_t>(column, 0, static_cast<int64_t>(m_columns.size()) - 1));
    }

    static void flip(State& state, bool flipped) {
        if (state.flipped == flipped) return;
        state.flipped = flipped;
        // The player keeps moving the same way, just slower.
        state.v *= -0.5f;
        state.grounded = false;
    }

    void setMode(State& state, Mode mode, float portalY) const {
        if (state.mode != mode) {
            state.v *= 0.5f;
            state.boost = 0.f;
            state.dashing = false;
        }
        state.mode = mode;
        if (isGroundMode(mode)) {
            state.floor = m_level.ground;
            state.ceiling = NO_CEILING;
        }
        else {
            // The room is centered on the portal and lined up with the grid.
            float height = modeHeight(mode);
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

        for (auto index : m_columns[this->columnAt(state.x)]) {
            auto const& object = m_level.objects[index];
            if (object.kind != Kind::Solid && object.kind != Kind::Breakable) continue;
            if (std::abs(static_cast<float>(state.x) - object.x) >= object.halfWidth + state.half() * 0.5f) continue;
            float bottom = side * object.y - object.halfHeight;
            if (bottom >= from && bottom < best) best = bottom;
        }
        if (best < NO_CEILING * 0.5f) {
            state.y = side * (best - state.half());
        }
        state.flipped = !state.flipped;
        state.v = 0.f;
        state.grounded = true;
    }

    void accelerate(State& state) const {
        float gravity = GRAVITIES[state.speed];
        float jump = JUMPS[state.speed] * (state.mini ? 0.8f : 1.f);
        // Small flying modes are a bit more nimble.
        float nimble = state.mini ? 1.f / 0.85f : 1.f;
        bool grounded = state.grounded;
        state.grounded = false;

        switch (state.mode) {
            case Mode::Cube:
                if (grounded && state.holding) {
                    state.v = jump;
                    state.fresh = false;
                }
                else {
                    state.v = std::max(state.v - gravity * TICK, -MAX_FALL);
                }
                break;

            case Mode::Ship: {
                float power;
                if (state.holding) power = state.v < 0.f ? 0.5f : 0.4f;
                else power = state.v < 0.f ? -0.32f : -0.48f;
                state.v += gravity * power * nimble * TICK;
                state.v = std::clamp(state.v, -345.6f * nimble, 432.f * nimble);
                break;
            }

            case Mode::Ball:
                if (grounded && state.fresh) {
                    state.flipped = !state.flipped;
                    state.v = -0.3f * jump;
                    state.fresh = false;
                }
                else {
                    state.v = std::max(state.v - gravity * 0.6f * TICK, -MAX_FALL);
                }
                break;

            case Mode::Ufo:
                if (state.fresh) {
                    state.v = std::max(state.v, state.mini ? 358.99f : 371.03f);
                    state.fresh = false;
                }
                else {
                    float power = state.v > 103.49f ? 0.6f : 0.4f;
                    state.v -= gravity * power * nimble * TICK;
                    state.v = std::max(state.v, -345.6f * nimble);
                }
                break;

            case Mode::Wave:
                state.v = SPEEDS[state.speed] * (state.mini ? 2.f : 1.f) * (state.holding ? 1.f : -1.f);
                break;

            case Mode::Robot:
                if (grounded && state.holding) {
                    state.v = jump * 0.5f;
                    state.boost = 0.25f;
                    state.fresh = false;
                }
                else if (state.boost > 0.f && state.holding) {
                    state.boost -= TICK;
                }
                else {
                    state.boost = 0.f;
                    state.v = std::max(state.v - gravity * 0.9f * TICK, -MAX_FALL);
                }
                break;

            case Mode::Spider:
                if (grounded && state.fresh) {
                    this->jumpAcross(state);
                    state.fresh = false;
                }
                else {
                    state.v = std::max(state.v - gravity * 0.6f * TICK, -MAX_FALL);
                }
                break;

            case Mode::Swing:
                if (state.fresh) {
                    flip(state, !state.flipped);
                    state.fresh = false;
                }
                state.v = std::max(state.v - gravity * 0.5f * nimble * TICK, -432.f * nimble);
                break;
        }
    }

    bool tick(State& state, bool hold) const {
        if (hold && !state.holding) state.fresh = true;
        if (!hold) {
            state.fresh = false;
            state.dashing = false;
        }
        state.holding = hold;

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
        return this->collideObjects(state);
    }

    static void collideBounds(State& state) {
        float half = state.half();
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

    static bool overlaps(State const& state, Object const& object, float half) {
        float dx = std::abs(static_cast<float>(state.x) - object.x);
        float dy = std::abs(state.y - object.y);
        if (object.radius > 0.f) {
            dx = std::max(dx - half, 0.f);
            dy = std::max(dy - half, 0.f);
            return dx * dx + dy * dy < object.radius * object.radius;
        }
        return dx < object.halfWidth + half && dy < object.halfHeight + half;
    }

    bool collideObjects(State& state) const {
        // Anything that changes how the player moves comes first, then the
        // things that can stop it.
        auto from = this->columnAt(state.x - state.half());
        auto to = this->columnAt(state.x + state.half());
        for (auto column = from; column <= to; column++) {
            for (auto index : m_columns[column]) {
                auto const& object = m_level.objects[index];
                if (object.kind >= Kind::YellowOrb && overlaps(state, object, state.half())) {
                    this->touch(state, object, index);
                    // Orbs only count if they were actually hit.
                    if (object.kind > Kind::SpiderOrb || state.used[0] == index) this->touchGate(state, index);
                }
            }
        }

        bool alive = true;
        for (auto column = from; column <= to; column++) {
            for (auto index : m_columns[column]) {
                auto const& object = m_level.objects[index];
                switch (object.kind) {
                    case Kind::Solid:
                    case Kind::Breakable:
                        if (!collideSolid(state, object)) alive = false;
                        break;
                    case Kind::Slope:
                        if (!collideSlope(state, object)) alive = false;
                        break;
                    case Kind::Hazard:
                        if (overlaps(state, object, state.half())) alive = false;
                        break;
                    default: break;
                }
            }
        }
        return alive;
    }

    static bool collideSolid(State& state, Object const& object) {
        float half = state.half();
        if (!overlaps(state, object, half)) return true;
        // A wave can't touch anything.
        if (state.mode == Mode::Wave) return object.kind == Kind::Breakable;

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
        if (!isGroundMode(state.mode) && state.v >= 0.f && y + half <= bottom + clip) {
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

    static bool collideSlope(State& state, Object const& object) {
        float half = state.half();
        if (!overlaps(state, object, half)) return true;

        float side = state.side();
        float y = side * state.y;
        float top = side * object.y + object.halfHeight;
        float bottom = side * object.y - object.halfHeight;
        bool below = side * static_cast<float>(object.cornerY) < 0.f;

        // How far along the slope the player is.
        float t = (static_cast<float>(state.x) - (object.x - object.halfWidth)) / (2.f * object.halfWidth);
        if (t < 0.f || t > 1.f) return true;
        float toCorner = object.cornerX > 0 ? t : 1.f - t;

        float steepness = object.halfHeight / object.halfWidth;
        float offset = half * std::sqrt(1.f + steepness * steepness);
        float slopeVelocity = steepness * SPEEDS[state.speed] * static_cast<float>(object.cornerX);

        if (below) {
            float surface = bottom + (top - bottom) * toCorner;
            if (y - offset > surface) return true;
            if (state.mode == Mode::Wave) return y - half > surface;
            if (y < surface - LANDING_CLIP) return false;
            if (state.v > slopeVelocity + 1.f) return true;
            state.y = side * (surface + offset);
            state.v = slopeVelocity;
            state.grounded = true;
            state.dashing = false;
            return true;
        }

        float surface = top - (top - bottom) * toCorner;
        if (y + offset < surface) return true;
        if (state.mode == Mode::Wave) return y + half < surface;
        if (isGroundMode(state.mode)) return y < surface;
        if (y > surface + LANDING_CLIP) return false;
        state.y = side * (surface - offset);
        state.v = std::min(state.v, -slopeVelocity);
        return true;
    }

    void touch(State& state, Object const& object, int32_t index) const {
        float jump = JUMPS[state.speed] * (state.mini ? 0.8f : 1.f);
        bool rolling = state.mode == Mode::Ball || state.mode == Mode::Spider;

        auto pressed = [&] {
            if (!state.fresh || state.wasUsed(index)) return false;
            state.fresh = false;
            state.use(index);
            state.grounded = false;
            state.boost = 0.f;
            return true;
        };
        auto stepped = [&] {
            if (state.wasUsed(index)) return false;
            state.use(index);
            state.grounded = false;
            state.boost = 0.f;
            state.dashing = false;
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
        auto pad = [&](float strength) {
            return 864.f * strength * (state.mini ? 0.8f : 1.f) * (rolling ? 0.6f : 1.f);
        };

        switch (object.kind) {
            case Kind::YellowOrb:
                if (pressed()) state.v = ring(1.f, 1.f, 1.f, 1.f, 0.9f);
                break;
            case Kind::PinkOrb:
                if (pressed()) state.v = ring(0.72f, 0.37f, 0.42f, 0.77f, 0.72f);
                break;
            case Kind::RedOrb:
                if (pressed()) state.v = ring(1.38f, 1.f, 1.02f, 1.34f, 1.28f);
                break;
            case Kind::BlueOrb:
                if (pressed()) {
                    state.v = ring(0.8f, 0.8f, 0.8f, 0.8f, 0.8f);
                    flip(state, !state.flipped);
                }
                break;
            case Kind::GreenOrb:
                if (pressed()) {
                    flip(state, !state.flipped);
                    state.v = ring(1.f, 0.7f, 1.f, 1.f, 0.9f);
                }
                break;
            case Kind::BlackOrb:
                if (pressed()) state.v = -MAX_FALL;
                break;
            case Kind::DashOrb:
            case Kind::GravityDashOrb:
                if (pressed()) {
                    if (object.kind == Kind::GravityDashOrb) flip(state, !state.flipped);
                    state.dashing = true;
                    state.dashSlope = object.value;
                }
                break;
            case Kind::SpiderOrb:
                if (pressed()) this->jumpAcross(state);
                break;

            case Kind::YellowPad:
                if (stepped()) state.v = pad(1.f);
                break;
            case Kind::PinkPad:
                if (stepped()) state.v = pad(0.65f);
                break;
            case Kind::RedPad:
                if (stepped()) state.v = pad(1.25f);
                break;
            case Kind::BluePad:
                if (stepped()) {
                    state.v = pad(0.8f);
                    flip(state, !state.flipped);
                }
                break;
            case Kind::SpiderPad:
                if (stepped()) this->jumpAcross(state);
                break;

            case Kind::NormalGravity: flip(state, false); break;
            case Kind::InverseGravity: flip(state, true); break;
            case Kind::ToggleGravity:
                if (stepped()) flip(state, !state.flipped);
                break;
            case Kind::ModePortal:
                if (!state.wasUsed(index)) {
                    state.use(index);
                    this->setMode(state, static_cast<Mode>(static_cast<int>(object.value)), object.y);
                }
                break;
            case Kind::MiniPortal: state.mini = true; break;
            case Kind::RegularPortal: state.mini = false; break;
            case Kind::DualPortal: state.dual = true; break;
            case Kind::SoloPortal: state.dual = false; break;
            case Kind::SpeedPortal: state.speed = static_cast<uint8_t>(object.value); break;
            case Kind::TeleportPortal:
                if (stepped()) state.y = object.value;
                break;
            default: break;
        }
    }

    Level const& m_level;
    std::vector<std::vector<int32_t>> m_columns;
    std::vector<float> m_limits;
    std::vector<Gate> m_gates;       // sorted by edge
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
};

enum Flags : uint8_t {
    Holding = 1,
    Mini = 2,
    Flipped = 4,
    Dual = 8,
    Grounded = 16,
    Clipping = 32,
};

Node toNode(State const& state, int32_t parent) {
    uint8_t flags = 0;
    if (state.holding) flags |= Holding;
    if (state.mini) flags |= Mini;
    if (state.flipped) flags |= Flipped;
    if (state.dual) flags |= Dual;
    if (state.grounded) flags |= Grounded;
    if (state.immune > 0) flags |= Clipping;
    return {static_cast<float>(state.x), state.y, state.side() * state.v, parent, state.cost, state.missed, state.mode, state.speed, flags};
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
        | static_cast<uint64_t>(s.immune) << 16;
    auto key = combine(bits, bucket(s.x, 1.5));
    key = combine(key, bucket(s.y, 1.5));
    key = combine(key, bucket(s.v, 15.0));
    return combine(key, bucket(s.boost, 0.03));
}

// States with the same key are roughly in the same situation.
uint64_t coarseKey(State const& s) {
    uint64_t bits = static_cast<uint64_t>(s.mode) | static_cast<uint64_t>(s.mini) << 8 | static_cast<uint64_t>(s.flipped) << 9;
    auto key = combine(bits, bucket(s.y, 20.0));
    return combine(key, bucket(s.v, 150.0));
}

class Search {
public:
    Search(Level const& level, World const& world, State const& start, Options const& options, Control& control, Run const* guide = nullptr)
        : m_level(level), m_world(world), m_guide(guide), m_options(options), m_control(control), m_states{start} {}

    Run run() {
        m_history.push_back({toNode(m_states.front(), -1)});

        // How hard to look, and until which step.
        auto effort = Effort::Normal;
        int until = -1;
        auto start = std::chrono::steady_clock::now();

        while (!m_control.cancelled) {
            auto step = static_cast<int>(m_history.size()) - 1;
            if (step % SNAPSHOT_STEPS == 0) {
                this->saveSnapshot(step);
                m_control.progress = static_cast<float>(m_states.front().x) / m_level.length;
            }
            if (this->finished()) break;
            if (effort != Effort::Normal && step > until) effort = Effort::Normal;

            if (this->advance(effort)) continue;

            // Every run died. Go back a bit and look harder. If that doesn't
            // help either, allow passing through things.
            m_hurrying = m_hurrying || std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() > m_options.patience;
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
        int32_t parent;
        uint32_t rank;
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
            state.immune = CLIP_STEPS;
            state.cost += CLIP_COST;
        }
    }

    bool advance(Effort effort) {
        auto width = static_cast<size_t>(m_hurrying ? m_options.hurriedWidth : effort == Effort::Normal ? m_options.width : m_options.retryWidth);
        m_candidates.clear();
        m_seen.clear();

        // All states are at about the same x, so they share one target.
        Frame target;
        if (m_guide) target = m_guide->at(static_cast<float>(m_states.front().x) + SPEEDS[m_states.front().speed] * TICK * TICKS_PER_STEP);

        for (size_t i = 0; i < m_states.size(); i++) {
            for (bool hold : {false, true}) {
                auto state = m_states[i];
                if (hold && !state.holding) {
                    state.cost += isSteered(state.mode) ? STEER_COST : PRESS_COST;
                }
                else if (hold && !state.fresh && !state.dashing && state.boost <= 0.f && !isSteered(state.mode)) {
                    state.cost += HOLD_COST;
                }
                if (m_world.step(state, hold, effort == Effort::Forgiving) != World::Result::Alive) continue;
                // Flying looks better than sliding along the floor.
                if (state.mode == Mode::Ship && state.v == 0.f) state.cost += SLIDE_COST;
                if (m_guide && target.mode == state.mode) {
                    // Stay with the plan, but don't fidget over tiny differences.
                    float distance = std::max(std::abs(state.y - target.y) - 4.f, 0.f);
                    state.cost += static_cast<uint32_t>(std::min(distance, 90.f) / 5.f);
                }

                auto [found, added] = m_seen.try_emplace(fineKey(state), m_candidates.size());
                if (added) m_candidates.push_back({state, static_cast<int32_t>(i), 0});
                else if (auto& other = m_candidates[found->second]; state.cost < other.state.cost) {
                    other = {state, static_cast<int32_t>(i), 0};
                }
            }
        }
        if (m_candidates.empty()) return false;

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
            nodes.push_back(toNode(candidate.state, candidate.parent));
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

    std::vector<State> m_states;
    std::vector<std::vector<Node>> m_history;
    std::vector<Snapshot> m_snapshots;
    std::vector<Candidate> m_candidates;
    std::unordered_map<uint64_t, size_t> m_seen;
    std::unordered_map<uint64_t, uint32_t> m_ranks;
};

// ---------------------------------------------------------------- triggers

// Turns positions into times, using the speed portals along the way.
class Clock {
public:
    explicit Clock(Level const& level) {
        std::vector<Object const*> portals;
        for (auto const& object : level.objects) {
            if (object.kind == Kind::SpeedPortal) portals.push_back(&object);
        }
        std::stable_sort(portals.begin(), portals.end(), [](auto a, auto b) { return a->x < b->x; });

        m_points.push_back({level.start.x, 0.f, speedValue(level.start.speed)});
        for (auto portal : portals) {
            auto const& last = m_points.back();
            if (portal->x <= last.x) continue;
            m_points.push_back({portal->x, last.time + (portal->x - last.x) / last.speed, speedValue(static_cast<int>(portal->value))});
        }
    }

    float at(float x) const {
        auto after = std::upper_bound(m_points.begin(), m_points.end(), x, [](float value, Point const& point) {
            return value < point.x;
        });
        auto const& point = after == m_points.begin() ? *after : *std::prev(after);
        return point.time + (x - point.x) / point.speed;
    }

private:
    struct Point {
        float x;
        float time;
        float speed;
    };
    std::vector<Point> m_points;
};

}

void applyTriggers(Level& level) {
    struct Event {
        float time;
        Trigger const* trigger;
    };
    // Spawn loops are common, so there has to be an end to them.
    constexpr size_t maxEvents = 200000;
    constexpr size_t maxEventsPerGroup = 3000;

    Clock clock(level);
    std::unordered_map<int, std::vector<Trigger const*>> waiting;
    std::unordered_map<int, std::vector<Event>> events;
    std::vector<Event> queue;
    for (auto const& trigger : level.triggers) {
        if (!trigger.waits) queue.push_back({clock.at(trigger.x), &trigger});
        else for (auto group : trigger.groups) waiting[group].push_back(&trigger);
    }

    float end = clock.at(level.length);
    for (size_t i = 0; i < queue.size() && i < maxEvents; i++) {
        auto [time, trigger] = queue[i];
        if (time > end) continue;
        if (trigger->type != Trigger::Type::Spawn) {
            auto& list = events[trigger->target];
            if (list.size() < maxEventsPerGroup) list.push_back({time, trigger});
            continue;
        }
        if (auto found = waiting.find(trigger->target); found != waiting.end()) {
            // Without a delay a loop would never get anywhere.
            float delay = std::max(trigger->duration, 0.001f);
            for (auto next : found->second) queue.push_back({time + delay, next});
        }
    }
    for (auto& [_, list] : events) {
        std::stable_sort(list.begin(), list.end(), [](auto const& a, auto const& b) { return a.time < b.time; });
    }

    std::erase_if(level.objects, [&](Object& object) {
        if (object.groups.empty()) return false;

        float moveX = 0.f;
        float moveY = 0.f;
        bool enabled = true;
        // Objects that move sideways are met at a different time than they
        // would have been, so work it out twice.
        for (int pass = 0; pass < 2; pass++) {
            float now = clock.at(object.x + moveX);
            moveX = moveY = 0.f;
            enabled = true;
            for (auto group : object.groups) {
                auto found = events.find(group);
                if (found == events.end()) continue;
                bool groupEnabled = true;
                for (auto const& [time, trigger] : found->second) {
                    if (time > now) break;
                    if (trigger->type == Trigger::Type::Toggle) {
                        groupEnabled = trigger->enable;
                        continue;
                    }
                    float progress = trigger->duration > 0.f ? std::min((now - time) / trigger->duration, 1.f) : 1.f;
                    moveX += trigger->moveX * progress;
                    moveY += trigger->moveY * progress;
                }
                enabled = enabled && groupEnabled;
            }
        }
        object.x += moveX;
        object.y += moveY;
        if (object.kind == Kind::TeleportPortal) object.value += moveY;
        return !enabled;
    });
}

// ---------------------------------------------------------------- interface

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
    frame.holding = after->holding;
    frame.clipping = after->clipping;
    frame.x = x;
    return frame;
}

Run solve(Level const& level, Options const& options, Control& control) {
    if (level.length <= level.start.x) return {};
    World world(level);
    return Search(level, world, startState(world, level.start), options, control).run();
}

// ---------------------------------------------------------------- pilot

struct Pilot::Impl {
    // What should be true before a step, and what to do in it.
    struct Planned {
        State state;
        bool hold;
    };

    Level level;
    Run const& run;
    Refresh refresh;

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
        std::sort(this->level.objects.begin(), this->level.objects.end(), [](auto const& a, auto const& b) { return a.x < b.x; });
    }

    static bool sameForm(Frame const& a, Frame const& b) {
        return a.mode == b.mode && a.flipped == b.flipped && a.mini == b.mini && a.speed == b.speed;
    }

    static bool differs(State const& expected, Frame const& player) {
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
        std::array<int32_t, 3> used{-1, -1, -1};
        bool known = tick / TICKS_PER_STEP < plan.size();
        if (known) {
            state = plan[tick / TICKS_PER_STEP].state;
            for (size_t i = 0; i < used.size(); i++) {
                if (state.used[i] >= 0) used[i] = nearby.objects[static_cast<size_t>(state.used[i])].id;
            }
        }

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
        state.used = {-1, -1, -1};
        for (size_t i = 0; i < nearby.objects.size(); i++) {
            for (size_t n = 0; n < used.size(); n++) {
                if (used[n] >= 0 && nearby.objects[i].id == used[n]) state.used[n] = static_cast<int32_t>(i);
            }
        }

        // The run's own inputs usually still work.
        plan.clear();
        tick = 0;
        auto end = state;
        while (end.x < nearby.length) {
            bool hold = run.at(static_cast<float>(end.x) + SPEEDS[end.speed] * TICK * TICKS_PER_STEP).holding;
            plan.push_back({end, hold});
            world.step(end, hold, true);
        }
        auto target = run.at(static_cast<float>(end.x));
        auto planned = target.cost - std::min(target.cost, now.cost);
        bool good = end.cost <= planned + PLAN_TOLERANCE && target.mode == end.mode && target.flipped == end.flipped
            && std::abs(end.y - target.y) < DRIFT_TOLERANCE * 5.f;

        if (!good) {
            Control control;
            Options options{.width = 120, .retryWidth = 240, .patience = 0.006f, .hurriedWidth = 40};
            auto inputs = Search(nearby, world, state, options, control, &run).run();
            std::vector<Planned> other;
            for (size_t i = 1; i < inputs.frames.size(); i++) {
                other.push_back({state, inputs.frames[i].holding});
                world.step(state, inputs.frames[i].holding, true);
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
            return {.hold = target.holding, .pulled = true, .y = y, .velocity = target.velocity};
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
    step = pilot.tick++ / TICKS_PER_STEP;
    return {.hold = step < pilot.plan.size() && pilot.plan[step].hold};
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
