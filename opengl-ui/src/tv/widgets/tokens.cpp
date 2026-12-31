// ProsperoTV - Dusk extended: the values (prototype p1-together, themes.js).
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/tokens.hpp"

namespace ptv
{
namespace
{
// The one place a colour is made from a hex value.
Color hex(std::uint32_t value, float alpha = 1.0f)
{
    return Color::rgb(value, alpha);
}
} // namespace

namespace tone
{
const Color night = hex(0x190807);
const Color panel = hex(0x2b100d);
const Color panel_lit = hex(0x3e1812);
const Color cream = hex(0xfff3ea);
const Color ink = hex(0x210b07);
const Color accent = hex(0xff9445);
// The accent a third of the way to white: 4.5:1 on the measured sky (theme_test.cpp).
const Color accent_text = hex(0xffb681);
const Color ember = hex(0xff4f36);
const Color wine = hex(0x7d2412);
const Color good = hex(0x6fe3ae);
const Color bad = hex(0xff7e7e); // 3% lighter than the prototype: AA on s2 over the measured sky
const Color wait = hex(0xf6c35f);
const Color black = hex(0x000000);

const Color muted = cream.with_alpha(0.73f); // .62 in the prototype: AA on the measured sky
const Color disabled_text = cream.with_alpha(0.4f);

const Color s1 = hex(0x2b100d, 0.66f);
const Color s2 = hex(0x462e2b, 0.74f);
const Color glass_high = hex(0xffffff, 0.1f);
const Color line = hex(0xffffff, 0.16f);
const Color light = hex(0xffffff, 0.22f);
const Color disabled_line = hex(0xffffff, 0.12f);
const Color sheet = hex(0x210c0a, 0.94f);
const Color dialog = hex(0x210c0a, 0.96f);
const Color form = hex(0x210c0a, 0.96f);
const Color keyboard = hex(0x190807, 0.96f);
const Color page = hex(0x190807, 0.72f);
const Color panel_shadow = hex(0x000000, 0.45f);

const Color selected = s2;
const Color field_error = bad;

const Color skeleton_base = hex(0xffffff, 0.05f);
const Color skeleton_shine = hex(0xffffff, 0.11f);
const Color skeleton_block = hex(0xffffff, 0.08f);

const Color sky_top = hex(0x240a08);
const Color sky_bottom = hex(0x100504);
const Color cloud_red = hex(0xb8261b);
const Color cloud_orange = hex(0xc4521a);

// The prototype's four (the third and fourth lightened to 3:1 on the measured sky), then
// hsl(h, 55%, l) at 46/52, 110/60, 174/68 and 60/84: at a single lightness no four hues clear
// ΔE2000 20 from accent, bad and each other (theme_test.cpp).
const std::array<Color, 8> source_dots = {hex(0x6fc3ff), hex(0xe8e6f0), hex(0xc4b0ff),
                                          hex(0xf475ca), hex(0xc8a941), hex(0x74d161),
                                          hex(0x81dad1), hex(0xededc0)};

Color source_dot(std::size_t position)
{
    return source_dots[position % source_dots.size()];
}

const Color plate_light = hex(0xe2d3ca);
const Color plate_dark = hex(0x3a2120);
const Color art_dim = hex(0x340a0e, 0.1f);
const Color art_fill = hex(0x1f0b09);
const Color art_badge = hex(0x190807, 0.78f);
const std::array<Color, 3> backdrop_grade = {hex(0xe09a78), hex(0xa04a44), hex(0x4a1a2a)};

// Every one sits comfortably on the red page.
const std::array<Ground, 8> channel_grounds = {{
    {hex(0xc9483f), hex(0x4a1a2c), hex(0xff9a7a)}, // ember
    {hex(0x8a3f9a), hex(0x2b1746), hex(0xd9a3ff)}, // orchid
    {hex(0xc98d2f), hex(0x4a2c12), hex(0xffd98a)}, // amber
    {hex(0x2f8fa3), hex(0x12303f), hex(0x8fe3f0)}, // lagoon
    {hex(0x4fae6d), hex(0x163325), hex(0xa6f0bf)}, // fern
    {hex(0x5d6cd6), hex(0x1c2152), hex(0xb0b9ff)}, // dusk blue
    {hex(0xd4587a), hex(0x47162b), hex(0xffa8c2)}, // rose
    {hex(0x35b0a4), hex(0x10363a), hex(0x9df0e4)}, // teal
}};

// Top, bottom, and the light of the rule under the initials.
const std::array<Ground, 6> missing_grounds = {{
    {hex(0xa8443a), hex(0x3a120f), hex(0xffa48a)}, // ember
    {hex(0x9c5030), hex(0x35160c), hex(0xffb88f)}, // terracotta
    {hex(0x96582c), hex(0x33190c), hex(0xffc48f)}, // copper
    {hex(0x92384c), hex(0x34111d), hex(0xffa3b8)}, // rosewood
    {hex(0x683070), hex(0x26112b), hex(0xe4adf0)}, // plum
    {hex(0x7a3a26), hex(0x2c110b), hex(0xf5b29a)}, // wine
}};

const std::array<Glow, 2> glow_large = {
    {{28.0f, ember.with_alpha(0.5f)}, {64.0f, wine.with_alpha(0.55f)}}};
const Glow glow_small = {10.0f, ember.with_alpha(0.45f)};

const Color qr_paper = hex(0xffffff);
const Color qr_ink = hex(0x000000);
const Color screen_glass = hex(0x080808);
const Color intro_room = hex(0x070202);
const Color intro_glass = hex(0x0b0504);
const Color intro_glass_lit = hex(0xc8431f);
const std::array<Color, 3> intro_wood = {hex(0xb4572a), hex(0x6e2a14), hex(0x3a1410)};
const Color multiview_page = hex(0x101015);
const Color multiview_tile = hex(0x050508);
const Color multiview_line = hex(0x343440);
const Color vod_panel = hex(0x210c0a); // sheet, opaque: a details page and its scrim

Color swatch(std::uint32_t rgb)
{
    return hex(rgb);
}
} // namespace tone

} // namespace ptv
