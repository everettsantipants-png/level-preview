#include "Icons.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GameManager.hpp>
#include <algorithm>

using namespace geode::prelude;

IconSet IconSet::ofPlayer() {
    auto gm = GameManager::sharedState();
    return {
        .cube = gm->m_playerFrame,
        .ship = gm->m_playerShip,
        .ball = gm->m_playerBall,
        .ufo = gm->m_playerBird,
        .wave = gm->m_playerDart,
        .robot = gm->m_playerRobot,
        .spider = gm->m_playerSpider,
        .swing = gm->m_playerSwing,
        .jetpack = gm->m_playerJetpack,
        .color1 = gm->m_playerColor,
        .color2 = gm->m_playerColor2,
        .glowColor = gm->m_playerGlowColor,
        .glow = gm->m_playerGlow,
        .trail = gm->m_playerStreak,
        .shipFire = gm->m_playerShipFire,
    };
}

void IconSet::fix() {
    auto gm = GameManager::sharedState();
    auto limit = [gm](int& id, IconType type) { id = std::clamp(id, 1, std::max(gm->countForType(type), 1)); };
    limit(cube, IconType::Cube);
    limit(ship, IconType::Ship);
    limit(ball, IconType::Ball);
    limit(ufo, IconType::Ufo);
    limit(wave, IconType::Wave);
    limit(robot, IconType::Robot);
    limit(spider, IconType::Spider);
    limit(swing, IconType::Swing);
    limit(jetpack, IconType::Jetpack);
}

void IconSet::select() const {
    auto gm = GameManager::sharedState();
    gm->m_playerFrame = cube;
    gm->m_playerShip = ship;
    gm->m_playerBall = ball;
    gm->m_playerBird = ufo;
    gm->m_playerDart = wave;
    gm->m_playerRobot = robot;
    gm->m_playerSpider = spider;
    gm->m_playerSwing = swing;
    gm->m_playerJetpack = jetpack;
    gm->m_playerColor = color1;
    gm->m_playerColor2 = color2;
    gm->m_playerGlowColor = glowColor;
    gm->m_playerGlow = glow;
    gm->m_playerStreak = trail;
    gm->m_playerShipFire = shipFire;
}

void IconSet::applyTo(PlayerObject* player, bool second) const {
    if (!player) return;
    auto gm = GameManager::sharedState();

    // The cube also sits in the ship and the UFO.
    if (player->m_isBall) player->updatePlayerRollFrame(ball);
    else if (player->m_isDart) player->updatePlayerDartFrame(wave);
    else if (player->m_isSwing) player->updatePlayerSwingFrame(swing);
    else if (!player->m_isRobot && !player->m_isSpider) player->updatePlayerFrame(cube);

    if (player->m_isShip) {
        if (player->m_isPlatformer) player->updatePlayerJetpackFrame(jetpack);
        else player->updatePlayerShipFrame(ship);
    }
    else if (player->m_isBird) {
        player->updatePlayerBirdFrame(ufo);
    }

    player->setColor(gm->colorForIdx(second ? color2 : color1));
    player->setSecondColor(gm->colorForIdx(second ? color1 : color2));
    player->m_hasGlow = glow;
    if (glow && glowColor >= 0) player->enableCustomGlowColor(gm->colorForIdx(glowColor));
    else player->disableCustomGlowColor();
    player->updateGlowColor();
    player->updatePlayerGlow();
}
