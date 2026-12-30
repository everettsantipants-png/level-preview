#pragma once

#include "GameView.hpp"
#include "SeekBar.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Button.hpp>
#include <Geode/ui/LoadingSpinner.hpp>
#include <Geode/ui/Popup.hpp>
#include <chrono>

class PreviewPopup : public geode::Popup {
public:
    static PreviewPopup* create(GJGameLevel* level);

    void onClose(cocos2d::CCObject* sender) override;

protected:
    bool init(GJGameLevel* level);
    void refresh(float dt);

    void showLoading();
    void showFailure();
    void setupControls();
    void refreshControls();
    void onSeek(float value, bool released);
    void cycleSpeed();
    void showNote(std::string text);

    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override;

    GameView* m_view = nullptr;
    GameView::State m_shownState = GameView::State::Loading;
    bool m_songMissing = false;

    geode::LoadingSpinner* m_spinner = nullptr;
    geode::Label* m_statusLabel = nullptr;

    SeekBar* m_seekBar = nullptr;
    geode::Label* m_percentLabel = nullptr;
    geode::Button* m_playButton = nullptr;
    geode::Button* m_speedButton = nullptr;
    size_t m_speedIndex = 1;
    bool m_showsPlaying = false;
    std::chrono::steady_clock::time_point m_lastSeek;
};
