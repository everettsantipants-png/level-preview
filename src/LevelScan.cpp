#include "LevelScan.hpp"

#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/EnhancedGameObject.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

using namespace geode::prelude;
using autoplay::Kind;
using autoplay::Mode;

namespace {

// The height of the floor in every level.
constexpr float GROUND = 90.f;
constexpr float TO_RADIANS = 3.14159265f / 180.f;

constexpr int MOVE_TRIGGER = 901;
constexpr int TOGGLE_TRIGGER = 1049;
constexpr int SPAWN_TRIGGER = 1268;
constexpr int ROTATE_TRIGGER = 1346;
constexpr int STOP_TRIGGER = 1616;
constexpr int FOLLOW_PLAYER_Y_TRIGGER = 1814;
constexpr int LINKED_TELEPORT_PORTAL = 747;

// Blocks with a letter on them that change the rules.
std::optional<Kind> specialBlock(int id) {
    switch (id) {
        case 1755: return Kind::SlideBlock;
        case 1859: return Kind::HeadBlock;
        case 1813: return Kind::NoHoldBlock;
        case 1829: return Kind::StopDashBlock;
        default: return std::nullopt;
    }
}

std::optional<float> speedForPortal(int id) {
    switch (id) {
        case 200: return 0.f;
        case 201: return 1.f;
        case 202: return 2.f;
        case 203: return 3.f;
        case 1334: return 4.f;
        default: return std::nullopt;
    }
}

int speedIndex(Speed speed) {
    switch (speed) {
        case Speed::Slow: return 0;
        case Speed::Fast: return 2;
        case Speed::Faster: return 3;
        case Speed::Fastest: return 4;
        default: return 1;
    }
}

// What an object does to the player, or nothing if it doesn't matter.
std::optional<Kind> kindOf(GameObject* object, float& value) {
    auto mode = [&value](Mode mode) {
        value = static_cast<float>(mode);
        return Kind::ModePortal;
    };

    if (auto special = specialBlock(object->m_objectID)) return special;

    switch (object->m_objectType) {
        case GameObjectType::Solid:
            if (object->m_isPassable) return std::nullopt;
            return Kind::Solid;
        case GameObjectType::Breakable: return Kind::Breakable;
        case GameObjectType::Hazard:
        case GameObjectType::AnimatedHazard: return Kind::Hazard;
        case GameObjectType::Slope: return Kind::Slope;

        case GameObjectType::YellowJumpRing: return Kind::YellowOrb;
        case GameObjectType::PinkJumpRing: return Kind::PinkOrb;
        case GameObjectType::RedJumpRing: return Kind::RedOrb;
        case GameObjectType::GravityRing: return Kind::BlueOrb;
        case GameObjectType::GreenRing: return Kind::GreenOrb;
        case GameObjectType::DropRing: return Kind::BlackOrb;
        case GameObjectType::DashRing: return Kind::DashOrb;
        case GameObjectType::GravityDashRing: return Kind::GravityDashOrb;
        case GameObjectType::SpiderOrb: return Kind::SpiderOrb;
        case GameObjectType::CustomRing: return Kind::TriggerOrb;

        case GameObjectType::YellowJumpPad: return Kind::YellowPad;
        case GameObjectType::PinkJumpPad: return Kind::PinkPad;
        case GameObjectType::RedJumpPad: return Kind::RedPad;
        case GameObjectType::GravityPad: return Kind::BluePad;
        case GameObjectType::SpiderPad: return Kind::SpiderPad;

        case GameObjectType::NormalGravityPortal: return Kind::NormalGravity;
        case GameObjectType::InverseGravityPortal: return Kind::InverseGravity;
        case GameObjectType::GravityTogglePortal: return Kind::ToggleGravity;
        case GameObjectType::CubePortal: return mode(Mode::Cube);
        case GameObjectType::ShipPortal: return mode(Mode::Ship);
        case GameObjectType::BallPortal: return mode(Mode::Ball);
        case GameObjectType::UfoPortal: return mode(Mode::Ufo);
        case GameObjectType::WavePortal: return mode(Mode::Wave);
        case GameObjectType::RobotPortal: return mode(Mode::Robot);
        case GameObjectType::SpiderPortal: return mode(Mode::Spider);
        case GameObjectType::SwingPortal: return mode(Mode::Swing);
        case GameObjectType::MiniSizePortal: return Kind::MiniPortal;
        case GameObjectType::RegularSizePortal: return Kind::RegularPortal;
        case GameObjectType::DualPortal: return Kind::DualPortal;
        case GameObjectType::SoloPortal: return Kind::SoloPortal;

        case GameObjectType::TeleportPortal:
            if (object->m_objectID != LINKED_TELEPORT_PORTAL) return std::nullopt;
            if (auto portal = typeinfo_cast<TeleportPortalObject*>(object)) {
                value = object->getPositionY() + portal->m_teleportYOffset;
                return Kind::TeleportPortal;
            }
            return std::nullopt;

        case GameObjectType::Modifier:
            if (auto speed = speedForPortal(object->m_objectID)) {
                value = *speed;
                return Kind::SpeedPortal;
            }
            return std::nullopt;

        default: return std::nullopt;
    }
}

std::vector<int16_t> groupsOf(GameObject* object) {
    if (!object->m_groups || object->m_groupCount <= 0) return {};
    auto first = object->m_groups->data();
    return {first, first + object->m_groupCount};
}

// Adds what the object makes happen, if anything. Returns true if that's all
// there is to it.
bool readTrigger(GameObject* object, autoplay::Level& level) {
    using Type = autoplay::Trigger::Type;

    bool isOrb = object->m_objectType == GameObjectType::CustomRing;
    Type type;
    switch (object->m_objectID) {
        case MOVE_TRIGGER: type = Type::Move; break;
        case ROTATE_TRIGGER: type = Type::Rotate; break;
        case TOGGLE_TRIGGER: type = Type::Toggle; break;
        case SPAWN_TRIGGER: type = Type::Spawn; break;
        case STOP_TRIGGER: type = Type::Stop; break;
        case FOLLOW_PLAYER_Y_TRIGGER: type = Type::FollowY; break;
        default:
            if (!isOrb) return false;
            // The player is expected to press these.
            type = Type::Toggle;
    }
    auto effect = typeinfo_cast<EffectGameObject*>(object);
    if (!effect) return false;

    if (effect->m_isTouchTriggered && !isOrb) {
        // It depends on the route whether these run at all. Most of them turn
        // obstacles on or off, so that's worth keeping track of.
        if (type != Type::Toggle) return true;
        auto const& rect = object->getObjectRect();
        level.objects.push_back({
            .kind = Kind::Switch,
            .x = rect.getMidX(),
            .y = rect.getMidY(),
            .width = rect.size.width / 2.f,
            .height = rect.size.height / 2.f,
            .value = static_cast<float>(effect->m_activateGroup ? effect->m_targetGroupID : -effect->m_targetGroupID),
            .groups = groupsOf(object),
        });
        level.objects.back().shape();
        return true;
    }
    // These follow something else.
    if (effect->m_useMoveTarget || effect->m_lockToPlayerY) return true;
    if (effect->m_lockToCameraX || effect->m_lockToCameraY) return true;
    // Following slowly is something else entirely.
    if (type == Type::FollowY && effect->m_followYSpeed < 0.5f) return true;

    autoplay::Trigger trigger{
        .type = type,
        .x = effect->getPositionX(),
        .target = effect->m_targetGroupID,
        .center = effect->m_centerGroupID,
        .moveX = effect->m_moveOffset.x,
        .moveY = type == Type::FollowY ? static_cast<float>(effect->m_followYOffset) : effect->m_moveOffset.y,
        .lockX = effect->m_lockToPlayerX ? (effect->m_moveModX != 0.f ? effect->m_moveModX : 1.f) : 0.f,
        .degrees = effect->m_rotationDegrees + 360.f * static_cast<float>(effect->m_times360),
        .keepRotation = effect->m_lockObjectRotation,
        .duration = type == Type::Spawn ? effect->m_spawnTriggerDelay : effect->m_duration,
        .easing = static_cast<int>(effect->m_easingType),
        .easingRate = effect->m_easingRate,
        .enable = effect->m_activateGroup,
        .waits = effect->m_isSpawnTriggered && !isOrb,
        .repeats = effect->m_isMultiTriggered,
        .groups = groupsOf(object),
    };
    level.triggers.push_back(trigger);
    if (isOrb && trigger.enable) {
        // Turning a group on this way also runs the triggers in it.
        trigger.type = Type::Spawn;
        trigger.duration = 0.f;
        level.triggers.push_back(std::move(trigger));
    }
    return !isOrb;
}

// How the game measures something: its size before turning it, and by how much
// it's turned.
void readShape(GameObject* object, autoplay::Object& result) {
    auto const& rect = object->getObjectRect();
    result.x = rect.getMidX();
    result.y = rect.getMidY();
    result.width = rect.size.width / 2.f;
    result.height = rect.size.height / 2.f;
    result.rotation = object->getRotation();
    // The game's rectangle already accounts for quarter turns.
    if (std::abs(std::remainder(result.rotation - 90.f, 180.f)) < 0.1f) std::swap(result.width, result.height);
}

std::optional<autoplay::Object> readObject(GameObject* object) {
    if (object->m_isNoTouch) return std::nullopt;

    float value = 0.f;
    auto kind = kindOf(object, value);
    if (!kind) return std::nullopt;

    autoplay::Object result{.kind = *kind, .value = value, .groups = groupsOf(object)};
    readShape(object, result);
    // Unturned slopes rise to the right, with the right angle at the bottom
    // right.
    result.flipX = object->isFlipX() ? -1 : 1;
    result.flipY = object->isFlipY() ? 1 : -1;
    // For pads it's the side they work on, which is up unless it's flipped.
    if (*kind == Kind::BluePad) result.flipY = static_cast<int8_t>(-result.flipY);

    if (*kind == Kind::Hazard && object->m_objectRadius > 0.f) {
        result.radius = object->getObjectRadius();
        result.x = object->getPositionX();
        result.y = object->getPositionY();
    }
    else if (*kind == Kind::DashOrb || *kind == Kind::GravityDashOrb) {
        result.value = std::clamp(-std::tan(result.rotation * TO_RADIANS), -3.f, 3.f);
    }
    if (auto enhanced = typeinfo_cast<EnhancedGameObject*>(object)) result.reusable = enhanced->m_isMultiActivate;
    result.shape();
    return result;
}

// Rotate triggers turn groups around the main object of another group.
void readCenters(PlayLayer* layer, autoplay::Level& level) {
    std::set<int> groups;
    for (auto const& trigger : level.triggers) {
        if (trigger.type == autoplay::Trigger::Type::Rotate && trigger.center > 0) groups.insert(trigger.center);
    }
    for (auto group : groups) {
        auto object = layer->tryGetMainObject(group);
        if (!object) continue;
        level.centers.push_back({
            .x = object->getPositionX(),
            .y = object->getPositionY(),
            .groups = groupsOf(object),
            .id = group,
        });
    }
}

}

LevelScan scanLevel(PlayLayer* layer) {
    LevelScan scan;
    auto& level = scan.level;
    scan.platformer = layer->m_isPlatformer;

    float last = 0.f;
    int index = -1;
    for (auto object : CCArrayExt<GameObject*>(layer->m_objects)) {
        index++;
        last = std::max(last, object->getPositionX());
        if (readTrigger(object, level)) continue;
        if (auto obstacle = readObject(object)) {
            // So that it can be found again while the level is running.
            obstacle->id = index;
            obstacle->homeX = obstacle->x;
            obstacle->homeY = obstacle->y;
            level.objects.push_back(std::move(*obstacle));
        }
    }

    readCenters(layer, level);

    level.ground = GROUND;
    level.length = last + 340.f;
    // The game's own number is better, as long as it makes sense.
    if (!scan.platformer && layer->m_levelLength > last * 0.5f && layer->m_levelLength < level.length + 1000.f) {
        level.length = layer->m_levelLength;
    }

    auto settings = layer->m_levelSettings;
    level.start = {
        .x = 0.f,
        .y = GROUND + 15.f,
        .mode = static_cast<Mode>(std::clamp(settings->m_startMode, 0, 7)),
        .speed = speedIndex(settings->m_startSpeed),
        .mini = settings->m_startMini,
        .flipped = settings->m_isFlipped,
        .dual = settings->m_startDual,
    };
    return scan;
}
