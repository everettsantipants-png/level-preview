#pragma once

#include <Geode/Geode.hpp>

// Draws a node that expects to fill the whole window into a texture instead.
class GameCapture {
public:
    GameCapture() = default;
    ~GameCapture();
    GameCapture(GameCapture const&) = delete;
    GameCapture& operator=(GameCapture const&) = delete;

    // Returns false if the picture couldn't be made.
    bool draw(cocos2d::CCNode* node);

    // The sprite showing the picture. Exists after the first draw.
    cocos2d::CCSprite* getSprite() const { return m_sprite; }

private:
    bool resize(GLsizei width, GLsizei height);
    void release();

    geode::Ref<cocos2d::CCSprite> m_sprite;
    GLuint m_framebuffer = 0;
    GLuint m_renderbuffer = 0;
    GLsizei m_width = 0;
    GLsizei m_height = 0;
};
