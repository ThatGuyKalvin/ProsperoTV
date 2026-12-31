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
#include <vector>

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

// A picture too small for its box: softened by a fraction of a pixel.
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
}

// A whole picture's edges melt into what is behind it, along the sides it leaves bare.
void feather(gfx::DrawList &list, const Rect &r, const Rect &box, Color edge)
{
    if (r.h < box.h - 1.0f)
    {
        const float band = std::min(r.h * 0.22f, 40.0f);
        list.gradient_rect({r.x, r.y, r.w, band}, 0.0f, edge, edge.with_alpha(0.0f));
        list.gradient_rect({r.x, r.y + r.h - band, r.w, band}, 0.0f, edge.with_alpha(0.0f), edge);
    }
    if (r.w < box.w - 1.0f)
    {
        const float band = std::min(r.w * 0.22f, 40.0f);
        list.gradient_rect_h({r.x, r.y, band, r.h}, 0.0f, edge, edge.with_alpha(0.0f));
        list.gradient_rect_h({r.x + r.w - band, r.y, band, r.h}, 0.0f, edge.with_alpha(0.0f),
                             edge);
    }
}

bool rtl_letter(std::uint32_t c)
{
    return (c >= 0x0590 && c <= 0x08ff) || (c >= 0xfb1d && c <= 0xfdff) ||
           (c >= 0xfe70 && c <= 0xfeff);
}

bool same_word(std::string_view word, std::string_view lower)
{
    return word.size() == lower.size() &&
           std::equal(word.begin(), word.end(), lower.begin(), [](char a, char b)
                      { return std::tolower(static_cast<unsigned char>(a)) == b; });
}

bool number_word(std::string_view word)
{
    if (std::all_of(word.begin(), word.end(),
                    [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }))
        return true;
    for (const std::string_view roman : {"I", "II", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X"})
        if (word == roman)
            return true;
    return false;
}

void draw_missing(gfx::DrawList &list, const UiContext &ui, const Rect &box, float radius,
                  const ArtView &view)
{
    const tone::Ground &ground = tone::missing_grounds[missing_ground(view.title)];
    list.gradient_rect(box, radius, ground.top, ground.bottom);
    // Light from above, as on the page's glass.
    list.gradient_rect({box.x, box.y, box.w, box.h * 0.45f}, radius, tone::cream.with_alpha(0.07f),
                       tone::cream.with_alpha(0.0f));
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
    // A short rule in the ground's light between the letters and the words.
    list.rounded_rect({box.cx() - 14.0f, box.y + box.h * 0.555f, 28.0f, 2.0f}, 1.0f,
                      ground.accent.with_alpha(0.8f));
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

std::size_t missing_ground(std::string_view title)
{
    return hash(title) % tone::missing_grounds.size();
}

std::string initials(std::string_view title)
{
    // A lead tag: "[US] ", "(DE) ", or a short capital prefix before ':' or '|'.
    std::size_t at = title.find_first_not_of(' ');
    if (at == std::string_view::npos)
        return {};
    if (const char open = title[at]; open == '[' || open == '(' || open == '{')
    {
        const char close = open == '[' ? ']' : open == '(' ? ')' : '}';
        if (const auto end = title.find(close, at); end != std::string_view::npos)
            at = end + 1;
    }
    else if (const auto mark = title.find_first_of(":|", at);
             mark != std::string_view::npos && mark - at <= 6 &&
             std::all_of(title.begin() + static_cast<std::ptrdiff_t>(at),
                         title.begin() + static_cast<std::ptrdiff_t>(mark), [](char c)
                         { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' '; }))
        at = mark + 1;
    // The words: spaces and punctuation part them (an apostrophe does not).
    std::vector<std::string_view> words;
    std::size_t begin = at;
    for (std::size_t i = at; i < title.size();)
    {
        std::size_t next = i;
        const std::uint32_t c = gfx::next_codepoint(title, &next);
        if (c <= 0x20 || (c < 0x80 && c != '\'' && !std::isalnum(static_cast<unsigned char>(c))) ||
            (c >= 0x2000 && c <= 0x206f) || c == 0x3000)
        {
            if (i > begin)
                words.push_back(title.substr(begin, i - begin));
            begin = next;
        }
        i = next;
    }
    if (begin < title.size())
        words.push_back(title.substr(begin));
    // Those that tell the title apart.
    std::vector<std::string_view> telling;
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        std::string_view word = words[i];
        bool skip = number_word(word);
        for (const std::string_view article :
             {"the", "a", "an", "der", "die", "das", "ein", "eine", "le", "la", "les", "un",
              "une", "el", "los", "las", "il", "lo", "gli", "het", "een", "de"})
            skip = skip || same_word(word, article);
        for (const std::string_view part : {"part", "pt", "vol", "volume", "chapter", "teil",
                                            "partie", "parte", "deel", "season", "staffel"})
            skip = skip || (same_word(word, part) && i + 1 < words.size() &&
                            number_word(words[i + 1]));
        // L'Odyssée, d'Artagnan: the word after the elision.
        if (word.size() > 2 && word[1] == '\'' &&
            std::isalpha(static_cast<unsigned char>(word[0])) != 0)
            word.remove_prefix(2);
        if (!skip)
            telling.push_back(word);
    }
    if (telling.empty())
        telling = words;
    std::string out;
    for (std::size_t i = 0; i < telling.size() && i < 2; ++i)
    {
        std::size_t end = 0;
        const std::uint32_t c = gfx::next_codepoint(telling[i], &end);
        if (c >= 'a' && c <= 'z')
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        else
            out.append(telling[i].substr(0, end));
        if (rtl_letter(c))
            break; // one letter reads as initials there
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
        // The fill, dimmed so the picture leads; the plain fill colour without one.
        const Color veil = view.fill.id != 0 ? tone::art_fill.with_alpha(0.5f) : tone::art_fill;
        if (view.fill.id != 0)
            list.image(view.fill.id, box, cover_uv(view.fill, box), tint, radius);
        list.rounded_rect(box, radius, veil);
        const Rect r = contained(view.texture, box, view.fallback ? tone::logo_scale : 1.0f);
        if (view.fallback)
        {
            // A card of its own, lifted off the fill.
            list.shadow({r.x, r.y + 6.0f, r.w, r.h}, 8.0f, 24.0f, tone::black.with_alpha(0.45f));
            picture(r, {0, 0, 1, 1}, 8.0f);
        }
        else
        {
            picture(r, {0, 0, 1, 1}, 0.0f);
            feather(list, r, box, veil);
        }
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
