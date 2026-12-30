#include "SeekBar.hpp"

#include <algorithm>

using namespace geode::prelude;

namespace {

constexpr float HEIGHT = 8.f;
// How far above and below the bar still counts as touching it.
constexpr float TOUCH_MARGIN = 8.f;

}

SeekBar* SeekBar::create(float width, Callback callback) {
    auto ret = new SeekBar();
    if (ret->init(width, std::move(callback))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool SeekBar::init(float width, Callback callback) {
    if (!CCLayer::init()) return false;
    m_callback = std::move(callback);

    this->ignoreAnchorPointForPosition(false);
    this->setAnchorPoint({0.5f, 0.5f});
    this->setContentSize({width, HEIGHT});

    auto groove = NineSlice::create("seek-groove.png"_spr);
    groove->setContentSize({width, HEIGHT});
    groove->setPosition({width / 2.f, HEIGHT / 2.f});
    this->addChild(groove);

    m_fill = NineSlice::create("seek-fill.png"_spr);
    m_fill->setAnchorPoint({0.f, 0.5f});
    m_fill->setPosition({0.f, HEIGHT / 2.f});
    this->addChild(m_fill);

    m_thumb = CCSprite::create("seek-thumb.png"_spr);
    this->addChild(m_thumb);

    this->setTouchEnabled(true);
    this->refresh();
    return true;
}

void SeekBar::setValue(float value) {
    if (m_dragging) return;
    m_value = std::clamp(value, 0.f, 1.f);
    this->refresh();
}

void SeekBar::refresh() {
    float x = this->getContentWidth() * m_value;
    m_thumb->setPosition({x, HEIGHT / 2.f});
    // Too short to be drawn with round ends, and hidden by the thumb anyway.
    m_fill->setVisible(x >= HEIGHT);
    m_fill->setContentSize({std::max(x, HEIGHT), HEIGHT});
}

void SeekBar::moveTo(CCTouch* touch) {
    m_value = std::clamp(this->convertTouchToNodeSpace(touch).x / this->getContentWidth(), 0.f, 1.f);
    this->refresh();
}

void SeekBar::registerWithTouchDispatcher() {
    CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);
}

bool SeekBar::ccTouchBegan(CCTouch* touch, CCEvent*) {
    auto size = this->getContentSize();
    CCRect area{-TOUCH_MARGIN, -TOUCH_MARGIN, size.width + TOUCH_MARGIN * 2.f, size.height + TOUCH_MARGIN * 2.f};
    if (!nodeIsVisible(this) || !area.containsPoint(this->convertTouchToNodeSpace(touch))) return false;

    m_dragging = true;
    this->moveTo(touch);
    m_callback(m_value, false);
    return true;
}

void SeekBar::ccTouchMoved(CCTouch* touch, CCEvent*) {
    this->moveTo(touch);
    m_callback(m_value, false);
}

void SeekBar::ccTouchEnded(CCTouch* touch, CCEvent*) {
    this->moveTo(touch);
    m_dragging = false;
    m_callback(m_value, true);
}

void SeekBar::ccTouchCancelled(CCTouch*, CCEvent*) {
    m_dragging = false;
    m_callback(m_value, true);
}
