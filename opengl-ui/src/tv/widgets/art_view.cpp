// ProsperoTV - One picture in its box, in every state: waiting, arrived, odd, low, logo, missing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/widgets/art_view.hpp"
#include "tv/widgets/skeleton.hpp"
#include "tv/widgets/tokens.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>

namespace ptv::widgets
{
namespace
{
// FNV-1a: the same in every build.
std::uint32_t hash(std::string_view text)
{
    std::uint32_t value = 2166136261u;
    for (const char c : text)
        value = (value ^ static_cast<unsigned char>(c)) * 16777619u;
    value ^= value >> 15;
    value *= 0x2c1b3c6du;
    value ^= value >> 12;
    return value;
}

float hue_of(Color c, float *saturation)
{
    const float high = std::max({c.r, c.g, c.b}), low = std::min({c.r, c.g, c.b});
    const float range = high - low;
    *saturation = high + low > 0.0f && high + low < 2.0f
                      ? range / (1.0f - std::abs(high + low - 1.0f))
                      : 0.0f;
    if (range <= 0.0f)
        return 0.0f;
    float h = high == c.r   ? std::fmod((c.g - c.b) / range, 6.0f)
              : high == c.g ? (c.b - c.r) / range + 2.0f
                            : (c.r - c.g) / range + 4.0f;
    h *= 60.0f;
    return h < 0.0f ? h + 360.0f : h;
}

Color hsl(float h, float s, float l)
{
    const float c = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
    const float x = c * (1.0f - std::abs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    const float m = l - c / 2.0f;
    float r = 0, g = 0, b = 0;
    switch (static_cast<int>(h / 60.0f) % 6)
    {
    case 0: r = c, g = x; break;
    case 1: r = x, g = c; break;
    case 2: g = c, b = x; break;
    case 3: g = x, b = c; break;
    case 4: r = x, b = c; break;
    default: r = c, b = x; break;
    }
    return {r + m, g + m, b + m, 1.0f};
}

float hue_distance(float a, float b)
{
    const float d = std::abs(a - b);
    return std::min(d, 360.0f - d);
}

// The part of the texture that covers `box`, centred.
Rect cover_uv(const ImageTexture &texture, const Rect &box)
{
    if (texture.width <= 0 || texture.height <= 0 || box.w <= 0.0f || box.h <= 0.0f)
        return {0, 0, 1, 1};
    const float ratio = static_cast<float>(texture.width) / static_cast<float>(texture.height);
    const float want = box.w / box.h;
    if (ratio > want)
    {
        const float w = want / ratio;
        return {(1.0f - w) * 0.5f, 0, w, 1};
    }
    const float h = ratio / want;
    return {0, (1.0f - h) * 0.5f, 1, h};
}

// The texture whole, within `scale` of the box, centred.
Rect contained(const ImageTexture &texture, const Rect &box, float scale)
{
    if (texture.width <= 0 || texture.height <= 0)
        return box;
    const float fit = std::min(box.w * scale / static_cast<float>(texture.width),
                               box.h * scale / static_cast<float>(texture.height));
    const float w = static_cast<float>(texture.width) * fit;
    const float h = static_cast<float>(texture.height) * fit;
    return {box.cx() - w * 0.5f, box.cy() - h * 0.5f, w, h};
}

// A picture too small for its box: softened by a fraction of a pixel, then a fine grain.
void draw_low_res(gfx::DrawList &list, const ImageTexture &texture, const Rect &r, const Rect &uv,
                  Color tint, float radius)
{
    const float d = tone::low_res_blur * 0.5f;
    // Four copies, each weighted so the result is their average.
    const float weights[] = {1.0f, 0.5f, 1.0f / 3.0f, 0.25f};
    const float dx[] = {-d, d, -d, d}, dy[] = {-d, -d, d, d};
    for (int i = 0; i < 4; ++i)
        list.image(texture.id, {r.x + dx[i], r.y + dy[i], r.w, r.h}, uv,
                   tint.with_alpha(tint.a * weights[i]), radius);
    std::uint32_t seed = texture.id * 2654435761u + 1u;
    const auto next = [&seed]
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f;
    };
    const int dots = std::clamp(static_cast<int>(r.w * r.h / 500.0f), 24, 160);
    const float inset = std::min(radius, 6.0f);
    for (int i = 0; i < dots; ++i)
    {
        const float x = r.x + inset + next() * (r.w - 2.0f * inset - 1.5f);
        const float y = r.y + inset + next() * (r.h - 2.0f * inset - 1.5f);
        list.rounded_rect({x, y, 1.5f, 1.5f}, 0.0f,
                          i % 2 == 0 ? tone::art_grain : tone::black.with_alpha(tone::low_res_grain));
    }
}

void draw_missing(gfx::DrawList &list, const UiContext &ui, const Rect &box, float radius,
                  const ArtView &view)
{
    const float h = missing_hue(view.title);
    list.gradient_rect(box, radius, gfx::mix(hsl(h, 0.5f, 0.44f), tone::missing_tint, 0.5f),
                       gfx::mix(hsl(h, 0.45f, 0.2f), tone::missing_tint, 0.62f));
    const ui::FontRef &face = view.face != nullptr ? *view.face : ui.fonts.semibold;
    if (face.font == nullptr)
        return;
    const std::string letters = initials(view.title);
    const bool titled = box.h >= metric::art_title_min_h && !view.title.empty();
    const float size = std::min(box.h * (titled ? 0.22f : 0.4f), box.w * 0.34f);
    const float centre = titled ? box.y + box.h * 0.4f : box.cy();
    if (!letters.empty())
        ui::text(list, face, letters, box.cx(), centre + size * 0.36f, size, tone::cream,
                 gfx::Align::center);
    if (!titled)
        return;
    const float room = box.w - 32.0f;
    ui::paragraph(list, face, view.title, box.cx(), box.y + box.h * 0.64f, metric::secondary,
                  room, metric::secondary * 1.25f, tone::cream.with_alpha(0.86f), 2,
                  gfx::Align::center);
}
} // namespace

ArtFit art_fit(const ArtView &view, const Rect &box)
{
    if (view.kind == ArtView::Kind::waiting)
        return ArtFit::skeleton;
    if (view.kind == ArtView::Kind::missing || view.texture.id == 0 || view.texture.height <= 0 ||
        box.h <= 0.0f)
        return ArtFit::missing;
    if (view.role == ArtRole::logo)
        return view.facts.plate == ArtPlate::opaque ? ArtFit::logo_opaque : ArtFit::logo_plate;
    if (view.fallback)
        return ArtFit::contain;
    const float ratio =
        static_cast<float>(view.texture.width) / static_cast<float>(view.texture.height);
    return std::abs(ratio / (box.w / box.h) - 1.0f) <= tone::art_ratio_slack ? ArtFit::cover
                                                                              : ArtFit::contain;
}

float missing_hue(std::string_view title)
{
    constexpr float kClear = 20.0f; // degrees from any coloured source dot
    float hue = static_cast<float>(hash(title) % 360u);
    for (int tries = 0; tries < 36; ++tries)
    {
        bool near = false;
        for (const Color &dot : tone::source_dots)
        {
            float saturation = 0.0f;
            const float dot_hue = hue_of(dot, &saturation);
            near = near || (saturation > 0.3f && hue_distance(hue, dot_hue) < kClear);
        }
        if (!near)
            break;
        hue = std::fmod(hue + 10.0f, 360.0f);
    }
    return hue;
}

std::string initials(std::string_view title)
{
    std::string out;
    bool start = true;
    int taken = 0;
    for (std::size_t at = 0; at < title.size() && taken < 2;)
    {
        const std::size_t begin = at;
        const std::uint32_t c = gfx::next_codepoint(title, &at);
        // Spaces and punctuation part words (an apostrophe does not).
        if (c <= 0x20 || (c < 0x80 && c != '\'' && !std::isalnum(static_cast<unsigned char>(c))) ||
            (c >= 0x2000 && c <= 0x206f) || c == 0x3000)
        {
            start = true;
            continue;
        }
        if (!start)
            continue;
        start = false;
        if (c >= 'a' && c <= 'z')
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        else
            out.append(title.substr(begin, at - begin));
        ++taken;
    }
    return out;
}

void stand_in(ArtView &view, const ImageTexture &fill, const ImageTexture &backdrop,
              std::string_view badge)
{
    view.fallback = true;
    view.fill = fill.id != 0 ? fill : backdrop;
    view.badge = badge;
}

void draw_art(gfx::DrawList &list, const UiContext &ui, const Rect &box, float radius,
              const ArtView &view)
{
    const ArtFit fit = art_fit(view, box);
    if (fit == ArtFit::skeleton)
    {
        draw_skeleton_block(list, box, radius, ui.clock, ui.reduce_motion);
        return;
    }
    const float opacity = std::clamp(view.opacity, 0.0f, 1.0f);
    // Fading in over the still block it replaces.
    if (opacity < 1.0f)
        list.rounded_rect(box, radius, tone::skeleton_block);
    list.push_opacity(opacity);
    const float bright = view.focused ? 1.0f : tone::art_idle;
    const Color tint{bright, bright, bright, 1.0f};
    const auto picture = [&](const Rect &r, const Rect &uv, float corner)
    {
        if (view.facts.low_res && view.role != ArtRole::logo)
            draw_low_res(list, view.texture, r, uv, tint, corner);
        else
            list.image(view.texture.id, r, uv, tint, corner);
    };
    switch (fit)
    {
    case ArtFit::cover:
    case ArtFit::logo_opaque:
        picture(box, cover_uv(view.texture, box), radius);
        break;
    case ArtFit::contain:
    {
        if (view.fill.id != 0)
        {
            list.image(view.fill.id, box, cover_uv(view.fill, box), tint, radius);
            list.rounded_rect(box, radius, tone::art_fill.with_alpha(0.45f));
        }
        else
            list.rounded_rect(box, radius, tone::art_fill);
        const Rect r = contained(view.texture, box, view.fallback ? tone::logo_scale : 1.0f);
        picture(r, {0, 0, 1, 1}, view.fallback ? 8.0f : 0.0f);
        break;
    }
    case ArtFit::logo_plate:
        list.rounded_rect(box, radius,
                          view.facts.plate == ArtPlate::light ? tone::plate_light
                                                              : tone::plate_dark);
        list.image(view.texture.id, contained(view.texture, box, tone::logo_scale), {0, 0, 1, 1},
                   tint);
        break;
    case ArtFit::missing:
        draw_missing(list, ui, box, radius, view);
        break;
    case ArtFit::skeleton:
        break;
    }
    if (!view.focused)
        list.rounded_rect(box, radius, tone::art_dim);
    if (fit == ArtFit::contain && view.fallback && !view.badge.empty() &&
        ui.fonts.semibold.font != nullptr)
    {
        const float size = metric::secondary;
        const float w = ui.fonts.semibold.measure(view.badge, size) + 28.0f;
        const Rect pill{box.x + 12.0f, box.y + box.h - 52.0f, std::min(w, box.w - 24.0f), 40.0f};
        list.rounded_rect(pill, pill.h * 0.5f, tone::art_badge);
        ui::text(list, ui.fonts.semibold,
                 ui.fonts.semibold.font->fit(view.badge, size, pill.w - 28.0f), pill.x + 14.0f,
                 pill.y + 28.0f, size, tone::cream);
    }
    list.pop_opacity();
}

} // namespace ptv::widgets
