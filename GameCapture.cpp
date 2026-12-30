#include "GameCapture.hpp"

#include <vector>

using namespace geode::prelude;

GameCapture::~GameCapture() {
    this->release();
}

void GameCapture::release() {
    if (m_framebuffer) glDeleteFramebuffers(1, &m_framebuffer);
    if (m_renderbuffer) glDeleteRenderbuffers(1, &m_renderbuffer);
    m_framebuffer = 0;
    m_renderbuffer = 0;
}

bool GameCapture::resize(GLsizei width, GLsizei height) {
    if (m_framebuffer && width == m_width && height == m_height) return true;
    if (width <= 0 || height <= 0) return false;
    this->release();
    m_width = width;
    m_height = height;

    std::vector<uint8_t> empty(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    auto texture = new CCTexture2D();
    texture->autorelease();
    bool created = texture->initWithData(
        empty.data(), kCCTexture2DPixelFormat_RGBA8888,
        static_cast<unsigned int>(width), static_cast<unsigned int>(height),
        CCSize{static_cast<float>(width), static_cast<float>(height)}
    );
    if (!created) return false;

    GLint previousFramebuffer = 0;
    GLint previousRenderbuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &previousRenderbuffer);

    glGenFramebuffers(1, &m_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture->getName(), 0);

    // Levels use clipping, which needs a stencil buffer.
    glGenRenderbuffers(1, &m_renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, m_renderbuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_renderbuffer);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_renderbuffer);

    bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previousRenderbuffer));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    if (!complete) {
        this->release();
        return false;
    }

    if (!m_sprite) m_sprite = CCSprite::createWithTexture(texture);
    else {
        m_sprite->setTexture(texture);
        auto scale = CCDirector::get()->getContentScaleFactor();
        m_sprite->setTextureRect({0.f, 0.f, static_cast<float>(width) / scale, static_cast<float>(height) / scale});
    }
    // OpenGL draws from the bottom up. The picture is opaque, but blending
    // leaves holes in its alpha channel, so that has to be ignored.
    m_sprite->setFlipY(true);
    m_sprite->setBlendFunc({GL_ONE, GL_ZERO});
    return true;
}

bool GameCapture::draw(CCNode* node) {
    // Layers with shaders switch between framebuffers themselves and set the
    // window's viewport afterwards. Using the same size as the window makes
    // that viewport the right one here too.
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (!this->resize(viewport[0] + viewport[2], viewport[1] + viewport[3])) return false;

    GLint previous = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
    glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);

    kmGLMatrixMode(KM_GL_PROJECTION);
    kmGLPushMatrix();
    kmGLMatrixMode(KM_GL_MODELVIEW);
    kmGLPushMatrix();
    // Starts over from the plain window view, without the popup's transforms.
    auto director = CCDirector::get();
    director->setProjection(director->getProjection());

    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    node->visit();

    kmGLMatrixMode(KM_GL_PROJECTION);
    kmGLPopMatrix();
    kmGLMatrixMode(KM_GL_MODELVIEW);
    kmGLPopMatrix();

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previous));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    return true;
}
