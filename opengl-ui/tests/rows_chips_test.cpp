// ProsperoTV - Chips, the hint bar and source groups.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "tv/widgets/chips.hpp"
#include "tv/widgets/hints.hpp"
#include "tv/widgets/row.hpp"
#include "tv/widgets/source_groups.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <vector>

namespace
{
using hui::Action;
using hui::Direction;
using ptv::widgets::Chip;
using ptv::widgets::Chips;
using ptv::widgets::ChipState;
using ptv::widgets::GroupEvent;
using ptv::widgets::SourceGroup;
using ptv::widgets::SourceGroups;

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

hui::InputFrame press(Action action)
{
    hui::InputFrame input;
    input.pressed = 1u << static_cast<unsigned>(action);
    return input;
}

hui::InputFrame arrow(Direction direction)
{
    hui::InputFrame input;
    input.nav = direction;
    return input;
}

// Invented sources, as the live demo has them.
const char *const kSources[] = {"Kestrel", "Willow", "Basalt", "Harbor"};

std::vector<Chip> source_chips(const std::vector<int> &present,
                               ChipState state = ChipState::on)
{
    std::vector<Chip> chips{{"all", "All sources", ChipState::on}};
    for (int id = 0; id < 4; ++id)
        for (const int here : present)
            if (here == id)
                chips.push_back({"source-" + std::to_string(id), kSources[id], state});
    return chips;
}

Chips row()
{
    Chips chips;
    chips.set_fonts(&fonts());
    chips.set_bounds({96.0f, 200.0f, 900.0f, 64.0f});
    chips.style.least = 3; // All sources and two sources
    return chips;
}

TEST(Chips, HiddenUnderTwoSources)
{
    Chips chips = row();
    chips.set(source_chips({2}));
    EXPECT_TRUE(chips.hidden());
    hui::gfx::DrawList list;
    chips.draw(list, fonts(), true, 1.0f, 0.0f);
    EXPECT_TRUE(list.empty());
    chips.set(source_chips({1, 2}));
    EXPECT_FALSE(chips.hidden());
}

TEST(Chips, ArrivingOrDisablingChipsNeverMoveFocus)
{
    Chips chips = row();
    // The sources finish loading in reverse order; the viewer is on the third chip by then.
    chips.set(source_chips({3}, ChipState::loading));
    chips.set(source_chips({2, 3}, ChipState::loading));
    chips.focus("all");
    ASSERT_TRUE(chips.move(1));
    ASSERT_TRUE(chips.move(1));
    ASSERT_EQ(chips.focused(), "source-3");
    const int index = chips.focus_index();
    const float x = chips.chip_rect(index).x;
    for (const std::vector<int> &arrived : {std::vector<int>{1, 2, 3}, {0, 1, 2, 3}})
    {
        chips.set(source_chips(arrived));
        EXPECT_EQ(chips.focused(), "source-3");
        EXPECT_FLOAT_EQ(chips.chip_rect(chips.focus_index()).x, x) << "the ring stays put";
    }
    // A loading chip stays selectable.
    chips.set(source_chips({0, 1, 2, 3}, ChipState::loading));
    EXPECT_EQ(chips.focused(), "source-3");

    // Disabled: the next chip that takes focus, the previous one at the end.
    std::vector<Chip> list = source_chips({0, 1, 2, 3});
    list[4].state = ChipState::disabled; // source-3
    chips.set(list);
    EXPECT_EQ(chips.focused(), "source-2");
    // Gone: its neighbour by the old order.
    chips.focus("source-1");
    chips.set(source_chips({0, 2}));
    EXPECT_EQ(chips.focused(), "source-2");
    // Navigation skips a disabled chip.
    list = source_chips({0, 1, 2});
    list[2].state = ChipState::disabled; // source-1
    chips.set(list);
    chips.focus("source-0");
    ASSERT_TRUE(chips.move(1));
    EXPECT_EQ(chips.focused(), "source-2");
    EXPECT_FALSE(chips.move(1)) << "the edge is the screen's";
}

TEST(Chips, AGlideGoesOnThroughASetAndTheScrollStaysInRange)
{
    Chips chips = row();
    chips.style.least = 1;
    chips.style.follow = true;
    chips.set_bounds({96.0f, 200.0f, 400.0f, 64.0f});
    std::vector<Chip> many;
    for (int i = 0; i < 12; ++i)
        many.push_back({"c" + std::to_string(i), "Category " + std::to_string(i)});
    chips.set(many);
    for (int i = 0; i < 5; ++i)
        ASSERT_TRUE(chips.move(1));
    EXPECT_EQ(chips.selected(), "c5");
    EXPECT_EQ(chips.scroll(), 0.0f) << "an arrow glides; it does not jump";
    chips.update(0.016f, false);
    const float midway = chips.scroll();
    EXPECT_GT(midway, 0.0f);
    chips.set(many); // the same chips again, mid-glide
    EXPECT_FLOAT_EQ(chips.scroll(), midway);
    for (int i = 0; i < 120; ++i)
        chips.update(0.016f, false);
    EXPECT_GT(chips.scroll(), midway) << "the glide went on";

    // The chips after the focused one go: it stays put until the next move, and from then no
    // empty room is left at the end.
    many.resize(6);
    chips.set(many);
    ASSERT_TRUE(chips.move(-1));
    for (int i = 0; i < 120; ++i)
        chips.update(0.016f, false);
    const auto last = chips.chip_rect(5);
    EXPECT_GE(last.x + last.w, 96.0f + 400.0f - 0.5f);
    EXPECT_GE(chips.scroll(), 0.0f);
}

TEST(Chips, CycleSkipsDisabledAndFlipsInRtl)
{
    Chips chips = row();
    chips.style.least = 1;
    chips.set({{"all", "All"},
               {"live", "Live TV"},
               {"movies", "Movies", ChipState::disabled},
               {"series", "Series"}});
    chips.select("all");
    EXPECT_TRUE(chips.cycle(1, false));
    EXPECT_EQ(chips.selected(), "live");
    EXPECT_TRUE(chips.cycle(1, false));
    EXPECT_EQ(chips.selected(), "series");
    EXPECT_TRUE(chips.cycle(1, false));
    EXPECT_EQ(chips.selected(), "all");
    EXPECT_TRUE(chips.cycle(1, true)) << "R1 in RTL goes the other way on screen";
    EXPECT_EQ(chips.selected(), "series");
}

TEST(Hints, AtMostSixAndOneBar)
{
    ptv::widgets::HintBar bar;
    const hui::ui::Button buttons[] = {hui::ui::Button::cross,   hui::ui::Button::square,
                                       hui::ui::Button::triangle, hui::ui::Button::circle,
                                       hui::ui::Button::options,  hui::ui::Button::l1,
                                       hui::ui::Button::r1};
    int added = 0;
    for (const auto button : buttons)
        added += bar.add(button, "Watch") ? 1 : 0;
    EXPECT_EQ(added, 6);
    EXPECT_EQ(bar.size(), 6);

    // Too wide for its room: it shrinks as a unit, glyphs, text and gaps together.
    const hui::ui::HintLayout wide;
    const hui::ui::HintLayout fit = ptv::widgets::fit_hints(fonts(), bar.hints(), wide, 400.0f);
    EXPECT_LE(hui::ui::measure_hints(fonts(), bar.hints().data(), bar.size(), fit), 400.0f);
    EXPECT_NEAR(fit.size / wide.size, fit.text_size / wide.text_size, 1e-4);
    EXPECT_NEAR(fit.size / wide.size, fit.item_gap / wide.item_gap, 1e-4);

    ptv::widgets::HintBar::reset_drawn();
    hui::gfx::DrawList list;
    bar.draw(list, fonts(), 1824.0f, 1200.0f, true);
    EXPECT_EQ(ptv::widgets::HintBar::drawn(), 1u) << "two rows are still one bar";
}

std::vector<SourceGroup> groups(int count)
{
    std::vector<SourceGroup> out;
    for (int g = 0; g < count; ++g)
    {
        SourceGroup group{"source-" + std::to_string(g), kSources[g],
                          static_cast<std::size_t>(g), {}};
        for (const char *name : {"News", "Sports", "Kids"})
            group.items.push_back({group.key + "/" + name, name});
        out.push_back(std::move(group));
    }
    return out;
}

TEST(SourceGroups, CrossTogglesAndFocusStaysOnTheHeader)
{
    SourceGroups column;
    column.set(groups(3));
    // Open at first: the first group only (nothing chosen yet).
    EXPECT_TRUE(column.is_open("source-0"));
    EXPECT_FALSE(column.is_open("source-1"));
    EXPECT_EQ(column.focused_group(), "source-0");
    EXPECT_TRUE(column.focused_item().empty());

    EXPECT_EQ(column.handle(press(Action::confirm)), GroupEvent::toggled);
    EXPECT_FALSE(column.is_open("source-0"));
    EXPECT_EQ(column.focused_group(), "source-0");
    EXPECT_TRUE(column.focused_item().empty()) << "still on the header";
    EXPECT_EQ(column.handle(press(Action::confirm)), GroupEvent::toggled);
    EXPECT_TRUE(column.is_open("source-0"));

    // Down to a category, Left back to its header; R1 to the next group's header.
    EXPECT_EQ(column.handle(arrow(Direction::down)), GroupEvent::moved);
    EXPECT_EQ(column.focused_item(), "source-0/News");
    EXPECT_EQ(column.handle(press(Action::confirm)), GroupEvent::activated);
    EXPECT_EQ(column.handle(arrow(Direction::left)), GroupEvent::moved);
    EXPECT_TRUE(column.focused_item().empty());
    EXPECT_EQ(column.handle(press(Action::page_next)), GroupEvent::moved);
    EXPECT_EQ(column.focused_group(), "source-1");
    EXPECT_EQ(column.handle(press(Action::page_prev)), GroupEvent::moved);
    EXPECT_EQ(column.focused_group(), "source-0");
    EXPECT_EQ(column.handle(press(Action::page_prev)), GroupEvent::refused);

    // The chosen category's group opens; the open set is what a screen keeps.
    column.choose("source-2/Kids");
    EXPECT_TRUE(column.is_open("source-2"));
    const auto kept = column.open_keys();
    SourceGroups again;
    again.set(groups(3));
    again.set_open(kept);
    EXPECT_EQ(again.open_keys(), kept);
}

TEST(SourceGroups, HeadersHiddenWithOneSource)
{
    SourceGroups column;
    column.set(groups(1));
    EXPECT_FALSE(column.headers());
    const auto lines = column.lines();
    ASSERT_EQ(lines.size(), 3u);
    for (const auto &line : lines)
        EXPECT_GE(line.item, 0) << "no header row";
    EXPECT_EQ(column.focused_item(), "source-0/News");
    EXPECT_EQ(column.handle(press(Action::page_next)), GroupEvent::refused);
    EXPECT_EQ(column.handle(arrow(Direction::left)), GroupEvent::refused);
}

// The capsule instances a closed chevron draws, as (x1, y1, x2, y2).
std::vector<std::array<float, 4>> segments(const hui::gfx::DrawList &list)
{
    std::vector<std::array<float, 4>> out;
    for (const auto &instance : list.instances())
        if (instance.params[3] == static_cast<float>(hui::gfx::Shape::capsule))
            out.push_back({instance.extra[0], instance.extra[1], instance.extra[2],
                           instance.extra[3]});
    return out;
}

TEST(Rtl, ChevronAndEdgeFadeMirror)
{
    // ▸ points to the end of the line: right, and left (◂) in a mirrored list.
    hui::gfx::DrawList ltr, rtl;
    rtl.set_rtl_width(1920.0f);
    ptv::widgets::draw_chevron(ltr, 500.0f, 300.0f, ptv::widgets::Chevron::closed, {});
    ptv::widgets::draw_chevron(rtl, 500.0f, 300.0f, ptv::widgets::Chevron::closed, {});
    const auto a = segments(ltr), b = segments(rtl);
    ASSERT_EQ(a.size(), 2u);
    ASSERT_EQ(b.size(), 2u);
    EXPECT_GT(a[0][2], a[0][0]) << "the tip is to the right";
    EXPECT_LT(b[0][2], b[0][0]) << "the tip is to the left";
    EXPECT_FLOAT_EQ(b[0][0], 1920.0f - a[0][0]);

    // The edge fade follows the side with more chips, mirrored with the row.
    Chips chips = row();
    chips.style.least = 1;
    chips.set_bounds({96.0f, 200.0f, 400.0f, 64.0f});
    std::vector<Chip> many;
    for (int i = 0; i < 12; ++i)
        many.push_back({"c" + std::to_string(i), "Category " + std::to_string(i)});
    chips.set(many);
    chips.focus("c0");
    const auto faded = [&](const hui::gfx::DrawList &list, bool from_left)
    {
        // The chip nearest the far edge is drawn fainter than the first one.
        float first = -1.0f, last = -1.0f, first_x = 0.0f, last_x = 0.0f;
        for (const auto &instance : list.instances())
        {
            if (instance.params[3] != static_cast<float>(hui::gfx::Shape::rounded_rect) ||
                instance.rect[3] != 64.0f)
                continue;
            const float x = instance.rect[0];
            if (first < 0.0f || (from_left ? x < first_x : x > first_x))
                first = instance.border_color[3], first_x = x;
            if (last < 0.0f || (from_left ? x > last_x : x < last_x))
                last = instance.border_color[3], last_x = x;
        }
        return last < first;
    };
    hui::gfx::DrawList left, right;
    right.set_rtl_width(1920.0f);
    chips.draw(left, fonts(), false, 1.0f, 0.0f);
    chips.draw(right, fonts(), false, 1.0f, 0.0f);
    EXPECT_TRUE(faded(left, true));
    EXPECT_TRUE(faded(right, false));

    // The check mark keeps its shape: mirrored, it would read as a chevron.
    chips.select("c0");
    hui::gfx::DrawList checked_ltr, checked_rtl;
    checked_rtl.set_rtl_width(1920.0f);
    chips.draw(checked_ltr, fonts(), false, 1.0f, 0.0f);
    chips.draw(checked_rtl, fonts(), false, 1.0f, 0.0f);
    for (const auto *list : {&checked_ltr, &checked_rtl})
    {
        const auto check = segments(*list);
        ASSERT_EQ(check.size(), 2u);
        EXPECT_GT(check[0][2], check[0][0]) << "the short stroke runs down to the right";
        EXPECT_GT(check[1][2], check[1][0]) << "the long stroke runs up to the right";
    }
}

} // namespace
