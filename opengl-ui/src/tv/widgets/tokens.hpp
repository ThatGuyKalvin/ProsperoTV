// ProsperoTV - Dusk extended: every colour, size and pace the interface names.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/kit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ptv
{

// Colours. Only widgets/tokens.cpp makes one from a hex value (tools/layers.txt).
namespace tone
{
// The palette.
extern const Color night;     // the page: red all but black
extern const Color panel;     // panels and tiles
extern const Color panel_lit; // the tile in focus
extern const Color cream;     // text, and the one main action
extern const Color ink;       // text on cream and on the accent
extern const Color accent;    // orange: one per region
extern const Color accent_text; // accent text under 24 px: AA on the brightest sky
extern const Color ember;     // the light the focus gives off
extern const Color wine;      // the dark half of that light
extern const Color good;
extern const Color bad;  // problems, always with an icon
extern const Color wait; // not refreshed yet; never a problem
extern const Color black;

// Text.
extern const Color muted;
extern const Color disabled_text;

// Surfaces.
extern const Color s1;         // glass
extern const Color s2;         // raised glass; also the selected fill
extern const Color glass_high; // the kit's raised surface today
extern const Color line;       // hairline around glass
extern const Color light;      // the light along a glass edge
extern const Color disabled_line;
extern const Color sheet;
extern const Color dialog;
extern const Color form;
extern const Color keyboard;
extern const Color page; // a full page over the sky
extern const Color panel_shadow;

// States.
extern const Color selected;    // with a check mark in accent
extern const Color field_error; // the 2 px underline and the icon; the message stays cream

// Skeletons.
extern const Color skeleton_base;
extern const Color skeleton_shine;
extern const Color skeleton_block;

// The sky.
extern const Color sky_top;
extern const Color sky_bottom;
extern const Color cloud_red;
extern const Color cloud_orange;

// Source dots, by source position; cycled past the end. The name is always beside one.
extern const std::array<Color, 8> source_dots;
Color source_dot(std::size_t position);

// Cover art.
extern const Color plate_light; // behind dark logos
extern const Color plate_dark;  // behind light logos
extern const Color art_dim;     // over all art
extern const Color missing_tint;
extern const Color art_fill;  // behind contained art with no fill picture of its own
extern const Color art_grain; // the noise over low-resolution art
extern const Color art_badge; // a stand-in picture's label, behind cream text
extern const std::array<Color, 3> backdrop_grade;
inline constexpr float art_idle = 0.88f; // art out of focus
inline constexpr float backdrop_bri = 0.9f;
inline constexpr float backdrop_sat = 0.8f;
inline constexpr float hero_opacity = 0.7f;
inline constexpr float art_ratio_slack = 0.08f; // within it of the box's ratio: cover
inline constexpr float logo_scale = 0.78f;      // a logo contained on its plate
inline constexpr float low_res_blur = 0.6f;     // px
inline constexpr float low_res_grain = 0.22f;

// A channel without a logo: its ground, picked by id.
struct Ground
{
    Color top;
    Color bottom;
    Color accent;
};
extern const std::array<Ground, 8> channel_grounds;

// Focus light.
struct Glow
{
    float blur;
    Color color;
};
extern const std::array<Glow, 2> glow_large; // tiles, rows, posters
extern const Glow glow_small;                // buttons, chips, keys

// One-off scenes.
extern const Color qr_paper;
extern const Color qr_ink;
extern const Color screen_glass; // a set's screen behind its picture
extern const Color intro_room;
extern const Color intro_glass;
extern const Color intro_glass_lit;
extern const std::array<Color, 3> intro_wood; // top, bottom, shade
extern const Color multiview_page;
extern const Color multiview_tile;
extern const Color multiview_line;
extern const Color vod_panel;
// A colour that is data, such as the subtitle colour a row offers; never an interface colour.
// Only player_sheet.cpp calls it (tools/layers.txt).
Color swatch(std::uint32_t rgb);
} // namespace tone

// Sizes, in virtual pixels.
namespace metric
{
inline constexpr float body = 28.0f;
inline constexpr float secondary = 24.0f;
inline constexpr float radius = 16.0f;
inline constexpr float radius_card = 24.0f;
inline constexpr float radius_logo = 12.0f;
inline constexpr float border = 1.5f;
inline constexpr float chip_h = 64.0f;
inline constexpr float row_h = 96.0f;
inline constexpr float poster_w = 184.0f;
inline constexpr float poster_h = 276.0f;
inline constexpr float grid_gap = 38.0f;
inline constexpr float focus_width = 3.0f;
inline constexpr float focus_gap = 5.0f;
inline constexpr float lift = 1.05f;
inline constexpr float field_error_line = 2.0f;
inline constexpr float shadow_offset = 12.0f;
inline constexpr float shadow_blur = 34.0f;
// Missing art writes its title in only when at least this tall.
inline constexpr float art_title_min_h = 180.0f;
inline constexpr float backdrop_w = 1440.0f, backdrop_h = 810.0f; // details pages
inline constexpr float hero_w = 1500.0f, hero_h = 700.0f;         // Home
} // namespace metric

// Pace, in seconds; reduce motion makes every tween 0.
namespace motion
{
inline constexpr float focus = 0.15f;
inline constexpr float panel = 0.2f;
inline constexpr float dialog = 0.18f;
inline constexpr float fade = 0.15f;
inline constexpr float toast = 7.0f;
inline constexpr float marquee_delay = 1.0f;
inline constexpr float marquee_speed = 70.0f; // px/s
inline constexpr float shimmer = 1.4f;
inline constexpr float art_fade = 0.15f; // a picture that arrives after its tile showed
inline constexpr float spring_omega = 18.0f;
inline constexpr float spring_damping = 1.0f;
} // namespace motion

} // namespace ptv
