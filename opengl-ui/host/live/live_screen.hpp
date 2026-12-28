// ProsperoTV - The live preview's screen: draws the interface offscreen with Mesa.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "gfx/renderer.hpp"
#include "tv/kit.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace live
{

class Screen
{
  public:
    // One surfaceless OpenGL context for the whole run; false when Mesa has none to give.
    bool open(int width, int height);
    // The renderer and the faces, as the console makes them each time the menu opens.
    bool load(const std::string &fonts_dir, bool larger_text);

    // RGBA, the bottom row first.
    void render(const ptv::Frame &frame, std::vector<std::uint8_t> &pixels);

    hui::gfx::Renderer &renderer()
    {
        return *renderer_;
    }
    const hui::ui::Fonts &fonts() const
    {
        return fonts_;
    }
    int width() const
    {
        return width_;
    }
    int height() const
    {
        return height_;
    }

  private:
    int width_ = 0, height_ = 0;
    unsigned framebuffer_ = 0;
    std::vector<std::unique_ptr<hui::gfx::Font>> faces_;
    hui::ui::Fonts fonts_;
    std::unique_ptr<hui::gfx::Renderer> renderer_;
};

} // namespace live
