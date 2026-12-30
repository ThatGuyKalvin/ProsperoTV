// ProsperoTV - The focus ring, its pop, self-disabling buttons and focus memory.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/focus_memory.hpp"
#include "tv/ui_session.hpp"
#include "tv/widgets/button.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/tokens.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

namespace
{
using ptv::FocusKind;
using ptv::FocusMemory;
using ptv::FocusSpot;
using ptv::widgets::ButtonGroup;

constexpr float kFrame = 1.0f / 60.0f;

hui::InputFrame pressed(hui::Action action)
{
    hui::InputFrame input;
    input.connected = true;
    input.pressed = hui::action_bit(action);
    return input;
}

ButtonGroup group(std::initializer_list<const char *> labels)
{
    ButtonGroup buttons;
    for (const char *label : labels)
        buttons.buttons.push_back({label});
    buttons.set_focus(0);
    return buttons;
}

// A list of ids, and where each is.
struct Ids
{
    std::vector<std::string> ids;
    int operator()(std::string_view id) const
    {
        const auto at = std::find(ids.begin(), ids.end(), id);
        return at == ids.end() ? -1 : static_cast<int>(at - ids.begin());
    }
};

} // namespace

TEST(Focus, OneRingIsOneOutlineInCream)
{
    hui::gfx::DrawList list;
    ptv::draw_focus(list, {100, 100, 200, 120}, 16, FocusKind::large);
    EXPECT_EQ(ptv::count_focus_rings(list), 1u);
    // Its light is not counted, and a ring all but faded out no longer is one.
    ptv::draw_focus(list, {400, 100, 200, 120}, 16, FocusKind::small, 0.15f);
    EXPECT_EQ(ptv::count_focus_rings(list), 1u);
    // Lifted, as a tile in focus is drawn, it is still one ring.
    list.push_transform(ptv::metric::lift, 200, 160, 0, 0);
    ptv::draw_focus(list, {700, 100, 200, 120}, 16, FocusKind::stacked);
    list.pop_transform();
    EXPECT_EQ(ptv::count_focus_rings(list), 2u);
    // A hairline in the same colour is not a ring.
    list.bordered_rect({100, 400, 50, 50}, 8, ptv::kClear, 1.5f, ptv::tone::cream);
    EXPECT_EQ(ptv::count_focus_rings(list), 2u);
}

TEST(Focus, ReachAndLiftFollowTheTokens)
{
    EXPECT_EQ(ptv::focus_reach(FocusKind::large),
              ptv::metric::focus_gap + ptv::metric::focus_width);
    EXPECT_EQ(ptv::focus_reach(FocusKind::stacked), ptv::metric::focus_width);
    const ptv::Rect r = ptv::lifted({0, 0, 100, 40}, 1.0f);
    EXPECT_FLOAT_EQ(r.w, 100 * ptv::metric::lift);
    EXPECT_FLOAT_EQ(r.cx(), 50);
    EXPECT_FLOAT_EQ(ptv::lifted({0, 0, 100, 40}, 0.0f).w, 100);
}

TEST(Focus, ReduceMotionDrawsNoTween)
{
    ptv::FocusPop pop;
    pop.arrive();
    pop.update(kFrame, true);
    EXPECT_FALSE(pop.running());
    EXPECT_EQ(pop.value(), 1.0f);
    // Without it, the pop takes motion::focus.
    pop.arrive();
    pop.update(kFrame, false);
    EXPECT_TRUE(pop.running());
    EXPECT_LT(pop.value(), 1.0f);
    for (int i = 0; i < 9; ++i)
        pop.update(kFrame, false);
    EXPECT_FALSE(pop.running());
}

TEST(Focus, APressCutsTheTween)
{
    ptv::FocusPop pop;
    pop.arrive();
    pop.update(kFrame, false);
    ASSERT_TRUE(pop.running());
    const hui::InputFrame input = pressed(hui::Action::confirm);
    ASSERT_TRUE(ptv::motion::pressed(input));
    pop.cut();
    EXPECT_FALSE(pop.running());
    EXPECT_EQ(pop.value(), 1.0f);
    // A held arrow's repeats are not a fresh press; its first step is.
    hui::InputFrame held;
    held.nav = hui::Direction::down;
    EXPECT_TRUE(ptv::motion::pressed(held));
    held.nav_repeat = true;
    EXPECT_FALSE(ptv::motion::pressed(held));
}

TEST(Focus, AButtonDisabledByItsOwnPressKeepsFocusUntilTheNextArrow)
{
    // Refresh, disabled while it runs: the press and the disable in one input event.
    ButtonGroup buttons = group({"Refresh", "Edit"});
    int refreshes = 0;
    ASSERT_EQ(buttons.press(), 0);
    ++refreshes;
    buttons.buttons[0].enabled = false;
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 0);
    EXPECT_TRUE(buttons.holding());
    // A second Cross does nothing and never reaches Edit.
    EXPECT_EQ(buttons.press(), -1);
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 0);
    EXPECT_EQ(refreshes, 1);
    // The next arrow leaves as usual; the way back skips the disabled button.
    EXPECT_TRUE(buttons.move(1));
    EXPECT_EQ(buttons.focus(), 1);
    EXPECT_FALSE(buttons.move(-1));
    EXPECT_EQ(buttons.focus(), 1);

    // Move up at the top: the address moves once; the second Cross moves nothing.
    std::vector<std::string> order = {"a", "b", "c"};
    int at = 1; // "b"
    ButtonGroup menu = group({"Edit", "Move up", "Move down", "Remove"});
    const auto sync = [&]
    {
        menu.buttons[1].enabled = at > 0;
        menu.buttons[2].enabled = at + 1 < static_cast<int>(order.size());
        menu.settle();
    };
    sync();
    ASSERT_TRUE(menu.move(1));
    const auto cross = [&]
    {
        switch (menu.press())
        {
        case 1:
            std::swap(order[at], order[at - 1]);
            --at;
            break;
        case 2:
            std::swap(order[at], order[at + 1]);
            ++at;
            break;
        default:
            break;
        }
        sync();
    };
    cross();
    EXPECT_EQ(order, (std::vector<std::string>{"b", "a", "c"}));
    EXPECT_EQ(menu.focus(), 1);
    cross();
    EXPECT_EQ(order, (std::vector<std::string>{"b", "a", "c"}));
    EXPECT_EQ(menu.focus(), 1);
    // The next arrow goes down to Move down.
    EXPECT_TRUE(menu.move(1));
    EXPECT_EQ(menu.focus(), 2);
}

TEST(Focus, AButtonDisabledByOtherCausesHandsFocusOn)
{
    ButtonGroup buttons = group({"Check now", "Turn off", "Remove"});
    // Data arriving turns Check now off: the focus goes on in reading order, this frame.
    buttons.buttons[0].enabled = false;
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 1);
    EXPECT_FALSE(buttons.holding());
    // At the end of the row it goes back instead.
    buttons.set_focus(2);
    buttons.buttons[2].enabled = false;
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 1);
    // A press on another button that disables this one is "other causes" too.
    ButtonGroup pair = group({"Turn off", "Check now"});
    ASSERT_TRUE(pair.move(1));
    pair.buttons[1].enabled = false; // as if from elsewhere, with no press this event
    pair.settle();
    EXPECT_EQ(pair.focus(), 0);
    // Disabled items do not take the focus on open.
    ButtonGroup opened = group({"Move up", "Edit"});
    opened.buttons[0].enabled = false;
    opened.set_focus(0);
    EXPECT_EQ(opened.focus(), 1);
}

TEST(Focus, ABusyButtonKeepsFocus)
{
    ButtonGroup buttons = group({"Check now", "Remove"});
    ASSERT_EQ(buttons.press(), 0);
    // Its work runs on: busy, which keeps the focus even where it would be disabled.
    buttons.buttons[0].busy = true;
    buttons.buttons[0].enabled = false;
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 0);
    EXPECT_FALSE(buttons.holding());
    EXPECT_EQ(buttons.press(), -1); // inert
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 0);
    // Busy from elsewhere keeps it too, and the arrows still cross it.
    ASSERT_TRUE(buttons.move(1));
    ASSERT_TRUE(buttons.move(-1));
    EXPECT_EQ(buttons.focus(), 0);
    buttons.buttons[0].busy = false;
    buttons.buttons[0].enabled = true;
    buttons.settle();
    EXPECT_EQ(buttons.press(), 0);
}

TEST(Focus, HoldingAtAnEdgeWithNothingEnabledDoesNotTrapTheFocus)
{
    ButtonGroup buttons = group({"Move up", "Move down"});
    ASSERT_EQ(buttons.press(), 0);
    // Its own press turned it off, and the other is off too: held, inert.
    buttons.buttons[0].enabled = false;
    buttons.buttons[1].enabled = false;
    buttons.settle();
    ASSERT_TRUE(buttons.holding());
    // An arrow against the edge ends the hold, though there is nowhere to go.
    EXPECT_FALSE(buttons.move(-1));
    EXPECT_FALSE(buttons.holding());
    EXPECT_FALSE(buttons.move(1));
    buttons.settle();
    EXPECT_FALSE(buttons.holding());
    EXPECT_EQ(buttons.press(), -1);
    // The neighbour turning on takes the focus in the same frame.
    buttons.buttons[1].enabled = true;
    buttons.settle();
    EXPECT_EQ(buttons.focus(), 1);
    EXPECT_EQ(buttons.press(), 1);
    // Held again with nothing on, then its own button back on: it acts at once.
    buttons.buttons[0].enabled = true;
    buttons.set_focus(0);
    ASSERT_EQ(buttons.press(), 0);
    buttons.buttons[0].enabled = buttons.buttons[1].enabled = false;
    buttons.settle();
    ASSERT_TRUE(buttons.holding());
    buttons.buttons[0].enabled = true;
    buttons.settle();
    EXPECT_FALSE(buttons.holding());
    EXPECT_EQ(buttons.press(), 0);
}

TEST(FocusMemory, KeepsAtMost256RowsPerScreen)
{
    FocusMemory memory;
    for (int i = 0; i < 300; ++i)
        memory.remember("live", {"row" + std::to_string(i), "a", "", "", 0, 0});
    memory.remember("vod", {"films", "b", "", "", 0, 0});
    // The oldest go first; a row looked at again counts as recent.
    EXPECT_EQ(memory.find("live", "row0"), nullptr);
    EXPECT_EQ(memory.find("live", "row43"), nullptr);
    ASSERT_NE(memory.find("live", "row44"), nullptr);
    memory.remember("live", {"row300", "a", "", "", 0, 0});
    EXPECT_NE(memory.find("live", "row44"), nullptr); // used just now, kept
    EXPECT_EQ(memory.find("live", "row45"), nullptr); // the least used, gone
    EXPECT_NE(memory.find("live", "row299"), nullptr);
    EXPECT_NE(memory.find("vod", "films"), nullptr); // another screen's rows are its own
}

TEST(FocusMemory, RestoresByKeyNotIndex)
{
    FocusMemory memory;
    Ids list{{"a", "b", "c", "d"}};
    memory.remember("live", {"all", "c", "b", "d", 2, 1});
    // Two items arrive above it: the same item, at a new place.
    list.ids = {"x", "y", "a", "b", "c", "d"};
    const FocusSpot *spot = memory.find("live", "all");
    ASSERT_NE(spot, nullptr);
    EXPECT_EQ(FocusMemory::seek(*spot, 6, list), 4);
    EXPECT_EQ(spot->offset, 1);
    // Each row keeps its own place; another screen has none.
    memory.remember("live", {"news", "y", "", "", 1, 0});
    EXPECT_EQ(memory.find("live", "all")->item, "c");
    EXPECT_EQ(memory.find("live", "news")->item, "y");
    EXPECT_EQ(memory.find("favorites", "all"), nullptr);
}

TEST(FocusMemory, AGoneItemFallsToItsNeighbour)
{
    FocusMemory memory;
    memory.remember("live", {"all", "c", "b", "d", 2, 0});
    const FocusSpot &spot = *memory.find("live", "all");
    EXPECT_EQ(FocusMemory::seek(spot, 3, Ids{{"a", "b", "d"}}), 2); // the one after it
    EXPECT_EQ(FocusMemory::seek(spot, 2, Ids{{"a", "b"}}), 1);      // else the one before
    EXPECT_EQ(FocusMemory::seek(spot, 3, Ids{{"x", "y", "z"}}), 2); // else its old place
    EXPECT_EQ(FocusMemory::seek(spot, 1, Ids{{"x"}}), 0);           // clamped
    EXPECT_EQ(FocusMemory::seek(spot, 0, Ids{}), -1);               // nothing to focus
}

TEST(FocusMemory, ResetForgetsEveryPlace)
{
    ptv::UiSession session;
    session.focus.remember("live", {"all", "c", "", "", 2, 0});
    ASSERT_FALSE(session.focus.empty());
    session.reset();
    EXPECT_TRUE(session.focus.empty());
    EXPECT_EQ(session.focus.find("live", "all"), nullptr);
}
