#pragma once

#include <Geode/Geode.hpp>
#include <Geode/ui/NineSlice.hpp>

// A progress bar that can be clicked anywhere or dragged. Goes from 0 to 1.
class SeekBar : public cocos2d::CCLayer {
public:
    using Callback = geode::Function<void(float value, bool released)>;

    static SeekBar* create(float width, Callback callback);

    // Ignored while the bar is being dragged.
    void setValue(float value);
    float getValue() const { return m_value; }
    bool isDragging() const { return m_dragging; }

protected:
    bool init(float width, Callback callback);
    void refresh();
    void moveTo(cocos2d::CCTouch* touch);

    void registerWithTouchDispatcher() override;
    bool ccTouchBegan(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchMoved(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchEnded(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;
    void ccTouchCancelled(cocos2d::CCTouch* touch, cocos2d::CCEvent* event) override;

    Callback m_callback;
    geode::NineSlice* m_fill = nullptr;
    cocos2d::CCSprite* m_thumb = nullptr;
    float m_value = 0.f;
    bool m_dragging = false;
};
