#include "LevelScan.hpp"

#include <Geode/binding/EffectGameObject.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/TeleportPortalObject.hpp>
#include <algorithm>
#include <cmath>
#include <optional>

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
constexpr int LINKED_TELEPORT_PORTAL = 747;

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

std::optional<autoplay::Trigger> readTrigger(GameObject* object) {
    using Type = autoplay::Trigger::Type;

    Type type;
    switch (object->m_objectID) {
        case MOVE_TRIGGER: type = Type::Move; break;
        case TOGGLE_TRIGGER: type = Type::Toggle; break;
        case SPAWN_TRIGGER: type = Type::Spawn; break;
        default: return std::nullopt;
    }
    auto effect = typeinfo_cast<EffectGameObject*>(object);
    if (!effect) return std::nullopt;
    // These follow something instead of moving by a fixed amount.
    if (effect->m_useMoveTarget || effect->m_lockToPlayerX || effect->m_lockToPlayerY) return std::nullopt;

    return autoplay::Trigger{
        .type = type,
        .x = effect->getPositionX(),
        .target = effect->m_targetGroupID,
        .moveX = effect->m_moveOffset.x,
        .moveY = effect->m_moveOffset.y,
        .duration = type == Type::Spawn ? effect->m_spawnTriggerDelay : effect->m_duration,
        .enable = effect->m_activateGroup,
        .waits = effect->m_isSpawnTriggered,
        .groups = groupsOf(object),
    };
}

std::optional<autoplay::Object> readObject(GameObject* object) {
    if (object->m_isNoTouch) return std::nullopt;

    float value = 0.f;
    auto kind = kindOf(object, value);
    if (!kind) return std::nullopt;

    // The game's rectangle already accounts for quarter turns. Anything in
    // between gets the box around the turned rectangle.
    auto rect = object->getObjectRect();
    float rotation = object->getRotation();
    float rest = (rotation - std::round(rotation / 90.f) * 90.f) * TO_RADIANS;
    float cosine = std::abs(std::cos(rest));
    float sine = std::abs(std::sin(rest));
    float halfWidth = rect.size.width / 2.f;
    float halfHeight = rect.size.height / 2.f;

    autoplay::Object result{
        .kind = *kind,
        .x = rect.getMidX(),
        .y = rect.getMidY(),
        .halfWidth = halfWidth * cosine + halfHeight * sine,
        .halfHeight = halfWidth * sine + halfHeight * cosine,
        .value = value,
        .groups = groupsOf(object),
    };
    if (*kind == Kind::Hazard && object->m_objectRadius > 0.f) {
        result.radius = object->getObjectRadius();
        result.x = object->getPositionX();
        result.y = object->getPositionY();
    }

    float angle = rotation * TO_RADIANS;
    if (*kind == Kind::Slope) {
        // Unturned slopes rise to the right, with the right angle at the
        // bottom right.
        float x = object->isFlipX() ? -1.f : 1.f;
        float y = object->isFlipY() ? 1.f : -1.f;
        result.cornerX = x * std::cos(angle) + y * std::sin(angle) > 0.f ? 1 : -1;
        result.cornerY = y * std::cos(angle) - x * std::sin(angle) > 0.f ? 1 : -1;
    }
    else if (*kind == Kind::DashOrb || *kind == Kind::GravityDashOrb) {
        result.value = std::clamp(-std::tan(angle), -3.f, 3.f);
    }
    return result;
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
        if (auto trigger = readTrigger(object)) level.triggers.push_back(std::move(*trigger));
        else if (auto obstacle = readObject(object)) {
            // So that it can be found again while the level is running.
            obstacle->id = index;
            obstacle->homeX = obstacle->x;
            obstacle->homeY = obstacle->y;
            level.objects.push_back(std::move(*obstacle));
        }
    }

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
