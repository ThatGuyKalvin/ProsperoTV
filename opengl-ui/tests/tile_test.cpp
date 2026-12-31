// ProsperoTV - Tiles with every art state, and the backdrop.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/save_file.hpp"
#include "host_platform.hpp"
#include "tv/art_service.hpp"
#include "tv/draw.hpp"
#include "tv/font_shape.hpp"
#include "tv/theme.hpp"
#include "tv/widgets/art_view.hpp"
#include "tv/widgets/backdrop.hpp"
#include "tv/widgets/skeleton.hpp"
#include "tv/widgets/tile.hpp"
#include "tv/widgets/tokens.hpp"
#include "tv/workers.hpp"

#include <gtest/gtest.h>
#include <png.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace
{
using ptv::ArtPriority;
using ptv::ArtRole;
using ptv::widgets::ArtFit;
using ptv::widgets::ArtView;
using Kind = ptv::ArtState::Kind;
using Clock = std::chrono::steady_clock;

constexpr hui::gfx::Rect kPoster{96, 282, 184, 276};

struct Fonts
{
    hui::gfx::Font regular, semibold;
    hui::ui::Fonts fonts;
    Fonts()
    {
        load("inter-regular.huifont", &regular, &fonts.regular, 0xf1000001u);
        load("inter-semibold.huifont", &semibold, &fonts.semibold, 0xf1000002u);
        fonts.display = fonts.mono = fonts.pixel = fonts.hand = fonts.semibold;
    }
    static void load(const char *name, hui::gfx::Font *font, hui::ui::FontRef *ref,
                     std::uint32_t handle)
    {
        const char *dir = std::getenv("KIT_FONTS");
        std::string data;
        const std::string path = std::string(dir != nullptr ? dir : ".") + "/" + name;
        if (!hui::save::read_file(path, &data, 64u << 20) || !font->load(data))
        {
            ADD_FAILURE() << "cannot load " << path;
            return;
        }
        ref->font = font;
        ref->texture = handle;
    }
};

const hui::ui::Fonts &fonts()
{
    static const Fonts set;
    return set.fonts;
}

ptv::UiContext context(bool reduce_motion = false)
{
    ptv::UiContext ui(fonts(), ptv::dusk());
    ui.reduce_motion = reduce_motion;
    ui.clock = 0.35f;
    return ui;
}

// What one draw put down: each image's texture and rect, and how many glyphs.
struct Drawn
{
    struct Image
    {
        std::uint32_t texture;
        hui::gfx::Rect rect;
        float alpha;
    };
    std::vector<Image> images;
    unsigned glyphs = 0, shapes = 0;
};
Drawn read(const hui::gfx::DrawList &list)
{
    Drawn out;
    for (const auto &run : list.runs())
        for (std::uint32_t i = run.first; i < run.first + run.count && !run.mesh; ++i)
        {
            const auto &item = list.instances()[i];
            const auto shape = static_cast<hui::gfx::Shape>(static_cast<int>(item.params[3]));
            if (shape == hui::gfx::Shape::image)
                out.images.push_back(
                    {run.texture,
                     {item.rect[0], item.rect[1], item.rect[2], item.rect[3]},
                     item.color_top[3]});
            else if (shape == hui::gfx::Shape::glyph)
                ++out.glyphs;
            else
                ++out.shapes;
        }
    return out;
}
const Drawn::Image *image_of(const Drawn &drawn, std::uint32_t texture)
{
    const auto at = std::find_if(drawn.images.begin(), drawn.images.end(),
                                 [&](const Drawn::Image &image) { return image.texture == texture; });
    return at == drawn.images.end() ? nullptr : &*at;
}
bool same(const hui::gfx::Rect &a, const hui::gfx::Rect &b)
{
    return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f &&
           std::abs(a.w - b.w) < 0.01f && std::abs(a.h - b.h) < 0.01f;
}

ArtView picture(std::uint32_t id, int width, int height)
{
    ArtView view;
    view.kind = ArtView::Kind::ok;
    view.texture = {id, width, height};
    return view;
}

std::vector<std::uint8_t> png_picture(unsigned width, unsigned height)
{
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4, 180);
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = width;
    png.height = height;
    png.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = 0;
    EXPECT_NE(png_image_write_to_memory(&png, nullptr, &size, 0, pixels.data(), 0, nullptr), 0);
    std::vector<std::uint8_t> bytes(size);
    EXPECT_NE(png_image_write_to_memory(&png, bytes.data(), &size, 0, pixels.data(), 0, nullptr),
              0);
    bytes.resize(size);
    png_image_free(&png);
    return bytes;
}

// The art service against the stand-in network, as the screens use it.
class Tile : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-tile-XXXXXX";
        dir_ = mkdtemp(pattern);
        host::set_network(true, "", 0);
        host::set_unix_time(1000);
    }
    void TearDown() override
    {
        for (const auto hold : holds_)
            host::release(hold);
        host::release_workers();
        EXPECT_TRUE(soon([&] { return jobs_.alive() == 0; }));
        host::set_monotonic_us(0);
        host::reset();
        std::filesystem::remove_all(dir_);
    }
    std::string serve(const std::string &name, unsigned width, unsigned height)
    {
        const auto url = "https://art.example.test/" + name + ".png";
        const auto bytes = png_picture(width, height);
        const auto file = dir_ + "/" + name;
        std::ofstream(file, std::ios::binary)
            .write(reinterpret_cast<const char *>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        host::set_network_response(url, file);
        return url;
    }
    void resume(ptv::ArtService &art)
    {
        art.resume([this](const ptv::ImagePixels &) { return ++texture_; },
                   [](std::uint32_t) {}, &jobs_);
    }
    static bool soon(const std::function<bool()> &done, int seconds = 10)
    {
        const auto until = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < until)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    }
    // What a screen does with a state: draw.cpp's art_view, at the host clock's now.
    static ArtView view_of(const ptv::ArtState &state, ArtRole role, bool reduce_motion = false)
    {
        return ptv::art_view(context(reduce_motion), state, role);
    }

    ptv::jobs::Scheduler jobs_{nullptr};
    std::string dir_;
    std::vector<unsigned> holds_;
    std::uint32_t texture_ = 0;
};

} // namespace

TEST_F(Tile, SkeletonUntilDecidedNeverBroken)
{
    const std::string gone = "https://art.example.test/gone.png";
    const auto late = serve("late", 200, 300);
    const std::vector<ptv::ArtCandidate> candidates{{gone}, {late}};
    const ptv::ArtRequest request{"title-1", ArtRole::poster, candidates, ArtPriority::visible};
    ptv::ArtService art;
    resume(art);
    holds_.push_back(host::hold({"ptv-art", "network.transfer"}));
    art.want({&request, 1});
    ASSERT_TRUE(soon([&] { return host::held(holds_.back()); }));
    const auto ui = context();
    // On its way: the block in the poster's shape, and nothing else.
    for (int frame = 0; frame < 5; ++frame)
    {
        art.want({&request, 1});
        const auto view = view_of(art.state("title-1", ArtRole::poster), ArtRole::poster);
        EXPECT_EQ(ptv::widgets::art_fit(view, kPoster), ArtFit::skeleton);
        hui::gfx::DrawList list;
        ptv::widgets::draw_art(list, ui, kPoster, 12, view);
        const auto drawn = read(list);
        EXPECT_TRUE(drawn.images.empty());
        EXPECT_EQ(drawn.glyphs, 0u);
        ASSERT_FALSE(list.instances().empty());
        EXPECT_TRUE(same({list.instances()[0].rect[0], list.instances()[0].rect[1],
                          list.instances()[0].rect[2], list.instances()[0].rect[3]},
                         kPoster));
    }
    host::release(holds_.back());
    // The first candidate's 404 is no decision: the tile stays a skeleton until the second.
    ASSERT_TRUE(soon(
        [&]
        {
            art.want({&request, 1});
            const auto state = art.state("title-1", ArtRole::poster);
            EXPECT_NE(state.kind, Kind::missing);
            return state.kind == Kind::ok;
        }));
    const auto state = art.state("title-1", ArtRole::poster);
    EXPECT_EQ(state.candidate, 1u);
    hui::gfx::DrawList list;
    ptv::widgets::draw_art(list, ui, kPoster, 12, view_of(state, ArtRole::poster, true));
    ASSERT_NE(image_of(read(list), state.texture.id), nullptr);
    // Reduce motion: one still block, no band of light.
    hui::gfx::DrawList still;
    ptv::widgets::draw_art(still, context(true), kPoster, 12, ArtView{});
    ASSERT_EQ(still.instances().size(), 1u);
    EXPECT_NEAR(still.instances()[0].color_top[3], ptv::tone::skeleton_block.a, 0.002f);
    hui::gfx::DrawList moving;
    ptv::widgets::draw_art(moving, context(false), kPoster, 12, ArtView{});
    EXPECT_GT(moving.instances().size(), 1u);
}

TEST_F(Tile, FadeOnlyForNewArrivals)
{
    host::set_monotonic_us(5'000'000);
    const auto fresh = serve("fresh", 200, 300), ahead = serve("ahead", 200, 300);
    ptv::ArtService art;
    resume(art);
    std::vector<ptv::ArtWant> wants{{fresh, ArtRole::poster, ArtPriority::visible},
                                    {ahead, ArtRole::poster, ArtPriority::prefetch}};
    ASSERT_TRUE(soon(
        [&]
        {
            art.want_each(wants);
            return art.find(fresh, ArtRole::poster).id && art.find(ahead, ArtRole::poster).id;
        }));
    // Shown waiting, then arrived: it fades in over motion::art_fade.
    const auto arrived = art.state(fresh, ArtRole::poster);
    ASSERT_EQ(arrived.fade_from_us, 5'000'000u);
    EXPECT_FLOAT_EQ(view_of(arrived, ArtRole::poster).opacity, 0.0f);
    host::set_monotonic_us(5'075'000);
    const auto half = view_of(arrived, ArtRole::poster);
    EXPECT_NEAR(half.opacity, 0.5f, 0.01f);
    hui::gfx::DrawList list;
    ptv::widgets::draw_art(list, context(), kPoster, 12, half);
    const auto faded = read(list);
    const auto *drawn = image_of(faded, arrived.texture.id);
    ASSERT_NE(drawn, nullptr);
    EXPECT_NEAR(drawn->alpha, 0.5f, 0.01f);
    host::set_monotonic_us(5'200'000);
    EXPECT_FLOAT_EQ(view_of(arrived, ArtRole::poster).opacity, 1.0f);
    EXPECT_FLOAT_EQ(view_of(arrived, ArtRole::poster, true).opacity, 1.0f); // reduce motion
    // Already here when it scrolls into view (the page ahead): at once.
    wants[1].priority = ArtPriority::visible;
    art.want_each(wants);
    EXPECT_EQ(art.state(ahead, ArtRole::poster).fade_from_us, 0u);
    // Kept across playback: at once.
    art.suspend();
    resume(art);
    art.want_each(wants);
    ASSERT_NE(art.find(fresh, ArtRole::poster).id, 0u);
    EXPECT_EQ(art.state(fresh, ArtRole::poster).fade_from_us, 0u);
    hui::gfx::DrawList at_once;
    ptv::widgets::draw_art(at_once, context(), kPoster, 12,
                           view_of(art.state(fresh, ArtRole::poster), ArtRole::poster));
    const auto now = read(at_once);
    const auto *kept = image_of(now, art.find(fresh, ArtRole::poster).id);
    ASSERT_NE(kept, nullptr);
    EXPECT_FLOAT_EQ(kept->alpha, 1.0f);
}

TEST_F(Tile, OddRatioUsesTheFill)
{
    // From the service: a 16:9 picture asked for as a poster comes with its fill.
    const auto wide = serve("wide", 320, 180);
    ptv::ArtService art;
    resume(art);
    const std::vector<ptv::ArtWant> wants{{wide, ArtRole::poster, ArtPriority::visible}};
    ASSERT_TRUE(soon(
        [&]
        {
            art.want_each(wants);
            return art.state(wide, ArtRole::poster).kind == Kind::ok;
        }));
    const auto state = art.state(wide, ArtRole::poster);
    ASSERT_NE(state.fill.id, 0u);
    const auto view = view_of(state, ArtRole::poster, true);
    EXPECT_EQ(ptv::widgets::art_fit(view, kPoster), ArtFit::contain);
    hui::gfx::DrawList list;
    ptv::widgets::draw_art(list, context(), kPoster, 12, view);
    const auto drawn = read(list);
    const auto *fill = image_of(drawn, state.fill.id);
    const auto *whole = image_of(drawn, state.texture.id);
    ASSERT_NE(fill, nullptr);
    ASSERT_NE(whole, nullptr);
    EXPECT_TRUE(same(fill->rect, kPoster)); // the fill covers the box
    EXPECT_NEAR(whole->rect.w, kPoster.w, 0.01f);
    EXPECT_NEAR(whole->rect.h, kPoster.w * 180.0f / 320.0f, 0.5f); // whole, centred
    EXPECT_NEAR(whole->rect.y + whole->rect.h * 0.5f, kPoster.cy(), 0.01f);

    // Within 8% of 2:3 covers the box; the rest is contained.
    EXPECT_EQ(ptv::widgets::art_fit(picture(1, 300, 450), kPoster), ArtFit::cover);
    EXPECT_EQ(ptv::widgets::art_fit(picture(1, 300, 425), kPoster), ArtFit::cover);
    EXPECT_EQ(ptv::widgets::art_fit(picture(1, 300, 380), kPoster), ArtFit::contain);
    // With no fill of its own: the fill colour behind it.
    hui::gfx::DrawList plain;
    ptv::widgets::draw_art(plain, context(), kPoster, 12, picture(7, 320, 180));
    ASSERT_FALSE(plain.instances().empty());
    EXPECT_NEAR(plain.instances()[0].color_top[0], ptv::tone::art_fill.r, 0.002f);
    // A logo: contained at 78% on its plate; an opaque one fills its box.
    auto logo = picture(9, 100, 100);
    logo.role = ArtRole::logo;
    logo.facts.plate = ptv::ArtPlate::light;
    const hui::gfx::Rect box{0, 0, 300, 100};
    EXPECT_EQ(ptv::widgets::art_fit(logo, box), ArtFit::logo_plate);
    hui::gfx::DrawList plate;
    ptv::widgets::draw_art(plate, context(), box, 16, logo);
    EXPECT_NEAR(plate.instances()[0].color_top[0], ptv::tone::plate_light.r, 0.002f);
    const auto plated = read(plate);
    const auto *mark = image_of(plated, 9);
    ASSERT_NE(mark, nullptr);
    EXPECT_NEAR(mark->rect.h, 78.0f, 0.01f);
    logo.facts.plate = ptv::ArtPlate::opaque;
    EXPECT_EQ(ptv::widgets::art_fit(logo, box), ArtFit::logo_opaque);
    // Too small for its box: softened, and nothing scattered over it.
    auto low = picture(5, 300, 450);
    low.facts.low_res = true;
    hui::gfx::DrawList soft;
    ptv::widgets::draw_art(soft, context(), kPoster, 12, low);
    const auto softened = read(soft);
    EXPECT_EQ(softened.images.size(), 4u);
    EXPECT_LE(softened.shapes, 1u); // the idle tint at most
    // A wide picture's bare top and bottom melt into the fill.
    hui::gfx::DrawList edges;
    ptv::widgets::draw_art(edges, context(), kPoster, 12, picture(7, 320, 180));
    EXPECT_GE(read(edges).shapes, 3u); // the fill colour and two soft edges
}

TEST_F(Tile, MissingShowsInitialsAndTitle)
{
    // Every candidate failed: missing, never a skeleton for ever.
    const std::vector<ptv::ArtCandidate> none{{"https://art.example.test/a.png"},
                                              {"https://art.example.test/b.png"}};
    const ptv::ArtRequest request{"lost", ArtRole::poster, none, ArtPriority::visible};
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(soon(
        [&]
        {
            art.want({&request, 1});
            return art.state("lost", ArtRole::poster).kind == Kind::missing;
        }));
    auto view = view_of(art.state("lost", ArtRole::poster), ArtRole::poster);
    EXPECT_EQ(ptv::widgets::art_fit(view, kPoster), ArtFit::missing);

    EXPECT_EQ(ptv::widgets::initials("Lantern Bay (2024)"), "LB");
    EXPECT_EQ(ptv::widgets::initials("the little astronomer"), "LA");
    EXPECT_EQ(ptv::widgets::initials("Midnight"), "M");
    EXPECT_EQ(ptv::widgets::initials("Ölberg – Süd"), "ÖS");
    // The words that tell titles apart: no "Part 2", numbers, articles or lead tags.
    EXPECT_EQ(ptv::widgets::initials("Part 2: A Journey Through the Valley"), "JT");
    EXPECT_EQ(ptv::widgets::initials("Copper Zone Sport 56"), "CZ");
    EXPECT_EQ(ptv::widgets::initials("[US] Harbour News"), "HN");
    EXPECT_EQ(ptv::widgets::initials("UK | Evening Report"), "ER");
    EXPECT_EQ(ptv::widgets::initials("DE: Die Nacht"), "N");
    EXPECT_EQ(ptv::widgets::initials("L'Odyssée bleue"), "OB");
    EXPECT_EQ(ptv::widgets::initials("Rocky II"), "R");
    EXPECT_EQ(ptv::widgets::initials("24"), "2"); // nothing else to go by
    // Right to left: one letter.
    EXPECT_EQ(ptv::widgets::initials("قناة الأخبار"), "ق");
    EXPECT_EQ(ptv::widgets::initials("ערוץ החדשות"), "ע");
    view.title = "Lantern Bay";
    const auto ui = context();
    hui::gfx::DrawList poster;
    ptv::widgets::draw_art(poster, ui, kPoster, 12, view);
    const auto large = read(poster);
    EXPECT_TRUE(large.images.empty());
    // "LB", then the title's ten letters (and its space, if the face draws one).
    EXPECT_GE(large.glyphs, 2u + 10u);
    EXPECT_LE(large.glyphs, 2u + 11u);
    // A small tile: the initials only.
    hui::gfx::DrawList small;
    ptv::widgets::draw_art(small, ui, {0, 0, 60, 68}, 8, view);
    EXPECT_EQ(read(small).glyphs, 2u);
    // Its ground is the title's, one of Dusk's warm ones, and never a source dot's hue.
    EXPECT_EQ(ptv::widgets::missing_ground("Lantern Bay"),
              ptv::widgets::missing_ground("Lantern Bay"));
    EXPECT_NEAR(poster.instances()[0].color_top[0],
                ptv::tone::missing_grounds[ptv::widgets::missing_ground("Lantern Bay")].top.r,
                0.002f);
    std::vector<bool> used(ptv::tone::missing_grounds.size());
    for (int i = 0; i < 400; ++i)
        used[ptv::widgets::missing_ground("Title " + std::to_string(i))] = true;
    EXPECT_TRUE(std::all_of(used.begin(), used.end(), [](bool b) { return b; }));
    const auto hue = [](const hui::gfx::Color &c, float *saturation)
    {
        const float high = std::max({c.r, c.g, c.b}), low = std::min({c.r, c.g, c.b});
        const float range = high - low;
        *saturation = range / (1.0f - std::abs(high + low - 1.0f));
        float h = high == c.r   ? std::fmod((c.g - c.b) / range, 6.0f)
                  : high == c.g ? (c.b - c.r) / range + 2.0f
                                : (c.r - c.g) / range + 4.0f;
        return h * 60.0f < 0.0f ? h * 60.0f + 360.0f : h * 60.0f;
    };
    for (const auto &ground : ptv::tone::missing_grounds)
    {
        float s = 0.0f;
        const float h = hue(ground.top, &s);
        EXPECT_TRUE(h <= 30.0f || h >= 280.0f) << h; // warm: Dusk's reds, coppers and plums
        for (const auto &dot : ptv::tone::source_dots)
        {
            float saturation = 0.0f;
            const float d = std::abs(h - hue(dot, &saturation));
            if (saturation > 0.3f)
                EXPECT_GE(std::min(d, 360.0f - d), 20.0f) << h;
        }
    }
}

TEST_F(Tile, TitleBelowIsShapedOnlyWhenVisible)
{
    const auto ui = context();
    ptv::widgets::TileView view;
    view.art = picture(3, 300, 450);
    const std::string first = "Die außergewöhnliche Reise des kleinen Uhrmachers";
    view.title = first;
    const hui::gfx::Rect cell{96, 282, 184, 340};
    // The poster in view, the title under it out of view: no shaping for it.
    const auto art = ptv::widgets::tile_art(cell, ptv::widgets::TileShape::poster);
    auto before = ptv::shaping::texts_shaped();
    hui::gfx::DrawList clipped;
    ptv::widgets::draw_tile(clipped, ui, cell, ptv::widgets::TileShape::poster, view, 0.0f,
                            {0, 0, 1920, art.y + art.h});
    EXPECT_EQ(ptv::shaping::texts_shaped(), before);
    EXPECT_EQ(read(clipped).glyphs, 0u);
    EXPECT_NE(image_of(read(clipped), 3), nullptr);
    // A tile wholly out of view draws nothing.
    hui::gfx::DrawList gone;
    ptv::widgets::draw_tile(gone, ui, {96, 1400, 184, 340}, ptv::widgets::TileShape::poster, view,
                            0.0f);
    EXPECT_TRUE(gone.instances().empty());
    EXPECT_EQ(ptv::shaping::texts_shaped(), before);
    // In view: two lines of it, shaped.
    hui::gfx::DrawList shown;
    ptv::widgets::draw_tile(shown, ui, cell, ptv::widgets::TileShape::poster, view, 1.0f);
    EXPECT_GT(ptv::shaping::texts_shaped(), before);
    const auto drawn = read(shown);
    EXPECT_GT(drawn.glyphs, 10u);
    for (const auto &item : shown.instances())
        if (static_cast<int>(item.params[3]) == static_cast<int>(hui::gfx::Shape::glyph))
            EXPECT_LE(item.rect[1], art.y + art.h + ptv::widgets::kPosterTitleGap + 28.0f + 4.0f);
}

TEST_F(Tile, EpisodeFallsBackToTheSeriesPoster)
{
    const std::string still = "https://art.example.test/episode-still.png";
    const auto series = serve("series", 200, 300);
    // Its group: the same wherever the episode is sorted, a new one when an address changes.
    const auto group = ptv::episode_group("e4", still, series);
    EXPECT_EQ(group, ptv::episode_group("e4", still, series));
    EXPECT_NE(group, ptv::episode_group("e4", "https://art.example.test/other.png", series));
    // Without a picture of its own, the poster's own group, shared by every such episode.
    EXPECT_EQ(ptv::episode_group("e6", "", series), series);
    EXPECT_EQ(ptv::episode_group("e7", "", series), series);
    EXPECT_EQ(ptv::episode_group("e6", still, ""), still);
    const auto want = ptv::group_want(group, ArtRole::poster, ArtPriority::focused);
    EXPECT_EQ(want.url, still);
    EXPECT_EQ(want.fallback, series);
    EXPECT_EQ(want.group(), group);
    EXPECT_EQ(ptv::group_want(series, ArtRole::poster, ArtPriority::visible).url, series);
    ptv::ArtService art;
    resume(art);
    ASSERT_TRUE(soon(
        [&]
        {
            art.want_each({want});
            const auto state = art.state(group, ArtRole::poster);
            EXPECT_NE(state.kind, Kind::missing);
            return state.kind == Kind::ok;
        }));
    const auto state = art.state(group, ArtRole::poster);
    EXPECT_EQ(state.candidate, 1u); // the series' poster
    ASSERT_NE(state.backdrop.id, 0u);
    // As the episodes list fills it (vod_screen.cpp poster_art).
    auto view = view_of(state, ArtRole::poster, true);
    ptv::widgets::stand_in(view, state.fill, state.backdrop, "Episode");
    EXPECT_EQ(ptv::widgets::art_fit(view, kPoster), ArtFit::contain);
    hui::gfx::DrawList list;
    ptv::widgets::draw_art(list, context(), kPoster, 12, view);
    const auto drawn = read(list);
    const auto *fill = image_of(drawn, state.backdrop.id);
    const auto *poster = image_of(drawn, state.texture.id);
    ASSERT_NE(fill, nullptr);
    ASSERT_NE(poster, nullptr);
    EXPECT_TRUE(same(fill->rect, kPoster));
    EXPECT_LT(poster->rect.w, kPoster.w * 0.8f); // whole, over its fill
    EXPECT_EQ(drawn.glyphs, 7u);                 // the badge
    // A re-sort asks for the same groups in another order: nothing starts again.
    const auto shared = ptv::group_want(ptv::episode_group("e6", "", series), ArtRole::poster,
                                        ArtPriority::visible);
    for (int frame = 0; frame < 3; ++frame)
    {
        art.want_each({shared, want});
        const auto again = art.state(group, ArtRole::poster);
        EXPECT_EQ(again.kind, Kind::ok);
        EXPECT_EQ(again.texture.id, state.texture.id);
        EXPECT_EQ(again.fade_from_us, state.fade_from_us);
    }
    // Its still turns up later (its details came in): its own picture takes the stand-in's place.
    const auto own = serve("own", 320, 180);
    const auto later = ptv::group_want(ptv::episode_group("e4", own, series), ArtRole::poster,
                                       ArtPriority::focused);
    ASSERT_TRUE(soon(
        [&]
        {
            art.want_each({later});
            return art.state(later.group(), ArtRole::poster).kind == Kind::ok;
        }));
    const auto mine = art.state(later.group(), ArtRole::poster);
    EXPECT_EQ(mine.candidate, 0u);
    EXPECT_NE(mine.texture.id, state.texture.id);
}

TEST_F(Tile, OnScreenBeforeLookAhead)
{
    // Every job busy with the page ahead, each slow to answer.
    std::vector<ptv::ArtWant> wants;
    for (std::size_t i = 0; i < ptv::ArtService::kJobs; ++i)
    {
        const auto url = serve("ahead-" + std::to_string(i), 200, 300);
        host::set_art_delay(url, 20000);
        wants.push_back({url, ArtRole::poster, ArtPriority::prefetch});
    }
    ptv::ArtService art;
    resume(art);
    for (int frame = 0; frame < 3; ++frame)
        art.want_each(wants);
    // A tile scrolls into view: one of them makes way, and it is not kept waiting 20 s.
    const auto seen = serve("seen", 200, 300);
    wants.push_back({seen, ArtRole::poster, ArtPriority::visible});
    ASSERT_TRUE(soon(
        [&]
        {
            art.want_each(wants);
            return art.state(seen, ArtRole::poster).kind == Kind::ok;
        },
        8));
    EXPECT_EQ(art.state(wants[0].url, ArtRole::poster).kind, Kind::waiting);
}

TEST(Backdrop, MirrorsInRtl)
{
    const hui::gfx::Rect page{0, 0, 1920, 1080};
    const ptv::widgets::BackdropView view{{11, 96, 144}, 1.0f};
    const auto scrim_of = [](const hui::gfx::DrawList &list)
    {
        // The start-side scrim: the first plain shape as wide as 58% of the picture.
        for (const auto &item : list.instances())
            if (static_cast<int>(item.params[3]) == 0 &&
                std::abs(item.rect[2] - ptv::metric::backdrop_w * 0.58f) < 0.5f)
                return item;
        ADD_FAILURE() << "no scrim";
        return hui::gfx::Instance{};
    };
    const auto image_uv = [](const hui::gfx::DrawList &list)
    {
        for (const auto &item : list.instances())
            if (static_cast<int>(item.params[3]) == static_cast<int>(hui::gfx::Shape::image))
                return std::vector<float>(item.extra, item.extra + 4);
        ADD_FAILURE() << "no picture";
        return std::vector<float>{};
    };
    hui::gfx::DrawList ltr;
    ptv::widgets::draw_backdrop(ltr, page, ptv::tone::vod_panel, view);
    const auto left = read(ltr);
    ASSERT_EQ(left.images.size(), 1u);
    EXPECT_FLOAT_EQ(left.images[0].rect.x, 1920.0f - ptv::metric::backdrop_w);
    EXPECT_FLOAT_EQ(left.images[0].rect.w, ptv::metric::backdrop_w);
    EXPECT_FLOAT_EQ(left.images[0].rect.h, ptv::metric::backdrop_h);
    const auto scrim = scrim_of(ltr);
    EXPECT_FLOAT_EQ(scrim.rect[0], 1920.0f - ptv::metric::backdrop_w);

    hui::gfx::DrawList rtl;
    rtl.set_rtl_width(1920);
    ptv::widgets::draw_backdrop(rtl, page, ptv::tone::vod_panel, view);
    const auto right = read(rtl);
    ASSERT_EQ(right.images.size(), 1u);
    EXPECT_FLOAT_EQ(right.images[0].rect.x, 0.0f); // at the end side, which is the left
    // The picture is moved, never flipped: the same part of it, the same way round.
    EXPECT_EQ(image_uv(ltr), image_uv(rtl));
    const auto mirrored = scrim_of(rtl);
    // The scrim's solid side faces the page's start, now on the right.
    EXPECT_FLOAT_EQ(mirrored.rect[0], ptv::metric::backdrop_w * (1.0f - 0.58f));
    EXPECT_FLOAT_EQ(scrim.color_top[3], mirrored.color_bottom[3]);
    EXPECT_FLOAT_EQ(scrim.color_bottom[3], mirrored.color_top[3]);
    EXPECT_NE(scrim.color_top[3], scrim.color_bottom[3]);
    // It is the page's own colour, so the picture melts into the page.
    EXPECT_NEAR(scrim.color_top[0], ptv::tone::vod_panel.r, 0.002f);

    // Half faded in: the scrim with it, never a dark box before the picture.
    hui::gfx::DrawList half;
    ptv::widgets::draw_backdrop(half, page, ptv::tone::vod_panel, {{11, 96, 144}, 0.5f});
    const auto fading = scrim_of(half);
    EXPECT_NEAR(fading.color_top[3], scrim.color_top[3] * 0.5f, 0.002f);
    // Nothing to show: nothing drawn.
    hui::gfx::DrawList empty;
    ptv::widgets::draw_backdrop(empty, page, ptv::tone::vod_panel, {});
    EXPECT_TRUE(empty.instances().empty());
}
