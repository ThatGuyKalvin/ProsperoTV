// ProsperoTV - The live preview's screen: draws the interface offscreen with Mesa.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "live_screen.hpp"

#include "core/save_file.hpp"
#include "gfx/gl_program.hpp"
#include "tv/theme.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>

#include <cstdio>

namespace live
{

bool Screen::open(int width, int height)
{
    width_ = width;
    height_ = height;
    const auto platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const EGLDisplay display =
        platform_display != nullptr
            ? platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr)
            : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
        !eglBindAPI(EGL_OPENGL_API))
        return false;
    const EGLint attributes[] = {EGL_CONTEXT_MAJOR_VERSION,
                                 4,
                                 EGL_CONTEXT_MINOR_VERSION,
                                 5,
                                 EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                 EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
                                 EGL_NONE};
    const EGLContext context =
        eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
    if (context == EGL_NO_CONTEXT ||
        !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        return false;
    hui::gfx::set_glsl_prefix("#version 450 core\n");

    GLuint color = 0;
    glGenFramebuffers(1, &framebuffer_);
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

bool Screen::load(const std::string &fonts_dir, bool larger_text)
{
    // The old one lets go of its textures first.
    renderer_.reset();
    renderer_ = std::make_unique<hui::gfx::Renderer>();
    faces_.clear();
    fonts_ = {};
    if (!renderer_->init())
        return false;
    const auto face = [&](const char *name, hui::ui::FontRef &ref)
    {
        std::string data;
        auto font = std::make_unique<hui::gfx::Font>();
        if (!hui::save::read_file(fonts_dir + "/" + name, &data, 64u << 20) ||
            !ptv::load_menu_font(std::move(data), *font, larger_text))
        {
            std::fprintf(stderr, "cannot load the font %s/%s\n", fonts_dir.c_str(), name);
            return false;
        }
        ref.font = font.get();
        ref.texture = renderer_->batch().create_font_texture(*font);
        faces_.push_back(std::move(font));
        return true;
    };
    if (!face("inter-regular.huifont", fonts_.regular) ||
        !face("inter-semibold.huifont", fonts_.semibold) ||
        !face("montserrat-medium.huifont", fonts_.display) ||
        !face("dejavu-sans-mono.huifont", fonts_.mono))
        return false;
    // The two slots left are for the scripts channel names need.
    fonts_.pixel = fonts_.mono;
    fonts_.hand = fonts_.regular;
    (void)face("noto-sans-east-asian.huifont", fonts_.hand);
    (void)face("noto-sans-korean.huifont", fonts_.pixel);
    return true;
}

void Screen::render(const ptv::Frame &frame, std::vector<std::uint8_t> &pixels)
{
    renderer_->begin();
    renderer_->backdrop(frame.backdrop);
    renderer_->draw(frame.scene);
    if (frame.glass)
        renderer_->glass();
    renderer_->draw(frame.overlay);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    renderer_->present(framebuffer_, width_, height_);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
    pixels.resize(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4);
    glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
}

} // namespace live
