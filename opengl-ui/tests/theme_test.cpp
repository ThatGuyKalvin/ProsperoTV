// ProsperoTV - Dusk extended: text, focus and dots stay readable over the sky.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/theme.hpp"
#include "tv/widgets/tokens.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace
{
using ptv::Color;
namespace tone = ptv::tone;

double linear(double v)
{
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

double luminance(Color c)
{
    return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b);
}

double ratio(Color a, Color b)
{
    const double x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// fg over an opaque bg, as the page composites it.
Color over(Color fg, Color bg)
{
    const float a = fg.a;
    return {fg.r * a + bg.r * (1 - a), fg.g * a + bg.g * (1 - a), fg.b * a + bg.b * (1 - a), 1.0f};
}

Color hsl(double h, double s, double l)
{
    const double a = s * std::min(l, 1 - l);
    const auto f = [&](double n)
    {
        const double k = std::fmod(n + h / 30, 12);
        return static_cast<float>(l - a * std::max(-1.0, std::min({k - 3, 9 - k, 1.0})));
    };
    return {f(0), f(8), f(4), 1.0f};
}

// CIEDE2000, as the prototype's contrast.js computes it.
double delta_e(Color c1, Color c2)
{
    const auto lab = [](Color c)
    {
        const double r = linear(c.r), g = linear(c.g), b = linear(c.b);
        const double x = (r * 0.4124 + g * 0.3576 + b * 0.1805) / 0.95047;
        const double y = r * 0.2126 + g * 0.7152 + b * 0.0722;
        const double z = (r * 0.0193 + g * 0.1192 + b * 0.9505) / 1.08883;
        const auto f = [](double t)
        { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116; };
        return std::vector<double>{116 * f(y) - 16, 500 * (f(x) - f(y)), 200 * (f(y) - f(z))};
    };
    const double rad = std::numbers::pi / 180;
    const auto p = lab(c1), q = lab(c2);
    const double C1 = std::hypot(p[1], p[2]), C2 = std::hypot(q[1], q[2]), Cb = (C1 + C2) / 2;
    const double G = 0.5 * (1 - std::sqrt(std::pow(Cb, 7) / (std::pow(Cb, 7) + std::pow(25, 7))));
    const double a1 = p[1] * (1 + G), a2 = q[1] * (1 + G);
    const double C1p = std::hypot(a1, p[2]), C2p = std::hypot(a2, q[2]);
    const auto hue = [&](double a, double b)
    {
        const double v = std::atan2(b, a) / rad;
        return v < 0 ? v + 360 : v;
    };
    const double h1 = hue(a1, p[2]), h2 = hue(a2, q[2]);
    const double dL = q[0] - p[0], dC = C2p - C1p;
    double dh = h2 - h1;
    if (std::abs(dh) > 180)
        dh -= std::copysign(360.0, dh);
    const double dH = 2 * std::sqrt(C1p * C2p) * std::sin(dh / 2 * rad);
    const double Lb = (p[0] + q[0]) / 2, Cbp = (C1p + C2p) / 2;
    double hb = (h1 + h2) / 2;
    if (std::abs(h1 - h2) > 180)
        hb += 180;
    const double T = 1 - 0.17 * std::cos((hb - 30) * rad) + 0.24 * std::cos(2 * hb * rad) +
                     0.32 * std::cos((3 * hb + 6) * rad) - 0.2 * std::cos((4 * hb - 63) * rad);
    const double SL = 1 + 0.015 * (Lb - 50) * (Lb - 50) / std::sqrt(20 + (Lb - 50) * (Lb - 50));
    const double SC = 1 + 0.045 * Cbp, SH = 1 + 0.015 * Cbp * T;
    const double RT = -2 * std::sqrt(std::pow(Cbp, 7) / (std::pow(Cbp, 7) + std::pow(25, 7))) *
                      std::sin(60 * std::exp(-std::pow((hb - 275) / 25, 2)) * rad);
    return std::sqrt(std::pow(dL / SL, 2) + std::pow(dC / SC, 2) + std::pow(dH / SH, 2) +
                     RT * (dC / SC) * (dH / SH));
}

// The brightest pixel of a real render: the kit's aurora shader (llvmpipe, 960x540) over 2,400
// s of drift at rest and leaning to each channel ground, 5,400 frames.
const Color kMeasuredSky{0x90 / 255.f, 0x35 / 255.f, 0x1a / 255.f, 1};

// The lightest the sky gets: the shader's mix (clouds up to 62% and 45% over its top colour)
// at the reach its noise was measured to get to, leaning to any channel's ground (amount
// .15) or, to be safe, to any hue at the prototype's .5.
Color worst_sky()
{
    constexpr float kReach = 0.8f;
    std::vector<std::pair<std::pair<Color, Color>, float>> leans = {{{tone::ember, tone::wine}, 0}};
    for (const auto &g : tone::channel_grounds)
        leans.push_back({{g.accent, g.top}, 0.15f});
    for (int h = 0; h < 360; h += 5)
        leans.push_back({{hsl(h, 0.7, 0.5), hsl(h, 0.7, 0.32)}, 0.5f});
    Color worst = tone::sky_top;
    for (const auto &[pair, amount] : leans)
    {
        const auto [lean, dark] = pair;
        const Color c1 =
            ptv::gfx::mix(tone::cloud_red, ptv::gfx::mix(lean, tone::night, 0.5f), amount);
        const Color c2 = ptv::gfx::mix(tone::cloud_orange, ptv::gfx::mix(dark, lean, 0.2f), amount);
        const Color sky =
            ptv::gfx::mix(ptv::gfx::mix(tone::sky_top, c1, 0.62f * kReach), c2, 0.45f * kReach);
        if (luminance(sky) > luminance(worst))
            worst = sky;
    }
    return worst;
}

struct Surface
{
    std::string name;
    Color color;
    bool problems = true; // problem text may sit on it
};

// Each surface composited on its worst background: the sky, or white content behind a layer.
std::vector<Surface> surfaces()
{
    const Color sky = worst_sky();
    const Color white{1, 1, 1, 1};
    const ptv::ui::Theme theme = ptv::dusk();
    const Color glass = over(theme.surface, sky);
    std::vector<Surface> out = {
        {"s1", over(tone::s1, sky)},
        {"selected", over(tone::selected, sky)},
        {"page", over(tone::page, sky)},
        {"theme surface", glass},
        // Today's raised kit surface: problem text goes on s1 or s2 (3i1).
        {"theme surface_high on surface", over(theme.surface_high, glass), false},
        {"panel_lit", tone::panel_lit}};
    for (const auto &[name, layer] : {std::pair{"sheet", tone::sheet},
                                      {"dialog", tone::dialog},
                                      {"form", tone::form},
                                      {"keyboard", tone::keyboard}})
    {
        out.push_back({std::string(name) + " on sky", over(layer, sky)});
        out.push_back({std::string(name) + " on white", over(layer, white)});
    }
    return out;
}

} // namespace

TEST(Theme, WorstSkyIsAtLeastTheBrightestRenderedPixel)
{
    EXPECT_GE(luminance(worst_sky()), luminance(kMeasuredSky));
    // The prototype's #663811 (both clouds at 30%) was darker than the real sky.
    EXPECT_GT(luminance(kMeasuredSky),
              luminance(Color{0x66 / 255.f, 0x38 / 255.f, 0x11 / 255.f, 1}));
}

TEST(Theme, SmallAccentTextMeetsContrast)
{
    const Color sky = worst_sky();
    EXPECT_GE(ratio(tone::accent_text, sky), 4.5) << "on the sky";
    for (const auto &surface : surfaces())
        EXPECT_GE(ratio(tone::accent_text, surface.color), 4.5) << surface.name;
}

TEST(Theme, TextPairsMeetContrast)
{
    const Color sky = worst_sky();
    // Body text: 4.5:1 on every surface. The plain sky carries only text and muted text.
    for (const auto &[role, color] : {std::pair{"text", tone::cream}, {"muted", tone::muted}})
        EXPECT_GE(ratio(over(color, sky), sky), 4.5) << role << " on the sky";
    for (const auto &surface : surfaces())
    {
        for (const auto &[role, color] : {std::pair{"text", tone::cream}, {"muted", tone::muted}})
            EXPECT_GE(ratio(over(color, surface.color), surface.color), 4.5)
                << role << " on " << surface.name;
        if (surface.problems)
            EXPECT_GE(ratio(tone::bad, surface.color), 4.5) << "problem on " << surface.name;
    }
    // Large text and controls: 3:1, the sky included.
    std::vector<Surface> all = surfaces();
    all.push_back({"sky", sky});
    for (const auto &surface : all)
        for (const auto &[role, color] : {std::pair{"accent", tone::accent},
                                          {"good", tone::good},
                                          {"wait", tone::wait},
                                          {"field error", tone::field_error}})
            EXPECT_GE(ratio(color, surface.color), 3.0) << role << " on " << surface.name;
    // Labels on filled controls.
    const ptv::ui::Theme theme = ptv::dusk();
    EXPECT_GE(ratio(theme.on_primary, theme.primary), 4.5);
    EXPECT_GE(ratio(tone::ink, tone::accent), 4.5);
    EXPECT_GE(ratio(tone::cream, over(tone::selected, sky)), 4.5);
}

TEST(Theme, FocusOutlineIsAtLeastThreeToOne)
{
    const ptv::ui::Theme theme = ptv::dusk();
    EXPECT_EQ(theme.focus_width, ptv::metric::focus_width);
    EXPECT_EQ(theme.focus_gap, ptv::metric::focus_gap);
    std::vector<Surface> all = surfaces();
    all.push_back({"sky", worst_sky()});
    for (const auto &surface : all)
        EXPECT_GE(ratio(theme.focus, surface.color), 3.0) << surface.name;
}

TEST(Theme, SourceDotsAreDistinct)
{
    const Color sky = worst_sky();
    const auto &dots = tone::source_dots;
    for (std::size_t i = 0; i < dots.size(); ++i)
    {
        EXPECT_GE(ratio(dots[i], sky), 3.0) << "dot " << i;
        EXPECT_GE(delta_e(dots[i], tone::accent), 20.0) << "dot " << i << " and accent";
        EXPECT_GE(delta_e(dots[i], tone::bad), 20.0) << "dot " << i << " and bad";
        for (std::size_t j = 0; j < i; ++j)
            EXPECT_GE(delta_e(dots[i], dots[j]), 20.0) << "dots " << j << " and " << i;
    }
    // Assigned by position, cycled past the end.
    EXPECT_EQ(tone::source_dot(9).r, dots[1].r);
    EXPECT_EQ(tone::source_dot(9).b, dots[1].b);
}

TEST(Theme, WaitIsNotUsedForProblems)
{
    const auto same = [](Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b; };
    const ptv::ui::Theme theme = ptv::dusk();
    EXPECT_TRUE(same(theme.danger, tone::bad));
    EXPECT_TRUE(same(tone::field_error, tone::bad));
    EXPECT_TRUE(same(theme.warning, tone::wait));
    // Too close to the accent to mean "problem" (prototype: ΔE 17.8); bad is clear of it.
    EXPECT_LT(delta_e(tone::wait, tone::accent), 20.0);
    EXPECT_GE(delta_e(tone::bad, tone::accent), 20.0);
}
