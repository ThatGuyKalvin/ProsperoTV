// ProsperoTV - One picture in its box, in every state: waiting, arrived, odd, low, logo, missing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/art_decode.hpp"
#include "tv/art_pixels.hpp"
#include "tv/art_url.hpp"
#include "tv/kit.hpp"
#include "tv/widgets/ui_context.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ptv::widgets
{

// What a presenter knows of one picture (ArtService::state), and how its tile shows.
struct ArtView
{
    enum class Kind : std::uint8_t
    {
        waiting, // no decision yet: a skeleton, never a broken picture
        ok,
        missing, // every candidate failed, or there is none
    };
    Kind kind = Kind::waiting;
    ArtRole role = ArtRole::poster;
    ImageTexture texture, fill; // fill: behind a contained picture; 0 for the art_fill colour
    ArtFacts facts;
    float opacity = 1.0f;  // a new arrival's fade-in
    bool focused = true;   // false: art_idle and the art_dim tint
    bool fallback = false; // another picture stands in (an episode's series poster)
    std::string_view title;             // missing: its colour, initials and words
    const ui::FontRef *face = nullptr;  // for the title and initials; null: semibold
    std::string_view badge;             // on a fallback: what the picture stands for
};

enum class ArtFit : std::uint8_t
{
    skeleton,
    cover,       // within tone::art_ratio_slack of the box: fills it
    contain,     // odd ratio, or a fallback: whole, over the fill
    logo_plate,  // contained at tone::logo_scale on plate_light or plate_dark
    logo_opaque, // a logo that covers its box: fills it
    missing,
};
ArtFit art_fit(const ArtView &view, const Rect &box);

// Which of tone::missing_grounds missing art is drawn on: the title's, always the same.
std::size_t missing_ground(std::string_view title);
// Up to two letters: the first of the first two words that tell the title apart. A lead tag
// ("[US]", "UK |"), numbers, articles and "Part 2" are passed over; one letter in a
// right-to-left script.
std::string initials(std::string_view title);

// A picture standing in for another's (an episode's series poster): whole, over its fill (the
// fill, or else the backdrop made from it), with `badge` saying what it stands for.
void stand_in(ArtView &view, const ImageTexture &fill, const ImageTexture &backdrop,
              std::string_view badge);

void draw_art(gfx::DrawList &list, const UiContext &ui, const Rect &box, float radius,
              const ArtView &view);

} // namespace ptv::widgets
