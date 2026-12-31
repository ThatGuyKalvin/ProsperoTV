// ProsperoTV - The sheet, the Version menu, the on-screen keyboard and the decision dialog.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "tv/i18n.hpp"
#include "tv/widgets/dialog_view.hpp"
#include "tv/widgets/keyboard.hpp"
#include "tv/widgets/sheet.hpp"
#include "tv/widgets/version_menu.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace
{
using hui::Action;
using hui::Direction;
using ptv::widgets::Keyboard;
using ptv::widgets::MenuItem;
using ptv::widgets::Sheet;
using ptv::widgets::SheetEvent;
using ptv::widgets::VersionItem;

hui::InputFrame press(Action action)
{
    hui::InputFrame input;
    input.pressed = hui::action_bit(action);
    return input;
}

hui::InputFrame arrow(Direction direction)
{
    hui::InputFrame input;
    input.nav = direction;
    return input;
}

MenuItem item(const char *label, int id)
{
    MenuItem made;
    made.label = label;
    made.id = id;
    return made;
}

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

// Where a key's letter is drawn: the x of the first glyph of `letter` in the first key row.
float letter_x(const hui::gfx::DrawList &list, char letter, float row_top, float row_bottom)
{
    hui::gfx::DrawList alone;
    hui::ui::text(alone, fonts().semibold, std::string(1, letter), 0, 0, 30,
                  hui::gfx::Color{1, 1, 1, 1});
    if (alone.instances().empty())
        return -1.0f;
    const auto &glyph = alone.instances().front();
    for (const auto &at : list.instances())
        if (std::equal(std::begin(at.extra), std::end(at.extra), std::begin(glyph.extra)) &&
            at.rect[1] >= row_top && at.rect[1] <= row_bottom)
            return at.rect[0];
    return -1.0f;
}

// Arabic for one test; English again after it.
struct Rtl
{
    Rtl()
    {
        ptv::set_interface_language(8);
    }
    ~Rtl()
    {
        ptv::set_interface_language(1);
    }
};

TEST(Sheet, BackClosesAndFocusReturnsToTheOpener)
{
    for (const Action leave : {Action::back, Action::menu})
    {
        Sheet sheet;
        hui::ui::Feedback feedback;
        sheet.open("Lantern Bay", "", {item("Kestrel", 0), item("Willow", 1)});
        ASSERT_TRUE(sheet.is_open());
        EXPECT_EQ(sheet.handle(arrow(Direction::down), feedback), SheetEvent::moved);
        // Closed: the opener reads the event and takes the focus back; nothing was chosen.
        EXPECT_EQ(sheet.handle(press(leave), feedback), SheetEvent::closed);
        EXPECT_FALSE(sheet.is_open());
        EXPECT_EQ(sheet.chosen(), -1);
        EXPECT_EQ(sheet.handle(press(Action::confirm), feedback), SheetEvent::none);
    }
}

TEST(Sheet, CrossClosesUnlessTheItemStays)
{
    Sheet sheet;
    hui::ui::Feedback feedback;
    auto stays = item("Basalt", 1);
    stays.stay = true;
    sheet.open("Lantern Bay", "", {item("Kestrel", 0), stays});
    EXPECT_EQ(sheet.handle(press(Action::confirm), feedback), SheetEvent::chosen);
    EXPECT_EQ(sheet.chosen(), 0);
    EXPECT_FALSE(sheet.is_open());
    sheet.open("Lantern Bay", "", {item("Kestrel", 0), stays}, 1);
    EXPECT_EQ(sheet.handle(press(Action::confirm), feedback), SheetEvent::chosen);
    EXPECT_EQ(sheet.chosen(), 1);
    EXPECT_TRUE(sheet.is_open());
}

TEST(Sheet, SectionHeadersAreSkipped)
{
    Sheet sheet;
    hui::ui::Feedback feedback;
    auto header = item("Kestrel", -1);
    header.header = true;
    auto second = item("Willow", -1);
    second.header = true;
    sheet.open("Sources", "", {header, item("Lantern Bay", 0), second, item("Harbor", 1)});
    EXPECT_EQ(sheet.focus(), 1); // a header takes no focus, even the first
    EXPECT_EQ(sheet.handle(arrow(Direction::down), feedback), SheetEvent::moved);
    EXPECT_EQ(sheet.focus(), 3);
    // The ends refuse and never wrap.
    EXPECT_EQ(sheet.handle(arrow(Direction::down), feedback), SheetEvent::refused);
    EXPECT_EQ(sheet.focus(), 3);
    EXPECT_EQ(sheet.handle(arrow(Direction::up), feedback), SheetEvent::moved);
    EXPECT_EQ(sheet.focus(), 1);
    EXPECT_EQ(sheet.handle(arrow(Direction::up), feedback), SheetEvent::refused);
    EXPECT_EQ(sheet.focus(), 1);
    EXPECT_EQ(ptv::widgets::item_height(header), ptv::widgets::kHeaderHeight);
}

TEST(Sheet, DisabledItemsTakeNoFocus)
{
    Sheet sheet;
    hui::ui::Feedback feedback;
    auto off = item("Record", 0);
    off.disabled = true;
    sheet.open("Program actions", "", {off, item("Remind", 1), off, item("Update guide", 3)}, 0);
    EXPECT_EQ(sheet.focus(), 1); // asked for the disabled one: the next that can have it
    EXPECT_EQ(sheet.handle(arrow(Direction::down), feedback), SheetEvent::moved);
    EXPECT_EQ(sheet.focus(), 3);
    EXPECT_EQ(sheet.handle(arrow(Direction::up), feedback), SheetEvent::moved);
    EXPECT_EQ(sheet.focus(), 1);
    EXPECT_EQ(sheet.handle(arrow(Direction::up), feedback), SheetEvent::refused);
    // A two-line item is the taller one.
    auto two = item("Lantern Bay", 4);
    two.detail = "Kestrel · Drama";
    EXPECT_EQ(ptv::widgets::item_height(two), ptv::widgets::kItemHeightTwo);
    EXPECT_EQ(ptv::widgets::item_height(off), ptv::widgets::kItemHeight);
}

std::vector<VersionItem> versions()
{
    std::vector<VersionItem> made(3);
    made[0] = {"Lantern Bay", "Kestrel", "Drama", "", "", {}, false, ""};
    made[1] = {"LANTERN BAY [4K] (2024)", "Willow", "Ultra HD", "", "MKV", {}, true, ""};
    made[2] = {"Lantern Bay (Multi)", "Basalt", "Drama", "", "Copy 3", {}, false, "PIN required"};
    return made;
}

TEST(VersionMenu, FocusStartsOnTheCurrent)
{
    Sheet sheet;
    const auto all = versions();
    ptv::widgets::open_versions(sheet, "Lantern Bay", all);
    EXPECT_TRUE(sheet.is_open());
    EXPECT_EQ(sheet.title(), "Versions");
    EXPECT_EQ(sheet.subtitle(), "Lantern Bay");
    EXPECT_EQ(sheet.focus(), 1);
    ASSERT_EQ(sheet.items().size(), 3u);
    EXPECT_TRUE(sheet.items()[1].checked);
    EXPECT_FALSE(sheet.items()[0].checked);
    // Choosing one closes the menu; its id is the version's index.
    hui::ui::Feedback feedback;
    sheet.handle(arrow(Direction::down), feedback);
    EXPECT_EQ(sheet.handle(press(Action::confirm), feedback), SheetEvent::chosen);
    EXPECT_EQ(sheet.chosen(), 2);
    EXPECT_FALSE(sheet.is_open());
}

TEST(VersionMenu, ShowsProviderTitleSourceCategoryAndSeasons)
{
    auto all = versions();
    all[0].seasons = "S1–S3";
    const auto items = ptv::widgets::version_items(all);
    ASSERT_EQ(items.size(), 3u);
    EXPECT_EQ(items[1].label, "LANTERN BAY [4K] (2024)"); // the provider's own, never cleaned
    EXPECT_EQ(items[0].detail, "Kestrel · Drama · S1–S3");
    EXPECT_EQ(items[1].detail, "Willow · Ultra HD · MKV"); // what tells the copies apart
    EXPECT_EQ(items[2].detail, "Basalt · Drama · Copy 3");
    EXPECT_EQ(items[2].problem, "PIN required");
    EXPECT_TRUE(items[0].problem.empty());
    EXPECT_EQ(ptv::widgets::version_label("Kestrel", "Lantern Bay", false),
              "Version · Kestrel · Lantern Bay");
    EXPECT_EQ(ptv::widgets::version_label("Kestrel", "Lantern Bay", true), "Version · Lantern Bay");
}

TEST(VersionMenu, SeasonRangeIsIsolatedInRtl)
{
    auto all = versions();
    all[0].seasons = "S1–S3";
    const Rtl rtl;
    const auto items = ptv::widgets::version_items(all);
    EXPECT_NE(items[0].detail.find("\u2068S1–S3\u2069"), std::string::npos);
    // No seasons: nothing isolated, no separator left over.
    EXPECT_NE(items[1].detail.find("\u2068MKV\u2069"), std::string::npos);
    all[1].tell.clear();
    const auto plain = ptv::widgets::version_items(all);
    EXPECT_EQ(plain[1].detail.find("\u2068"), std::string::npos);
    EXPECT_EQ(plain[1].detail.substr(plain[1].detail.size() - 2), "HD");
}

TEST(Keyboard, EdgeHandsFocusBack)
{
    for (const bool right_to_left : {false, true})
    {
        std::optional<Rtl> rtl; // the language back to English, whatever fails
        if (right_to_left)
            rtl.emplace();
        Keyboard keys;
        hui::ui::Feedback feedback;
        std::string text;
        keys.open();
        keys.focus_character('a');
        // The app's arrows, as App::step turns them in RTL. The results are on the start
        // side: left of the keys in LTR, right of them in RTL.
        const Direction toward_results = Direction::left;
        const Direction away = Direction::right;
        if (right_to_left)
        {
            // 'a' is at the screen's left: the screen edge refuses...
            EXPECT_EQ(keys.handle(arrow(away), feedback, text, 64), Keyboard::Result::refused);
            keys.focus_character('f'); // ...and the edge by the results hands on.
        }
        else
        {
            keys.focus_character('a');
        }
        EXPECT_EQ(keys.handle(arrow(toward_results), feedback, text, 64), Keyboard::Result::edge)
            << right_to_left;
        // Held down, the edge refuses: a repeat never leaves the keys.
        auto held = arrow(toward_results);
        held.nav_repeat = true;
        EXPECT_EQ(keys.handle(held, feedback, text, 64), Keyboard::Result::refused);
        keys.focus_character(right_to_left ? 'a' : 'f');
        EXPECT_EQ(keys.handle(arrow(away), feedback, text, 64), Keyboard::Result::refused);
        // Up from the first row is the field.
        EXPECT_EQ(keys.handle(arrow(Direction::up), feedback, text, 64), Keyboard::Result::up);
    }
}

TEST(Keyboard, KeysKeepLatinOrderInRtl)
{
    const Rtl rtl;
    const hui::gfx::Rect area{100, 200, Keyboard::width(), Keyboard::height()};
    // On screen, after the mirror: a is left of b, f at the right end.
    const auto a = Keyboard::key_rect(0, 0, area, true);
    const auto b = Keyboard::key_rect(0, 1, area, true);
    const auto f = Keyboard::key_rect(0, 5, area, true);
    EXPECT_LT(a.x, b.x);
    EXPECT_LT(b.x, f.x);
    // The keys' block itself sits on the mirrored side.
    EXPECT_FLOAT_EQ(a.x, 1920.0f - area.x - area.w);
    EXPECT_FLOAT_EQ(Keyboard::key_rect(0, 0, area, false).x, area.x);
    // The Space row follows RTL: Space on the right.
    EXPECT_GT(Keyboard::key_rect(Keyboard::kGridRows, 0, area, true).x,
              Keyboard::key_rect(Keyboard::kGridRows, 2, area, true).x);
    // As drawn, in the app's mirrored list: a's letter left of b's, f's at the right end.
    {
        Keyboard drawn;
        drawn.open();
        hui::gfx::DrawList list;
        {
            const hui::gfx::ScopedRtl mirror(list, 1920.0f);
            drawn.draw(list, fonts(), area, true, 0.0f);
        }
        const float top = area.y, bottom = area.y + Keyboard::kKeyH;
        const float xa = letter_x(list, 'a', top, bottom), xb = letter_x(list, 'b', top, bottom),
                    xf = letter_x(list, 'f', top, bottom);
        ASSERT_GE(xa, 0.0f);
        ASSERT_GE(xb, 0.0f);
        EXPECT_LT(xa, xb);
        EXPECT_LT(xb, xf);
        EXPECT_GT(xa, 1920.0f - area.x - area.w); // on the mirrored side
    }
    // The right arrow, which the app hands on as Left in RTL, goes from a to b.
    Keyboard keys;
    hui::ui::Feedback feedback;
    std::string text;
    keys.open();
    keys.focus_character('a');
    EXPECT_EQ(keys.handle(arrow(Direction::left), feedback, text, 64), Keyboard::Result::moved);
    EXPECT_EQ(keys.character(), 'b');
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(text, "b");
}

TEST(Keyboard, TypesDeletesAndClears)
{
    Keyboard keys;
    hui::ui::Feedback feedback;
    std::string text = "kestrel";
    keys.open();
    keys.focus_key(Keyboard::Key::space);
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64),
              Keyboard::Result::refused); // never two spaces
    keys.focus_key(Keyboard::Key::erase);
    text += "é";
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(text, "kestrel "); // one character, both of its bytes
    keys.focus_key(Keyboard::Key::clear);
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_TRUE(text.empty());
    // At the limit nothing more goes in.
    text = "abc";
    keys.focus_character('d');
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 3), Keyboard::Result::refused);
    EXPECT_TRUE(Keyboard::type(text = "", "lantern\nbay", 64));
    EXPECT_EQ(text, "lanternbay");
}

TEST(Keyboard, TriangleIsSpaceAndSquareDeleteFromAnyKey)
{
    Keyboard keys;
    hui::ui::Feedback feedback;
    std::string text = "lantern";
    keys.open();
    keys.focus_character('q');
    EXPECT_EQ(keys.handle(press(Action::north), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(text, "lantern ");
    EXPECT_EQ(keys.handle(press(Action::west), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(keys.handle(press(Action::west), feedback, text, 64), Keyboard::Result::typed);
    EXPECT_EQ(text, "lanter");
    EXPECT_TRUE(keys.is_open());
    EXPECT_EQ(keys.character(), 'q'); // the focus stays where it was
}

TEST(Keyboard, MoreCharactersOpensTheSystemKeyboard)
{
    Keyboard keys;
    hui::ui::Feedback feedback;
    std::string text;
    keys.open();
    keys.focus_character('a');
    for (int row = 0; row < Keyboard::kRows - 1; ++row)
        EXPECT_EQ(keys.handle(arrow(Direction::down), feedback, text, 64), Keyboard::Result::moved);
    EXPECT_EQ(keys.key(), Keyboard::Key::more);
    EXPECT_EQ(keys.handle(arrow(Direction::down), feedback, text, 64), Keyboard::Result::refused);
    EXPECT_EQ(keys.handle(press(Action::confirm), feedback, text, 64), Keyboard::Result::more);
    EXPECT_TRUE(text.empty());
}

TEST(Keyboard, BackClosesTheKeysFirst)
{
    Keyboard keys;
    hui::ui::Feedback feedback;
    std::string text = "lan";
    keys.open();
    EXPECT_EQ(keys.handle(press(Action::back), feedback, text, 64), Keyboard::Result::closed);
    EXPECT_FALSE(keys.is_open());
    EXPECT_EQ(text, "lan"); // what was typed stays
    EXPECT_EQ(keys.handle(press(Action::back), feedback, text, 64), Keyboard::Result::none);
}

TEST(Dialog, FocusOnTheSafeChoice)
{
    const auto view = ptv::widgets::decision("Remove Kestrel?", "Its lists are deleted.",
                                             {"Remove", ptv::widgets::Verb::remove, true});
    ASSERT_EQ(view.verbs.size(), 2u);
    EXPECT_EQ(view.verbs[0].verb, ptv::widgets::Verb::remove);
    EXPECT_TRUE(view.verbs[0].destructive);
    EXPECT_EQ(view.verbs[1].verb, ptv::widgets::Verb::back);
    EXPECT_FALSE(view.verbs[1].destructive);
    EXPECT_EQ(view.focus, 1u);
    const auto content = ptv::widgets::dialog_content(view);
    EXPECT_EQ(content.default_button, 1);
}

} // namespace
