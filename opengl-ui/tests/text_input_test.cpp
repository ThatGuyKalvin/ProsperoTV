// ProsperoTV - The keyboard's one owner: requests, answers, cancels, placeholders.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/diag.hpp"
#include "tv/form_flow.hpp"
#include "tv/status_text.hpp"
#include "tv/i18n.hpp"
#include "tv/model.hpp"
#include "tv/share_sheet.hpp"
#include "tv/text_input.hpp"
#include "host_platform.hpp"
#include "iptv_ime.h"
#include "typing.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace
{

std::vector<std::string> g_wiped;
void note_wipe(const std::string &text)
{
    g_wiped.push_back(text);
}
long wiped(const std::string &text)
{
    return std::count(g_wiped.begin(), g_wiped.end(), text);
}
struct WatchWipes
{
    WatchWipes()
    {
        g_wiped.clear();
        ptv::watch_wipes(&note_wipe);
    }
    ~WatchWipes()
    {
        ptv::watch_wipes(nullptr);
    }
};

int g_logged = 0;
void count_log(const char *)
{
    ++g_logged;
}

// UTF-16 units, as the console's keyboard counts a title.
std::size_t utf16_units(std::string_view text)
{
    std::size_t units = 0;
    for (const unsigned char c : text)
        units += (c & 0xc0u) == 0x80u ? 0 : c >= 0xf0u ? 2 : 1;
    return units;
}

class TextInputTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-text-XXXXXX";
        dir_ = mkdtemp(pattern);
        const std::string playlist = dir_ + "/playlist.m3u";
        std::ofstream(playlist) << "#EXTM3U\n#EXTINF:-1 group-title=\"News\",Alder News\n"
                                   "https://streams.example.invalid/alder.m3u8\n"
                                   "#EXTINF:-1 group-title=\"Kids\",Clover Kids\n"
                                   "https://streams.example.invalid/clover.m3u8\n";
        host::set_network(true, playlist);
        host::add_playlist_source(dir_);
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir_);
    }
    void load(ptv::Model &model)
    {
        ASSERT_TRUE(model.open());
        for (int i = 0; i < 400 && model.refreshing(); ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_TRUE(model.has_catalog());
        model.take_notices();
    }
    static host::KeyboardPrompt prompt()
    {
        host::KeyboardPrompt open{};
        EXPECT_TRUE(host::keyboard_prompt(&open));
        return open;
    }
    std::string dir_;
};

TEST_F(TextInputTest, AModelRequestOpensTheKeyboardOnce)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    ASSERT_TRUE(keys.ready());
    ASSERT_TRUE(model.ask_query());
    EXPECT_EQ(host::keyboard_requests(), 0); // asked, not yet opened
    EXPECT_FALSE(keys.text_pending());
    for (int frame = 0; frame < 5; ++frame)
        test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_TRUE(keys.text_pending());
    EXPECT_EQ(prompt().title, "Search channels or programs on now");
    host::set_keyboard_text("kids");
    test::typing_frame(keys, model);
    EXPECT_EQ(model.query(), "kids");
    EXPECT_FALSE(keys.text_pending());
    EXPECT_EQ(model.text_open(), 0u);
    for (int frame = 0; frame < 5; ++frame)
        test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_requests(), 1);
    model.close();
}

TEST_F(TextInputTest, CancelReachesTheModel)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    ASSERT_TRUE(model.pin_prompt());
    ASSERT_NE(model.text_open(), 0u);
    host::cancel_keyboard(); // the system keyboard says nothing on a cancel
    test::typing_frame(keys, model);
    EXPECT_FALSE(model.pin_prompt());
    EXPECT_EQ(model.text_open(), 0u);
    EXPECT_FALSE(keys.text_pending());

    // Back (cancel_all) does the same for a search, and nothing is set.
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model);
    ASSERT_TRUE(keys.text_pending());
    host::set_keyboard_text("never typed");
    keys.cancel_all();
    test::typing_frame(keys, model);
    EXPECT_TRUE(model.query().empty());
    EXPECT_EQ(model.text_open(), 0u);

    // A search the Model gives up (a cleared filter) closes the keyboard too.
    host::cancel_keyboard(); // the stand-in forgets the unsent text
    model.set_country("US");
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model);
    model.clear_filters();
    test::typing_frame(keys, model);
    host::KeyboardPrompt open{};
    EXPECT_FALSE(host::keyboard_prompt(&open));
    EXPECT_FALSE(keys.text_pending());
    model.close();
}

TEST_F(TextInputTest, CloseShutsTheKeyboardWithoutModel)
{
    ptv::Model model(dir_);
    load(model);
    {
        ptv::TextInput keys(model);
        EXPECT_TRUE(model.keyboard_ready());
        bool cancelled = false;
        const auto id = keys.ask(
            ptv::text_request(ptv::TextField::folder_name, "New favorite folder", "Folder name"),
            [&](const std::string *text) { cancelled = text == nullptr; });
        ASSERT_NE(id, 0u);
        // The Model's close no longer touches the keyboard.
        model.close();
        EXPECT_TRUE(iptv_ime_busy());
        EXPECT_TRUE(keys.text_pending());
        EXPECT_FALSE(cancelled);
    }
    // The App's end does: nothing is open, and no request is taken.
    EXPECT_FALSE(iptv_ime_busy());
    EXPECT_FALSE(model.keyboard_ready());
    const int before = host::keyboard_requests();
    iptv_ime_request_prompt("", "after", "", 8, nullptr, nullptr);
    EXPECT_EQ(host::keyboard_requests(), before);
}

TEST_F(TextInputTest, PinIsAskedAsPassword)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    auto open = prompt();
    EXPECT_TRUE(open.password);
    EXPECT_TRUE(keys.password_open());
    EXPECT_EQ(open.title, "New parent PIN");
    EXPECT_EQ(open.placeholder, "4 to 8 digits");
    EXPECT_EQ(open.max_characters, 8u);
    EXPECT_TRUE(open.initial.empty());
    host::set_keyboard_text("836295");
    test::typing_frame(keys, model);
    open = prompt();
    EXPECT_TRUE(open.password);
    EXPECT_EQ(open.title, "Confirm parent PIN");
    host::set_keyboard_text("836295");
    test::typing_frame(keys, model);
    EXPECT_TRUE(model.parental().enabled());
    EXPECT_FALSE(keys.password_open());
    // A search is not a password.
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model);
    EXPECT_FALSE(prompt().password);
    EXPECT_FALSE(keys.password_open());
    model.close();
}

TEST_F(TextInputTest, WipeTextZeroesTheStorageItLeaves)
{
    std::string text = "836295";
    text.reserve(40);
    text = "12345678901234567890";
    text = "836295"; // the longer text still lies past the end
    const char *storage = text.data();
    const std::size_t capacity = text.capacity();
    ptv::wipe_text(text);
    EXPECT_TRUE(text.empty());
    ASSERT_EQ(text.data(), storage);
    for (std::size_t i = 0; i < capacity; ++i)
        ASSERT_EQ(storage[i], '\0') << i;
}

TEST_F(TextInputTest, EveryCopyOfAPinIsWiped)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    const WatchWipes watch;
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("836295");
    test::typing_frame(keys, model);
    // The keyboard's answer, the copy handed on, and the Model's copy.
    EXPECT_EQ(wiped("836295"), 3);
    host::set_keyboard_text("836295");
    test::typing_frame(keys, model);
    ASSERT_TRUE(model.parental().enabled());
    // The same three, and the first PIN kept for the comparison.
    EXPECT_EQ(wiped("836295"), 7);

    // Text from the phone: the copy handed on, and the Model's.
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model);
    ASSERT_TRUE(keys.answer(ptv::TextField::channel_search, "kids"));
    EXPECT_EQ(wiped("kids"), 2);
    EXPECT_EQ(model.query(), "kids");
    model.close();
}

TEST_F(TextInputTest, DifferentPinsAreSaidNotToMatch)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("836295");
    test::typing_frame(keys, model);
    host::set_keyboard_text("836296");
    test::typing_frame(keys, model);
    test::typing_frame(keys, model);
    EXPECT_FALSE(model.parental().enabled());
    // Asked again from the start, the reason said where the PIN is typed: no notice.
    EXPECT_TRUE(model.pin_prompt());
    EXPECT_EQ(host::keyboard_title(), "New parent PIN \xe2\x80\x94 The PINs don't match");
    EXPECT_TRUE(model.take_notices().empty());
    model.close();
}

TEST_F(TextInputTest, RequestsKeepToTheConsoleLimits)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    // 46 letters and a character of two units: the title stops before it, not inside it.
    const std::string title = std::string(46, 'a') + "\xF0\x9F\x98\x80";
    const auto id = keys.ask(
        ptv::text_request(ptv::TextField::folder_name, title.c_str(), "Folder name", {}, 256), {});
    ASSERT_NE(id, 0u); // the console opens nothing for 256 characters
    auto open = prompt();
    EXPECT_EQ(open.title, std::string(46, 'a'));
    EXPECT_EQ(open.max_characters, IPTV_IME_BUFFER_CHARACTERS);
    keys.cancel(id);
    model.close();
}

TEST_F(TextInputTest, EveryPromptTitleFitsTheConsoleInEveryLanguage)
{
    struct ResetLanguage
    {
        ~ResetLanguage()
        {
            ptv::set_interface_language(0);
        }
    } reset;
    const char *titles[] = {
        "Search channels or programs on now",
        "Search on demand",
        "XMLTV URL (empty uses provider guide)",
        "XMLTV channel ID (empty matches automatically)",
        "New parent PIN",
        "Confirm parent PIN",
        "Parent PIN",
        "New favorite folder",
        "Rename channel",
        "Receiving console's IPv4 address",
        "Receiver's full SHA-256 fingerprint",
    };
    for (unsigned language = 1; language <= 9; ++language)
    {
        ptv::set_interface_language(language);
        for (const char *title : titles)
            EXPECT_LE(utf16_units(ptv::tr(title)), IPTV_IME_TITLE_CHARACTERS)
                << ptv::interface_language() << ": " << ptv::tr(title);
    }
}

// A form's step titles, and each field's name with every reason it can be refused with.
TEST_F(TextInputTest, EveryFormTitleAndRefusalFitsTheConsoleInEveryLanguage)
{
    struct ResetLanguage
    {
        ~ResetLanguage()
        {
            ptv::set_interface_language(0);
        }
    } reset;
    std::vector<ptv::TextRequest> steps;
    for (unsigned kind = 0; kind < ptv::FormFlow::kKinds; ++kind)
    {
        ptv::FormFlow flow;
        flow.start(static_cast<ptv::FormKind>(kind), 0, {});
        for (unsigned step = 0; step < flow.steps(); ++step)
            steps.push_back(flow.request(step));
    }
    unsigned refusals = 0;
    for (unsigned language = 1; language <= 9; ++language)
    {
        ptv::set_interface_language(language);
        for (const auto &step : steps)
        {
            EXPECT_LE(utf16_units(ptv::tr(step.title_key)), IPTV_IME_TITLE_CHARACTERS)
                << ptv::interface_language() << ": " << ptv::tr(step.title_key);
            ASSERT_NE(*step.label_key, '\0') << step.title_key;
            for (const auto code : ptv::FormFlow::reasons(step.field))
            {
                ptv::Notice notice;
                notice.code = code;
                const auto said =
                    std::string(ptv::tr(step.label_key)) + ": " + ptv::notice_text(notice).title;
                EXPECT_LE(utf16_units(said), IPTV_IME_TITLE_CHARACTERS)
                    << ptv::interface_language() << ": " << said;
                ++refusals;
            }
        }
    }
    EXPECT_GT(refusals, 200u);
}

TEST_F(TextInputTest, ALongSearchIsCutBetweenLetters)
{
    ptv::Model model(dir_);
    load(model);
    std::string alef;
    for (int i = 0; i < 100; ++i)
        alef += "\xD7\x90"; // two bytes each
    // One letter first, so the byte limit falls inside a Hebrew letter.
    model.set_query("a" + alef);
    const std::size_t most = IPTV_IME_MAX_TEXT_BYTES - 1u;
    ASSERT_EQ(most % 2, 0u);
    EXPECT_EQ(model.query(), "a" + alef.substr(0, most - 2));
    model.close();
}

TEST_F(TextInputTest, AKeyboardThatNeverClosesIsGivenUp)
{
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    g_logged = 0;
    const auto previous = ptv::diag::set_log(&count_log);
    host::set_monotonic_us(1'000'000);
    const auto id = keys.ask(
        ptv::text_request(ptv::TextField::folder_name, "New favorite folder", "Folder name"), {});
    ASSERT_NE(id, 0u);
    host::set_keyboard_stuck(true);
    keys.cancel_all(); // Back: the keyboard still says busy
    keys.poll();
    EXPECT_TRUE(keys.text_pending());
    host::set_monotonic_us(29'000'000);
    keys.poll();
    EXPECT_TRUE(keys.text_pending()); // Back still goes to the keyboard
    host::set_monotonic_us(32'000'000);
    keys.poll();
    EXPECT_FALSE(keys.text_pending()); // Back and the PS button reach the menu
    keys.poll();
    EXPECT_EQ(g_logged, 1);
    EXPECT_EQ(keys.ask(ptv::text_request(ptv::TextField::folder_name, "New favorite folder",
                                         "Folder name"),
                       {}),
              0u);

    // Free again: asking works.
    host::set_keyboard_stuck(false);
    keys.poll();
    EXPECT_NE(keys.ask(ptv::text_request(ptv::TextField::folder_name, "New favorite folder",
                                         "Folder name"),
                       {}),
              0u);
    keys.cancel_all();
    ptv::diag::set_log(previous);
    host::set_monotonic_us(0);
    model.close();
}

TEST_F(TextInputTest, PlaceholderIsShownAndExampleAddressesAreNotTranslated)
{
    struct ResetLanguage
    {
        ~ResetLanguage()
        {
            ptv::set_interface_language(0);
        }
    } reset;
    ptv::set_interface_language(4); // German
    ptv::Model model(dir_);
    load(model);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model);
    auto open = prompt();
    EXPECT_EQ(open.title, ptv::tr("Search channels or programs on now"));
    EXPECT_EQ(open.placeholder, ptv::tr("Channel or program title"));
    EXPECT_NE(open.placeholder, "Channel or program title");
    keys.cancel_all();

    // An example address is copied as it is, even where it reads like a key.
    const auto id = keys.ask(ptv::text_request(ptv::TextField::share_address,
                                               "Receiving console's IPv4 address", "Folder name",
                                               {}, 15, ptv::kLiteralPlaceholder),
                             {});
    ASSERT_NE(id, 0u);
    open = prompt();
    EXPECT_EQ(open.title, ptv::tr("Receiving console's IPv4 address"));
    EXPECT_EQ(open.placeholder, "Folder name");
    EXPECT_EQ(open.max_characters, 15u);
    keys.cancel(id);
    EXPECT_FALSE(keys.text_pending());
    model.close();
}

TEST_F(TextInputTest, ShareSheetReenteringThePageNeverOpensASecondPrompt)
{
    ptv::Model model(dir_);
    load(model);
    const hui::ui::Fonts fonts{};
    ptv::UiSession session;
    ptv::Shared shared(model, session, fonts, {});
    ptv::TextInput keys(model);
    ptv::ShareSheet sheet(shared, keys);
    hui::ui::Feedback feedback;
    const auto press = [&](hui::Action action)
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(action);
        sheet.handle(input, feedback);
        keys.poll();
    };
    const auto idle = [&](int frames)
    {
        for (int i = 0; i < frames; ++i)
        {
            sheet.handle({}, feedback);
            keys.poll();
        }
    };
    sheet.open("http://192.168.4.2:8080");
    press(hui::Action::confirm); // send: the preview
    press(hui::Action::confirm); // the address
    ASSERT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(host::keyboard_title(), "Receiving console's IPv4 address");
    EXPECT_EQ(prompt().placeholder, "192.168.4.40");
    idle(10);
    EXPECT_EQ(host::keyboard_requests(), 1);

    // Back on the keyboard: the preview again; Confirm re-enters the page with one prompt.
    host::cancel_keyboard();
    idle(3);
    EXPECT_FALSE(keys.text_pending());
    EXPECT_EQ(host::keyboard_requests(), 1);
    press(hui::Action::confirm);
    EXPECT_EQ(host::keyboard_requests(), 2);
    idle(10);
    EXPECT_EQ(host::keyboard_requests(), 2);

    // The fingerprint follows the address, once.
    host::set_keyboard_text("127.0.0.1");
    idle(10);
    EXPECT_EQ(host::keyboard_requests(), 3);
    EXPECT_EQ(host::keyboard_title(), "Receiver's full SHA-256 fingerprint");
    EXPECT_EQ(prompt().placeholder, "Copy all 64 hex digits from the receiving console");

    // Closed with its prompt open: the prompt goes too, and opening again asks nothing.
    sheet.dismiss();
    EXPECT_FALSE(keys.text_pending());
    sheet.open("http://192.168.4.2:8080");
    idle(10);
    EXPECT_EQ(host::keyboard_requests(), 3);
    sheet.dismiss();
    model.close();
}

} // namespace
