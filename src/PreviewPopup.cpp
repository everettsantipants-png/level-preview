#include "PreviewPopup.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/MusicDownloadManager.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <array>

using namespace geode::prelude;
using State = GameView::State;

namespace {

constexpr float VIEW_HEIGHT = 196.f;
constexpr float MARGIN = 14.f;
constexpr float TITLE_HEIGHT = 32.f;
constexpr float CONTROLS_HEIGHT = 42.f;
constexpr float CONTROLS_Y = 21.f;
// Everything next to the seek bar needs this much room.
constexpr float CONTROLS_WIDTH = 236.f;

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

// The same shape as the window, because that's the shape levels are drawn in.
CCSize getViewSize() {
    auto window = CCDirector::get()->getWinSize();
    return {std::clamp(VIEW_HEIGHT * window.width / window.height, 260.f, window.width - 60.f), VIEW_HEIGHT};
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
    auto viewSize = getViewSize();
    float width = std::max(viewSize.width + MARGIN * 2.f, CONTROLS_WIDTH + 130.f);
    if (!Popup::init(width, viewSize.height + TITLE_HEIGHT + CONTROLS_HEIGHT)) return false;

    this->setID("preview-popup"_spr);
    this->setTitle(level->m_levelName, "bigFont.fnt", 0.45f, 16.f);
    this->setKeyboardEnabled(true);

    CCPoint center{m_size.width / 2.f, CONTROLS_HEIGHT + viewSize.height / 2.f};
    auto box = NineSlice::create("square02b_001.png");
    box->setContentSize(viewSize);
    box->setColor({0, 0, 0});
    box->setOpacity(90);
    m_mainLayer->addChildAtPosition(box, Anchor::BottomLeft, center);

    m_view = GameView::create(viewSize, level);
    if (!m_view) return false;
    m_mainLayer->addChildAtPosition(m_view, Anchor::BottomLeft, center);

    m_spinner = LoadingSpinner::create(36.f);
    m_mainLayer->addChildAtPosition(m_spinner, Anchor::BottomLeft, center + CCPoint{0.f, 14.f});
    m_statusLabel = Label::create("Loading level", "bigFont.fnt");
    m_statusLabel->setScale(0.4f);
    m_mainLayer->addChildAtPosition(m_statusLabel, Anchor::BottomLeft, center - CCPoint{0.f, 22.f});

    m_songMissing = level->m_songID != 0 && !MusicDownloadManager::sharedState()->isSongDownloaded(level->m_songID);

    this->schedule(schedule_selector(PreviewPopup::refresh));
    return true;
}

void PreviewPopup::refresh(float) {
    auto state = m_view->getState();
    if (state != m_shownState) {
        m_shownState = state;
        if (state == State::Ready) this->setupControls();
        else if (state == State::Failed) this->showFailure();
    }

    if (state == State::Ready) this->refreshControls();
    else if (state != State::Failed) this->showLoading();
}

void PreviewPopup::showLoading() {
    char const* text = m_view->getState() == State::Loading ? "Loading level" : "Working out how to play it";
    m_statusLabel->setText(fmt::format("{}: {}%", text, static_cast<int>(m_view->getLoadProgress() * 100.f)));
}

void PreviewPopup::showFailure() {
    if (m_spinner) m_spinner->removeFromParent();
    m_spinner = nullptr;
    m_statusLabel->setVisible(true);
    m_statusLabel->setText("This level can't be previewed");
}

void PreviewPopup::setupControls() {
    m_spinner->removeFromParent();
    m_spinner = nullptr;
    m_statusLabel->setVisible(false);

    // The level grabbed the keyboard when it started. Take it back.
    this->setKeyboardEnabled(false);
    this->setKeyboardEnabled(true);

    auto addButton = [this](char const* id, CCNode* sprite, float x, auto callback) {
        auto button = Button::createWithNode(sprite, [callback](Button*) { callback(); });
        button->setID(id);
        m_mainLayer->addChildAtPosition(button, Anchor::BottomLeft, {x, CONTROLS_Y});
        return button;
    };
    float right = m_size.width;

    m_playButton = addButton("play-button"_spr, CCSprite::create("play.png"_spr), 28.f, [this] {
        m_view->setPlaying(!m_view->isPlaying());
    });
    m_speedButton = addButton("speed-button"_spr, createSpeedSprite(SPEEDS[m_speedIndex].label), right - 119.f, [this] {
        this->cycleSpeed();
    });
    addButton("zoom-out-button"_spr, CCSprite::create("zoom-out.png"_spr), right - 80.f, [this] {
        m_view->zoomBy(1.f / 1.25f);
    });
    addButton("zoom-in-button"_spr, CCSprite::create("zoom-in.png"_spr), right - 53.f, [this] {
        m_view->zoomBy(1.25f);
    });
    addButton("reset-view-button"_spr, CCSprite::create("reset-view.png"_spr), right - 26.f, [this] {
        m_view->resetZoom();
    });

    m_seekBar = SeekBar::create(right - CONTROLS_WIDTH, [this](float value, bool released) {
        this->onSeek(value, released);
    });
    m_seekBar->setID("seek-bar"_spr);
    m_mainLayer->addChildAtPosition(m_seekBar, Anchor::BottomLeft, {52.f + (right - CONTROLS_WIDTH) / 2.f, CONTROLS_Y});

    m_percentLabel = Label::create("0%", "bigFont.fnt");
    m_percentLabel->setID("percent-label"_spr);
    m_percentLabel->setScale(0.35f);
    m_mainLayer->addChildAtPosition(m_percentLabel, Anchor::BottomLeft, {right - 163.f, CONTROLS_Y});

    // Be upfront about what isn't a real run.
    if (m_view->isPlatformer()) {
        this->showNote("Platformer levels only get a tour, not a player");
    }
    else if (auto clips = m_view->getClips(); clips > 0) {
        this->showNote(fmt::format("Passes through {} {} it couldn't get around", clips, clips == 1 ? "obstacle" : "obstacles"));
    }
    if (m_songMissing) this->showNote("Download the song to hear it here");
}

void PreviewPopup::showNote(std::string text) {
    Notification::create(std::move(text), NotificationIcon::Info, 2.5f)->show();
}

void PreviewPopup::refreshControls() {
    if (!m_seekBar->isDragging()) m_seekBar->setValue(m_view->getProgress());
    m_percentLabel->setText(fmt::format("{}%", static_cast<int>(m_seekBar->getValue() * 100.f)));

    if (m_showsPlaying != m_view->isPlaying()) {
        m_showsPlaying = m_view->isPlaying();
        m_playButton->setDisplayNode(CCSprite::create(m_showsPlaying ? "pause.png"_spr : "play.png"_spr));
    }
}

void PreviewPopup::onSeek(float value, bool released) {
    // Jumping takes longer in bigger levels. Follow the mouse as well as the
    // level allows, and always end up where it was let go.
    auto now = std::chrono::steady_clock::now();
    auto waited = std::chrono::duration<float>(now - m_lastSeek).count();
    if (!released && waited < std::max(0.1f, m_view->getSeekCost() * 4.f)) return;
    m_view->seek(value);
    m_lastSeek = std::chrono::steady_clock::now();
}

void PreviewPopup::cycleSpeed() {
    m_speedIndex = (m_speedIndex + 1) % SPEEDS.size();
    m_view->setPlaybackSpeed(SPEEDS[m_speedIndex].value);
    m_speedButton->setDisplayNode(createSpeedSprite(SPEEDS[m_speedIndex].label));
}

bool PreviewPopup::ccTouchBegan(CCTouch* touch, CCEvent* event) {
    // Clicking the picture pauses and resumes.
    if (m_view && m_view->getState() == State::Ready) {
        auto point = m_view->convertTouchToNodeSpace(touch);
        if (CCRect{CCPointZero, m_view->getContentSize()}.containsPoint(point)) {
            m_view->setPlaying(!m_view->isPlaying());
            return true;
        }
    }
    return Popup::ccTouchBegan(touch, event);
}

void PreviewPopup::keyDown(enumKeyCodes key, double timestamp) {
    if (m_view->getState() == State::Ready) {
        switch (key) {
            case KEY_Space: return m_view->setPlaying(!m_view->isPlaying());
            case KEY_Left: return m_view->skipSeconds(-3.f);
            case KEY_Right: return m_view->skipSeconds(3.f);
            default: break;
        }
    }
    Popup::keyDown(key, timestamp);
}

void PreviewPopup::onClose(CCObject* sender) {
    this->setKeyboardEnabled(false);
    Popup::onClose(sender);
}
