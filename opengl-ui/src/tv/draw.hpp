// ProsperoTV - Drawing the screens share: channel artwork, tiles, the mark.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "iptv_catalog.h"
#include "tv/art_service.hpp"
#include "tv/widgets/art_view.hpp"
#include "tv/widgets/marquee.hpp"
#include "tv/widgets/tile.hpp"
#include "tv/widgets/menu_item.hpp"
#include "tv/widgets/ui_context.hpp"
#include "ui/glyphs.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace ptv
{

struct Shared;

// Text as a face can write it: letters of a script the baked fonts do not
// hold (they cover Latin, Greek and Cyrillic) are left out instead of being
// drawn as question marks, and the spaces around them are closed up.
std::string readable(const ui::FontRef &font, std::string_view text);
// A channel's name for the screen. display_name() when the fonts can write
// it; otherwise what is left of it, then the playlist's own id for the
// channel, then the word "Channel". `notes` as display_name() fills them.
// A sheet item's provider text (a channel, a title, a category) in the face that writes the most
// of it, as readable() leaves it; the label and, with `detail`, the second line.
void provider_text(const ui::Fonts &fonts, widgets::MenuItem &item, bool detail = false);
std::string shown_name(const ui::Fonts &fonts, const iptv::ChannelView &channel,
                       std::vector<std::string> *notes = nullptr);
// The face a text is written with: `usual` when it holds every letter of it;
// otherwise the one of the usual face, the Chinese and Japanese face
// (fonts.hand) and the Korean face (fonts.pixel) that holds the most of it.
const ui::FontRef &face_for(const ui::Fonts &fonts, const ui::FontRef &usual,
                            std::string_view text);
// The display face when it holds every letter of the text, else face_for() the semibold one.
const ui::FontRef &title_face(const ui::Fonts &fonts, std::string_view text);

// A channel without a picture gets a ground of its own and its initials.
struct ArtColors
{
    Color top;
    Color bottom;
    Color accent; // the light it gives off when focused
};
ArtColors art_colors(std::string_view channel_id);
// The channel's picture as a television set standing in r: antenna on top,
// the shell with its screen and knobs. tv_body() is the shell's
// place in r, for whoever puts a shadow or a light behind it.
Rect tv_body(const Rect &r);
// The set with `art` (a logo, its plate, or the missing ground) on its screen.
void draw_tv_set(gfx::DrawList &list, const UiContext &ui, const Rect &r, float radius,
                 const ArtColors &colors, const widgets::ArtView &art);
// The set without a picture: rods, shell, knobs. Returns where its screen is
// (the corner radius of a screen is 0.13 of its height).
Rect draw_tv_shell(gfx::DrawList &list, const Rect &r, float radius, const ArtColors &colors);
using widgets::draw_antenna;

// A picture's ArtService::state as a tile shows it: its fade from now on, idle out of focus.
widgets::ArtView art_view(const Shared &shared, const ArtState &state, ArtRole role,
                          bool focused = true);
// By address; none is missing at once.
widgets::ArtView art_view(const Shared &shared, std::string_view url, ArtRole role,
                          bool focused = true);
// A channel's tile: its name, programme or category, picture size and logo, as the faces write
// them. `text` keeps the words the view points into.
struct ChannelTileText
{
    std::string name, meta, corner;
};
widgets::TileView channel_tile(const Shared &shared, const iptv::ChannelView &channel, float focus,
                               ChannelTileText &text, const widgets::Marquee *marquee = nullptr);

// The app's mark: a sun setting behind a horizon.
void draw_mark(gfx::DrawList &list, float cx, float cy, float size);

// A glass panel in the theme. Over the screens (canvas.glass set) it frosts
// what is behind it; inside a screen it is a tint with a hairline of light,
// which over the soft sky reads the same.
void draw_glass(ui::Canvas &canvas, const ui::Theme &theme, const Rect &r, float radius = -1.0f);

} // namespace ptv
