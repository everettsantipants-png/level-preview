#pragma once

#include "Autoplay.hpp"
#include "GameCapture.hpp"
#include "Icons.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/utils/async.hpp>
#include <chrono>
#include <memory>

// Runs a real level inside of a small view and plays it by itself.
//
// The level runs on a copy, and the hooks in PreviewHooks.cpp keep the game
// from counting any of it as the player's own attempts.
class GameView : public cocos2d::CCNode {
public:
    enum class State {
        Loading,   // the game is creating the objects
        Solving,   // the autoplayer is looking for a way through
        Starting,  // waiting for the game to begin
        Ready,
        Failed,
    };

    static GameView* create(cocos2d::CCSize const& size, GJGameLevel* level);
    ~GameView() override;

    State getState() const { return m_state; }
    // 0 to 1, while loading or solving
    float getLoadProgress() const;
    // How many obstacles the autoplayer couldn't get around.
    int getClips() const { return m_run.clips; }
    bool isPlatformer() const { return m_platformer; }

    // What the player in the preview looks like.
    void setIcons(IconSet icons);
    IconSet const& getIcons() const { return m_icons; }

    bool isPlaying() const { return m_playing; }
    void setPlaying(bool playing);
    void setPlaybackSpeed(float speed);

    // 0 to 1
    float getProgress() const;
    void seek(float progress);
    void skipSeconds(float seconds);
    // How long the last jump took, in seconds.
    float getSeekCost() const { return m_seekCost; }

    void zoomBy(float factor);
    void resetZoom();

    // For the hooks.
    static GameView* forLayer(cocos2d::CCNode* layer);
    void onTick();
    void onFinished();

    void visit() override;
    void onExit() override;

protected:
    bool init(cocos2d::CCSize const& size, GJGameLevel* level);
    void update(float dt) override;

    void updateLoading();
    void startSolving();
    void updateStarting();
    void advance(float seconds);
    void fastForward(float x);
    void shutdown();

    void takeControls();
    void showIcons(float progress);
    void setHolding(bool holding);
    float getPlayerX() const;
    void updatePicture();

    geode::Ref<GJGameLevel> m_level;
    PlayLayer* m_layer = nullptr;                 // owned by the stage
    geode::Ref<cocos2d::CCNode> m_stage;          // keeps the level running without showing it
    geode::Ref<PlayLayer> m_loadingLayer;         // until it's on the stage
    GameCapture m_capture;
    cocos2d::CCClippingNode* m_clip = nullptr;

    State m_state = State::Loading;
    int m_waitedFrames = 0;

    std::shared_ptr<autoplay::Control> m_control;
    geode::async::TaskHolder<std::pair<autoplay::Level, autoplay::Run>> m_solveTask;
    autoplay::Run m_run;
    std::unique_ptr<autoplay::Pilot> m_pilot;     // follows m_run
    float m_length = 1.f;
    bool m_platformer = false;
    IconSet m_icons = IconSet::ofPlayer();

    bool m_playing = false;
    bool m_finished = false;
    bool m_holding = false;
    bool m_needsPicture = true;
    float m_playbackSpeed = 1.f;
    float m_seekCost = 0.f;
    float m_tourX = 0.f;  // platformer levels are moved through at a steady pace
    float m_zoom = 1.f;
};
