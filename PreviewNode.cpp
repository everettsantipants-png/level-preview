#include "PreviewNode.hpp"

#include <Geode/binding/GameManager.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <algorithm>
#include <cmath>

using namespace geode::prelude;

namespace preview {

namespace {

// The game always shows 320 units of height.
constexpr float VIEW_HEIGHT = 320.f;
// How much of the ground is visible when the camera is as low as it goes.
constexpr float GROUND_VISIBLE = 90.f;
// Where the player would be on screen, from the left.
constexpr float PLAYER_POSITION = 0.37f;

constexpr float MIN_ZOOM = 0.4f;
constexpr float MAX_ZOOM = 4.f;

// Creating sprites in bursts causes stutters, so spread them over frames.
constexpr int SPAWNS_PER_FRAME = 600;
// A batch node can't index more sprites than this.
constexpr unsigned int BATCH_LIMIT = 16000;
// How far outside of the view to look for objects that might reach into it.
constexpr float SEARCH_MARGIN = 500.f;

constexpr int TEXT_OBJECT = 914;

// Between the bottom layers (up to 3) and the top layers (from 5).
constexpr int GROUND_LAYER = 4;

ccColor3B toCocos(Color color) {
    return {color.r, color.g, color.b};
}

Color fromCocos(ccColor3B color) {
    return {color.r, color.g, color.b};
}

GLubyte toByte(float opacity) {
    return static_cast<GLubyte>(std::lround(std::clamp(opacity, 0.f, 1.f) * 255.f));
}

template <class Node>
void applyColor(Node* node, ColorState const& state, float opacity) {
    // Changing a color rebuilds the sprite's vertices, so skip it if possible.
    auto color = toCocos(state.color);
    if (node->getColor() != color) node->setColor(color);
    auto alpha = toByte(state.opacity * opacity);
    if (node->getOpacity() != alpha) node->setOpacity(alpha);
}

bool isInView(ObjectData const& object, CCRect const& view) {
    float reach = 90.f * std::max({1.f, std::abs(object.scaleX), std::abs(object.scaleY)});
    return object.x > view.getMinX() - reach && object.x < view.getMaxX() + reach
        && object.y > view.getMinY() - reach && object.y < view.getMaxY() + reach;
}

Blueprint const& textBlueprint() {
    static Blueprint const blueprint{
        .mainColor = 1,
        .zLayer = static_cast<int>(ZLayer::T1),
        .zOrder = 1,
        .decoration = true,
    };
    return blueprint;
}

}

PreviewNode* PreviewNode::create(CCSize const& size, std::shared_ptr<LevelData> level) {
    auto ret = new PreviewNode();
    if (ret->init(size, std::move(level))) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

bool PreviewNode::init(CCSize const& size, std::shared_ptr<LevelData> level) {
    if (!level || !CCLayer::init()) return false;

    m_level = std::move(level);
    m_endTime = m_level->speed.timeAt(m_level->length);
    m_colorCache.resize(channel::Count);

    auto mod = Mod::get();
    m_zoom = static_cast<float>(mod->getSettingValue<double>("default-zoom"));
    m_maxObjects = static_cast<size_t>(mod->getSettingValue<int64_t>("max-objects"));
    m_hideDecorations = mod->getSettingValue<bool>("hide-decorations");

    auto gm = GameManager::sharedState();
    m_font = gm->getFontFile(m_level->font);
    m_level->colors.setPlayerColors(
        fromCocos(gm->colorForIdx(gm->getPlayerColor())),
        fromCocos(gm->colorForIdx(gm->getPlayerColor2()))
    );

    this->setContentSize(size);
    this->ignoreAnchorPointForPosition(false);
    this->setAnchorPoint({0.5f, 0.5f});
    this->setID("preview"_spr);

    auto stencil = NineSlice::create("square02b_001.png");
    stencil->setContentSize(size);
    stencil->setAnchorPoint({0.f, 0.f});

    auto clip = CCClippingNode::create(stencil);
    clip->setAlphaThreshold(0.05f);
    clip->setContentSize(size);
    this->addChild(clip);

    m_backgroundNode = CCNode::create();
    clip->addChild(m_backgroundNode, 0);
    m_world = CCNode::create();
    clip->addChild(m_world, 1);

    this->setupBackground();
    this->setupGround();

    this->setTouchEnabled(true);
    this->setMouseEnabled(true);
    this->scheduleUpdate();

    // Draw the first frame right away instead of flashing an empty box.
    this->update(0.f);
    return true;
}

void PreviewNode::setupBackground() {
    auto size = this->getContentSize();
    m_backgroundFill = CCLayerColor::create({0, 0, 0, 255}, size.width, size.height);
    m_backgroundNode->addChild(m_backgroundFill, -1);

    std::string file = GameManager::sharedState()->getBGTexture(m_level->background);
    auto first = CCSprite::create(file.c_str());
    if (!first) return;

    float scale = size.height * 1.2f / first->getContentHeight();
    float width = first->getContentWidth() * scale;
    auto count = static_cast<int>(std::ceil(size.width / width)) + 1;
    for (int i = 0; i < count; i++) {
        auto tile = i == 0 ? first : CCSprite::create(file.c_str());
        if (!tile) break;
        tile->setAnchorPoint({0.f, 0.f});
        // A hair wider than needed so no seams show between tiles.
        tile->setScaleX(scale * 1.002f);
        tile->setScaleY(scale);
        m_backgroundNode->addChild(tile);
        m_backgroundTiles.push_back(tile);
    }
}

void PreviewNode::setupGround() {
    m_groundNode = CCNode::create();
    m_world->addChild(m_groundNode, GROUND_LAYER);

    m_groundFill = CCLayerColor::create({0, 0, 0, 255});
    m_groundNode->addChild(m_groundFill, -1);
    m_groundLine = CCLayerColor::create({255, 255, 255, 255});
    m_groundNode->addChild(m_groundLine, 1);

    std::string file = GameManager::sharedState()->getGTexture(m_level->ground);
    auto first = CCSprite::create(file.c_str());
    if (!first) return;

    // Enough tiles for the widest view possible.
    float widest = this->getContentWidth() / (this->getContentHeight() / VIEW_HEIGHT * MIN_ZOOM);
    auto count = static_cast<int>(std::ceil(widest / first->getContentWidth())) + 1;
    for (int i = 0; i < count; i++) {
        auto tile = i == 0 ? first : CCSprite::create(file.c_str());
        if (!tile) break;
        tile->setAnchorPoint({0.f, 1.f});
        m_groundNode->addChild(tile);
        m_groundTiles.push_back(tile);
    }
}

// ---------------------------------------------------------------- playback

void PreviewNode::setPlaying(bool playing) {
    // Pressing play at the very end starts over.
    if (playing && m_time >= m_endTime) m_time = 0.0;
    m_playing = playing;
}

float PreviewNode::getProgress() const {
    return std::clamp(m_level->speed.xAt(m_time) / m_level->length, 0.f, 1.f);
}

void PreviewNode::setProgress(float progress) {
    m_time = m_level->speed.timeAt(std::clamp(progress, 0.f, 1.f) * m_level->length);
}

void PreviewNode::skipSeconds(float seconds) {
    m_time = std::clamp(m_time + seconds, 0.0, m_endTime);
}

void PreviewNode::zoomBy(float factor) {
    m_zoom = std::clamp(m_zoom * factor, MIN_ZOOM, MAX_ZOOM);
}

void PreviewNode::resetView() {
    m_zoom = static_cast<float>(Mod::get()->getSettingValue<double>("default-zoom"));
    m_offsetY = 0.f;
}

void PreviewNode::update(float dt) {
    m_frame++;

    if (m_playing && !m_dragging) {
        // Don't leap ahead after a lag spike.
        m_time += std::min(dt, 0.1f) * m_playbackSpeed;
        if (m_time >= m_endTime) {
            m_time = m_endTime;
            m_playing = false;
        }
    }

    auto view = this->getView();
    auto scale = this->getScaleFactor();
    m_world->setScale(scale);
    m_world->setPosition(view.origin * -scale);

    this->updateBackground();
    this->updateObjects();
    this->updateColors();

    if (m_onUpdate) m_onUpdate();
}

float PreviewNode::getScaleFactor() const {
    return m_obContentSize.height / VIEW_HEIGHT * m_zoom;
}

CCRect PreviewNode::getView() const {
    auto scale = this->getScaleFactor();
    auto width = m_obContentSize.width / scale;
    auto height = m_obContentSize.height / scale;

    auto playerX = m_level->speed.xAt(m_time);
    auto bottom = m_level->camera.centerAt(playerX) - height / 2.f;
    bottom = std::max(bottom, -GROUND_VISIBLE) + m_offsetY;
    return {playerX - width * PLAYER_POSITION, bottom, width, height};
}

// ---------------------------------------------------------------- drawing

void PreviewNode::updateBackground() {
    auto view = this->getView();

    auto background = toCocos(this->getChannel(channel::Background).color);
    m_backgroundFill->setColor(background);
    if (!m_backgroundTiles.empty()) {
        float width = m_backgroundTiles.front()->getScaledContentWidth() / 1.002f;
        // The background is far away, so it moves slower than the level.
        float offset = std::fmod(view.getMinX() * this->getScaleFactor() * 0.1f, width);
        if (offset < 0.f) offset += width;
        for (size_t i = 0; i < m_backgroundTiles.size(); i++) {
            m_backgroundTiles[i]->setPosition({static_cast<float>(i) * width - offset, 0.f});
            m_backgroundTiles[i]->setColor(background);
        }
    }

    bool groundVisible = view.getMinY() < 0.f;
    m_groundNode->setVisible(groundVisible);
    if (!groundVisible) return;

    auto ground = this->getChannel(channel::Ground).color;
    m_groundFill->setColor(toCocos(mix(ground, {0, 0, 0}, 0.4f)));
    m_groundFill->setPosition(view.origin);
    m_groundFill->setContentSize({view.size.width, -view.getMinY()});

    m_groundLine->setColor(toCocos(this->getChannel(channel::Line).color));
    m_groundLine->setPosition({view.getMinX(), -0.5f});
    m_groundLine->setContentSize({view.size.width, 1.f});

    if (!m_groundTiles.empty()) {
        float width = m_groundTiles.front()->getContentWidth();
        float start = std::floor(view.getMinX() / width) * width;
        for (size_t i = 0; i < m_groundTiles.size(); i++) {
            m_groundTiles[i]->setPosition({start + static_cast<float>(i) * width, 0.f});
            m_groundTiles[i]->setColor(toCocos(ground));
        }
    }
}

void PreviewNode::updateObjects() {
    auto const& objects = m_level->objects;
    auto view = this->getView();

    size_t gone = 0;
    for (auto const& [index, _] : m_active) {
        if (!isInView(objects[index], view)) gone++;
    }
    if (gone > 0 && gone == m_active.size()) {
        // Jumped somewhere else. Clearing whole batches is much faster than
        // removing their sprites one by one.
        this->hideAllObjects();
    }
    else if (gone > 0) {
        std::erase_if(m_active, [&](auto& entry) {
            if (isInView(objects[entry.first], view)) return false;
            this->hideObject(entry.second);
            return true;
        });
    }

    auto first = std::lower_bound(
        objects.begin(), objects.end(), view.getMinX() - SEARCH_MARGIN,
        [](ObjectData const& object, float x) { return object.x < x; }
    );
    int spawned = 0;
    for (auto it = first; it != objects.end() && it->x < view.getMaxX() + SEARCH_MARGIN; ++it) {
        if (spawned >= SPAWNS_PER_FRAME || m_active.size() >= m_maxObjects) break;
        if (it->hidden || !isInView(*it, view)) continue;

        auto index = static_cast<uint32_t>(it - objects.begin());
        if (m_active.contains(index)) continue;

        auto blueprint = it->id == TEXT_OBJECT ? &textBlueprint() : m_blueprints.get(it->id);
        if (!blueprint || (m_hideDecorations && blueprint->decoration)) continue;

        this->showObject(index, *it, *blueprint);
        spawned++;
    }
}

void PreviewNode::updateColors() {
    for (auto& [index, active] : m_active) {
        auto const& object = m_level->objects[index];
        if (active.label) {
            applyColor(active.label, this->getColor(object, textBlueprint(), ColorRole::Main), 1.f);
            continue;
        }
        auto blueprint = m_blueprints.get(object.id);
        if (!blueprint) continue;
        for (auto const& part : active.parts) {
            applyColor(part.sprite, this->getColor(object, *blueprint, part.role), part.opacity);
        }
    }
}

void PreviewNode::showObject(uint32_t index, ObjectData const& object, Blueprint const& blueprint) {
    int zLayer = object.zLayer != 0 ? object.zLayer : blueprint.zLayer;
    int zOrder = object.zOrder != 0 ? object.zOrder : blueprint.zOrder;
    ActiveObject active;

    if (object.id == TEXT_OBJECT) {
        if (object.text < 0) return;
        auto const& text = m_level->texts[static_cast<size_t>(object.text)];
        auto label = CCLabelBMFont::create(text.c_str(), m_font.c_str());
        if (!label) return;

        auto placement = place(object, {});
        label->setPosition({placement.x, placement.y});
        label->setRotationX(placement.rotationX);
        label->setRotationY(placement.rotationY);
        label->setScaleX(placement.scaleX);
        label->setScaleY(placement.scaleY);
        auto color = this->getColor(object, blueprint, ColorRole::Main);
        applyColor(label, color, 1.f);
        if (color.blending) label->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
        this->getLayerNode(zLayer)->addChild(label, 1);
        active.label = label;
        m_active.emplace(index, std::move(active));
        return;
    }

    active.parts.reserve(blueprint.parts.size());
    for (auto const& part : blueprint.parts) {
        auto color = this->getColor(object, blueprint, part.role);
        auto batch = this->getBatch(zLayer, color.blending, part.frame->getTexture());
        if (!batch || batch->getChildrenCount() >= BATCH_LIMIT) continue;

        auto sprite = CCSprite::createWithSpriteFrame(part.frame);
        if (!sprite) continue;

        auto placement = place(object, part.placement);
        sprite->setPosition({placement.x, placement.y});
        sprite->setRotationX(placement.rotationX);
        sprite->setRotationY(placement.rotationY);
        sprite->setScaleX(placement.scaleX);
        sprite->setScaleY(placement.scaleY);
        applyColor(sprite, color, part.opacity);

        // Leave room between objects for the parts of each object.
        batch->addChild(sprite, zOrder * 8 + std::clamp(part.zOrder, -3, 3));
        active.parts.push_back({sprite, part.role, part.opacity});
    }
    // Even an object without parts is remembered, so it isn't tried again
    // every frame.
    m_active.emplace(index, std::move(active));
}

void PreviewNode::hideObject(ActiveObject& object) {
    for (auto const& part : object.parts) {
        part.sprite->removeFromParentAndCleanup(true);
    }
    object.parts.clear();
    if (object.label) {
        object.label->removeFromParentAndCleanup(true);
        object.label = nullptr;
    }
}

void PreviewNode::hideAllObjects() {
    for (auto& [_, active] : m_active) {
        if (active.label) active.label->removeFromParentAndCleanup(true);
    }
    m_active.clear();
    for (auto const& [_, batch] : m_batches) {
        batch->removeAllChildrenWithCleanup(true);
    }
}

CCNode* PreviewNode::getLayerNode(int zLayer) {
    auto& node = m_layers[zLayer];
    if (!node) {
        node = CCNode::create();
        m_world->addChild(node, zLayer);
    }
    return node;
}

CCSpriteBatchNode* PreviewNode::getBatch(int zLayer, bool blending, CCTexture2D* texture) {
    if (!texture) return nullptr;

    auto& batch = m_batches[{zLayer, blending, texture}];
    if (!batch) {
        batch = CCSpriteBatchNode::createWithTexture(texture, 128);
        if (blending) batch->setBlendFunc({GL_SRC_ALPHA, GL_ONE});
        this->getLayerNode(zLayer)->addChild(batch, blending ? -1 : 0);
    }
    return batch;
}

// ---------------------------------------------------------------- colors

ColorState const& PreviewNode::getChannel(int id) {
    static ColorState const white{};
    if (id <= 0 || id >= channel::Count) return white;

    // Many objects share a channel, so work each one out once per frame.
    auto& cached = m_colorCache[static_cast<size_t>(id)];
    if (cached.frame != m_frame) {
        cached.frame = m_frame;
        cached.state = m_level->colors.evaluate(id, m_time);
    }
    return cached.state;
}

ColorState PreviewNode::getColor(ObjectData const& object, Blueprint const& blueprint, ColorRole role) {
    if (role == ColorRole::Black) return {.color = {0, 0, 0}};

    int main = object.mainColor != 0 ? object.mainColor : blueprint.mainColor;
    int detail = object.detailColor != 0 ? object.detailColor : blueprint.detailColor;
    if (object.legacyColor != 0) {
        main = blueprint.detailColor != 0 ? blueprint.mainColor : object.legacyColor;
        detail = object.legacyColor;
    }

    auto withHSV = [&](ColorState state, int hsv) {
        if (hsv >= 0) state.color = applyHSV(state.color, m_level->hsvs[static_cast<size_t>(hsv)]);
        return state;
    };

    auto mainColor = withHSV(this->getChannel(main), object.mainHSV);
    if (role == ColorRole::Main) return mainColor;

    // "Lighter" isn't a real channel, it's a paler version of the main color.
    if (detail == channel::Lighter) {
        mainColor.color = applyHSV(mainColor.color, {0.f, -0.2f, 0.2f, true, true});
        return withHSV(mainColor, object.detailHSV);
    }
    return withHSV(this->getChannel(detail), object.detailHSV);
}

// ---------------------------------------------------------------- input

void PreviewNode::registerWithTouchDispatcher() {
    CCTouchDispatcher::get()->addTargetedDelegate(this, -500, true);
}

bool PreviewNode::ccTouchBegan(CCTouch* touch, CCEvent*) {
    auto point = this->convertTouchToNodeSpace(touch);
    if (!nodeIsVisible(this) || !CCRect{CCPointZero, this->getContentSize()}.containsPoint(point)) {
        return false;
    }
    m_dragging = true;
    m_dragDistance = 0.f;
    return true;
}

void PreviewNode::ccTouchMoved(CCTouch* touch, CCEvent*) {
    auto delta = touch->getDelta();
    m_dragDistance += std::abs(delta.x) + std::abs(delta.y);

    auto scale = this->getScaleFactor();
    auto x = m_level->speed.xAt(m_time) - delta.x / scale;
    m_time = std::clamp(m_level->speed.timeAt(x), 0.0, m_endTime);
    m_offsetY -= delta.y / scale;
}

void PreviewNode::ccTouchEnded(CCTouch*, CCEvent*) {
    m_dragging = false;
    // A click that didn't move anything pauses or resumes.
    if (m_dragDistance < 3.f) this->togglePlaying();
}

void PreviewNode::ccTouchCancelled(CCTouch*, CCEvent*) {
    m_dragging = false;
}

bool PreviewNode::scrollWheel(float y, float) {
    auto point = this->convertToNodeSpace(getMousePos());
    if (!nodeIsVisible(this) || !CCRect{CCPointZero, this->getContentSize()}.containsPoint(point)) {
        return false;
    }
    this->zoomBy(y > 0.f ? 1.f / 1.1f : 1.1f);
    return true;
}

}
