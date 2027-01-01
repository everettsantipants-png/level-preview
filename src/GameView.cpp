#include "GameView.hpp"

#include "LevelScan.hpp"

#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/binding/GameManager.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/PlatformToolbox.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/StartPosObject.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace {

// The longest the game should have to simulate in one go.
constexpr float MAX_STEP = 1.f / 60.f;
// How much of each frame may be spent on creating objects.
constexpr auto LOADING_BUDGET = std::chrono::milliseconds(10);
// Give up on loading after this many frames without any progress.
constexpr int LOADING_PATIENCE = 600;
constexpr int START_PATIENCE = 120;

// The game measures vertical speed in its own unit.
constexpr float VELOCITY_UNIT = 54.f;
constexpr int JUMP_BUTTON = 1;

// How far off a moving object may be for the plan to still make sense.
constexpr float MAX_SHIFT = 60.f;

// How far off a jump may land before it counts as failed.
constexpr float SEEK_TOLERANCE = 150.f;
// The longest the game may freeze to get somewhere without jumping.
constexpr auto FAST_FORWARD_BUDGET = std::chrono::seconds(4);

constexpr float MAX_ZOOM = 4.f;

GameView* s_current = nullptr;
// While a layer is being created, there is no pointer to compare with yet.
bool s_creating = false;

// Keeps a running level in the scene without drawing it.
class Stage : public CCNode {
public:
    static Stage* create() {
        auto ret = new Stage();
        ret->init();
        ret->autorelease();
        return ret;
    }
    void visit() override {}
};

// Everything that matters for playing, and nothing that connects it to the
// player's progress.
GJGameLevel* copyLevel(GJGameLevel* level) {
    auto copy = GJGameLevel::create();
    copy->m_levelType = GJLevelType::Editor;
    copy->m_levelName = level->m_levelName;
    copy->m_levelString = level->m_levelString;
    copy->m_levelLength = level->m_levelLength;
    copy->m_audioTrack = level->m_audioTrack;
    copy->m_songID = level->m_songID;
    copy->m_songIDs = level->m_songIDs;
    copy->m_sfxIDs = level->m_sfxIDs;
    copy->m_capacityString = level->m_capacityString;
    copy->m_objectCount = level->m_objectCount.value();
    copy->m_twoPlayerMode = level->m_twoPlayerMode;
    copy->m_lowDetailMode = level->m_lowDetailMode;
    copy->m_lowDetailModeToggled = level->m_lowDetailModeToggled;
    copy->m_gameVersion = level->m_gameVersion;
    copy->m_levelVersion = level->m_levelVersion;
    return copy;
}

Speed toGameSpeed(int index) {
    switch (index) {
        case 0: return Speed::Slow;
        case 2: return Speed::Fast;
        case 3: return Speed::Faster;
        case 4: return Speed::Fastest;
        default: return Speed::Normal;
    }
}

using Solution = std::pair<autoplay::Level, autoplay::Run>;

arc::Future<Solution> findRun(autoplay::Level level, std::shared_ptr<autoplay::Control> control) {
    co_return co_await arc::spawnBlocking<Solution>([level = std::move(level), control]() mutable {
        // Leave some cores for the game itself.
        int threads = static_cast<int>(std::thread::hardware_concurrency()) / 2;
        auto run = autoplay::applyAndSolve(level, {.threads = std::clamp(threads, 1, 6)}, *control);
        return Solution(std::move(level), std::move(run));
    });
}

autoplay::Mode modeOf(PlayerObject* player) {
    using autoplay::Mode;
    if (player->m_isShip) return Mode::Ship;
    if (player->m_isBall) return Mode::Ball;
    if (player->m_isBird) return Mode::Ufo;
    if (player->m_isDart) return Mode::Wave;
    if (player->m_isRobot) return Mode::Robot;
    if (player->m_isSpider) return Mode::Spider;
    if (player->m_isSwing) return Mode::Swing;
    return Mode::Cube;
}

uint8_t speedOf(PlayerObject* player) {
    float speed = player->m_playerSpeed;
    if (speed < 0.8f) return 0;
    if (speed < 1.f) return 1;
    if (speed < 1.2f) return 2;
    if (speed < 1.45f) return 3;
    return 4;
}

// What the player in the game is doing right now.
autoplay::Frame readPlayer(PlayLayer* layer, bool holding) {
    auto player = layer->m_player1;
    autoplay::Frame frame{
        .x = player->getPositionX(),
        .y = player->getPositionY(),
        .velocity = static_cast<float>(player->m_yVelocity) * VELOCITY_UNIT,
        .mode = modeOf(player),
        .speed = speedOf(player),
        .holding = holding,
        .mini = player->m_vehicleSize < 0.9f,
        .flipped = player->m_isUpsideDown,
        .dual = layer->m_gameState.m_isDualMode,
        .grounded = player->m_isOnGround,
        .twin = {},
    };
    if (auto twin = layer->m_player2; twin && frame.dual) {
        frame.twin = {
            .y = twin->getPositionY(),
            .velocity = static_cast<float>(twin->m_yVelocity) * VELOCITY_UNIT,
            .mode = modeOf(twin),
            .mini = twin->m_vehicleSize < 0.9f,
            .flipped = twin->m_isUpsideDown,
            .grounded = twin->m_isOnGround,
        };
    }
    return frame;
}

// Triggers can put objects anywhere, so ask the game where something is
// instead of trusting what the level looked like when it was loaded.
bool refreshObject(PlayLayer* layer, autoplay::Object& object) {
    auto objects = layer->m_objects;
    if (object.id < 0 || object.id >= static_cast<int>(objects->count())) return true;
    auto real = static_cast<GameObject*>(objects->objectAtIndex(object.id));
    float playerX = layer->m_player1->getPositionX();

    CCPoint position;
    if (object.radius > 0.f) {
        position = real->getRealPosition();
    }
    else {
        auto const& rect = real->getObjectRect();
        position = ccp(rect.getMidX(), rect.getMidY());
    }

    if (!object.path.empty()) {
        // It's on the move. The plan knows where to, but may be a bit early or
        // late, so shift it to where the object is right now.
        auto next = std::upper_bound(object.path.begin(), object.path.end(), playerX, [](float x, autoplay::Waypoint const& point) {
            return x < point.player;
        });
        if (next == object.path.begin() || next == object.path.end()) return true;
        auto const& last = *std::prev(next);
        float amount = (playerX - last.player) / (next->player - last.player);
        float offsetX = position.x - (last.x + (next->x - last.x) * amount);
        float offsetY = position.y - (last.y + (next->y - last.y) * amount);
        if (std::hypot(offsetX, offsetY) > MAX_SHIFT) return true;
        for (auto& point : object.path) {
            point.x += offsetX;
            point.y += offsetY;
        }
        return true;
    }

    // Movement that was planned for may not have happened yet, unless the
    // player is almost there.
    bool close = object.x - playerX < 90.f;
    bool planned = object.x != object.homeX || object.y != object.homeY;
    if (planned && !close) return true;
    if (real->m_isGroupDisabled && (close || object.switchedBy != 0)) return false;

    object.x = position.x;
    object.y = position.y;
    if (float rotation = real->getRotation(); std::abs(rotation - object.rotation) > 0.01f) {
        object.rotation = rotation;
        object.shape();
    }
    return true;
}

PlayLayer* createLayer(GJGameLevel* level, bool withoutObjects) {
    s_creating = true;
    auto layer = PlayLayer::create(level, withoutObjects);
    s_creating = false;
    return layer;
}

void forgetLayer(PlayLayer* layer) {
    auto gm = GameManager::sharedState();
    if (gm->m_playLayer == layer) gm->m_playLayer = nullptr;
    if (gm->m_gameLayer == layer) gm->m_gameLayer = nullptr;
}

}

// ---------------------------------------------------------------- setup

GameView* GameView::create(CCSize const& size, GJGameLevel* level) {
    auto ret = new GameView();
    if (ret->init(size, level)) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

GameView::~GameView() {
    this->shutdown();
}

GameView* GameView::forLayer(CCNode* layer) {
    if (!s_current || !layer) return nullptr;
    if (s_creating) return s_current;
    return layer == s_current->m_layer || layer == s_current->m_loadingLayer.data() ? s_current : nullptr;
}

bool GameView::init(CCSize const& size, GJGameLevel* level) {
    // Two levels can't run at once.
    if (s_current || !CCNode::init()) return false;
    s_current = this;

    m_level = copyLevel(level);
    this->setContentSize(size);
    this->setAnchorPoint({0.5f, 0.5f});
    this->setID("game-view"_spr);

    auto stencil = NineSlice::create("square02b_001.png");
    stencil->setContentSize(size);
    stencil->setAnchorPoint({0.f, 0.f});
    m_clip = CCClippingNode::create(stencil);
    m_clip->setAlphaThreshold(0.05f);
    m_clip->setContentSize(size);
    this->addChild(m_clip);

    this->scheduleUpdate();
    return true;
}

void GameView::onExit() {
    this->shutdown();
    CCNode::onExit();
}

void GameView::shutdown() {
    if (s_current != this) return;

    if (m_control) m_control->cancelled = true;
    m_solveTask.cancel();

    if (m_layer) {
        auto audio = FMODAudioEngine::sharedEngine();
        this->setPlaybackSpeed(1.f);
        audio->resumeAllAudio();
        audio->stopAllMusic(true);
        audio->stopAllEffects();

        forgetLayer(m_layer);
        m_layer = nullptr;
        // This can happen while the whole scene is going away, and changing
        // its children at that moment isn't safe.
        queueInMainThread([stage = std::move(m_stage)] {
            stage->removeFromParent();
            GameManager::sharedState()->fadeInMenuMusic();
        });
        m_stage = nullptr;
    }
    if (m_loadingLayer) {
        forgetLayer(m_loadingLayer);
        m_loadingLayer = nullptr;
        if (!FMODAudioEngine::sharedEngine()->isMusicPlaying(0)) GameManager::sharedState()->fadeInMenuMusic();
    }

    m_playing = false;
    m_state = State::Failed;
    s_current = nullptr;
}

// ---------------------------------------------------------------- loading

void GameView::update(float dt) {
    switch (m_state) {
        case State::Loading: this->updateLoading(); break;
        case State::Starting: this->updateStarting(); break;
        case State::Ready:
            this->takeControls();
            // Don't leap ahead after a lag spike.
            if (m_playing) this->advance(std::min(dt, 0.1f) * m_playbackSpeed);
            break;
        case State::Solving:
        case State::Failed: break;
    }
}

float GameView::getLoadProgress() const {
    if (m_state == State::Loading) return m_loadingLayer ? std::clamp(m_loadingLayer->m_loadingProgress, 0.f, 1.f) : 0.f;
    if (m_state == State::Solving) return m_control ? m_control->progress.load() : 0.f;
    return 1.f;
}

void GameView::updateLoading() {
    if (!m_loadingLayer) {
        // Give the popup a moment to appear, this can take a while.
        if (++m_waitedFrames < 3) return;
        m_waitedFrames = 0;

        // Creates the layer now and the objects bit by bit, like the play
        // button does.
        IconDisguise disguise(m_icons);
        m_loadingLayer = createLayer(m_level, true);
        if (m_loadingLayer && m_loadingLayer->m_objectStrings.empty() && !(m_loadingLayer->m_loadingProgress >= 1.f)) {
            forgetLayer(m_loadingLayer);
            m_loadingLayer = createLayer(m_level, false);
        }
        if (!m_loadingLayer) m_state = State::Failed;
        return;
    }

    auto before = m_loadingLayer->m_loadingProgress;
    auto start = std::chrono::steady_clock::now();
    while (m_loadingLayer->m_loadingProgress < 1.f && std::chrono::steady_clock::now() - start < LOADING_BUDGET) {
        m_loadingLayer->processCreateObjectsFromSetup();
    }
    if (m_loadingLayer->m_loadingProgress >= 1.f) return this->startSolving();

    m_waitedFrames = m_loadingLayer->m_loadingProgress > before ? 0 : m_waitedFrames + 1;
    if (m_waitedFrames > LOADING_PATIENCE) {
        log::warn("Level stopped loading at {}", m_loadingLayer->m_loadingProgress);
        m_state = State::Failed;
    }
}

void GameView::startSolving() {
    auto scan = scanLevel(m_loadingLayer);
    m_platformer = scan.platformer;
    m_length = std::max(scan.level.length, 1.f);
    m_waitedFrames = 0;

    if (m_platformer) {
        autoplay::applyTriggers(scan.level);
        m_run = autoplay::tour(scan.level);
        m_state = State::Starting;
        return;
    }

    m_state = State::Solving;
    m_control = std::make_shared<autoplay::Control>();
    m_solveTask.spawn(
        "Level Preview: autoplay",
        findRun(std::move(scan.level), m_control),
        [this](Solution solution) {
            m_run = std::move(solution.second);
            log::debug("Found a run with {} frames and {} clips", m_run.frames.size(), m_run.clips);
            m_pilot = std::make_unique<autoplay::Pilot>(std::move(solution.first), m_run, [this](autoplay::Object& object) {
                return refreshObject(m_layer, object);
            });
            m_state = State::Starting;
        }
    );
}

void GameView::updateStarting() {
    if (!m_layer) {
        auto scene = CCDirector::get()->getRunningScene();
        if (!scene) return;

        // The level has to be in the scene to run, and directly in it because
        // it expects to fill the window.
        m_stage = Stage::create();
        m_stage->setID("stage"_spr);
        scene->addChild(m_stage, -1000);

        m_layer = m_loadingLayer;
        m_stage->addChild(m_layer);
        m_loadingLayer = nullptr;
        this->takeControls();
        return;
    }

    // The game starts by itself a moment after the level appears.
    this->takeControls();
    if (!m_layer->m_started) {
        if (++m_waitedFrames < START_PATIENCE) return;
        IconDisguise disguise(m_icons);
        m_layer->startGame();
    }
    // Starting a level hides the mouse.
    PlatformToolbox::showCursor();
    m_state = State::Ready;
    this->showIcons(0.f);
    this->setPlaying(Mod::get()->getSettingValue<bool>("autoplay"));
}

// ---------------------------------------------------------------- playing

void GameView::takeControls() {
    // The view decides when the level moves on.
    m_layer->unscheduleUpdate();

    if (auto ui = m_layer->m_uiLayer) {
        ui->setVisible(false);
        ui->setTouchEnabled(false);
        ui->setKeypadEnabled(false);
        ui->setKeyboardEnabled(false);
    }
    for (CCNode* node : std::initializer_list<CCNode*>{
        m_layer->m_attemptLabel, m_layer->m_percentageLabel, m_layer->m_statusLabel,
        m_layer->m_infoLabel, m_layer->m_progressBar,
    }) {
        if (node) node->setVisible(false);
    }
    if (m_platformer) m_layer->m_player1->setVisible(false);
}

void GameView::advance(float seconds) {
    IconDisguise disguise(m_icons);
    while (seconds > 0.f && m_playing) {
        float step = std::min(seconds, MAX_STEP);
        seconds -= step;
        if (m_platformer) m_tourX += autoplay::speedValue(1) * step;
        m_layer->update(step);
        this->takeControls();
        if (this->getPlayerX() >= m_length) this->onFinished();
    }
    m_needsPicture = true;
}

void GameView::setHolding(bool holding) {
    if (m_holding == holding) return;
    m_holding = holding;
    m_layer->handleButton(holding, JUMP_BUTTON, true);
    if (m_layer->m_levelSettings->m_twoPlayerMode) m_layer->handleButton(holding, JUMP_BUTTON, false);
}

void GameView::onTick() {
    if (m_state != State::Ready || m_run.empty()) return;
    auto player = m_layer->m_player1;

    if (m_platformer) {
        player->m_yVelocity = 0.0;
        player->setPosition({m_tourX, m_run.at(m_tourX).y});
        return;
    }
    // The run only knows how to go right. Let the game handle the rest.
    if (!m_pilot || player->m_isGoingLeft || player->m_isSideways) return this->setHolding(false);

    // Like a real macro, this only presses the button. The game does all of
    // the moving, so what's on screen is what the level really does.
    auto move = m_pilot->decide(readPlayer(m_layer, m_holding));
    this->setHolding(move.hold);
    if (move.pulled) {
        player->m_yVelocity = move.velocity / VELOCITY_UNIT;
        player->setPosition({player->getPositionX(), move.y});
        if (auto twin = m_layer->m_player2; twin && m_layer->m_gameState.m_isDualMode) {
            twin->m_yVelocity = move.twinVelocity / VELOCITY_UNIT;
            twin->setPosition({twin->getPositionX(), move.twinY});
        }
    }
}

void GameView::onFinished() {
    if (m_finished || m_state != State::Ready) return;
    m_finished = true;
    this->setPlaying(false);
}

void GameView::setPlaying(bool playing) {
    if (m_state != State::Ready) return;
    if (playing && m_finished) this->seek(0.f);
    m_playing = playing;

    auto audio = FMODAudioEngine::sharedEngine();
    if (playing) audio->resumeAllAudio();
    else audio->pauseAllAudio();
}

void GameView::setPlaybackSpeed(float speed) {
    m_playbackSpeed = speed;
    auto audio = FMODAudioEngine::sharedEngine();
    if (audio->m_backgroundMusicChannel) audio->m_backgroundMusicChannel->setPitch(speed);
    if (audio->m_globalChannel) audio->m_globalChannel->setPitch(speed);
}

float GameView::getPlayerX() const {
    if (!m_layer) return 0.f;
    return m_platformer ? m_tourX : m_layer->m_player1->getPositionX();
}

float GameView::getProgress() const {
    if (m_finished) return 1.f;
    return std::clamp(this->getPlayerX() / m_length, 0.f, 1.f);
}

void GameView::seek(float progress) {
    if (m_state != State::Ready) return;
    auto start = std::chrono::steady_clock::now();
    IconDisguise disguise(m_icons);

    this->setHolding(false);
    m_finished = false;
    // The very end would finish right away.
    float x = std::clamp(progress, 0.f, 0.995f) * m_length;
    m_tourX = x;

    // Start positions make the game set up everything the way it would be at
    // that point, music included.
    StartPosObject* startPos = nullptr;
    if (x > 1.f) {
        auto frame = m_run.at(x);
        if (m_run.empty()) frame.y = m_layer->m_player1->getPositionY();
        startPos = m_layer->createLiveStartPosObject();
        startPos->setStartPos({x, frame.y});

        auto settings = startPos->m_startSettings;
        settings->m_startMode = m_platformer ? 0 : static_cast<int>(frame.mode);
        settings->m_startSpeed = toGameSpeed(frame.speed);
        settings->m_startMini = frame.mini;
        settings->m_startDual = frame.dual;
        settings->m_isFlipped = frame.flipped;
        settings->m_mirrorMode = false;
        settings->m_reverseGameplay = false;
        settings->m_rotateGameplay = false;
        settings->m_yVelocity = frame.velocity / VELOCITY_UNIT;
    }
    m_layer->switchToStartPosObject(startPos);

    // A few steps so that the camera and everything around it settles.
    for (int i = 0; i < 4; i++) m_layer->update(MAX_STEP);
    if (std::abs(this->getPlayerX() - x) > SEEK_TOLERANCE) {
        log::warn("Jumped to {} instead of {}, fast forwarding", this->getPlayerX(), x);
        this->fastForward(x);
    }
    this->takeControls();
    PlatformToolbox::showCursor();

    // Starting the music again also unpauses it.
    this->setPlaybackSpeed(m_playbackSpeed);
    if (!m_playing) FMODAudioEngine::sharedEngine()->pauseAllAudio();
    m_needsPicture = true;

    m_seekCost = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
}

// The slow way of getting somewhere, in case jumping didn't work.
void GameView::fastForward(float x) {
    if (this->getPlayerX() > x) m_layer->switchToStartPosObject(nullptr);
    auto start = std::chrono::steady_clock::now();
    while (this->getPlayerX() < x && !m_finished && std::chrono::steady_clock::now() - start < FAST_FORWARD_BUDGET) {
        m_layer->update(MAX_STEP);
    }
}

void GameView::setIcons(IconSet icons) {
    if (icons == m_icons) return;
    m_icons = icons;
    if (m_state == State::Ready) this->showIcons(this->getProgress());
}

void GameView::showIcons(float progress) {
    // There's no player to look at.
    if (m_platformer) return this->seek(progress);
    auto players = {m_layer->m_player1, m_layer->m_player2};
    // These two are only made once. Everything else gets picked again whenever
    // the player changes into it.
    for (auto player : players) {
        if (!player) continue;
        player->updatePlayerRobotFrame(m_icons.robot);
        player->updatePlayerSpiderFrame(m_icons.spider);
    }
    // Starting again from here makes the player change into what it is now.
    this->seek(progress);
    for (auto player : players) m_icons.applyTo(player, player == m_layer->m_player2);
}

void GameView::skipSeconds(float seconds) {
    if (m_state != State::Ready) return;
    float x = this->getPlayerX();
    int speed = m_run.empty() ? 1 : m_run.at(x).speed;
    this->seek((x + seconds * autoplay::speedValue(speed)) / m_length);
}

// ---------------------------------------------------------------- picture

void GameView::zoomBy(float factor) {
    m_zoom = std::clamp(m_zoom * factor, 1.f, MAX_ZOOM);
    m_needsPicture = true;
}

void GameView::resetZoom() {
    m_zoom = 1.f;
    m_needsPicture = true;
}

void GameView::visit() {
    if (this->isVisible() && m_state == State::Ready && m_needsPicture) this->updatePicture();
    CCNode::visit();
}

void GameView::updatePicture() {
    // While paused the last picture stays up.
    m_needsPicture = m_playing;
    if (!m_capture.draw(m_layer)) return;

    auto sprite = m_capture.getSprite();
    if (!sprite->getParent()) m_clip->addChild(sprite);

    auto size = this->getContentSize();
    sprite->setScale(size.width / sprite->getContentWidth() * m_zoom);

    // Zooming in keeps the player in view, without showing past the edges.
    auto window = CCDirector::get()->getWinSize();
    auto player = m_layer->m_objectLayer->convertToWorldSpace(m_layer->m_player1->getPosition());
    auto offset = [this](float position, float windowLength, float length) {
        float limit = length * (m_zoom - 1.f) / 2.f;
        return std::clamp((position / windowLength - 0.5f) * length * m_zoom, -limit, limit);
    };
    sprite->setPosition({
        size.width / 2.f - offset(player.x, window.width, size.width),
        size.height / 2.f - offset(player.y, window.height, size.height),
    });
}
