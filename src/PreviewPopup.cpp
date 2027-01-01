#include "PreviewPopup.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/MusicDownloadManager.hpp>
#include <Geode/binding/SimplePlayer.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/ui/Notification.hpp>
#include <algorithm>
#include <array>
#include <unordered_map>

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

constexpr float ICON_SIZE = 26.f;
constexpr float ICON_LABEL_WIDTH = 56.f;
constexpr char const* ICONS_KEY = "icons";
// How the choice is saved, in the order of PreviewPopup::Icons.
constexpr std::array<char const*, 3> ICON_CHOICES{"yours", "verifier", "default"};

// Asking once per level is enough until the game is closed.
std::unordered_map<int, verifiers::Verifier> s_verifiers;

// Shows the icon that matters the most.
SimplePlayer* createIcon(IconSet const& icons) {
    auto gm = GameManager::sharedState();
    auto player = SimplePlayer::create(icons.cube);
    player->setColors(gm->colorForIdx(icons.color1), gm->colorForIdx(icons.color2));
    if (icons.glow) player->setGlowOutline(gm->colorForIdx(icons.glowColor));
    else player->disableGlowOutline();
    return player;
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

    m_level = level;
    this->setupIcons();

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

void PreviewPopup::setupIcons() {
    auto saved = Mod::get()->getSavedValue<std::string>(ICONS_KEY, ICON_CHOICES[0]);
    auto choice = std::find(ICON_CHOICES.begin(), ICON_CHOICES.end(), saved);
    if (choice != ICON_CHOICES.end()) m_icons = static_cast<Icons>(choice - ICON_CHOICES.begin());

    m_iconBox = CCNode::create();
    m_iconBox->setContentSize({ICON_SIZE, ICON_SIZE});
    m_iconBox->setAnchorPoint({0.5f, 0.5f});
    auto button = Button::createWithNode(m_iconBox, [this](Button*) { this->cycleIcons(); });
    button->setID("icons-button"_spr);
    m_mainLayer->addChildAtPosition(button, Anchor::TopRight, {-24.f, -17.f});

    m_iconLabel = Label::create("", "bigFont.fnt");
    m_iconLabel->setID("icons-label"_spr);
    m_iconLabel->setAnchorPoint({1.f, 0.5f});
    m_mainLayer->addChildAtPosition(m_iconLabel, Anchor::TopRight, {-41.f, -17.f});

    this->wearIcons();
}

void PreviewPopup::cycleIcons() {
    m_icons = static_cast<Icons>((static_cast<size_t>(m_icons) + 1) % ICON_CHOICES.size());
    Mod::get()->setSavedValue<std::string>(ICONS_KEY, ICON_CHOICES[static_cast<size_t>(m_icons)]);
    this->wearIcons();

    switch (m_icons) {
        case Icons::Yours: return this->showNote("Your icons");
        case Icons::Default: return this->showNote("Default icons");
        case Icons::Verifier: break;
    }
    if (!m_verifier) return this->showNote("Looking up who verified this level");
    if (!m_verifier->icons) return this->showNote(fmt::format("Couldn't find {}'s icons", m_verifier->name));
    this->showNote(fmt::format("{}'s icons, who {} this level", m_verifier->name, m_verifier->isCreator ? "made" : "verified"));
}

void PreviewPopup::findVerifier() {
    auto query = verifiers::Query::of(m_level);
    if (auto known = s_verifiers.find(query.level); known != s_verifiers.end() && query.level > 0) {
        m_verifier = known->second;
        return;
    }
    if (m_verifierTask.isPending()) return;
    m_verifierTask.spawn("Level Preview: verifier", verifiers::find(query), [this, level = query.level](verifiers::Verifier verifier) {
        if (verifier.icons) {
            verifier.icons->fix();
            s_verifiers[level] = verifier;
        }
        m_verifier = std::move(verifier);
        if (m_icons == Icons::Verifier) this->wearIcons();
    });
}

void PreviewPopup::wearIcons() {
    if (m_icons == Icons::Verifier && !m_verifier) this->findVerifier();

    // Until it's known who it is, and if they can't be found, it's the
    // default ones.
    IconSet icons;
    std::string name = "Default";
    if (m_icons == Icons::Yours) {
        icons = IconSet::ofPlayer();
        name = "You";
    }
    else if (m_icons == Icons::Verifier) {
        name = m_verifier ? m_verifier->name : "...";
        if (m_verifier && m_verifier->icons) icons = *m_verifier->icons;
    }
    m_view->setIcons(icons);

    m_iconBox->removeAllChildren();
    auto icon = createIcon(icons);
    icon->setScale(0.7f);
    icon->setPosition({ICON_SIZE / 2.f, ICON_SIZE / 2.f});
    m_iconBox->addChild(icon);

    m_iconLabel->setText(name);
    m_iconLabel->setScale(1.f);
    m_iconLabel->setScale(std::min(0.35f, ICON_LABEL_WIDTH / std::max(m_iconLabel->getContentWidth(), 1.f)));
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
