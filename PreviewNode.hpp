#pragma once

#include "LevelData.hpp"
#include "ObjectBlueprints.hpp"

#include <Geode/Geode.hpp>
#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace preview {

// A window into a level. Scrolls along at the speed the level is played at and
// only keeps the sprites around that are currently in view.
class PreviewNode : public cocos2d::CCLayer {
public:
    static PreviewNode* create(cocos2d::CCSize const& size, std::shared_ptr<LevelData> level);

    bool isPlaying() const { return m_playing; }
    void setPlaying(bool playing);
    void togglePlaying() { this->setPlaying(!m_playing); }
    void setPlaybackSpeed(float speed) { m_playbackSpeed = speed; }

    // 0 to 1
    float getProgress() const;
    void setProgress(float progress);
    void skipSeconds(float seconds);

    void zoomBy(float factor);
    void resetView();

    // Called every frame the position or the playing state may have changed.
    void setUpdateCallback(geode::Function<void()> callback) { m_onUpdate = std::move(callback); }

protected:
    struct ActivePart {
        cocos2d::CCSprite* sprite;
        ColorRole role;
        float opacity;
    };
    struct ActiveObject {
        std::vector<ActivePart> parts;
        cocos2d::CCLabelBMFont* label = nullptr;
    };
    struct CachedColor {
        uint32_t frame = 0;
        ColorState state;
    };
    // z layer, additive blending, texture
    using BatchKey = std::tuple<int, bool, cocos2d::CCTexture2D*>;

    bool init(cocos2d::CCSize const& size, std::shared_ptr<LevelData> level);
    void update(float dt) override;

    void setupBackground();
    void setupGround();
    void updateBackground();
    void updateObjects();
    void updateColors();

    void showObject(uint32_t index, ObjectData const& object, Blueprint const& blueprint);
    void hideObject(ActiveObject& object);
    void hideAllObjects();

    cocos2d::CCNode* getLayerNode(int zLayer);
    cocos2d::CCSpriteBatchNode* getBatch(int zLayer, bool blending, cocos2d::CCTexture2D* texture);

    ColorState const& getChannel(int channel);
    ColorState getColor(ObjectData const& object, Blueprint const& blueprint, ColorRole role);

    float getScaleFactor() const;
    cocos2d::CCRect getView() const;

    void registerWithTouchDispatcher() override;
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    bool scrollWheel(float y, float x) override;

    std::shared_ptr<LevelData> m_level;
    BlueprintCache m_blueprints;
    geode::Function<void()> m_onUpdate;

    cocos2d::CCNode* m_backgroundNode = nullptr;
    cocos2d::CCLayerColor* m_backgroundFill = nullptr;
    std::vector<cocos2d::CCSprite*> m_backgroundTiles;
    cocos2d::CCNode* m_world = nullptr;
    cocos2d::CCNode* m_groundNode = nullptr;
    cocos2d::CCLayerColor* m_groundFill = nullptr;
    cocos2d::CCLayerColor* m_groundLine = nullptr;
    std::vector<cocos2d::CCSprite*> m_groundTiles;

    std::map<int, cocos2d::CCNode*> m_layers;
    std::map<BatchKey, cocos2d::CCSpriteBatchNode*> m_batches;
    std::unordered_map<uint32_t, ActiveObject> m_active;
    std::vector<CachedColor> m_colorCache;
    uint32_t m_frame = 0;

    double m_time = 0.0;
    double m_endTime = 0.0;
    float m_playbackSpeed = 1.f;
    bool m_playing = false;

    float m_zoom = 1.f;
    float m_offsetY = 0.f;
    bool m_dragging = false;
    float m_dragDistance = 0.f;

    size_t m_maxObjects = 4000;
    bool m_hideDecorations = false;
    std::string m_font = "bigFont.fnt";
};

}
