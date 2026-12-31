// ProsperoTV - Drawing the screens share: channel artwork, tiles, the mark.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/draw.hpp"
#include "tv/shared.hpp"
#include "tv/platform.hpp"
#include "tv/title_text.hpp"

#include "ui/components/overlay.hpp"

#include <algorithm>
#include <cstdint>

namespace ptv
{

namespace
{

// FNV-1a: stable across builds, which a std::hash is not promised to be.
std::uint32_t hash(std::string_view text)
{
    std::uint32_t value = 2166136261u;
    for (const char c : text)
        value = (value ^ static_cast<unsigned char>(c)) * 16777619u;
    // Ids that differ in one digit must not end up neighbours: stir the bits.
    value ^= value >> 16;
    value *= 0x85ebca6bu;
    value ^= value >> 13;
    value *= 0xc2b2ae35u;
    value ^= value >> 16;
    return value;
}

// Letters and digits of a text, whatever the script.
int visible_count(std::string_view text)
{
    int count = 0;
    for (std::size_t index = 0; index < text.size();)
        if (gfx::next_codepoint(text, &index) > 0x20)
            ++count;
    return count;
}

} // namespace

std::string readable(const ui::FontRef &font, std::string_view decorated)
{
    // Raised letters and the like first become the letters they stand for:
    // the faces hold few of them, and a provider writes whole words that way.
    const std::string plain = plain_text(decorated);
    const std::string_view text = plain;
    std::string kept;
    kept.reserve(text.size());
    bool space = false;
    for (std::size_t index = 0; index < text.size();)
    {
        const std::size_t start = index;
        const std::uint32_t codepoint = gfx::next_codepoint(text, &index);
        if (codepoint <= 0x20)
        {
            space = !kept.empty();
            continue;
        }
        // Bidi isolates (locale::isolate) draw nothing but keep a value's order in RTL.
        const bool isolate = codepoint >= 0x2066 && codepoint <= 0x2069;
        // No face loaded (a test without fonts) keeps every letter.
        if (!isolate && font.font != nullptr && !font.font->has_glyph(codepoint))
            continue;
        if (space)
            kept.push_back(' ');
        space = false;
        kept.append(text.substr(start, index - start));
    }
    // Punctuation that stood between two words now stands alone at an end.
    static constexpr std::string_view kLoose = " -|/\\:.,;";
    while (!kept.empty() && kLoose.find(kept.back()) != std::string_view::npos)
        kept.pop_back();
    std::size_t first = 0;
    while (first < kept.size() && kLoose.find(kept[first]) != std::string_view::npos)
        ++first;
    return kept.substr(first);
}

const ui::FontRef &face_for(const ui::Fonts &fonts, const ui::FontRef &usual, std::string_view text)
{
    const ui::FontRef *faces[] = {&usual, &fonts.hand, &fonts.pixel};
    const ui::FontRef *best = &usual;
    int most = -1;
    for (const ui::FontRef *face : faces)
    {
        if (face->font == nullptr)
            continue;
        int held = 0;
        int missing = 0;
        for (std::size_t index = 0; index < text.size();)
        {
            const std::uint32_t codepoint = gfx::next_codepoint(text, &index);
            if (codepoint <= 0x20)
                continue;
            if (face->font->has_glyph(codepoint))
                ++held;
            else
                ++missing;
        }
        if (missing == 0)
            return face == &usual || most < held ? *face : *best;
        if (held > most)
        {
            most = held;
            best = face;
        }
    }
    return *best;
}

void provider_text(const ui::Fonts &fonts, widgets::MenuItem &item, bool detail)
{
    const auto pick = [&](std::string &text, const ui::FontRef *&face)
    {
        const ui::FontRef &best = face_for(fonts, fonts.regular, text);
        text = readable(best, text);
        face = best.font != nullptr && &best != &fonts.regular ? &best : nullptr;
    };
    pick(item.label, item.label_face);
    if (detail)
        pick(item.detail, item.detail_face);
}

std::string shown_name(const ui::Fonts &fonts, const iptv::ChannelView &channel,
                       std::vector<std::string> *notes)
{
    const std::string name = channel_text(channel, notes);
    if (notes != nullptr)
    {
        for (std::string &note : *notes)
            note = readable(face_for(fonts, fonts.semibold, note), note);
        std::erase_if(*notes, [](const std::string &note) { return note.empty(); });
    }
    const std::string kept = readable(face_for(fonts, fonts.semibold, name), name);
    if (kept.size() == name.size())
        return name;
    // Most of the name survived: a letter or two the fonts lack is no reason
    // to give it up.
    const int left = visible_count(kept);
    if (left >= 3 && left * 2 >= visible_count(name))
        return kept;
    // The playlist's id for the channel is written in plain letters
    // ("Name.cc"): better than a few stray characters.
    const std::string id =
        readable(fonts.semibold, channel.tvg_id.substr(0, channel.tvg_id.find_first_of(".@")));
    if (!id.empty())
        return id;
    return left >= 2 ? kept : "Channel";
}

const ui::FontRef &title_face(const ui::Fonts &fonts, std::string_view text)
{
    for (std::size_t index = 0; index < text.size();)
    {
        const std::uint32_t codepoint = gfx::next_codepoint(text, &index);
        if (codepoint > 0x20 && !fonts.display.font->has_glyph(codepoint))
            return face_for(fonts, fonts.semibold, text);
    }
    return fonts.display;
}

ArtColors art_colors(std::string_view channel_id)
{
    const auto &ground = tone::channel_grounds[hash(channel_id) % tone::channel_grounds.size()];
    return {ground.top, ground.bottom, ground.accent};
}

Rect tv_body(const Rect &r)
{
    const float antenna = r.h * 0.17f;
    return {r.x, r.y + antenna, r.w, r.h - antenna};
}

void draw_tv_set(gfx::DrawList &list, const UiContext &ui, const Rect &r, float radius,
                 const ArtColors &colors, const widgets::ArtView &art)
{
    const Rect screen = draw_tv_shell(list, r, radius, colors);
    const float corner = screen.h * 0.13f;
    widgets::draw_art(list, ui, screen, corner, art);
    // The glass: light from above, fading before the middle.
    list.gradient_rect({screen.x, screen.y, screen.w, screen.h * 0.46f}, corner,
                       kWhite.with_alpha(0.11f), kWhite.with_alpha(0.0f));
    // A hairline of light is what makes a flat rectangle read as an object.
    list.bordered_rect(screen, corner, kClear, std::max(1.5f, screen.w * 0.004f),
                       kWhite.with_alpha(0.16f));
}

Rect draw_tv_shell(gfx::DrawList &list, const Rect &r, float radius, const ArtColors &colors)
{
    const Rect body = tv_body(r);
    const Color metal = gfx::mix(colors.accent, kWhite, 0.45f).with_alpha(0.9f);
    draw_antenna(list, body.cx(), body.y, r.h * 0.17f * 0.92f, metal);

    // The shell, in the channel's colour gone dark.
    const float corner = std::min(radius, body.h * 0.14f);
    list.gradient_rect(body, corner, gfx::mix(colors.top, tone::night, 0.42f),
                       gfx::mix(colors.bottom, tone::night, 0.70f));
    list.bordered_rect(body, corner, kClear, std::max(1.5f, body.w * 0.004f),
                       kWhite.with_alpha(0.18f));

    // The screen on the left, the controls in a strip on the right.
    const float bezel = body.h * 0.075f;
    const float strip = body.w * 0.135f;
    const Rect screen{body.x + bezel, body.y + bezel, body.w - 2.0f * bezel - strip,
                      body.h - 2.0f * bezel};
    list.rounded_rect(screen.inset(-bezel * 0.32f), screen.h * 0.13f + bezel * 0.32f,
                      tone::night.with_alpha(0.62f));

    const float kx = screen.x + screen.w + (strip + bezel) * 0.5f;
    const float knob = strip * 0.27f;
    for (int i = 0; i < 2; ++i)
    {
        const float ky = body.y + body.h * (0.25f + 0.24f * static_cast<float>(i));
        list.circle(kx, ky, knob, tone::night.with_alpha(0.55f));
        list.ring(kx, ky, knob, std::max(1.5f, knob * 0.16f), metal.with_alpha(0.75f));
        // Each knob's mark, turned to its own place.
        const float turn = i == 0 ? -0.7f : 0.5f;
        list.line(kx, ky, kx + std::sin(turn) * knob * 0.72f, ky - std::cos(turn) * knob * 0.72f,
                  std::max(1.5f, knob * 0.18f), metal);
    }
    // The speaker grille and the light that says the set is on.
    for (int i = 0; i < 4; ++i)
    {
        const float gy = body.y + body.h * (0.68f + 0.05f * static_cast<float>(i));
        list.line(kx - knob, gy, kx + knob, gy, std::max(1.5f, body.h * 0.008f),
                  tone::night.with_alpha(0.55f));
    }
    list.circle(kx, body.y + body.h * 0.60f, std::max(2.0f, knob * 0.2f), colors.accent);
    return screen;
}

void draw_mark(gfx::DrawList &list, float cx, float cy, float size)
{
    const float radius = size * 0.5f;
    list.glow({cx - radius, cy - radius, size, size}, radius, size * 0.5f,
              tone::accent.with_alpha(0.3f));
    list.gradient_rect({cx - radius, cy - radius, size, size}, radius, tone::accent, tone::ember);
    // The horizon and one ripple under it, cut into the disc.
    const float line = std::max(2.0f, size * 0.07f);
    list.line(cx - radius * 0.62f, cy + radius * 0.3f, cx + radius * 0.62f, cy + radius * 0.3f,
              line, tone::night.with_alpha(0.85f));
    list.line(cx - radius * 0.34f, cy + radius * 0.58f, cx + radius * 0.34f, cy + radius * 0.58f,
              line, tone::night.with_alpha(0.6f));
}

void draw_glass(ui::Canvas &canvas, const ui::Theme &theme, const Rect &r, float radius)
{
    if (canvas.glass != 0)
    {
        ui::draw_overlay_panel(canvas, theme, r, true, 0.55f, radius);
        return;
    }
    gfx::DrawList &list = canvas.list;
    const float corner = radius < 0.0f ? theme.radius_card : radius;
    list.shadow({r.x, r.y + theme.shadow_offset, r.w, r.h}, corner, theme.shadow_blur,
                theme.shadow.with_alpha(0.7f));
    list.rounded_rect(r, corner, tone::panel.with_alpha(0.66f));
    list.bordered_rect(r, corner, kClear, 1.5f, theme.light.with_alpha(0.7f));
}

widgets::ArtView art_view(const Shared &shared, const ArtState &state, ArtRole role,
                          bool focused)
{
    widgets::ArtView view;
    view.role = role;
    view.focused = focused;
    view.kind = state.kind == ArtState::Kind::ok        ? widgets::ArtView::Kind::ok
                : state.kind == ArtState::Kind::missing ? widgets::ArtView::Kind::missing
                                                        : widgets::ArtView::Kind::waiting;
    view.texture = state.texture;
    view.fill = state.fill;
    view.facts = state.facts;
    if (state.fade_from_us != 0 && !shared.reduce_motion)
    {
        const std::uint64_t now = platform::monotonic_us();
        const float since =
            now > state.fade_from_us ? static_cast<float>(now - state.fade_from_us) : 0.0f;
        view.opacity = std::min(1.0f, since / (motion::art_fade * 1e6f));
    }
    return view;
}

widgets::ArtView art_view(const Shared &shared, std::string_view url, ArtRole role, bool focused)
{
    if (url.empty())
    {
        widgets::ArtView view;
        view.role = role;
        view.focused = focused;
        view.kind = widgets::ArtView::Kind::missing;
        return view;
    }
    return art_view(shared, shared.art.state(url, role), role, focused);
}

widgets::TileView channel_tile(const Shared &shared, const iptv::ChannelView &channel, float focus,
                               ChannelTileText &text, const widgets::Marquee *marquee)
{
    const ui::Fonts &fonts = shared.fonts;
    widgets::TileView view;
    text.name = shown_name(fonts, channel);
    const auto *programme =
        shared.model.guide().now(channel.id, static_cast<std::int64_t>(platform::unix_time()));
    const std::string category = programme ? programme->title : category_text(channel);
    const ui::FontRef &meta_face = face_for(fonts, fonts.regular, category);
    text.meta = readable(meta_face, category);
    text.corner = resolution_label(channel);
    view.title = text.name;
    view.title_face = &face_for(fonts, fonts.semibold, text.name);
    view.meta = text.meta;
    view.meta_face = &meta_face;
    view.corner = text.corner;
    view.failed = channel.playback_status == iptv::PlaybackStatus::failed;
    view.favorite = shared.model.is_favorite(channel);
    view.light = art_colors(channel.id).accent;
    view.marquee = marquee;
    view.art = art_view(shared, channel.tvg_logo, ArtRole::logo, focus > 0.5f);
    view.art.title = text.name;
    view.art.face = view.title_face;
    return view;
}

} // namespace ptv
