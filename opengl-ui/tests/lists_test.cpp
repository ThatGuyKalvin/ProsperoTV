// ProsperoTV - Windowed lists and grids, the marquee and the letter jump.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "tv/channel_text.hpp"
#include "tv/font_shape.hpp"
#include "tv/i18n.hpp"
#include "tv/widgets/grid.hpp"
#include "tv/widgets/letter_jump.hpp"
#include "tv/widgets/list.hpp"
#include "tv/widgets/marquee.hpp"
#include "tv/widgets/tokens.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

namespace
{
using hui::Action;
using hui::Direction;
using ptv::widgets::Grid;
using ptv::widgets::List;
using ptv::widgets::RowView;

constexpr float kDt = 1.0f / 60.0f;
constexpr std::size_t kLarge = 55000;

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

// Invented titles, each one different, so a shaped text is never a cached one.
struct Titles final : ptv::widgets::WindowSource
{
    std::size_t count = kLarge;
    std::size_t unloaded_from = static_cast<std::size_t>(-1), unloaded_to = 0;
    bool unknown = false;
    std::set<std::size_t> asked;
    std::size_t wanted_first = 0, wanted_count = 0;

    std::size_t size_hint() const override
    {
        return unknown ? ptv::widgets::kUnknownSize : count;
    }
    bool row(std::size_t index, RowView *out) override
    {
        asked.insert(index);
        if (index >= count || (index >= unloaded_from && index < unloaded_to))
            return false;
        char text[96];
        std::snprintf(text, sizeof(text), "Lantern Valley Chronicle %06zu", index);
        out->key = "t" + std::to_string(index);
        out->text = text;
        out->art = "https://art.example.invalid/" + std::to_string(index) + ".jpg";
        return true;
    }
    void want(std::size_t first, std::size_t n) override
    {
        wanted_first = first;
        wanted_count = n;
    }
};

hui::InputFrame nav(Direction direction)
{
    hui::InputFrame input;
    input.connected = true;
    input.nav = direction;
    return input;
}

hui::InputFrame pressed(Action action)
{
    hui::InputFrame input;
    input.connected = true;
    input.pressed = hui::action_bit(action);
    input.held = input.pressed;
    return input;
}

List episodes()
{
    List list;
    list.style.bounds = {96, 288, 1110, 585};
    list.window.set_shape(1, 7);
    return list;
}

Grid posters()
{
    Grid grid;
    grid.style().cell_height = 200;
    grid.style().padding = 10;
    grid.set_shape(5, 2);
    grid.set_bounds({86, 500, 1600, 2 * 220 + 20});
    return grid;
}

unsigned skeletons(const hui::gfx::DrawList &list)
{
    unsigned found = 0;
    for (const auto &item : list.instances())
        if (std::abs(item.color_top[0] - ptv::tone::skeleton_block.r) < 0.002f &&
            std::abs(item.color_top[3] - ptv::tone::skeleton_block.a) < 0.002f)
            ++found;
    return found;
}

} // namespace

TEST(Lists, OnlyVisibleRowsAndOnePageAreShaped)
{
    Titles titles;
    List list = episodes();
    list.update(kDt, false, titles);
    hui::gfx::DrawList drawn;
    const std::uint64_t before = ptv::shaping::texts_shaped();
    list.draw(drawn, fonts(), true, 1.0f);
    const std::uint64_t first = ptv::shaping::texts_shaped() - before;
    EXPECT_GT(first, 0u);      // the fonts shape
    EXPECT_LE(first, 7u * 3u); // the 7 rows in view, a few pieces each at most
    // The same frame again: everything is in the cache, nothing is shaped.
    const std::uint64_t settled = ptv::shaping::texts_shaped();
    hui::gfx::DrawList same;
    list.update(kDt, false, titles);
    list.draw(same, fonts(), true, 1.0f);
    EXPECT_EQ(ptv::shaping::texts_shaped(), settled);
    // Read: the 7 in view, a page ahead and the row behind; nothing else of 55,000.
    EXPECT_LE(titles.asked.size(), 15u);
    ASSERT_FALSE(titles.asked.empty());
    EXPECT_LT(*titles.asked.rbegin(), 15u);

    // Deep in the list, then down a row: still the window only.
    titles.asked.clear();
    list.window.place(41000, 3);
    list.update(kDt, false, titles);
    list.handle(nav(Direction::down));
    list.update(kDt, false, titles);
    const std::uint64_t deep = ptv::shaping::texts_shaped();
    hui::gfx::DrawList again;
    list.draw(again, fonts(), true, 1.0f);
    EXPECT_LE(ptv::shaping::texts_shaped() - deep, 7u * 3u);
    EXPECT_EQ(list.window.focus(), 41001u);
    ASSERT_FALSE(titles.asked.empty());
    EXPECT_GE(*titles.asked.begin(), 41001u - 7u);
    EXPECT_LE(*titles.asked.rbegin(), 41001u + 15u);
    EXPECT_LE(titles.asked.size(), 32u);
    // The page ahead is what the source is asked to bring in.
    EXPECT_GE(titles.wanted_first + titles.wanted_count, list.window.visible().end + 7u);
}

// The art's order: the focus, the rows in view, the row each side, the page ahead.
std::vector<std::size_t> art_indices(const std::vector<ptv::widgets::ArtAsk> &asks)
{
    std::vector<std::size_t> indices;
    for (const auto &ask : asks)
        indices.push_back(std::stoul(ask.url.substr(ask.url.rfind('/') + 1)));
    return indices;
}

std::vector<std::size_t> span(std::size_t first, std::size_t end)
{
    std::vector<std::size_t> out;
    for (std::size_t i = first; i < end; ++i)
        out.push_back(i);
    return out;
}

std::vector<std::size_t> joined(std::initializer_list<std::vector<std::size_t>> parts)
{
    std::vector<std::size_t> out;
    for (const auto &part : parts)
        for (const std::size_t i : part)
            if (std::find(out.begin(), out.end(), i) == out.end())
                out.push_back(i);
    return out;
}

TEST(Lists, ArtIsAskedOnlyForVisibleAndPrefetch)
{
    Titles titles;
    Grid grid = posters();
    grid.fetch(titles);
    grid.place(30001, 0);
    grid.update(kDt, true); // settled: nothing glides
    grid.fetch(titles);
    // Forward (no move yet reads ahead): the focus, the two rows in view, the row above, the
    // row below, the page after.
    EXPECT_EQ(art_indices(grid.art()), joined({{30001},
                                               span(30000, 30010),
                                               span(29995, 30000),
                                               span(30010, 30015),
                                               span(30015, 30025)}));
    // Paging back: the page ahead is the one above.
    // Its priorities: the focus, the rows in view, then the rest ahead of time.
    const auto asks = grid.art();
    for (std::size_t i = 0; i < asks.size(); ++i)
        EXPECT_EQ(asks[i].priority, i == 0   ? ptv::ArtPriority::focused
                                    : i < 10 ? ptv::ArtPriority::visible
                                             : ptv::ArtPriority::prefetch)
            << i;
    hui::ui::Feedback feedback;
    grid.handle(pressed(Action::jump_prev), feedback);
    grid.update(kDt, true);
    grid.fetch(titles);
    ASSERT_EQ(grid.focus(), 29991);
    EXPECT_EQ(art_indices(grid.art()), joined({{29991},
                                               span(29990, 30000),
                                               span(29985, 29990),
                                               span(30000, 30005),
                                               span(29975, 29985)}));
    // A jump (place) has no side yet: forward again, whatever the last move was.
    grid.place(30001, 0);
    grid.update(kDt, true);
    grid.fetch(titles);
    EXPECT_EQ(art_indices(grid.art()), joined({{30001},
                                               span(30000, 30010),
                                               span(29995, 30000),
                                               span(30010, 30015),
                                               span(30015, 30025)}));
    // The episode list asks through the same window.
    List list = episodes();
    list.update(kDt, false, titles);
    list.window.place(500, 0);
    list.update(kDt, false, titles);
    EXPECT_EQ(art_indices(list.window.art()),
              joined({{500}, span(500, 507), span(499, 500), span(507, 508), span(508, 515)}));
}

TEST(Grid, APageGlideKeepsThePageItLeaves)
{
    Titles titles;
    Grid grid = posters();
    grid.fetch(titles);
    grid.set_focus(5); // the second row: a page from here scrolls the view a whole page
    grid.fetch(titles);
    hui::ui::Feedback feedback;
    grid.handle(pressed(Action::jump_next), feedback);
    grid.fetch(titles);
    ASSERT_EQ(grid.focus(), 15);
    // Every cell the glide shows on its way is read: none flashes as a placeholder.
    const hui::gfx::Rect view = grid.bounds();
    for (int frame = 0; frame < 40; ++frame)
    {
        for (int i = 0; i < 40; ++i)
        {
            const hui::gfx::Rect cell = grid.cell_rect(i);
            if (cell.y + cell.h > view.y + 10.0f && cell.y < view.y + view.h - 10.0f)
                EXPECT_NE(grid.row(static_cast<std::size_t>(i)), nullptr)
                    << "frame " << frame << " cell " << i;
        }
        // What the glide shows is asked for as if in view.
        for (const auto &ask : grid.art())
        {
            const auto index = std::stoul(ask.url.substr(ask.url.rfind('/') + 1));
            const hui::gfx::Rect cell = grid.cell_rect(static_cast<int>(index));
            if (cell.y + cell.h > view.y + 10.0f && cell.y < view.y + view.h - 10.0f)
                EXPECT_NE(ask.priority, ptv::ArtPriority::prefetch)
                    << "frame " << frame << " cell " << index;
        }
        grid.update(kDt, false);
        grid.fetch(titles);
    }
}

TEST(Grid, ReduceMotionSettlesAPageAtOnce)
{
    Titles titles;
    Grid grid = posters();
    grid.fetch(titles);
    const float top = grid.cell_rect(0).y;
    hui::ui::Feedback feedback;
    grid.handle(pressed(Action::jump_next), feedback);
    grid.update(kDt, false);
    Grid snapped = posters();
    snapped.fetch(titles);
    snapped.set_focus(10, true);
    const float there = snapped.cell_rect(10).y;
    ASSERT_LT(there, top + 300.0f);
    EXPECT_GT(grid.cell_rect(10).y, there + 1.0f); // still gliding
    Grid still = posters();
    still.fetch(titles);
    still.handle(pressed(Action::jump_next), feedback);
    still.update(kDt, true);
    EXPECT_NEAR(still.cell_rect(10).y, there, 0.5f); // there at once
}

TEST(Grid, PagerSpeedsUpAndAHoldStopsAtTheEnd)
{
    // Held: one page, then single steps, then 2, 4 and 8 pages a step after 3, 5 and 7 s.
    ptv::widgets::Pager pager;
    hui::InputFrame held = pressed(Action::jump_next);
    EXPECT_EQ(pager.turn(held), 1);
    held.pressed = 0;
    std::set<int> early, at3, at5, at7;
    for (float t = kDt; t < 8.0f; t += kDt)
    {
        pager.update(kDt);
        const int turn = pager.turn(held);
        if (turn == 0)
            continue;
        (t < 3.0f ? early : t < 5.0f ? at3 : t < 7.0f ? at5 : at7).insert(turn);
    }
    EXPECT_EQ(early, std::set<int>{1});
    EXPECT_EQ(at3, std::set<int>{2});
    EXPECT_EQ(at5, std::set<int>{4});
    EXPECT_EQ(at7, std::set<int>{8});

    // A grid held to its end: it stops there with one short bump, and stays stopped.
    Titles titles;
    titles.count = 95;
    Grid grid = posters();
    grid.fetch(titles);
    hui::InputFrame hold = pressed(Action::jump_next);
    hui::ui::Feedback feedback;
    int bumps = 0, refusals = 0, tabs = 0;
    for (int i = 0; i < 240; ++i)
    {
        feedback.clear();
        grid.handle(hold, feedback);
        hold.pressed = 0;
        grid.update(kDt, false);
        for (const auto &cue : feedback.cues)
        {
            if (cue.cue == hui::audio::Cue::tab)
                ++tabs;
            if (cue.cue == hui::audio::Cue::error)
                (cue.gain < 0.5f ? bumps : refusals) += 1;
        }
    }
    EXPECT_EQ(grid.focus(), 94);
    EXPECT_EQ(bumps, 1);
    EXPECT_EQ(refusals, 0);
    EXPECT_EQ(tabs, 10); // a cue for each page turned: 0 to 94 in 10 turns
}

TEST(Grid, EndSounds)
{
    Titles titles;
    titles.count = 12;
    Grid grid = posters();
    grid.fetch(titles);
    hui::ui::Feedback feedback;
    grid.handle(pressed(Action::jump_next), feedback);
    ASSERT_EQ(feedback.cues.size(), 1u);
    EXPECT_EQ(feedback.cues[0].cue, hui::audio::Cue::tab);
    grid.update(kDt, false);
    grid.handle(pressed(Action::jump_next), feedback); // to the last item, 11
    grid.update(kDt, false);
    feedback.clear();
    // A page pressed at the end refuses, as any edge does.
    grid.handle(pressed(Action::jump_next), feedback);
    ASSERT_EQ(feedback.cues.size(), 1u);
    EXPECT_EQ(feedback.cues[0].cue, hui::audio::Cue::error);
    EXPECT_GT(feedback.cues[0].gain, 0.5f);
    EXPECT_EQ(grid.focus(), 11);
}

TEST(Lists, AnUnloadedRowDrawsASkeleton)
{
    Titles titles;
    titles.unloaded_from = 2;
    titles.unloaded_to = 5;
    List list = episodes();
    list.update(kDt, false, titles);
    hui::gfx::DrawList drawn;
    list.draw(drawn, fonts(), true, 1.0f);
    EXPECT_EQ(skeletons(drawn), 3u);
    EXPECT_EQ(list.window.row(3), nullptr);
    // The page comes in: the next frame asks again and draws the rows.
    titles.unloaded_to = 0;
    list.update(kDt, false, titles);
    hui::gfx::DrawList filled;
    list.draw(filled, fonts(), true, 1.0f);
    EXPECT_EQ(skeletons(filled), 0u);
    ASSERT_NE(list.window.row(3), nullptr);
    EXPECT_EQ(list.window.row(3)->key, "t3");

    // A paged source that does not know its size yet: one page of skeletons past what is in.
    Titles paged;
    paged.unknown = true;
    paged.count = 3;
    List growing = episodes();
    growing.update(kDt, false, paged);
    EXPECT_EQ(growing.window.count(), 3u + 7u);
    hui::gfx::DrawList shapes;
    growing.draw(shapes, fonts(), false, 0.0f);
    EXPECT_EQ(skeletons(shapes), 4u);
}

TEST(Lists, ReduceMotionStopsTheMarquee)
{
    ptv::widgets::Marquee marquee;
    marquee.focus("a");
    marquee.update(0.9f, false);
    EXPECT_EQ(marquee.offset(400.0f), 0.0f); // it waits a second first
    marquee.update(1.1f, false);
    EXPECT_NEAR(marquee.offset(400.0f), 70.0f, 1.0f); // then 70 px/s
    marquee.focus("b");
    EXPECT_EQ(marquee.offset(400.0f), 0.0f); // a new row starts again
    marquee.update(3.0f, false);
    ASSERT_GT(marquee.offset(400.0f), 0.0f);
    marquee.update(kDt, true);
    EXPECT_TRUE(marquee.still());
    EXPECT_EQ(marquee.offset(400.0f), 0.0f);
    marquee.update(5.0f, true);
    EXPECT_EQ(marquee.offset(400.0f), 0.0f);

    // Drawn: with reduce motion the focused row wraps to two lines; without, one that scrolls.
    const std::string text =
        "Lantern Valley Chronicle: the very long director's edition with every extra scene";
    hui::gfx::DrawList still, moving, plain;
    EXPECT_EQ(ptv::widgets::draw_long_text(still, fonts().semibold, text, 0, 40, 25, 300,
                                           ptv::tone::cream, &marquee),
              2);
    ptv::widgets::Marquee running;
    running.focus("c");
    running.update(2.0f, false);
    EXPECT_EQ(ptv::widgets::draw_long_text(moving, fonts().semibold, text, 0, 40, 25, 300,
                                           ptv::tone::cream, &running),
              1);
    // Not focused: one line that ends with an ellipsis.
    EXPECT_EQ(ptv::widgets::draw_long_text(plain, fonts().semibold, text, 0, 40, 25, 300,
                                           ptv::tone::cream, nullptr),
              1);
    EXPECT_LT(plain.instances().size(), moving.instances().size());
}

TEST(Lists, TheMarqueeRestsAtTheEndAndStopsAfterThreeLoops)
{
    // 140 px over: a second's wait, two seconds' travel, a second's rest at the end.
    ptv::widgets::Marquee marquee;
    marquee.focus("a");
    marquee.update(3.5f, false);
    EXPECT_NEAR(marquee.offset(140.0f), 140.0f, 0.5f); // resting at the end
    marquee.update(0.6f, false);
    EXPECT_EQ(marquee.offset(140.0f), 0.0f); // back at the start, waiting again
    marquee.update(7.4f, false);             // 11.5 s: the third loop's rest
    EXPECT_NEAR(marquee.offset(140.0f), 140.0f, 0.5f);
    marquee.update(1.0f, false); // three loops done: still at the start
    EXPECT_EQ(marquee.offset(140.0f), 0.0f);
    marquee.update(30.0f, false);
    EXPECT_EQ(marquee.offset(140.0f), 0.0f);
    marquee.focus("b"); // until the focus moves
    marquee.update(2.0f, false);
    EXPECT_GT(marquee.offset(140.0f), 0.0f);
}

TEST(Lists, LinesJoinWithoutSpacesBetweenCjk)
{
    EXPECT_EQ(ptv::widgets::join_lines({"x", "Lantern", "Valley"}, 1), "Lantern Valley");
    EXPECT_EQ(ptv::widgets::join_lines({"x", "\xE6\x9D\xB1\xE4\xBA\xAC", "\xE5\xA4\xA7"}, 1),
              "\xE6\x9D\xB1\xE4\xBA\xAC\xE5\xA4\xA7");
}

// The leftmost and rightmost glyph drawn, on the page as it is shown.
std::pair<float, float> glyph_span(const hui::gfx::DrawList &list)
{
    float low = 1e9f, high = -1e9f;
    for (const auto &run : list.runs())
        if (!run.mesh && run.texture == fonts().semibold.texture)
            for (std::uint32_t i = run.first; i < run.first + run.count; ++i)
            {
                const auto &item = list.instances()[i];
                low = std::min(low, item.rect[0]);
                high = std::max(high, item.rect[0] + item.rect[2]);
            }
    return {low, high};
}

TEST(Lists, TheMarqueeReadsItsDirectionFromTheList)
{
    const std::string text = "Lantern Valley Chronicle: the very long director's edition";
    ptv::widgets::Marquee waiting;
    waiting.focus("a");
    waiting.update(0.1f, false); // focused, not moving yet
    // A left-to-right title starts at its box's left edge, in a plain list...
    hui::gfx::DrawList plain;
    ptv::widgets::draw_long_text(plain, fonts().semibold, text, 100, 40, 25, 300, ptv::tone::cream,
                                 &waiting);
    EXPECT_NEAR(glyph_span(plain).first, 100.0f, 3.0f);
    // ...and in a mirrored one (an RTL interface), where the box is at 1520..1820 on screen.
    hui::gfx::DrawList mirrored;
    mirrored.set_rtl_width(1920.0f);
    ptv::widgets::draw_long_text(mirrored, fonts().semibold, text, 100, 40, 25, 300,
                                 ptv::tone::cream, &waiting);
    EXPECT_NEAR(glyph_span(mirrored).first, 1520.0f, 3.0f);
    EXPECT_GT(glyph_span(mirrored).second, 1820.0f); // its end runs out, to scroll in
}

TEST(Grid, DoesNotWrap)
{
    Titles titles;
    titles.count = 12;
    Grid grid = posters();
    grid.style().exits.right = false;
    grid.fetch(titles);
    hui::ui::Feedback feedback;
    grid.set_focus(4);
    grid.handle(nav(Direction::right), feedback);
    EXPECT_EQ(grid.focus(), 4); // the end of a row is not the start of the next
    grid.set_focus(5);
    grid.handle(nav(Direction::left), feedback);
    EXPECT_EQ(grid.focus(), 5);
    grid.set_focus(0);
    grid.handle(nav(Direction::up), feedback);
    EXPECT_EQ(grid.focus(), 0); // nor the top the bottom
    grid.set_focus(11);
    grid.handle(nav(Direction::down), feedback);
    EXPECT_EQ(grid.focus(), 11);
    grid.handle(nav(Direction::right), feedback);
    EXPECT_EQ(grid.focus(), 11);
    // An exit hands the edge over instead.
    grid.style().exits.right = true;
    grid.set_focus(9);
    grid.handle(nav(Direction::right), feedback);
    EXPECT_EQ(grid.exit(), Direction::right);
    EXPECT_EQ(grid.focus(), 9);
}

TEST(Grid, L2R2PageOneScreen)
{
    Titles titles;
    Grid grid = posters();
    grid.fetch(titles);
    hui::ui::Feedback feedback;
    grid.handle(pressed(Action::jump_next), feedback);
    EXPECT_EQ(grid.focus(), 10); // two rows of five
    EXPECT_EQ(grid.paged(), 1);
    grid.update(kDt, false);
    grid.handle(pressed(Action::jump_prev), feedback);
    EXPECT_EQ(grid.focus(), 0);
    // Held: one page, a wait, then a steady run; let go and it stops.
    hui::InputFrame held = pressed(Action::jump_next);
    grid.handle(held, feedback);
    held.pressed = 0;
    for (int i = 1; i < 60; ++i)
    {
        grid.update(kDt, false);
        grid.handle(held, feedback);
    }
    const int after = grid.focus();
    EXPECT_GE(after, 40);
    EXPECT_LT(after, 100);
    grid.update(kDt, false);
    grid.handle({}, feedback);
    grid.update(kDt, false);
    EXPECT_EQ(grid.focus(), after);
    // At the end a page stops on the last item.
    titles.count = 14;
    grid.fetch(titles);
    grid.set_focus(8);
    grid.handle(pressed(Action::jump_next), feedback);
    EXPECT_EQ(grid.focus(), 13);
    grid.handle(pressed(Action::jump_next), feedback);
    EXPECT_EQ(grid.focus(), 13);
    EXPECT_EQ(grid.paged(), 0);
}

TEST(LetterJump, SeeksAndBackCloses)
{
    std::array<bool, ptv::kLetterCount> leads{};
    for (const int letter : {0, 1, 3, 13, 20}) // '#', A, C, M, T
        leads[static_cast<std::size_t>(letter)] = true;
    ptv::widgets::LetterJump jump;
    hui::ui::Feedback feedback;
    jump.open(1, leads);
    ASSERT_TRUE(jump.is_open());
    EXPECT_EQ(jump.focus(), 1); // where the list is
    EXPECT_EQ(jump.handle(nav(Direction::right), feedback), -1);
    EXPECT_EQ(jump.focus(), 3); // B has nothing under it: skipped
    jump.handle(nav(Direction::down), feedback);
    EXPECT_EQ(jump.focus(), 13); // M, the nearest in the next row
    jump.handle(nav(Direction::down), feedback);
    EXPECT_EQ(jump.focus(), 20);
    jump.handle(nav(Direction::down), feedback);
    EXPECT_EQ(jump.focus(), 20); // no wrap
    jump.handle(nav(Direction::up), feedback);
    EXPECT_EQ(jump.focus(), 13);
    // Cross seeks: the letter, and the jump closes.
    EXPECT_EQ(jump.handle(pressed(Action::confirm), feedback), 13);
    EXPECT_FALSE(jump.is_open());

    // Back closes it with nothing chosen, one layer, and then has nothing to close.
    jump.open(20, leads);
    jump.handle(nav(Direction::left), feedback);
    EXPECT_TRUE(jump.back());
    EXPECT_FALSE(jump.is_open());
    EXPECT_FALSE(jump.back());

    // A letter with nothing under it opens on the nearest that has.
    jump.open(2, leads);
    EXPECT_EQ(jump.focus(), 3);

    // Left and Right stop at a row's ends: H is the first row's last key, I the next's first.
    std::array<bool, ptv::kLetterCount> all{};
    all.fill(true);
    jump.open(8, all);
    jump.handle(nav(Direction::right), feedback);
    EXPECT_EQ(jump.focus(), 8);
    jump.open(9, all);
    jump.handle(nav(Direction::left), feedback);
    EXPECT_EQ(jump.focus(), 9);
    jump.close();

    // One letter is not worth a jump: the edge refuses instead.
    std::array<bool, ptv::kLetterCount> one{};
    one[3] = true;
    EXPECT_FALSE(ptv::widgets::LetterJump::worth_opening(one));
    one[0] = true;
    EXPECT_TRUE(ptv::widgets::LetterJump::worth_opening(one));

    // In RTL the app turns arrows round; the keys keep their Latin order, so Right is still
    // the next letter.
    struct Reset
    {
        ~Reset()
        {
            ptv::set_interface_language(0);
        }
    } reset;
    ptv::set_interface_language(8);
    ASSERT_TRUE(ptv::interface_rtl());
    jump.open(1, leads);
    jump.handle(nav(Direction::left), feedback); // a physical Right, as the app passes it
    EXPECT_EQ(jump.focus(), 3);
    jump.close();
}

TEST(Letters, AChannelWithoutANameSortsUnderTheNumberSign)
{
    iptv::ChannelView unnamed{};
    unnamed.name = "   ";
    EXPECT_EQ(ptv::letter_of_key(ptv::sort_key(unnamed)), 0);
    iptv::ChannelView named{};
    named.name = "Umber Coast";
    EXPECT_EQ(ptv::letter_char(ptv::letter_of_key(ptv::sort_key(named))), 'U');
}
