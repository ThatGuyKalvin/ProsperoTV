// ProsperoTV - A wait in place: the skeleton, and the bar with Cancel past 10 s.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace ptv::widgets
{

struct ProgressView
{
    std::string label;  // named by its object: "Getting movies"
    std::string detail; // only what is known: how many so far, or the time left
    std::optional<float> fraction; // none: the size is unknown, the bar runs without end
    std::string cancel; // the button; empty for none
    bool focused = false; // Cancel holds the focus
};

// One job's furthest value: what a bar or its count shows never goes backwards, even when the
// job's own count starts again for its next step.
class ProgressHold
{
  public:
    std::uint64_t take(std::optional<std::uint64_t> job_started, std::uint64_t value);
    float take(std::optional<std::uint64_t> job_started, float fraction);

  private:
    void follow(std::optional<std::uint64_t> job_started);
    std::optional<std::uint64_t> job_;
    std::uint64_t most_ = 0;
    float fraction_ = 0.0f;
};

inline constexpr float kProgressWidth = 560.0f;
inline constexpr float kProgressBar = 8.0f;

// Centred on cx from `top`: the label, the bar, the detail and Cancel. Returns the height.
float draw_progress(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top,
                    const ProgressView &view, float clock, bool reduce_motion, float pop = 1.0f);
// The bar alone, as a tile or row carries it.
void draw_bar(gfx::DrawList &list, const Rect &r, std::optional<float> fraction, float clock,
              bool reduce_motion);
// Blocks in the final layout: `columns` by `rows` cells of `cell`, `gap` apart, from `origin`.
void draw_skeleton(gfx::DrawList &list, Rect origin, int columns, int rows, float gap,
                   float clock, bool reduce_motion);
// A pill button: cream with ink text while focused (with the ring), glass otherwise.
Rect draw_pill_button(gfx::DrawList &list, const ui::Fonts &fonts, float cx, float top,
                      std::string_view label, bool focused, float pop = 1.0f);

} // namespace ptv::widgets
