// Keeps the previewed level from affecting anything outside of the preview.
// All of these do nothing for levels that are played normally.

#include "GameView.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/UILayer.hpp>

using namespace geode::prelude;

class $modify(PreviewBaseGameLayer, GJBaseGameLayer) {
    // Runs before every physics step.
    $override
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (auto view = GameView::forLayer(this)) view->onTick();
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PreviewPlayLayer, PlayLayer) {
    // The autoplayer passes through what it can't get around. The game places
    // one spike to check that dying works, so that one has to count.
    $override
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (GameView::forLayer(this) && object != m_anticheatSpike) return;
        PlayLayer::destroyPlayer(player, object);
    }

    // Attempts and jumps would be added to the player's statistics.
    $override
    void updateAttempts() {
        if (GameView::forLayer(this)) return;
        PlayLayer::updateAttempts();
    }

    $override
    void commitJumps() {
        if (GameView::forLayer(this)) {
            m_uncommittedJumps = 0;
            return;
        }
        PlayLayer::commitJumps();
    }

    // Reaching the end stops the preview instead of completing the level.
    $override
    void levelComplete() {
        if (auto view = GameView::forLayer(this)) return view->onFinished();
        PlayLayer::levelComplete();
    }

    $override
    void playEndAnimationToPos(CCPoint position) {
        if (auto view = GameView::forLayer(this)) return view->onFinished();
        PlayLayer::playEndAnimationToPos(position);
    }

    $override
    void playPlatformerEndAnimationToPos(CCPoint position, bool instant) {
        if (auto view = GameView::forLayer(this)) return view->onFinished();
        PlayLayer::playPlatformerEndAnimationToPos(position, instant);
    }

    // Happens when the window loses focus.
    $override
    void pauseGame(bool unfocused) {
        if (auto view = GameView::forLayer(this)) return view->setPlaying(false);
        PlayLayer::pauseGame(unfocused);
    }

    $override
    void showHint() {
        if (GameView::forLayer(this)) return;
        PlayLayer::showHint();
    }

    $override
    void showTwoPlayerGuide() {
        if (GameView::forLayer(this)) return;
        PlayLayer::showTwoPlayerGuide();
    }
};

// The popup has its own controls.
class $modify(PreviewUILayer, UILayer) {
    $override
    void keyDown(enumKeyCodes key, double timestamp) {
        if (GameView::forLayer(m_gameLayer)) return;
        UILayer::keyDown(key, timestamp);
    }

    $override
    void keyBackClicked() {
        if (GameView::forLayer(m_gameLayer)) return;
        UILayer::keyBackClicked();
    }

    $override
    bool handleAction(int action, bool down, double timestamp) {
        if (GameView::forLayer(m_gameLayer)) return false;
        return UILayer::handleAction(action, down, timestamp);
    }
};
