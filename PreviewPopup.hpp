#pragma once

#include "PreviewNode.hpp"

#include <Geode/Geode.hpp>
#include <Geode/ui/Button.hpp>
#include <Geode/ui/LoadingSpinner.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/SliderNode.hpp>
#include <Geode/utils/async.hpp>
#include <memory>

namespace preview {

class PreviewPopup : public geode::Popup {
public:
    static PreviewPopup* create(GJGameLevel* level);

    void onClose(cocos2d::CCObject* sender) override;

protected:
    using LoadResult = std::shared_ptr<LevelData>;

    bool init(GJGameLevel* level);
    void onLoaded(LoadResult level);
    void setupControls();
    void refreshControls();
    void cycleSpeed();

    void keyDown(cocos2d::enumKeyCodes key, double timestamp) override;

    geode::async::TaskHolder<LoadResult> m_loadTask;
    geode::LoadingSpinner* m_spinner = nullptr;
    PreviewNode* m_preview = nullptr;

    geode::Button* m_playButton = nullptr;
    geode::Button* m_speedButton = nullptr;
    geode::SliderNode* m_slider = nullptr;
    geode::Label* m_percentLabel = nullptr;
    size_t m_speedIndex = 1;
    bool m_showsPlaying = false;
    bool m_updatingSlider = false;
};

}
