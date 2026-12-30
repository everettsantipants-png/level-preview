#include "PreviewPopup.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <array>

using namespace geode::prelude;

namespace preview {

namespace {

constexpr CCSize POPUP_SIZE{440.f, 270.f};
constexpr CCSize PREVIEW_SIZE{412.f, 188.f};
constexpr float CONTROLS_Y = 23.f;

struct PlaybackSpeed {
    float value;
    char const* label;
};
constexpr std::array<PlaybackSpeed, 4> SPEEDS{{
    {0.5f, "0.5x"},
    {1.f, "1x"},
    {2.f, "2x"},
    {4.f, "4x"},
}};

ButtonSprite* createSpeedSprite(char const* text) {
    return ButtonSprite::create(text, 32, true, "bigFont.fnt", "GJ_button_04.png", 24.f, 0.5f);
}

// Decompressing and reading a big level takes a moment, so it happens on a
// background thread. The string is taken by value because the level itself
// must not be touched from there.
arc::Future<std::shared_ptr<LevelData>> loadLevel(std::string levelString) {
    co_return co_await arc::spawnBlocking<std::shared_ptr<LevelData>>([levelString = std::move(levelString)] {
        // Downloaded levels are compressed, but copies made by other mods
        // sometimes aren't.
        if (levelString.find(';') != std::string::npos) return parseLevel(levelString);
        return parseLevel(ZipUtils::decompressString(levelString, false, 0));
    });
}

}

PreviewPopup* PreviewPopup::create(GJGameLevel* level) {
    auto ret = new PreviewPopup();
    if (ret->init(level)) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool PreviewPopup::init(GJGameLevel* level) {
    if (!Popup::init(POPUP_SIZE)) return false;

    this->setID("preview-popup"_spr);
    this->setTitle(level->m_levelName, "bigFont.fnt", 0.5f, 18.f);
    this->setKeyboardEnabled(true);

    auto box = NineSlice::create("square02b_001.png");
    box->setContentSize(PREVIEW_SIZE);
    box->setColor({0, 0, 0});
    box->setOpacity(90);
    m_mainLayer->addChildAtPosition(box, Anchor::Center, {0.f, 5.f});

    m_spinner = LoadingSpinner::create(40.f);
    m_mainLayer->addChildAtPosition(m_spinner, Anchor::Center, {0.f, 5.f});

    m_loadTask.spawn(
        "Level Preview: load level",
        loadLevel(level->m_levelString),
        [this](LoadResult result) { this->onLoaded(std::move(result)); }
    );
    return true;
}

void PreviewPopup::onLoaded(LoadResult level) {
    m_spinner->removeFromParent();
    m_spinner = nullptr;

    if (level) m_preview = PreviewNode::create(PREVIEW_SIZE, std::move(level));
    if (!m_preview) {
        auto label = Label::create("This level can't be previewed", "bigFont.fnt");
        label->setScale(0.45f);
        m_mainLayer->addChildAtPosition(label, Anchor::Center, {0.f, 5.f});
        return;
    }

    m_mainLayer->addChildAtPosition(m_preview, Anchor::Center, {0.f, 5.f});
    this->setupControls();

    m_preview->setPlaying(Mod::get()->getSettingValue<bool>("autoplay"));
    m_preview->setUpdateCallback([this] { this->refreshControls(); });
}

void PreviewPopup::setupControls() {
    auto addButton = [this](char const* id, CCNode* sprite, float x, auto callback) {
        auto button = Button::createWithNode(sprite, [callback](Button*) { callback(); });
        button->setID(id);
        m_mainLayer->addChildAtPosition(button, Anchor::BottomLeft, {x, CONTROLS_Y});
        return button;
    };

    m_playButton = addButton("play-button"_spr, CCSprite::create("play.png"_spr), 32.f, [this] {
        m_preview->togglePlaying();
    });

    m_slider = SliderNode::create([this](SliderNode*, float value) {
        // The slider also reports the changes made by refreshControls.
        if (!m_updatingSlider) m_preview->setProgress(value);
    });
    m_slider->setContentWidth(190.f);
    m_slider->setID("progress-slider"_spr);
    m_mainLayer->addChildAtPosition(m_slider, Anchor::BottomLeft, {153.f, CONTROLS_Y});

    m_percentLabel = Label::create("0%", "bigFont.fnt");
    m_percentLabel->setID("percent-label"_spr);
    m_percentLabel->setScale(0.4f);
    m_mainLayer->addChildAtPosition(m_percentLabel, Anchor::BottomLeft, {277.f, CONTROLS_Y});

    m_speedButton = addButton("speed-button"_spr, createSpeedSprite(SPEEDS[m_speedIndex].label), 321.f, [this] {
        this->cycleSpeed();
    });
    addButton("zoom-out-button"_spr, CCSprite::create("zoom-out.png"_spr), 358.f, [this] {
        m_preview->zoomBy(1.f / 1.25f);
    });
    addButton("zoom-in-button"_spr, CCSprite::create("zoom-in.png"_spr), 385.f, [this] {
        m_preview->zoomBy(1.25f);
    });
    addButton("reset-view-button"_spr, CCSprite::create("reset-view.png"_spr), 412.f, [this] {
        m_preview->resetView();
    });
}

void PreviewPopup::refreshControls() {
    auto progress = m_preview->getProgress();

    m_updatingSlider = true;
    m_slider->setValue(progress);
    m_updatingSlider = false;

    m_percentLabel->setText(fmt::format("{}%", static_cast<int>(progress * 100.f)));

    if (m_showsPlaying != m_preview->isPlaying()) {
        m_showsPlaying = m_preview->isPlaying();
        m_playButton->setDisplayNode(CCSprite::create(m_showsPlaying ? "pause.png"_spr : "play.png"_spr));
    }
}

void PreviewPopup::cycleSpeed() {
    m_speedIndex = (m_speedIndex + 1) % SPEEDS.size();
    m_preview->setPlaybackSpeed(SPEEDS[m_speedIndex].value);
    m_speedButton->setDisplayNode(createSpeedSprite(SPEEDS[m_speedIndex].label));
}

void PreviewPopup::keyDown(enumKeyCodes key, double timestamp) {
    if (m_preview) {
        switch (key) {
            case KEY_Space: return m_preview->togglePlaying();
            case KEY_Left: return m_preview->skipSeconds(-2.f);
            case KEY_Right: return m_preview->skipSeconds(2.f);
            default: break;
        }
    }
    Popup::keyDown(key, timestamp);
}

void PreviewPopup::onClose(CCObject* sender) {
    m_loadTask.cancel();
    this->setKeyboardEnabled(false);
    Popup::onClose(sender);
}

}
