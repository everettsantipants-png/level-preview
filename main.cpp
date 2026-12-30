#include "PreviewPopup.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/ui/Notification.hpp>

using namespace geode::prelude;

class $modify(LevelPreviewInfoLayer, LevelInfoLayer) {
    $override
    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        if (!Mod::get()->getSettingValue<bool>("show-button")) return true;

        auto menu = this->getChildByID("left-side-menu");
        if (!menu) return true;

        auto button = CCMenuItemExt::createSpriteExtra(
            CCSprite::create("preview-button.png"_spr),
            [this](CCMenuItemSpriteExtra*) { this->openPreview(); }
        );
        button->setID("preview-button"_spr);
        menu->addChild(button);
        menu->updateLayout();
        return true;
    }

    void openPreview() {
        // The game fetches the level itself after this page has opened.
        if (std::string_view(m_level->m_levelString).empty()) {
            Notification::create("The level is still downloading", NotificationIcon::Loading)->show();
            return;
        }
        if (auto popup = PreviewPopup::create(m_level)) popup->show();
        else Notification::create("Another preview is still open", NotificationIcon::Error)->show();
    }
};
