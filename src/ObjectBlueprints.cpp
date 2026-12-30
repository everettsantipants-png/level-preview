#include "ObjectBlueprints.hpp"

#include <Geode/binding/GJSpriteColor.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/ObjectToolbox.hpp>
#include <string_view>

using namespace geode::prelude;

namespace preview {

namespace {

// Letter blocks and other markers that look like normal objects in the editor
// but disappear when the level is played.
bool isEditorMarker(int id) {
    switch (id) {
        case 1755:  // D block
        case 1813:  // J block
        case 1829:  // S block
        case 1859:  // H block
        case 2866:  // F block
            return true;
        default:
            return false;
    }
}

// Every trigger icon lives in the editor sheet with an "edit_" name.
bool isTriggerFrame(std::string_view frame) {
    return frame.starts_with("edit_");
}

// Copies a sprite and everything attached to it into `out`.
void collect(CCSprite* sprite, Placement const& parent, ColorRole role, GameObject* object, int depth, std::vector<BlueprintPart>& out) {
    if (depth > 4) return;

    Placement self = parent;
    if (sprite != object) {
        auto size = sprite->getContentSize();
        auto anchor = sprite->getAnchorPoint();
        auto origin = sprite->getParent() ? sprite->getParent()->getAnchorPointInPoints() : CCPointZero;

        // Cocos positions a child from its parent's bottom left corner and by
        // its own anchor. Centers are easier to work with.
        ObjectData frame;
        frame.x = parent.x;
        frame.y = parent.y;
        frame.rotationX = parent.rotationX;
        frame.rotationY = parent.rotationY;
        frame.scaleX = parent.scaleX;
        frame.scaleY = parent.scaleY;
        self = place(frame, {
            .x = sprite->getPositionX() - origin.x + (0.5f - anchor.x) * size.width * sprite->getScaleX(),
            .y = sprite->getPositionY() - origin.y + (0.5f - anchor.y) * size.height * sprite->getScaleY(),
            .rotationX = sprite->getRotationX(),
            .rotationY = sprite->getRotationY(),
            .scaleX = sprite->getScaleX(),
            .scaleY = sprite->getScaleY(),
        });

        if (sprite == object->m_colorSprite) {
            if (object->m_isColorSpriteBlack) role = ColorRole::Black;
            else role = object->m_detailColor ? ColorRole::Detail : ColorRole::Main;
        }
        else if (sprite->getColor() == ccColor3B{0, 0, 0}) {
            role = ColorRole::Black;
        }
    }

    if (auto texture = sprite->getTexture()) {
        // Flips are stored as negative scales so the parts can be combined
        // with the object's own flip later.
        auto placement = self;
        if (sprite->isFlipX()) placement.scaleX *= -1.f;
        if (sprite->isFlipY()) placement.scaleY *= -1.f;

        auto rect = sprite->getTextureRect();
        if (texture && rect.size.width > 0.f && rect.size.height > 0.f) {
            out.push_back({
                .frame = sprite->displayFrame(),
                .placement = placement,
                .role = role,
                .opacity = sprite == object ? 1.f : sprite->getOpacity() / 255.f,
                .zOrder = sprite == object ? 0 : sprite->getZOrder(),
            });
        }
    }

    for (auto child : CCArrayExt<CCNode*>(sprite->getChildren())) {
        if (child == object->m_glowSprite || !child->isVisible()) continue;
        if (auto childSprite = typeinfo_cast<CCSprite*>(child)) {
            collect(childSprite, self, role, object, depth + 1, out);
        }
    }
}

}

Blueprint const* BlueprintCache::get(int objectID) {
    auto found = m_blueprints.find(objectID);
    if (found == m_blueprints.end()) {
        found = m_blueprints.emplace(objectID, build(objectID)).first;
    }
    return found->second.parts.empty() ? nullptr : &found->second;
}

Blueprint BlueprintCache::build(int objectID) {
    Blueprint blueprint;

    // Only ask the game for objects it knows. Levels can contain made-up IDs
    // or ones from a newer version.
    auto const& known = ObjectToolbox::sharedState()->m_allKeys;
    auto frame = known.find(objectID);
    if (frame == known.end() || isTriggerFrame(frame->second) || isEditorMarker(objectID)) {
        return blueprint;
    }

    auto object = GameObject::createWithKey(objectID);
    if (!object) return blueprint;

    // The color sprite starts out detached because the game normally puts it
    // in a separate batch.
    if (object->m_colorSprite && !object->m_colorSprite->getParent()) {
        object->addColorSpriteToSelf();
    }

    blueprint.zLayer = static_cast<int>(object->getObjectZLayer());
    blueprint.zOrder = object->getObjectZOrder();
    blueprint.decoration = object->m_objectType == GameObjectType::Decoration;
    if (object->m_baseColor) blueprint.mainColor = object->m_baseColor->m_defaultColorID;
    if (object->m_detailColor) blueprint.detailColor = object->m_detailColor->m_defaultColorID;

    Placement root{.scaleX = object->getScaleX(), .scaleY = object->getScaleY()};
    auto role = object->m_isObjectBlack ? ColorRole::Black : ColorRole::Main;
    collect(object, root, role, object, 0, blueprint.parts);
    return blueprint;
}

}
