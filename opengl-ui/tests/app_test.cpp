// ProsperoTV - Tests of the interface: it is driven like a controller would, without OpenGL.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "host_platform.hpp"
#include "host_preview.hpp"
#include "large_list.hpp"
#include "tv/parental.hpp"
#include "tv/widgets/focus.hpp"
#include "tv/widgets/corner.hpp"
#include "tv/app.hpp"
#include "tv/i18n.hpp"
#include "tv/library.hpp"
#include "tv/locale_format.hpp"
#include "tv/draw.hpp"
#include "tv/diag.hpp"
#include "tv/guide_sheet.hpp"
#include "tv/share_sheet.hpp"
#include "tv/sources_screen.hpp"
#include "tv/remote_input.hpp"
#include "tv/playback_osd.hpp"
#include "iptv_ime.h"
#include "iptv_input.h"
#include "iptv_xtream.h"
#include "iptv_catalog.h"
#include "iptv_store.h"
#include "iptv_source_state.h"

#include <gtest/gtest.h>
#include <png.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>

namespace
{

namespace fs = std::filesystem;
using hui::Action;
using hui::Direction;

constexpr float kDt = 1.0f / 60.0f;

// The baked fonts of the kit: text is measured with them, so the tests lay
// out what the console lays out. KIT_FONTS is set by tools/run-tests.sh.
struct FontSet
{
    hui::gfx::Font regular, semibold, display, mono, east_asian, korean;
    hui::ui::Fonts fonts;

    FontSet()
    {
        const char *dir = std::getenv("KIT_FONTS");
        load(dir, "inter-regular.huifont", &regular, &fonts.regular, 0xf0000001u);
        load(dir, "inter-semibold.huifont", &semibold, &fonts.semibold, 0xf0000002u);
        load(dir, "montserrat-medium.huifont", &display, &fonts.display, 0xf0000003u);
        load(dir, "dejavu-sans-mono.huifont", &mono, &fonts.mono, 0xf0000004u);
        load(dir, "noto-sans-east-asian.huifont", &east_asian, &fonts.hand, 0xf0000005u);
        load(dir, "noto-sans-korean.huifont", &korean, &fonts.pixel, 0xf0000006u);
    }

    static void load(const char *dir, const char *name, hui::gfx::Font *font, hui::ui::FontRef *ref,
                     std::uint32_t handle)
    {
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

const FontSet &font_set()
{
    static const FontSet set;
    return set;
}

// Whether the text was drawn, at any place and size: its glyphs, one after the other.
bool drawn(const hui::gfx::DrawList &list, const hui::ui::FontRef &font, std::string_view text)
{
    hui::gfx::DrawList alone;
    hui::ui::text(alone, font, text, 0, 0, 24, hui::gfx::Color{1, 1, 1, 1});
    const auto same = [](const hui::gfx::Instance &a, const hui::gfx::Instance &b)
    { return std::equal(std::begin(a.extra), std::end(a.extra), std::begin(b.extra)); };
    return !alone.instances().empty() &&
           std::search(list.instances().begin(), list.instances().end(), alone.instances().begin(),
                       alone.instances().end(), same) != list.instances().end();
}

// Sixty channels in five kinds, enough for several rows of the grid.
std::string playlist_text()
{
    static constexpr const char *kinds[] = {"General", "News", "Sports", "Kids", "Movies"};
    static constexpr const char *sizes[] = {"", " (720p)", " (1080p)", " (576p)"};
    std::string text = "#EXTM3U\n";
    for (int i = 0; i < 60; ++i)
    {
        char line[320];
        std::snprintf(line, sizeof(line),
                      "#EXTINF:-1 tvg-id=\"c%02d.xx\" tvg-country=\"%s\" tvg-language=\"%s\" "
                      "group-title=\"%s\",Channel %02d%s\n"
                      "https://streams.example.invalid/c%02d/index.m3u8\n",
                      i, i % 2 == 0 ? "US" : "DE", i % 2 == 0 ? "English" : "German", kinds[i % 5],
                      i, sizes[i % 4], i);
        text += line;
    }
    return text;
}

class AppTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-app-XXXXXX";
        dir_ = mkdtemp(pattern);
        playlist_ = dir_ + "/playlist.m3u";
        std::ofstream(playlist_) << playlist_text();
        host::set_network(true, playlist_);
        host::add_playlist_source(dir_);
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(model_->open());
        for (int i = 0; i < 400 && (model_->refreshing() || model_->reading()); ++i)
        {
            model_->poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_TRUE(model_->has_catalog());
        model_->take_notices();
        model_->view.tab = 1; // Most regressions exercise the Live TV screen.
        make_app();
    }

    void TearDown() override
    {
        app_.reset();
        if (model_)
            model_->close();
        model_.reset();
        std::error_code error;
        fs::remove_all(dir_, error);
    }

    // The old App goes first, as at a player start: one App per UiSession at a time.
    void make_app()
    {
        app_.reset();
        app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, ptv::Settings{},
                                          "test");
        idle(30);
    }

    // One frame: update with an input, then record the frame the way the
    // renderer would be handed it.
    void frame(const hui::InputFrame &input)
    {
        feedback_.clear();
        app_->update(input, kDt, feedback_);
        EXPECT_LE(decoders(), most_decoders_);
        app_->draw(frame_);
        cues_ += static_cast<int>(feedback_.cues.size());
    }
    // Polls the model until `done`, for at most 10 s.
    bool poll_until(const std::function<bool()> &done)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until)
        {
            model_->poll();
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    // Decoders open at once: no preview starts beside one still closing.
    static unsigned decoders()
    {
        const auto starts = host::preview_starts(), stops = host::preview_stops();
        return starts > stops ? starts - stops : 0u; // set_preview() starts both again
    }
    void idle(int frames = 20)
    {
        hui::InputFrame input;
        input.connected = true;
        for (int i = 0; i < frames; ++i)
            frame(input);
    }
    void press(Action action, int settle = 20)
    {
        hui::InputFrame input;
        input.connected = true;
        input.pressed = hui::action_bit(action);
        input.held = input.pressed;
        frame(input);
        idle(settle);
    }
    void move(Direction direction, int settle = 12)
    {
        hui::InputFrame input;
        input.connected = true;
        input.nav = direction;
        frame(input);
        idle(settle);
    }
    void settings_row(const std::string &label)
    {
        for (int i = 0; i < 30; ++i)
            move(Direction::up, 0);
        for (int i = 0; i < 30 && app_->settings_row() != label; ++i)
            move(Direction::down, 0);
        ASSERT_EQ(app_->settings_row(), label);
        idle();
    }
    // Saves a playlist through the phone page and waits for its download; 0 on failure.
    std::int64_t add_test_playlist(int index)
    {
        const std::string body =
            R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/)" +
            std::to_string(index) + R"(.m3u","name":"Test playlist"})";
        std::string response;
        if (model_->remote_sources(body, response) != 200)
            return 0;
        for (int i = 0; i < 400 && model_->refreshing(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return model_->refreshing() || !model_->has_catalog() ? 0 : model_->selected_source_id();
    }
    // Runs a row of the focused source's menu: 0 Edit, 1 schedule, 2 timing, 3 XMLTV, 4 HTTP.
    void source_menu(int row)
    {
        press(Action::north);
        for (int i = 0; i < row; ++i)
            move(Direction::down, 0);
        idle();
        press(Action::confirm);
    }
    // Focuses the source's menu and moves to its last row, Remove.
    void focus_remove()
    {
        press(Action::north);
        for (int i = 0; i < 8; ++i)
            move(Direction::down, 0);
        idle();
    }
    // Remove, then the dialog's Remove: the focus starts on Cancel.
    void remove_focused_source()
    {
        focus_remove();
        press(Action::confirm);
        ASSERT_TRUE(app_->message_open());
        move(Direction::up);
        move(Direction::left);
        press(Action::confirm);
        idle();
    }
    // Cross on the search field opens the keys; More characters asks the system keyboard.
    void ask_search_keyboard()
    {
        press(Action::confirm);
        for (int row = 0; row < 7; ++row)
            move(Direction::down, 0);
        press(Action::confirm);
    }
    // A button that goes down and stays down for that many frames.
    void hold(Action action, int frames)
    {
        hui::InputFrame input;
        input.connected = true;
        input.pressed = hui::action_bit(action);
        input.held = input.pressed;
        frame(input);
        input.pressed = 0;
        for (int i = 1; i < frames; ++i)
            frame(input);
    }
    // Downloads another playlist and starts the interface again on it.
    void use_playlist(const std::string &text)
    {
        app_.reset();
        session_.focus.clear(); // as a fresh launch would find it
        std::ofstream(playlist_) << text;
        model_->refresh();
        // A large list takes its time: three minutes at most.
        for (int i = 0; i < 36000 && model_->refreshing(); ++i)
        {
            model_->poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        model_->take_notices();
        make_app();
    }
    // Closes the profile, lets edit change its files, and opens it again; without the app.
    template <class Edit> void reopen(const Edit &edit)
    {
        app_.reset();
        model_->close();
        edit();
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(model_->open());
        for (int i = 0; i < 400 && model_->refreshing(); ++i)
        {
            model_->poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    int position() const
    {
        return model_->position_of(model_->view.focused_channel);
    }
    // The drives are scanned on a job: frames until it is taken in, and the question with it.
    void storage_scanned()
    {
        for (int i = 0; i < 2000 && model_->usb_scanning(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        idle(1);
    }

    std::string dir_;
    std::string playlist_;
    std::unique_ptr<ptv::Model> model_;
    ptv::UiSession session_; // outlives every app_, as main's does
    std::unique_ptr<ptv::App> app_;
    unsigned most_decoders_ = 4; // what frame() allows open at once
    ptv::Frame frame_;
    hui::ui::Feedback feedback_;
    int cues_ = 0;
};

TEST_F(AppTest, TranslatedMenusUseBakedGlyphsAndPreserveProviderNames)
{
    struct ResetLanguage
    {
        ~ResetLanguage()
        {
            ptv::set_console_language(1);
        }
    } reset;
    struct Entry
    {
        const char *english;
        std::array<const char *, 6> texts;
    };
    const Entry entries[] = {
#include "tv/translations.inc"
#include "tv/translations_share.inc"
    };
    use_playlist("#EXTM3U\n#EXTINF:-1 group-title=\"News\",Settings\n"
                 "https://streams.example.invalid/one.m3u8\n");
    const auto &font = *font_set().fonts.regular.font;
    const std::string provider_name(model_->channel(0).name);
    const auto sources = model_->saved_sources();
    for (const int language : {3, 2, 4, 5, 7, 6})
    {
        ptv::set_console_language(language);
        make_app();
        EXPECT_EQ(app_->settings_row(), ptv::tr("Reduce motion"));
        EXPECT_EQ(model_->channel(0).name, provider_name);
        EXPECT_EQ(model_->channel(0).group_title, "News");
        for (const auto &source : sources)
        {
            ASSERT_NE(model_->saved_source(source.id), nullptr);
            EXPECT_EQ(model_->saved_source(source.id)->name, source.name);
        }
        frame({});
        EXPECT_FALSE(frame_.scene.empty());
        for (const auto &entry : entries)
        {
            const std::string_view text(ptv::tr(entry.english));
            for (std::size_t at = 0; at < text.size();)
            {
                const auto codepoint = hui::gfx::next_codepoint(text, &at);
                EXPECT_TRUE(codepoint <= 0x20 || font.has_glyph(codepoint)) << text;
            }
        }
    }
}

TEST(MultiviewAudio, ReservesThePortBeforeItBecomesAudible)
{
    ptv::PreviewAudio first, second;
    ASSERT_TRUE(first.claim());
    EXPECT_FALSE(first.active.load());
    EXPECT_FALSE(second.claim());
    second.release(); // A waiting tile cannot release another tile's reservation.
    EXPECT_FALSE(second.claim());
    first.release();
    EXPECT_TRUE(second.claim());
    EXPECT_FALSE(first.claim());
    second.release();
}

TEST_F(AppTest, MultiviewReleasesRemovedTilesAndSwitchesOneAudioOwner)
{
    host::set_preview(true);
    ptv::UiSession ui_session;
    ptv::Shared shared(*model_, ui_session, font_set().fonts, {});
    ptv::Multiview view(shared);
    unsigned next_texture = 100, created = 0, released = 0;
    view.configure(
        [&](unsigned old, const ptv::ImagePixels &pixels)
        {
            EXPECT_LE(pixels.width, 960);
            if (!old)
                ++created;
            return old ? old : next_texture++;
        },
        [&](unsigned) { ++released; });
    view.open(std::string(model_->channel(0).id));
    const auto button = [&](Action action)
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(action);
        view.handle(input, feedback_);
    };
    const auto direction = [&](Direction value)
    {
        hui::InputFrame input;
        input.nav = value;
        view.handle(input, feedback_);
    };
    const auto settle = [&]
    {
        for (int i = 0; i < 30; ++i)
        {
            view.update(kDt);
            EXPECT_LE(view.audible_count(), 1u);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    button(Action::north);
    ASSERT_EQ(view.count(), 4u);
    direction(Direction::right);
    ASSERT_TRUE(view.choose(std::string(model_->channel(1).id)));
    direction(Direction::down);
    ASSERT_TRUE(view.choose(std::string(model_->channel(2).id)));
    direction(Direction::left);
    ASSERT_TRUE(view.choose(std::string(model_->channel(3).id)));
    EXPECT_FALSE(view.choose("missing"));
    settle();
    EXPECT_EQ(host::preview_starts(), 4u);
    EXPECT_EQ(created, 4u);
    EXPECT_EQ(view.audible_count(), 1u);
    for (const auto value : {Direction::right, Direction::up, Direction::left, Direction::down})
    {
        direction(value);
        settle();
        EXPECT_EQ(view.audible_count(), 1u);
    }
    button(Action::r3);
    settle();
    EXPECT_EQ(view.audible_count(), 0u);
    button(Action::north);
    settle();
    EXPECT_EQ(host::preview_stops(), 2u);
    EXPECT_EQ(view.count(), 2u);
    EXPECT_TRUE(view.channel(2).empty());
    // Four again, then two, then four: the new tiles wait for the decoders of the two let go.
    const auto choose_lower = [&]
    {
        direction(Direction::up);
        direction(Direction::left);
        direction(Direction::down);
        ASSERT_TRUE(view.choose(std::string(model_->channel(2).id)));
        direction(Direction::right);
        ASSERT_TRUE(view.choose(std::string(model_->channel(3).id)));
    };
    button(Action::north);
    ASSERT_EQ(view.count(), 4u);
    choose_lower();
    settle();
    EXPECT_EQ(host::preview_starts(), 6u);
    const auto first = host::hold({"ptv-preview", "end"});
    const auto second = host::hold({"ptv-preview", "end"});
    button(Action::north);
    ASSERT_EQ(view.count(), 2u);
    ASSERT_TRUE(poll_until(
        [&]
        {
            view.update(kDt);
            return host::held(first) && host::held(second);
        }));
    button(Action::north);
    choose_lower();
    settle();
    EXPECT_EQ(host::preview_starts(), 6u);
    host::release(first);
    host::release(second);
    ASSERT_TRUE(poll_until(
        [&]
        {
            view.update(kDt);
            EXPECT_LE(decoders(), 4u);
            return host::preview_starts() == 8u;
        }));
    view.stop(); // lets them go: each stops on its own thread
    ASSERT_TRUE(poll_until([&] { return host::preview_stops() == 8u; }));
    EXPECT_EQ(released, created);
    EXPECT_EQ(view.audible_count(), 0u);
    host::set_preview(false);
}

// 1h: L3 lets the browse preview go; the multiview's first tile waits for its decoder, and Back
// to browsing waits for the tile's.
TEST_F(AppTest, MultiviewAndBrowsingWaitForTheDecoderTheyReplace)
{
    most_decoders_ = 1;
    host::set_preview(true);
    app_->configure_preview([](unsigned old, const ptv::ImagePixels &) { return old ? old : 91u; },
                            [](unsigned) {});
    ASSERT_TRUE(poll_until(
        [&]
        {
            idle(1);
            return host::preview_starts() == 1u;
        }));
    auto held = host::hold({"ptv-preview", "end"});
    press(Action::l3);
    ASSERT_TRUE(poll_until(
        [&]
        {
            idle(1);
            return host::held(held);
        }));
    idle(10);
    EXPECT_EQ(host::preview_starts(), 1u);
    host::release(held);
    ASSERT_TRUE(poll_until(
        [&]
        {
            idle(1);
            return host::preview_starts() == 2u;
        }));
    held = host::hold({"ptv-preview", "end"});
    press(Action::back);
    ASSERT_TRUE(poll_until(
        [&]
        {
            idle(1);
            return host::held(held);
        }));
    idle(90); // past the browse preview's delay
    EXPECT_EQ(host::preview_starts(), 2u);
    host::release(held);
    ASSERT_TRUE(poll_until(
        [&]
        {
            idle(1);
            return host::preview_starts() == 3u;
        }));
    app_->stop_preview();
    ASSERT_TRUE(poll_until([&] { return host::preview_starts() == host::preview_stops(); }));
    host::set_preview(false);
}

TEST_F(AppTest, MultiviewChannelPickerDoesNotStartForegroundPlayback)
{
    most_decoders_ = 1;
    host::set_preview(true);
    app_->configure_preview([](unsigned old, const ptv::ImagePixels &) { return old ? old : 91u; },
                            [](unsigned) {});
    press(Action::l3);
    press(Action::west);
    press(Action::confirm);
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    press(Action::confirm);
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, model_->channel(0).id);
    app_->stop_preview(); // lets it go: it stops on its own thread
    ASSERT_TRUE(poll_until([&] { return host::preview_starts() == host::preview_stops(); }));
    host::set_preview(false);
}

// An account's film in no category and its show's seasons, as the screens draw them.
TEST_F(AppTest, AnAccountsOwnGroupsAreDrawnInTheInterfacesLanguage)
{
    const iptv::XtreamCredentials account{"https://provider.invalid", "viewer", "secret"};
    int number = 0;
    const auto reply = [&](const std::string &url, std::string_view body)
    {
        const auto file = dir_ + "/response" + std::to_string(number++);
        std::ofstream(file) << body;
        host::set_network_response(url, file);
    };
    const auto response = [&](std::string_view action, std::string_view body)
    {
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, action, &url));
        reply(url, body);
    };
    response("", R"({"user_info":{"auth":1}})");
    response("get_live_categories", "[]");
    response("get_live_streams", R"([{"stream_id":1,"name":"Live"}])");
    response("get_vod_categories", R"([{"category_id":1,"category_name":"US"}])");
    response("get_vod_streams",
             R"([{"stream_id":10,"name":"A film","container_extension":"mkv","category_id":99}])");
    response("get_series_categories", "[]");
    response("get_series", R"([{"series_id":20,"name":"A show"}])");
    std::string series;
    iptv::BuildXtreamSeriesUrl(account, "20", &series);
    reply(series, R"({"episodes":{"2":[{"id":202,"title":"Earlier","episode_num":2}]}})");
    app_.reset();
    model_->close();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source;
        source.kind = 2;
        source.url = account.server_url;
        source.username = account.username;
        source.password = account.password;
        source.schedule = ptv::RefreshSchedule::manual;
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(source.id));
    }
    ptv::set_console_language(4);
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    const auto shows = [&](int tab, std::string_view text)
    {
        model_->view.tab = tab;
        make_app();
        for (int i = 0;
             i < 400 && (model_->refreshing() || model_->vod().busy() || model_->vod().requested());
             ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        idle();
        return drawn(frame_.scene, font_set().fonts.regular, text);
    };
    auto &view = model_->view;
    view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    view.vod_all = true;
    EXPECT_TRUE(shows(2, "Alle Kategorien"));
    EXPECT_TRUE(shows(2, "Sonstige")); // beside the film
    ASSERT_EQ(model_->vod().catalog().size(), 1u);
    ASSERT_TRUE(model_->play_vod(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_FALSE(model_->finish_vod(request, 12000000, 100000000, false));
    view.vod_category = "Other";
    view.vod_sort = 1;
    EXPECT_TRUE(shows(2, "Sonstige · Titel A-Z")); // the heading
    ASSERT_EQ(model_->home_items()[0].size(), 1u);
    EXPECT_EQ(model_->home_items()[0][0].detail, "Other");
    EXPECT_TRUE(shows(0, "Sonstige"));
    view.vod_kind = static_cast<int>(ptv::VodKind::episodes);
    view.vod_series = "20";
    view.vod_series_name = "A show";
    view.vod_category = "Season 2";
    EXPECT_TRUE(shows(2, "Staffel 2 · Titel A-Z"));
    ptv::set_console_language(1);
}

TEST_F(AppTest, HomeStartsFirstRoutesFavoritesAndKeepsLiveAndVodAdjacent)
{
    model_->view.tab = 0;
    ASSERT_EQ(model_->toggle_favorite(3), ptv::Model::Starred::added);
    model_->report_watch(model_->channel(3).id);
    auto rows = model_->home_items();
    ASSERT_EQ(rows[1].size(), 1u);
    ASSERT_EQ(rows[2].size(), 1u);
    EXPECT_EQ(rows[1][0].id, rows[2][0].id);
    make_app();
    EXPECT_EQ(app_->tab(), 0);
    move(Direction::right);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, model_->channel(3).id);
    ASSERT_TRUE(model_->hide_channel(request.channel_id, true));
    EXPECT_TRUE(model_->home_items()[1].empty());
    EXPECT_TRUE(model_->home_items()[2].empty());
    EXPECT_FALSE(model_->play_home(request.channel_id, false));
    press(Action::north);
    EXPECT_TRUE(app_->searching());
    press(Action::back);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 1);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
}

TEST_F(AppTest, OnDemandAlphabetRailKeepsUpAndBackInsideTheCurrentList)
{
    app_.reset();
    std::ofstream(playlist_)
        << "#EXTM3U\n#EXTINF:-1 "
           "group-title=\"Movies\",Alpha\nhttps://stream.invalid/movie/u/p/1.mp4\n"
           "#EXTINF:-1 group-title=\"Movies\",Beta\nhttps://stream.invalid/movie/u/p/2.mp4\n"
           "#EXTINF:-1 group-title=\"Movies\",Gamma\nhttps://stream.invalid/movie/u/p/3.mp4\n";
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model_->refreshing());
    model_->view.tab = 2;
    model_->view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model_->view.vod_all = true;
    model_->view.vod_sort = 1; // sorted by title: the letter jump is there
    make_app();
    move(Direction::right);
    move(Direction::right);
    move(Direction::right); // From the incomplete last row onto the letter jump.
    ASSERT_EQ(model_->view.vod_sort, 1);
    ASSERT_EQ(model_->view.vod_focus, 2);
    move(Direction::left); // G -> B, past the letters with nothing under them.
    move(Direction::up);   // the jump's top row: Up stays in it, not on the tab bar
    EXPECT_FALSE(app_->tabs_focused());
    press(Action::back); // Circle closes the jump only, the list where it was.
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_EQ(model_->view.vod_focus, 2);
    EXPECT_TRUE(model_->view.vod_all);
    move(Direction::right);
    move(Direction::left);
    press(Action::confirm); // Cross jumps to B
    EXPECT_EQ(model_->view.vod_focus, 1);
    press(Action::back);
    EXPECT_FALSE(model_->view.vod_all); // The next Circle returns to categories.
}

TEST_F(AppTest, VersionMenuLeavesOutWhatTheGridLeavesOut)
{
    app_.reset();
    // One film four times: two to choose from, one locked, one in a hidden category.
    std::ofstream(playlist_)
        << "#EXTM3U\n"
           "#EXTINF:-1 group-title=\"Drama\",Lantern Bay (2024)\n"
           "https://stream.invalid/movie/u/p/1.mp4\n"
           "#EXTINF:-1 group-title=\"Adult\",Lantern Bay (2024)\n"
           "https://stream.invalid/movie/u/p/2.mp4\n"
           "#EXTINF:-1 group-title=\"Archive\",Lantern Bay (2024)\n"
           "https://stream.invalid/movie/u/p/3.avi\n"
           "#EXTINF:-1 group-title=\"Ultra HD\",Lantern Bay (2024)\n"
           "https://stream.invalid/movie/u/p/4.mkv?token=1\n";
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model_->refreshing());
    ASSERT_TRUE(model_->hide_category("Archive", true));
    reopen(
        [&]
        {
            ptv::Parental parental;
            ASSERT_TRUE(parental.load(dir_ + "/prosperotv-parental-v1.txt"));
            ASSERT_TRUE(parental.set_pin("836295"));
        });
    ASSERT_TRUE(model_->parental().enabled());
    ASSERT_FALSE(model_->parental().unlocked());
    model_->view.tab = 2;
    model_->view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model_->view.vod_all = true;
    make_app();
    idle(40);
    press(Action::west); // the details
    press(Action::menu);
    ASSERT_TRUE(app_->vod_screen().versions_open());
    const auto &items = app_->vod_screen().versions().items();
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].detail, "Custom playlist · Drama · MP4");
    EXPECT_EQ(items[1].detail, "Custom playlist · Ultra HD · MKV");
    for (const auto &item : items)
        EXPECT_TRUE(item.problem.empty());
}

// Two copies of one film beside another title, for the Version menu.
const char *const kTwoCopies = "#EXTM3U\n"
                               "#EXTINF:-1 group-title=\"Drama\",Kestrel Run (2023)\n"
                               "https://stream.invalid/movie/u/p/1.mp4\n"
                               "#EXTINF:-1 group-title=\"Drama\",Lantern Bay (2024)\n"
                               "https://stream.invalid/movie/u/p/2.mp4\n"
                               "#EXTINF:-1 group-title=\"Ultra HD\",Lantern Bay (2024)\n"
                               "https://stream.invalid/movie/u/p/3.mkv\n";

class VersionMenuApp : public AppTest
{
  protected:
    void load(const char *playlist)
    {
        std::ofstream(playlist_) << playlist;
        model_->refresh();
        for (int i = 0; i < 400 && model_->refreshing(); ++i)
        {
            model_->poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_FALSE(model_->refreshing());
    }
    // The details page of Lantern Bay, the second title in title order.
    void open_page(const char *playlist = kTwoCopies)
    {
        app_.reset();
        load(playlist);
        model_->view.tab = 2;
        model_->view.vod_kind = static_cast<int>(ptv::VodKind::movies);
        model_->view.vod_all = true;
        model_->view.vod_sort = 1;
        model_->view.vod_focus = 0;
        make_app();
        idle(40);
        move(Direction::right);
        press(Action::west);
        ASSERT_TRUE(app_->vod_screen().takes_options());
    }
    const ptv::widgets::Sheet &menu() const
    {
        return app_->vod_screen().versions();
    }
    // The menu's item for the copy whose detail holds `words`, or -1.
    int item_with(const std::string &words) const
    {
        const auto &items = menu().items();
        for (std::size_t i = 0; i < items.size(); ++i)
            if (items[i].detail.find(words) != std::string::npos)
                return static_cast<int>(i);
        return -1;
    }
    void choose(const std::string &words)
    {
        const int want = item_with(words);
        ASSERT_GE(want, 0) << words;
        for (int i = 0; i < 4 && menu().focus() != want; ++i)
            move(menu().focus() < want ? Direction::down : Direction::up);
        ASSERT_EQ(menu().focus(), want);
        press(Action::confirm);
    }
};

TEST_F(VersionMenuApp, OptionsOpensItAndBackLeavesThePageWithTheFocus)
{
    open_page();
    press(Action::menu);
    ASSERT_TRUE(app_->vod_screen().versions_open());
    EXPECT_EQ(menu().items().size(), 2u);
    EXPECT_TRUE(menu().items()[static_cast<std::size_t>(menu().focus())].checked);
    EXPECT_FALSE(app_->screen_focused()); // the menu has it
    press(Action::back);
    EXPECT_FALSE(app_->vod_screen().versions_open());
    EXPECT_TRUE(app_->vod_screen().takes_options()); // the page that opened it, still open
    EXPECT_TRUE(app_->screen_focused());
    EXPECT_EQ(app_->tab(), 2);
}

TEST_F(VersionMenuApp, AlikeCopiesAreEachNumbered)
{
    // Two copies with the same category and container; a third told apart by its own.
    open_page("#EXTM3U\n"
              "#EXTINF:-1 group-title=\"Drama\",Kestrel Run (2023)\n"
              "https://stream.invalid/movie/u/p/1.mp4\n"
              "#EXTINF:-1 group-title=\"Drama\",Lantern Bay (2024)\n"
              "https://stream.invalid/movie/u/p/2.mp4\n"
              "#EXTINF:-1 group-title=\"Drama\",Lantern Bay (2024)\n"
              "https://stream.invalid/movie/u/p/3.mp4\n"
              "#EXTINF:-1 group-title=\"Ultra HD\",Lantern Bay (2024)\n"
              "https://stream.invalid/movie/u/p/4.mkv\n");
    press(Action::menu);
    ASSERT_EQ(menu().items().size(), 3u);
    std::vector<std::string> numbered;
    for (const auto &item : menu().items())
        if (item.detail.find("Copy") != std::string::npos)
            numbered.push_back(item.detail);
    ASSERT_EQ(numbered.size(), 2u);
    EXPECT_NE(numbered[0], numbered[1]);
    for (const auto &detail : numbered)
        EXPECT_NE(detail.find("Drama · MP4 · Copy "), std::string::npos) << detail;
    EXPECT_GE(item_with("Ultra HD · MKV"), 0);
    EXPECT_EQ(menu().items()[static_cast<std::size_t>(item_with("Ultra HD · MKV"))]
                  .detail.find("Copy"),
              std::string::npos);
}

TEST_F(VersionMenuApp, ChoosingAVersionPlaysThatVersion)
{
    open_page();
    press(Action::menu);
    choose("MKV");
    EXPECT_FALSE(app_->vod_screen().versions_open());
    ASSERT_TRUE(app_->vod_screen().takes_options());
    press(Action::menu); // the ✓ moved with the choice
    ASSERT_GE(item_with("MKV"), 0);
    EXPECT_TRUE(menu().items()[static_cast<std::size_t>(item_with("MKV"))].checked);
    press(Action::back);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    ASSERT_FALSE(request.urls.empty());
    EXPECT_EQ(request.urls.front(), "https://stream.invalid/movie/u/p/3.mkv");
}

TEST_F(VersionMenuApp, ALibraryChangeAndAResortUnderTheOpenMenuKeepTheRightCopy)
{
    open_page();
    press(Action::menu);
    ASSERT_TRUE(app_->vod_screen().versions_open());
    // More titles ahead of it, a third copy, and another order: every index moves.
    load("#EXTM3U\n"
         "#EXTINF:-1 group-title=\"Drama\",Basalt Cove (2021)\n"
         "https://stream.invalid/movie/u/p/7.mp4\n"
         "#EXTINF:-1 group-title=\"Drama\",Alder Point (2020)\n"
         "https://stream.invalid/movie/u/p/8.mp4\n"
         "#EXTINF:-1 group-title=\"Archive\",Lantern Bay (2024)\n"
         "https://stream.invalid/movie/u/p/9.avi\n"
         "#EXTINF:-1 group-title=\"Drama\",Kestrel Run (2023)\n"
         "https://stream.invalid/movie/u/p/1.mp4\n"
         "#EXTINF:-1 group-title=\"Drama\",Lantern Bay (2024)\n"
         "https://stream.invalid/movie/u/p/2.mp4\n"
         "#EXTINF:-1 group-title=\"Ultra HD\",Lantern Bay (2024)\n"
         "https://stream.invalid/movie/u/p/3.mkv\n");
    model_->view.vod_sort = 2;
    for (int i = 0; i < 200 && item_with("AVI") < 0; ++i)
    {
        model_->poll();
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(app_->vod_screen().versions_open());
    ASSERT_EQ(menu().items().size(), 3u);
    for (const auto &item : menu().items())
        EXPECT_EQ(item.label, "Lantern Bay (2024)");
    choose("MKV");
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    ASSERT_FALSE(request.urls.empty());
    EXPECT_EQ(request.urls.front(), "https://stream.invalid/movie/u/p/3.mkv");
}

TEST(InterfaceLanguage, BulkCategoryGeometryMatchesIndividualTabs)
{
    hui::ui::TabBar tabs;
    std::vector<hui::ui::TabItem> labels;
    for (unsigned i = 0; i < 1000; ++i)
        labels.push_back(
            {(i & 1 ? std::string("رياضة ") : std::string("Sports ")) + std::to_string(i)});
    tabs.set_tabs(std::move(labels));
    tabs.set_bounds({96, 440, 1000, 56});
    tabs.set_active(777, true);
    const auto &fonts = font_set().fonts;
    const auto all = tabs.tab_rects(fonts);
    ASSERT_EQ(all.size(), 1000u);
    for (unsigned i : {0u, 501u, 777u, 999u})
    {
        const auto single = tabs.tab_rect(fonts, static_cast<int>(i));
        EXPECT_FLOAT_EQ(all[i].x, single.x);
        EXPECT_FLOAT_EQ(all[i].w, single.w);
        EXPECT_GT(all[i].w, 0);
    }
    EXPECT_LT(all.front().x + all.front().w, 96);
    EXPECT_GT(all.back().x, 1096);
    EXPECT_GE(all[777].x, 96);
    EXPECT_LE(all[777].x + all[777].w, 1096);
}

TEST_F(AppTest, RtlCatalogGlyphsNavigationAndPlayerSeekAreConsistent)
{
    struct Reset
    {
        ~Reset()
        {
            ptv::set_console_language(1);
        }
    } reset;
    struct Entry
    {
        const char *english;
        std::array<const char *, 2> texts;
    };
    const Entry entries[] = {
#include "tv/translations_rtl.inc"
    };
    for (const auto &entry : entries)
        for (const auto *text : entry.texts)
            for (std::size_t at = 0; at < std::string_view(text).size();)
            {
                const auto point = hui::gfx::next_codepoint(text, &at);
                // An isolate keeps a path's order and draws nothing.
                if (point > 0x20 && (point < 0x2066 || point > 0x2069))
                    EXPECT_TRUE(font_set().fonts.regular.font->has_glyph(point))
                        << entry.english << " U+" << std::hex << point;
            }
    ptv::set_interface_language(8);
    ASSERT_TRUE(ptv::interface_rtl());
    make_app();
    ASSERT_EQ(position(), 0);
    move(Direction::left);
    EXPECT_EQ(position(), 1);
    move(Direction::right);
    EXPECT_EQ(position(), 0);
    EXPECT_EQ(frame_.scene.rtl_width(), 0);
    EXPECT_EQ(frame_.overlay.rtl_width(), 0);
    ptv::VideoPanel panel;
    panel.reset(80, 100, 820, 860);
    EXPECT_EQ(panel.x, 1020u);
    panel.text(*font_set().fonts.regular.font, "192.168.4.30:63614", 30, 60, 24, 760);
    ptv::PlayRequest request;
    request.record_channel_result = false;
    ptv::PlaybackOsd osd(*model_, request);
    iptv_player_media_state_t media{};
    media.available = true;
    media.seekable = true;
    media.position_us = 30000000;
    media.duration_us = 120000000;
    osd.set_media_state(media);
    // Left is back and Right forward whatever the language; one seek once the presses stop.
    EXPECT_EQ(osd.input(IPTV_INPUT_LEFT, 1000000), 1);
    osd.input(-1, 1700001);
    EXPECT_EQ(osd.take_media_seek(), 20000000u);
    EXPECT_EQ(osd.input(IPTV_INPUT_RIGHT, 2000000), 1);
    osd.input(-1, 2700001);
    EXPECT_EQ(osd.take_media_seek(), 30000000u);
    ptv::Settings settings;
    settings.interface_language = 9;
    ASSERT_TRUE(ptv::save_settings(dir_, settings));
    EXPECT_EQ(ptv::load_settings(dir_).interface_language, 9);
    ptv::set_interface_language(9);
    EXPECT_STREQ(ptv::interface_language(), "he");
    EXPECT_TRUE(ptv::interface_rtl());
    ptv::set_console_language(21);
    EXPECT_STREQ(ptv::interface_language(), "ar");
    ptv::set_interface_language(1);
    EXPECT_FALSE(ptv::interface_rtl());
    EXPECT_STREQ(ptv::interface_language(), "en");
    ptv::set_interface_language(0);
    EXPECT_STREQ(ptv::interface_language(), "ar");
}

TEST_F(AppTest, OpensOnLiveTvWithTheWholeCatalog)
{
    EXPECT_EQ(app_->tab(), 1);
    EXPECT_EQ(model_->group(), ptv::Group::all);
    EXPECT_EQ(model_->visible_count(), 60u);
    EXPECT_FALSE(frame_.scene.empty());
    EXPECT_TRUE(frame_.overlay.empty());
    EXPECT_FALSE(frame_.glass);
    EXPECT_EQ(frame_.backdrop.mode, hui::gfx::BackdropMode::aurora);
    EXPECT_EQ(model_->view.focused_channel, model_->channel(0).id);
}

TEST_F(AppTest, CrossQueuesTheChannelInFocus)
{
    move(Direction::right);
    move(Direction::down);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    // One to the right and one row of five down.
    EXPECT_EQ(request.channel_id, model_->channel(6).id);
    EXPECT_EQ(model_->view.focused_channel, request.channel_id);
    EXPECT_GT(cues_, 0);
}

TEST_F(AppTest, PhoneDirectionsAndEnterSelectTheVisibleChannel)
{
    frame(ptv::remote_input(IPTV_INPUT_RIGHT));
    frame(ptv::remote_input(IPTV_INPUT_DOWN));
    EXPECT_EQ(position(), 6);
    frame(ptv::remote_input(IPTV_INPUT_LEFT));
    frame(ptv::remote_input(IPTV_INPUT_UP));
    EXPECT_EQ(position(), 0);
    frame(ptv::remote_input(IPTV_INPUT_CROSS));
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, model_->channel(0).id);
}

TEST_F(AppTest, PhoneTextReplacesOpenKeyboardAndClearKeepsFilters)
{
    model_->set_country("US");
    frame(ptv::remote_input(IPTV_INPUT_TRIANGLE));
    ASSERT_TRUE(app_->searching());
    ask_search_keyboard();
    ASSERT_GT(host::keyboard_requests(), 0);
    host::set_keyboard_text("stale keyboard text");
    ASSERT_TRUE(app_->remote_search("Channel 10"));
    idle();
    EXPECT_FALSE(app_->searching());
    EXPECT_EQ(model_->query(), "Channel 10");
    EXPECT_EQ(model_->visible_count(), 1u);
    ASSERT_TRUE(app_->remote_search(""));
    idle();
    EXPECT_EQ(model_->country(), "US");
    EXPECT_EQ(model_->visible_count(), 30u);
}

TEST_F(AppTest, PhoneBackDismissesSearchAndShouldersChangeTabs)
{
    frame(ptv::remote_input(IPTV_INPUT_TRIANGLE));
    ASSERT_TRUE(app_->searching());
    ask_search_keyboard();
    host::set_keyboard_text("cancelled by Back");
    frame(ptv::remote_input(IPTV_INPUT_CIRCLE)); // the keyboard is first in the Back order
    idle();
    EXPECT_TRUE(app_->searching());
    EXPECT_TRUE(model_->query().empty());
    // Cancelled, it leaves the keys open on More characters; Back closes them, then the drawer.
    EXPECT_TRUE(app_->search_sheet().on_keys());
    frame(ptv::remote_input(IPTV_INPUT_CIRCLE));
    EXPECT_TRUE(app_->searching());
    EXPECT_FALSE(app_->search_sheet().on_keys());
    frame(ptv::remote_input(IPTV_INPUT_CIRCLE));
    idle();
    EXPECT_FALSE(app_->searching());
    frame(ptv::remote_input(IPTV_INPUT_R1));
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_FALSE(app_->remote_search("Channel")); // On demand is not the live channel search.
    frame(ptv::remote_input(IPTV_INPUT_R1));
    EXPECT_EQ(app_->tab(), 3);
    EXPECT_TRUE(app_->remote_search("Channel")); // Favorites remains a channel list.
    frame(ptv::remote_input(IPTV_INPUT_L1));
    EXPECT_EQ(app_->tab(), 2);
}

TEST_F(AppTest, ClosingTheKeyboardForATuningTellsTheSearch)
{
    frame(ptv::remote_input(IPTV_INPUT_TRIANGLE));
    ask_search_keyboard();
    ASSERT_TRUE(app_->text_pending());
    ASSERT_NE(model_->text_open(), 0u);
    app_->close_keyboard(); // a portal channel tunes; the App has no update meanwhile
    host::KeyboardPrompt open{};
    EXPECT_FALSE(host::keyboard_prompt(&open));
    EXPECT_FALSE(app_->text_pending());
    EXPECT_EQ(model_->text_open(), 0u);
}

TEST_F(AppTest, APressInTheFrameAFormOpensStaysWithTheKeyboard)
{
    const std::string focused = model_->view.focused_channel;
    model_->edit_source(iptv::SourceKind::Xtream);
    move(Direction::down, 0); // the form opens during this frame's poll
    EXPECT_TRUE(iptv_ime_busy());
    EXPECT_EQ(model_->view.focused_channel, focused);
    iptv_ime_cancel();
    idle();
}

TEST_F(AppTest, TheMenuComesBackWhereItWas)
{
    press(Action::page_next); // On demand
    press(Action::page_prev);
    move(Direction::down);
    move(Direction::down);
    move(Direction::right);
    const std::string focused = model_->view.focused_channel;
    EXPECT_EQ(focused, model_->channel(11).id);

    // A channel plays: the interface is thrown away and made again.
    app_.reset();
    model_->close();
    ASSERT_TRUE(model_->open());
    make_app();
    EXPECT_EQ(model_->view.focused_channel, focused);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, focused);
}

TEST_F(AppTest, ShouldersTurnTheTabsAndCircleGoesUpToTheTabBar)
{
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_EQ(model_->group(), ptv::Group::all);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 3);
    EXPECT_EQ(model_->group(), ptv::Group::favorites);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(model_->view.tab, 4);
    press(Action::page_next); // Settings
    EXPECT_EQ(app_->tab(), 5);
    press(Action::page_next); // About
    EXPECT_EQ(app_->tab(), 6);
    press(Action::page_next); // the last tab: nothing further
    EXPECT_EQ(app_->tab(), 6);
    // About only reads: nothing on it answers Cross.
    press(Action::confirm);
    EXPECT_EQ(app_->tab(), 6);
    EXPECT_FALSE(frame_.scene.empty());
    // Back goes up to the tab bar, never to another tab.
    press(Action::back);
    EXPECT_EQ(app_->tab(), 6);
    EXPECT_TRUE(app_->tabs_focused());
}

TEST_F(AppTest, ArrowsReachTheTabBarFromTheTopOfEveryScreen)
{
    move(Direction::up);
    EXPECT_FALSE(app_->tabs_focused());
    move(Direction::up);
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::up);
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::right);
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::right);
    EXPECT_EQ(app_->tab(), 3);
    EXPECT_EQ(model_->group(), ptv::Group::favorites);
    move(Direction::down); // an empty Favorites list has nothing to focus
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::left);
    move(Direction::left);
    EXPECT_EQ(app_->tab(), 1);
    press(Action::confirm);
    EXPECT_FALSE(app_->tabs_focused());
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request)); // OK only went back into the list

    // Back goes up a level at a time: the chips, the tab bar, then nothing.
    press(Action::back);
    EXPECT_FALSE(app_->tabs_focused());
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_EQ(app_->tab(), 1);
    move(Direction::down);
    EXPECT_FALSE(app_->tabs_focused());

    // Settings: only Up from its first row leaves it.
    move(Direction::up);
    move(Direction::up);
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    EXPECT_EQ(app_->tab(), 5);
    move(Direction::down);
    const std::string first = app_->settings_row();
    move(Direction::down);
    ASSERT_NE(app_->settings_row(), first);
    move(Direction::up);
    EXPECT_EQ(app_->settings_row(), first);
    EXPECT_FALSE(app_->tabs_focused());
    move(Direction::up);
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::right);
    EXPECT_EQ(app_->tab(), 6);
    move(Direction::right);
    EXPECT_EQ(app_->tab(), 6);
}

TEST_F(AppTest, LeftOfTheFirstTabIsSearch)
{
    move(Direction::up);
    move(Direction::up);
    move(Direction::left);
    ASSERT_EQ(app_->tab(), 0);
    EXPECT_FALSE(app_->search_focused());
    move(Direction::left);
    EXPECT_TRUE(app_->search_focused());
    move(Direction::left);
    EXPECT_TRUE(app_->search_focused());
    move(Direction::right);
    EXPECT_FALSE(app_->search_focused());
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_EQ(app_->tab(), 0);
    move(Direction::left);
    press(Action::confirm);
    EXPECT_TRUE(app_->searching());
    EXPECT_FALSE(app_->tabs_focused());
    press(Action::back);
    EXPECT_FALSE(app_->searching());
    EXPECT_EQ(app_->tab(), 0);
}

TEST_F(AppTest, AHeldUpStopsAtTheTopOfTheScreen)
{
    move(Direction::up);
    hui::InputFrame input;
    input.connected = true;
    input.nav = Direction::up;
    input.nav_repeat = true;
    frame(input);
    idle(12);
    EXPECT_FALSE(app_->tabs_focused());
}

TEST_F(AppTest, SquareStarsAndTheFavoritesTabListsIt)
{
    move(Direction::right);
    press(Action::west);
    EXPECT_TRUE(model_->is_favorite(model_->channel(1)));
    EXPECT_FALSE(frame_.overlay.empty()); // the toast
    EXPECT_TRUE(frame_.glass);

    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(model_->visible_count(), 1u);
    EXPECT_EQ(model_->view.focused_channel, model_->channel(1).id);
    press(Action::west);
    EXPECT_EQ(model_->visible_count(), 0u);
    // An empty list has nothing to focus: the tab bar holds it, and Cross stays there.
    EXPECT_TRUE(app_->tabs_focused());
    press(Action::confirm);
    EXPECT_EQ(app_->tab(), 3);
    EXPECT_TRUE(app_->tabs_focused());
}

TEST_F(AppTest, TheListsAreReachedFromTheTopRow)
{
    move(Direction::up);    // onto the chips
    move(Direction::right); // past Recent: empty, so not focusable
    EXPECT_EQ(model_->group(), ptv::Group::recently_added);
    EXPECT_EQ(model_->visible_count(), 60u);
    // Provider categories follow the four built-in lists.
    ASSERT_FALSE(model_->provider_categories().empty());
    const std::string first = model_->provider_categories().front().value;
    const unsigned held = model_->provider_categories().front().count;
    move(Direction::right);
    EXPECT_EQ(model_->group(), ptv::Group::all);
    EXPECT_EQ(model_->provider_category(), first);
    EXPECT_EQ(model_->visible_count(), held);
    move(Direction::down); // back into the grid
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, model_->channel(model_->visible(0)).id);
    EXPECT_EQ(model_->view.live_group, ptv::Group::all);
    // Left four times is All again, and the whole list.
    move(Direction::up);
    move(Direction::left);
    move(Direction::left);
    move(Direction::left);
    move(Direction::left);
    EXPECT_TRUE(model_->provider_category().empty());
    EXPECT_EQ(model_->visible_count(), 60u);
}

// Back keeps the focus (UX: Back returns one layer and keeps the focus where it was): onto the
// chips, then the tab bar; the chip stays chosen and the list does not jump to its top.
TEST_F(AppTest, BackGoesToTheChipsThenToTheTabBar)
{
    move(Direction::up);
    move(Direction::right);
    move(Direction::right); // Recently added
    move(Direction::right); // Most watched
    move(Direction::right); // the list's first category
    ASSERT_FALSE(model_->provider_category().empty());
    ASSERT_GT(model_->visible_count(), 6u);
    move(Direction::down);
    move(Direction::down);
    move(Direction::right);
    const std::string deep(model_->channel(model_->visible(6)).id);
    EXPECT_EQ(model_->view.focused_channel, deep);
    const std::string category = model_->provider_category();
    press(Action::back); // onto the chips: the channel stays focused under them
    EXPECT_EQ(model_->view.focused_channel, deep);
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_EQ(model_->provider_category(), category);
    EXPECT_EQ(model_->view.focused_channel, deep);
}

TEST_F(AppTest, TheSearchDrawerNarrowsTheListBehindIt)
{
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    EXPECT_TRUE(frame_.glass);

    host::set_keyboard_text("channel 0");
    ask_search_keyboard();
    EXPECT_EQ(model_->query(), "channel 0");
    EXPECT_EQ(model_->visible_count(), 10u); // 00..09

    move(Direction::down);  // Country
    press(Action::confirm); // its list
    move(Direction::down);
    press(Action::confirm); // the first country
    EXPECT_FALSE(model_->country().empty());
    const unsigned narrowed = model_->visible_count();
    EXPECT_EQ(narrowed, 5u);

    move(Direction::down);  // Category
    move(Direction::down);  // Language
    move(Direction::down);  // Picture size
    move(Direction::right); // SD
    EXPECT_EQ(model_->quality(), static_cast<unsigned>(ptv::kQualitySd));
    move(Direction::down); // Show the channels
    press(Action::confirm);
    EXPECT_FALSE(app_->searching());
    EXPECT_TRUE(model_->filtering());

    // Circle undoes the search before anything else.
    press(Action::back);
    EXPECT_FALSE(model_->filtering());
    EXPECT_EQ(model_->visible_count(), 60u);
    EXPECT_EQ(app_->tab(), 1);
}

// 3i2: a greyed-out "Show the channels" takes no focus; Reset beside it takes the step.
TEST_F(AppTest, SearchWithNoMatchesSkipsShowTheChannels)
{
    press(Action::north);
    host::set_keyboard_text("zzzz");
    ask_search_keyboard(); // its answer closes the keys, on the field
    ASSERT_EQ(model_->visible_count(), 0u);
    for (int i = 0; i < 4; ++i)
        move(Direction::down); // to Picture size
    move(Direction::right);    // SD
    ASSERT_EQ(model_->quality(), static_cast<unsigned>(ptv::kQualitySd));
    move(Direction::down); // Reset, not Show the channels
    press(Action::confirm);
    EXPECT_FALSE(model_->filtering());
    EXPECT_TRUE(app_->searching());
}

TEST_F(AppTest, UnifiedSearchResultsOpenTheSelectedLiveChannel)
{
    press(Action::north);
    host::set_keyboard_text("channel 03");
    ask_search_keyboard();
    move(Direction::left); // the results
    press(Action::confirm);
    EXPECT_FALSE(app_->searching());
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Channel 03 (576p)");
}

TEST_F(AppTest, ArrowsAndOkSearchAndPlayAResult)
{
    move(Direction::up);
    move(Direction::up);
    move(Direction::left);
    move(Direction::left); // the magnifier
    press(Action::confirm);
    ASSERT_TRUE(app_->searching());
    host::set_keyboard_text("channel 03");
    ask_search_keyboard();
    move(Direction::left); // from the field to the results
    press(Action::confirm);
    EXPECT_FALSE(app_->searching());
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Channel 03 (576p)");
}

TEST_F(AppTest, KeyboardBackOrderIsKeyboardFirst)
{
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    press(Action::confirm); // the keys, on a
    ASSERT_TRUE(app_->search_sheet().on_keys());
    EXPECT_EQ(host::keyboard_requests(), 0); // not the system keyboard
    press(Action::confirm);
    EXPECT_EQ(model_->query(), "a");
    move(Direction::right);
    press(Action::confirm);
    EXPECT_EQ(model_->query(), "ab");
    press(Action::back); // the keys close; the field has the focus again
    EXPECT_TRUE(app_->searching());
    EXPECT_TRUE(app_->search_sheet().on_field());
    EXPECT_EQ(model_->query(), "ab");
    press(Action::back);
    EXPECT_FALSE(app_->searching());
}

TEST_F(AppTest, KeyboardEdgeHandsFocusToTheResults)
{
    press(Action::north);
    press(Action::confirm);
    // "ch": c is the third key, h the second of the next row.
    move(Direction::right);
    move(Direction::right);
    press(Action::confirm);
    move(Direction::down);
    move(Direction::left);
    press(Action::confirm);
    ASSERT_EQ(model_->query(), "ch");
    move(Direction::left); // g
    move(Direction::left); // the start edge: the results
    EXPECT_TRUE(app_->search_sheet().on_results());
    move(Direction::right); // and back to the keys
    EXPECT_TRUE(app_->search_sheet().on_keys());
}

TEST_F(AppTest, OptionsClosesTheCategoriesAndTheChannelOptions)
{
    press(Action::touch);
    ASSERT_TRUE(app_->library_open());
    press(Action::menu);
    EXPECT_FALSE(app_->library_open());
    press(Action::touch);
    move(Direction::down);
    const int row = app_->library_sheet().sheet().focus();
    press(Action::page_prev);
    ASSERT_EQ(app_->library_sheet().sheet().title(), "Channel options");
    press(Action::back); // Back: the row that opened it
    EXPECT_EQ(app_->library_sheet().sheet().focus(), row);
    press(Action::page_prev);
    press(Action::menu);
    EXPECT_FALSE(app_->library_open());
    // The hidden channels, empty, say so; Options closes them too.
    press(Action::touch);
    press(Action::page_prev);
    for (int i = 0; i < 6; ++i)
        move(Direction::down);
    press(Action::confirm);
    ASSERT_EQ(app_->library_sheet().sheet().title(), "Hidden channels");
    ASSERT_EQ(app_->library_sheet().sheet().items().size(), 1u);
    EXPECT_EQ(app_->library_sheet().sheet().items()[0].label, "No hidden channels");
    EXPECT_TRUE(app_->library_sheet().sheet().items()[0].disabled);
    press(Action::menu);
    EXPECT_FALSE(app_->library_open());
    // And the number pad.
    press(Action::touch);
    press(Action::page_next);
    ASSERT_EQ(app_->library_sheet().sheet().title(), "Channel number");
    press(Action::menu);
    EXPECT_FALSE(app_->library_open());
}

TEST_F(AppTest, BackAfterTheChannelOptionsKeyboardIsTheOptions)
{
    press(Action::touch);
    ASSERT_TRUE(app_->library_open());
    press(Action::page_prev);
    ASSERT_EQ(app_->library_sheet().sheet().title(), "Channel options");
    press(Action::confirm); // Rename channel: the keyboard over the options
    ASSERT_GT(host::keyboard_requests(), 0);
    host::cancel_keyboard(); // Back on the keyboard
    idle();
    ASSERT_TRUE(app_->library_open());
    EXPECT_EQ(app_->library_sheet().sheet().title(), "Channel options");
    EXPECT_EQ(app_->library_sheet().sheet().focus(), 0);
    press(Action::back); // up one level
    EXPECT_EQ(app_->library_sheet().sheet().title(), "Provider categories");
    press(Action::back);
    EXPECT_FALSE(app_->library_open());
}

TEST_F(AppTest, SquareInTheDrawerResetsAndCircleClosesIt)
{
    press(Action::north);
    host::set_keyboard_text("news");
    ask_search_keyboard();
    EXPECT_TRUE(model_->filtering());
    press(Action::west);
    EXPECT_FALSE(model_->filtering());
    EXPECT_TRUE(app_->searching());
    press(Action::back);
    EXPECT_FALSE(app_->searching());
}

TEST_F(AppTest, AChannelThatFailedIsAskedAboutFirst)
{
    const std::string id(model_->channel(4).id);
    app_.reset();
    model_->close();
    ASSERT_TRUE(model_->open());
    model_->report_playback_failure(id.c_str(), "Channel 04", -5, 2, "The stream did not answer.");
    make_app();
    ASSERT_TRUE(app_->asking());
    // The dialog takes the input: the tabs do not turn under it.
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 1);
    press(Action::confirm); // Try again
    EXPECT_FALSE(app_->asking());
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, id);
}

TEST_F(AppTest, WithNoSourceLiveTvLeadsToSourcesWhereOneIsSetUp)
{
    // A console that has never had a source: nothing is downloaded.
    app_.reset();
    model_->close();
    const std::string fresh = dir_ + "/fresh";
    fs::create_directories(fresh);
    const int fetches = host::fetch_count();
    model_ = std::make_unique<ptv::Model>(fresh);
    ASSERT_TRUE(model_->open());
    EXPECT_FALSE(model_->refreshing());
    EXPECT_FALSE(model_->has_catalog());
    EXPECT_FALSE(model_->catalog_failed());
    EXPECT_EQ(host::fetch_count(), fetches);
    model_->view.tab = 1;
    make_app();
    ASSERT_EQ(app_->tab(), 1);
    press(Action::confirm); // Open Sources
    ASSERT_EQ(app_->tab(), 4);
    press(Action::confirm); // Custom playlist, the first row: not set up, its form
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(host::keyboard_title(), "Playlist address");
    host::set_keyboard_text("https://lists.example.invalid/mine.m3u");
    idle(4);
    EXPECT_EQ(model_->active_source(), iptv::SourceKind::Custom);
    for (int i = 0; i < 200 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(model_->has_catalog());
    EXPECT_EQ(model_->view.focused_source, 0);
}

TEST_F(AppTest, SourceUserAgentPickerCancelsSelectsPresetsAndRetainsCustomEntry)
{
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next); // Sources: the playlist in use is the first row
    const auto selected = model_->selected_source_id();
    source_menu(4); // HTTP settings
    press(Action::page_next); // The chooser owns input until selected or cancelled.
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(host::keyboard_requests(), 0);
    EXPECT_TRUE(model_->saved_source(2)->user_agent.empty());
    source_menu(4); // HTTP settings
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "IPTVSmartersPro");
    EXPECT_EQ(model_->selected_source_id(), selected);
    EXPECT_EQ(host::keyboard_requests(), 0);
    source_menu(4); // HTTP settings
    for (unsigned i = 0; i < 3; ++i)
        move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "VLC/3.0.21 LibVLC/3.0.21");
    source_menu(4); // HTTP settings
    move(Direction::down);
    press(Action::confirm);
    EXPECT_TRUE(model_->saved_source(2)->user_agent.empty());
    source_menu(4); // HTTP settings
    press(Action::confirm);
    EXPECT_EQ(host::keyboard_title(), "Source user agent (1 of 3)");
    host::cancel_keyboard();
    idle();
    EXPECT_TRUE(model_->saved_source(2)->user_agent.empty());
}

TEST_F(AppTest, SourceTimingPanelOwnsControllerAndReturnsToSources)
{
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    const auto source = model_->selected_source_id();
    source_menu(2); // Guide timing
    move(Direction::right);
    EXPECT_EQ(model_->guide_timing(source), (std::pair{30, 0}));
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(host::keyboard_requests(), 0);
    source_menu(2); // Guide timing
    press(Action::confirm);
    EXPECT_EQ(model_->guide_timing(source), (std::pair{0, 0}));
    press(Action::back);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 5);
}

TEST_F(AppTest, CrossOnASourceRowUsesIt)
{
    const auto first = add_test_playlist(0);
    const auto second = add_test_playlist(1);
    ASSERT_GT(first, 4);
    ASSERT_GT(second, first);
    ASSERT_EQ(model_->selected_source_id(), second);
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    for (int row = 0; row < 3; ++row)
        move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->selected_source_id(), first);
    EXPECT_EQ(app_->tab(), 4);
}

TEST_F(AppTest, SourceMenuHttpSettingsChoosesAUserAgent)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    press(Action::north);
    for (int row = 0; row < 4; ++row)
        move(Direction::down); // Edit, schedule, timing, XMLTV, then HTTP settings.
    press(Action::confirm);
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "IPTVSmartersPro");
}

TEST_F(AppTest, SourceMenuHttpPresetSavesAfterACancelledXtreamForm)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    move(Direction::down); // The Xtream slot.
    source_menu(0);        // Edit: its three-step form.
    EXPECT_EQ(host::keyboard_title(), "Xtream server (1 of 3)");
    host::cancel_keyboard(); // The system keyboard reports no answer.
    idle();
    press(Action::back); // the menu Edit came from
    move(Direction::up);
    source_menu(4);
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "IPTVSmartersPro");
}

TEST_F(AppTest, SourceMenuHttpPresetSavesAfterCancelledPrompts)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    source_menu(3); // XMLTV guide
    EXPECT_NE(host::keyboard_title().find("XMLTV URL"), std::string::npos);
    host::cancel_keyboard();
    idle();
    source_menu(4);
    press(Action::confirm); // Custom user agent: the HTTP form.
    EXPECT_EQ(host::keyboard_title(), "Source user agent (1 of 3)");
    host::cancel_keyboard();
    idle();
    source_menu(4);
    for (int i = 0; i < 3; ++i)
        move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "VLC/3.0.21 LibVLC/3.0.21");
}

TEST_F(AppTest, TriangleFocusesTheSourceMenuUntilCircleOrLeft)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    press(Action::north);
    EXPECT_EQ(host::keyboard_requests(), 0); // The menu, not the edit form.
    press(Action::page_next); // The menu owns L1/R1 too.
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back); // Back to the list only.
    EXPECT_EQ(app_->tab(), 4);
    press(Action::north);
    move(Direction::left);
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back); // From the list, Circle goes up to the tab bar.
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_TRUE(app_->tabs_focused());
}

TEST_F(AppTest, SourceMenuEditIsTheFirstRow)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    press(Action::north);
    press(Action::confirm);
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(host::keyboard_title(), "Playlist address");
    host::cancel_keyboard();
    idle();
    // Back from the form is back on Edit.
    EXPECT_TRUE(app_->sources_screen().in_menu());
    EXPECT_EQ(app_->sources_screen().menu_row(), 0);
    press(Action::back); // the menu
    press(Action::back); // nothing open: Circle goes up to the tab bar
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_TRUE(app_->tabs_focused());
}

TEST_F(AppTest, SourceMenuRemoveAsksFirst)
{
    ASSERT_EQ(model_->selected_source_id(), 2);
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    // Cross on the dialog's safe choice keeps the source.
    focus_remove();
    press(Action::confirm);
    ASSERT_TRUE(app_->message_open());
    press(Action::confirm);
    idle();
    EXPECT_FALSE(app_->message_open());
    EXPECT_FALSE(model_->saved_source(2)->url.empty());
    // Back keeps it too.
    focus_remove();
    press(Action::confirm);
    ASSERT_TRUE(app_->message_open());
    press(Action::back);
    EXPECT_FALSE(app_->message_open());
    EXPECT_FALSE(model_->saved_source(2)->url.empty());
    remove_focused_source();
    ASSERT_NE(model_->saved_source(2), nullptr);
    EXPECT_TRUE(model_->saved_source(2)->url.empty());
    EXPECT_EQ(model_->selected_source_id(), 1);
    EXPECT_FALSE(model_->has_catalog());
    EXPECT_EQ(app_->tab(), 4);

    app_.reset();
    model_->close();
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    ASSERT_NE(model_->saved_source(2), nullptr);
    EXPECT_TRUE(model_->saved_source(2)->url.empty());
    EXPECT_EQ(model_->selected_source_id(), 1);
    EXPECT_FALSE(model_->has_catalog());
}

TEST_F(AppTest, SourceShortcutsDoNothingOnSources)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    const auto before = *model_->saved_source(2);
    // Square, R3, L2 and R2 once had source actions; the menu has them now.
    for (const auto action : {Action::west, Action::r3, Action::jump_prev, Action::jump_next})
        press(action);
    EXPECT_EQ(model_->saved_source(2)->schedule, before.schedule);
    EXPECT_EQ(model_->guide_timing(2), (std::pair{0, 0}));
    EXPECT_EQ(host::keyboard_requests(), 0);
    press(Action::back); // nothing open: Circle goes up to the tab bar
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_TRUE(app_->tabs_focused());
}

TEST_F(AppTest, RowsThatAreNotSourcesKeepTheirCross)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    // Every source but the empty first slot, then the source check: Add another playlist.
    for (std::size_t i = 0; i < model_->saved_sources().size(); ++i)
        move(Direction::down);
    press(Action::north); // No menu here.
    EXPECT_EQ(host::keyboard_requests(), 0);
    press(Action::confirm);
    EXPECT_EQ(host::keyboard_requests(), 1);
}

TEST_F(AppTest, SourceMenuRemoveOnlyTheFocusedAddedPlaylist)
{
    std::array<std::int64_t, 2> ids{add_test_playlist(0), add_test_playlist(1)};
    ASSERT_GT(ids[0], 4);
    ASSERT_GT(ids[1], ids[0]);

    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    for (int row = 0; row < 3; ++row)
        move(Direction::down);
    remove_focused_source();
    EXPECT_EQ(model_->saved_source(ids[0]), nullptr);
    EXPECT_EQ(model_->selected_source_id(), ids[1]);
    EXPECT_TRUE(model_->has_catalog());

    remove_focused_source(); // The active playlist now occupies the same row.
    EXPECT_EQ(model_->saved_source(ids[1]), nullptr);
    EXPECT_EQ(model_->selected_source_id(), 1);
    EXPECT_FALSE(model_->has_catalog());
    EXPECT_EQ(app_->tab(), 4);
}

TEST_F(AppTest, SourceMenuRemoveXtreamPortalsAndLocalSources)
{
    app_.reset();
    model_->close();
    model_.reset();
    const iptv::XtreamCredentials xtream{"https://xtream.example.invalid", "viewer", "secret"};
    const auto legacy_xtream = dir_ + "/prosperotv-xtream-v1.txt";
    ASSERT_EQ(iptv::SaveXtreamCredentials(legacy_xtream, xtream), iptv::XtreamStatus::ok);
    const auto watched =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Alpha\nhttps://host/a.ts\n", 3);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource sources[] = {
            {3, 2, "Xtream slot", xtream.server_url, xtream.username, xtream.password, {}},
            {4, 3, "Portal slot", "https://portal.example.invalid/portal.php", {}, {},
             "00:1A:79:12:34:56"},
            // The same account twice is refused, so the added one is another account.
            {5, 2, "Added Xtream", xtream.server_url, "second", xtream.password, {}},
            {6, 3, "Added portal", "https://other.example.invalid/portal.php", {}, {},
             "00:1A:79:12:34:57"},
            {7, 4, "HDHomeRun", "http://192.168.1.10", {}, {}, {}},
            {8, 5, "Tvheadend", "http://192.168.1.11:9981", {}, {}, {}}};
        for (auto &source : sources)
            ASSERT_TRUE(library.save_source(&source)) << source.name;
        ASSERT_TRUE(library.observe_channels(3, watched, 100));
        ASSERT_TRUE(library.record_watch(3, watched[0].id));
    }
    for (const char *file : {"prosperotv-source-4.sqlite3", "prosperotv-source-5.sqlite3",
                             "prosperotv-source-5.sqlite3-journal",
                             "prosperotv-source-5.sqlite3-wal"})
        std::ofstream(dir_ + "/" + file) << "cache";

    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    for (int frame = 0; frame < 400 && model_->refreshing(); ++frame)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model_->refreshing());
    ASSERT_EQ(model_->selected_source_id(), 2);
    ASSERT_TRUE(model_->has_catalog());
    model_->view.tab = 4;
    make_app();
    ASSERT_EQ(app_->tab(), 4);

    move(Direction::down);
    remove_focused_source();
    ASSERT_NE(model_->saved_source(3), nullptr);
    EXPECT_TRUE(model_->saved_source(3)->url.empty());
    EXPECT_TRUE(model_->saved_source(3)->password.empty());
    EXPECT_FALSE(fs::exists(legacy_xtream));

    move(Direction::down);
    remove_focused_source();
    ASSERT_NE(model_->saved_source(4), nullptr);
    EXPECT_TRUE(model_->saved_source(4)->url.empty());
    EXPECT_TRUE(model_->saved_source(4)->mac.empty());

    move(Direction::down);
    for (const int id : {5, 6, 7, 8})
    {
        remove_focused_source();
        EXPECT_EQ(model_->saved_source(id), nullptr) << id;
    }
    EXPECT_EQ(model_->selected_source_id(), 2);
    EXPECT_TRUE(model_->has_catalog());
    // An added source's cache goes with it; an original slot's stays.
    EXPECT_TRUE(fs::exists(dir_ + "/prosperotv-source-4.sqlite3"));
    for (const char *suffix : {"", "-journal", "-wal"})
        EXPECT_FALSE(fs::exists(dir_ + "/prosperotv-source-5.sqlite3" + suffix)) << suffix;

    app_.reset();
    model_->close();
    model_.reset();
    ptv::Library library;
    ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
    const auto history = library.channel_history(3, watched);
    ASSERT_EQ(history.size(), 1u);
    EXPECT_EQ(history[0].first_seen, 0);
    EXPECT_EQ(history[0].watches, 0);
}

TEST_F(AppTest, ServerAddressSheetEditsTheListWithoutReloadingTheChannels)
{
    constexpr char kA[] = "http://a.example.invalid";
    constexpr char kB[] = "http://b.example.invalid:8080";
    constexpr char kC[] = "http://c.example.invalid";
    constexpr char kPanel[] = "http://panel.example.invalid:8080";
    app_.reset();
    model_->close();
    model_.reset();
    const iptv::XtreamCredentials account{kA, "viewer", "secret"};
    int number = 0;
    const auto answer = [&](const std::string &url, std::string_view body)
    {
        const auto file = dir_ + "/response" + std::to_string(number++);
        std::ofstream(file) << body;
        host::set_network_response(url, file);
    };
    const auto api = [&](std::string_view action)
    {
        std::string url;
        EXPECT_TRUE(iptv::BuildXtreamApiUrl(account, action, &url));
        return url;
    };
    // The sign-in names another server of the provider: a suggestion only.
    answer(api(""), R"({"user_info":{"auth":1,"status":"Active"},)"
                    R"("server_info":{"url":"panel.example.invalid","port":"8080",)"
                    R"("server_protocol":"http"}})");
    answer(api("get_live_categories"), R"([{"category_id":1,"category_name":"A"}])");
    answer(api("get_live_streams"), R"([{"stream_id":7,"name":"Seven","category_id":1}])");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3, 2, "Account", kA, account.username, account.password, {}};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(3));
    }
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    for (int i = 0; i < 1000 && (model_->refreshing() || model_->guide_refreshing()); ++i)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(model_->selected_source_id(), 3);
    ASSERT_TRUE(model_->has_catalog());
    ASSERT_EQ(model_->suggested_host(3), kPanel);
    const auto channels = model_->channel_count();
    const auto saved = model_->saved_unix();
    // Reading the channel list again would miss its cache and download it.
    fs::remove(dir_ + "/prosperotv-xtream-catalog.sqlite3");
    // A background sign-in may try an address moved to the top; the lists are never fetched.
    const auto from = host::requests().size();
    const auto list_fetches = [&]
    {
        const auto requests = host::requests();
        return std::count_if(requests.begin() + static_cast<long>(from), requests.end(),
                             [](const auto &request)
                             { return request.url.find("action=get_") != std::string::npos; });
    };
    const auto live = [&]
    {
        std::vector<std::string> urls;
        for (const auto &host : model_->source_hosts(3))
            if (!(host.flags & ptv::kHostRemoved))
                urls.push_back(host.url + (host.enabled ? "" : " off"));
        return urls;
    };
    model_->view.tab = 4;
    int row = 0;
    for (const auto &source : model_->saved_sources())
        if (source.kind >= 1 && source.kind <= 5 && source.id < 3)
            ++row;
    model_->view.focused_source = row;
    make_app();
    ASSERT_EQ(app_->tab(), 4);

    // The playlist's menu has no address row: its second row is still the schedule.
    move(Direction::up);
    const auto schedule = model_->saved_source(2)->schedule;
    source_menu(1);
    EXPECT_NE(model_->saved_source(2)->schedule, schedule);
    press(Action::back);
    move(Direction::down);

    source_menu(1); // Server addresses: kA, Add address, the suggestion, Check all addresses.
    press(Action::page_next); // The sheet owns L1/R1 and Circle.
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(host::keyboard_requests(), 0);
    move(Direction::down);
    host::set_keyboard_text(kB);
    press(Action::confirm);
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(host::keyboard_title(), "Server address");
    EXPECT_EQ(live(), (std::vector<std::string>{kA, kB}));
    // The same address in another spelling is refused.
    move(Direction::down); // Add address moved down a row.
    host::set_keyboard_text("HTTP://A.Example.invalid:80/");
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kA, kB}));
    EXPECT_EQ(host::keyboard_title(), "Server: Already in the list"); // on the step
    press(Action::back);
    // The suggestion is added only when chosen.
    EXPECT_EQ(model_->suggested_host(3), kPanel);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kA, kB, kPanel}));
    EXPECT_TRUE(model_->suggested_host(3).empty());

    // Edit asks for the address only, never the user name or password.
    for (int i = 0; i < 6; ++i)
        move(Direction::up, 0);
    move(Direction::down); // kB
    const auto prompts = host::keyboard_requests();
    press(Action::confirm); // its menu: Edit address first
    press(Action::confirm);
    idle();
    // Back comes back to Edit address in its menu.
    press(Action::back);
    const auto &screen = app_->sources_screen();
    EXPECT_TRUE(screen.in_host_menu());
    EXPECT_EQ(screen.host_buttons().focus(), 0);
    host::set_keyboard_text(kC);
    press(Action::confirm);
    idle();
    EXPECT_FALSE(screen.in_host_menu()); // saved
    EXPECT_EQ(host::keyboard_requests(), prompts + 2);
    EXPECT_EQ(host::keyboard_title(), "Server address");
    EXPECT_EQ(live(), (std::vector<std::string>{kA, kC, kPanel}));
    EXPECT_EQ(model_->saved_source(3)->username, account.username);
    EXPECT_EQ(model_->saved_source(3)->password, account.password);

    // Move up: kC becomes the primary address.
    press(Action::confirm);
    move(Direction::down); // Move up
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, kA, kPanel}));
    EXPECT_EQ(model_->saved_source(3)->url, kC);
    EXPECT_EQ(model_->xtream_server(), kC);
    // At the top Move up disabled itself and kept the focus: a second Cross moves nothing and
    // never reaches Move down.
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, kA, kPanel}));
    press(Action::back);

    // Off and on again (kC, now first: Edit, Move down, Turn off).
    press(Action::confirm);
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{std::string(kC) + " off", kA, kPanel}));
    EXPECT_EQ(model_->saved_source(3)->url, kA);
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, kA, kPanel}));
    press(Action::back);

    // Remove takes a second Cross (kPanel: Edit, Move up, Turn off, Check now, Remove).
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    for (int i = 0; i < 4; ++i)
        move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(live().size(), 3u);
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, kA}));

    // Nothing was downloaded or read again; the channels on screen are the same.
    EXPECT_EQ(list_fetches(), 0);
    EXPECT_FALSE(model_->refreshing());
    EXPECT_TRUE(model_->has_catalog());
    EXPECT_EQ(model_->channel_count(), channels);
    EXPECT_EQ(model_->saved_unix(), saved);
    EXPECT_EQ(model_->selected_source_id(), 3);

    // Turning off the last address that is on is refused, and so is removing it.
    move(Direction::up); // kA
    press(Action::confirm);
    move(Direction::down);
    move(Direction::down); // Turn off
    press(Action::confirm);
    press(Action::back);
    move(Direction::up); // kC: Edit, Move down, Turn off, Check now, Remove
    press(Action::confirm);
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, std::string(kA) + " off"}));
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm); // the last address on: no second Cross, just the reason
    press(Action::confirm);
    EXPECT_EQ(live(), (std::vector<std::string>{kC, std::string(kA) + " off"}));

    // Check now signs in on that address and shows what it found (a name failure alone is offline).
    host::set_host_status(kC, 503);
    move(Direction::up); // Check now
    press(Action::confirm);
    for (int i = 0; i < 400 && (model_->source_hosts_check(3).total || model_->probe_busy()); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto hosts = model_->source_hosts(3);
    ASSERT_FALSE(hosts.empty());
    EXPECT_EQ(hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(hosts[0].last_error, "server error 503");
    // The check over, Check now is no longer busy: a second Cross checks again.
    host::set_host_status(kC, 502);
    press(Action::confirm);
    for (int i = 0; i < 400 && (model_->source_hosts_check(3).total || model_->probe_busy()); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(model_->source_hosts(3)[0].last_error, "server error 502");
    press(Action::back);
    // With the menu closed its rows still say the focused address's state.
    const auto &rows = app_->sources_screen().host_buttons().buttons;
    ASSERT_EQ(rows.size(), 6u);    // Edit, Move up, Move down, Turn off, Check now, Remove
    EXPECT_FALSE(rows[1].enabled); // kC is first
    EXPECT_TRUE(rows[2].enabled);
    move(Direction::down); // kA, the last
    EXPECT_TRUE(rows[1].enabled);
    EXPECT_FALSE(rows[2].enabled);
    move(Direction::up);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 4); // Circle closes the sheet first.
}

TEST_F(AppTest, SettingsAreChangedAndReported)
{
    press(Action::page_prev); // Home precedes Live TV.
    EXPECT_EQ(app_->tab(), 0);
    press(Action::page_prev); // The first tab does not wrap.
    EXPECT_EQ(app_->tab(), 0);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 1);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 5);
    EXPECT_FALSE(app_->take_settings_changed());
    press(Action::confirm); // Reduce motion
    EXPECT_TRUE(app_->settings().reduced_motion);
    EXPECT_TRUE(app_->take_settings_changed());
    EXPECT_FALSE(app_->take_settings_changed());
    move(Direction::down);
    press(Action::confirm); // Interface sounds off
    EXPECT_FALSE(app_->settings().sounds);
    cues_ = 0;
    move(Direction::down);
    move(Direction::left); // Volume
    EXPECT_EQ(app_->settings().volume, 95);
    move(Direction::down);
    move(Direction::right); // Menu sharpness
    EXPECT_EQ(app_->settings().resolution, static_cast<int>(ptv::Settings::kFullHd));
    EXPECT_EQ(cues_, 0); // and nothing sounds any more
}

TEST_F(AppTest, PairingIsASettingsModalWithAnExplicitRequest)
{
    app_->set_pairing_info("http://192.0.2.1:8888", "123456", 120, 1);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    settings_row("Pair a phone");
    EXPECT_FALSE(app_->take_pair_phone_requested());
    press(Action::confirm);
    EXPECT_TRUE(app_->pairing_open());
    EXPECT_TRUE(app_->take_pair_phone_requested());
    EXPECT_FALSE(app_->take_pair_phone_requested());
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 5);
    app_->set_pairing_info("http://192.0.2.1:8888", "", 0, 1);
    press(Action::confirm);
    EXPECT_TRUE(app_->take_pair_phone_requested());
    press(Action::back);
    EXPECT_FALSE(app_->pairing_open());
    EXPECT_EQ(app_->tab(), 5);
    press(Action::confirm);
    EXPECT_TRUE(app_->pairing_open());
    app_->phone_connected();
    EXPECT_FALSE(app_->pairing_open());
    EXPECT_EQ(app_->tab(), 5);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_TRUE(app_->take_forget_phones_requested());
}

TEST_F(AppTest, ParentPinMasksInputLocksRestoreAndRequiresUnlockToLeaveKidsMode)
{
    fs::create_directory(dir_ + "/usb0");
    app_->set_usb_root(dir_);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Set or change parent PIN");
    press(Action::confirm);
    ASSERT_TRUE(model_->pin_prompt());
    press(Action::page_next); // IME must own input while the PIN is being entered.
    EXPECT_EQ(app_->tab(), 5);
    host::set_keyboard_text("483920");
    idle();
    EXPECT_EQ(host::keyboard_title(), "Confirm parent PIN");
    host::set_keyboard_text("483920");
    idle();
    ASSERT_TRUE(model_->parental().enabled());
    EXPECT_FALSE(model_->parental().unlocked());
    settings_row("Restore from USB");
    press(Action::confirm);
    storage_scanned();
    EXPECT_FALSE(app_->storage_open());
    EXPECT_EQ(app_->take_storage_request().action, ptv::StorageAction::none);
    // The PIN is asked for in a dialog with Unlock (focused) and Back.
    idle();
    ASSERT_TRUE(app_->message_open());
    press(Action::confirm);
    host::set_keyboard_text("483920");
    idle();
    ASSERT_TRUE(model_->parental().unlocked());
    settings_row("Toggle kids-only mode");
    press(Action::confirm);
    EXPECT_TRUE(model_->parental().kids_only());
    EXPECT_FALSE(model_->parental().unlocked());
    press(Action::confirm);
    EXPECT_TRUE(model_->parental().kids_only());
    idle();
    ASSERT_TRUE(app_->message_open());
    press(Action::confirm);
    host::cancel_keyboard();
    idle();
    EXPECT_FALSE(model_->pin_prompt());
    EXPECT_FALSE(model_->parental().unlocked());
}

TEST_F(AppTest, UsbRestoreRequiresConfirmationAndCanChooseAnotherDrive)
{
    fs::create_directory(dir_ + "/usb0");
    fs::create_directory(dir_ + "/usb2");
    app_->set_usb_root(dir_);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Restore from USB");
    press(Action::confirm);
    storage_scanned();
    ASSERT_TRUE(app_->storage_open());
    EXPECT_EQ(app_->take_storage_request().action, ptv::StorageAction::none);
    press(Action::confirm); // Cancel has the initial focus.
    EXPECT_FALSE(app_->storage_open());
    EXPECT_FALSE(app_->storage_busy());
    press(Action::confirm);
    storage_scanned();
    move(Direction::left);
    press(Action::confirm); // Next drive, then the question opens on Cancel again.
    ASSERT_TRUE(app_->storage_open());
    move(Direction::left);
    move(Direction::left);
    press(Action::confirm);
    auto request = app_->take_storage_request();
    EXPECT_EQ(request.action, ptv::StorageAction::restore);
    EXPECT_EQ(request.drive, dir_ + "/usb2");
    EXPECT_TRUE(app_->storage_busy());
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::page_prev); // Controls cannot change settings during the job.
    EXPECT_EQ(app_->tab(), 5);
    EXPECT_EQ(app_->take_storage_request().action, ptv::StorageAction::none);
    EXPECT_FALSE(frame_.overlay.empty());
    press(Action::back); // the job itself runs: Back does nothing
    EXPECT_TRUE(app_->storage_busy());
    EXPECT_FALSE(app_->take_storage_cancelled());
}

// S2: while the Model's jobs end before it, Back gives the backup or restore up.
TEST_F(AppTest, BackGivesUpAStorageThatWaitsForTheJobs)
{
    fs::create_directory(dir_ + "/usb0");
    app_->set_usb_root(dir_);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Back up to USB");
    press(Action::confirm);
    storage_scanned();
    ASSERT_TRUE(app_->storage_open());
    move(Direction::left); // a backup replaces the last one: it starts on Cancel
    press(Action::confirm);
    ASSERT_EQ(app_->take_storage_request().action, ptv::StorageAction::backup);
    ASSERT_TRUE(app_->storage_busy());
    app_->set_storage_waiting(true);
    press(Action::page_prev);
    EXPECT_TRUE(app_->storage_busy());
    EXPECT_FALSE(app_->take_storage_cancelled());
    press(Action::back);
    EXPECT_FALSE(app_->storage_busy());
    EXPECT_TRUE(app_->take_storage_cancelled());
    EXPECT_FALSE(app_->take_storage_cancelled()); // once
    // The settings are the viewer's again.
    press(Action::page_prev);
    EXPECT_EQ(app_->tab(), 4);
}

TEST_F(AppTest, SharingCanBeCancelledAndKeyboardStepsAreSequential)
{
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Share with another console");
    press(Action::confirm);
    ASSERT_TRUE(app_->storage_open());
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::confirm); // Prepare sender preview without opening a connection.
    press(Action::confirm); // Address keyboard.
    EXPECT_EQ(host::keyboard_title(), "Receiving console's IPv4 address");
    host::set_keyboard_text("127.0.0.1");
    idle();
    EXPECT_EQ(host::keyboard_title(), "Receiver's full SHA-256 fingerprint");
    host::set_keyboard_text("123456");
    idle();
    EXPECT_EQ(app_->take_storage_request().action, ptv::StorageAction::none);
    press(Action::back);
    EXPECT_FALSE(app_->storage_open());
    EXPECT_FALSE(app_->storage_busy());
}

TEST_F(AppTest, SleepTimerSurvivesMenuReopenExpiresOnceAndKeepsPreviewAsleep)
{
    host::set_monotonic_us(1000000);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Sleep timer");
    move(Direction::right);
    EXPECT_EQ(model_->sleep_timer.choice(), 1u);
    const auto deadline = model_->sleep_timer.deadline();
    ASSERT_GT(deadline, 0u);
    app_.reset();
    model_->close();
    ASSERT_TRUE(model_->open());
    make_app();
    EXPECT_EQ(model_->sleep_timer.deadline(), deadline);
    // Advance the controlled clock to the exact deadline, independently of host uptime.
    host::set_monotonic_us(deadline);
    idle();
    EXPECT_TRUE(model_->sleep_timer.sleeping());
    EXPECT_EQ(model_->sleep_timer.choice(), 0u);
    EXPECT_EQ(model_->sleep_timer.deadline(), 0u);
    EXPECT_FALSE(model_->check_sleep_timer());
    EXPECT_FALSE(model_->preview_request(model_->channel(0).id));
    model_->resume_last(true);
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    ASSERT_TRUE(model_->play(0));
    EXPECT_FALSE(model_->sleep_timer.sleeping());
    EXPECT_TRUE(model_->preview_request(model_->channel(0).id));
    EXPECT_EQ(ptv::load_settings(dir_).volume, app_->settings().volume);
}

TEST(SleepTimer, BoundaryCancellationAndInvalidClockDoNotRearm)
{
    ptv::SleepTimer timer;
    timer.arm(2, 1000000);
    EXPECT_EQ(timer.remaining_minutes(1000000), 30u);
    EXPECT_EQ(timer.remaining_minutes(61000000), 29u);
    const auto deadline = timer.deadline();
    EXPECT_FALSE(timer.expire(deadline - 1));
    EXPECT_TRUE(timer.expire(deadline));
    EXPECT_TRUE(timer.sleeping());
    EXPECT_FALSE(timer.expire(deadline));
    timer.wake();
    EXPECT_EQ(timer.deadline(), 0u);
    timer.arm(3, 1000000);
    timer.arm(0, 2000000);
    EXPECT_EQ(timer.deadline(), 0u);
    EXPECT_FALSE(timer.sleeping());
    timer.arm(3, 0);
    EXPECT_EQ(timer.choice(), 0u);
    timer.arm(99, 1000000);
    EXPECT_EQ(timer.deadline(), 0u);
    timer.arm(5, UINT64_MAX - 1);
    EXPECT_EQ(timer.deadline(), 0u);
}

TEST_F(AppTest, UsbActionsLeaveSettingsUsableWhenNoDriveIsAttached)
{
    app_->set_usb_root(dir_);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Back up to USB");
    press(Action::confirm);
    storage_scanned();
    EXPECT_FALSE(app_->storage_open());
    EXPECT_FALSE(app_->storage_busy());
    EXPECT_EQ(app_->take_storage_request().action, ptv::StorageAction::none);
    // Connect a drive: a dialog, and one Back leaves it.
    idle();
    ASSERT_TRUE(app_->message_open());
    press(Action::back);
    EXPECT_FALSE(app_->message_open());
    press(Action::page_prev);
    EXPECT_EQ(app_->tab(), 4);
}

// S3: while the drives are looked for the screen says so; Back gives it up, and the question
// never opens for it.
TEST_F(AppTest, LookingForUsbDrivesCanBeGivenUp)
{
    std::filesystem::create_directories(dir_ + "/usb0");
    app_->set_usb_root(dir_);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Back up to USB");
    const auto read = host::hold({"ptv-usb", "read.open"});
    press(Action::confirm);
    for (int i = 0; i < 2000 && !host::held(read); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(host::held(read));
    idle(5);
    EXPECT_FALSE(app_->storage_open());
    const int tab = app_->tab();
    press(Action::back); // given up
    host::release(read);
    storage_scanned();
    idle(5);
    EXPECT_FALSE(app_->storage_open());
    EXPECT_EQ(app_->tab(), tab); // Back was taken by the wait alone
    press(Action::confirm);
    storage_scanned();
    EXPECT_TRUE(app_->storage_open());
}

// M2: the namespace root ("") on a console that is not elevated: one scan, then the answer.
TEST_F(AppTest, StorageOnTheNamespaceRootIsScannedOnce)
{
    app_->set_usb_root("");
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Back up to USB");
    press(Action::confirm);
    storage_scanned();
    idle(20);
    EXPECT_FALSE(model_->usb_scanning());
    EXPECT_EQ(model_->usb_scanned_root(), "");
}

std::vector<std::string> g_traced;

bool traced(const std::string &part)
{
    for (const std::string &line : g_traced)
        if (line.find(part) != std::string::npos)
            return true;
    return false;
}

TEST_F(AppTest, ParentalLockBlocksSourceRemovalWithOneMessage)
{
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Set or change parent PIN");
    press(Action::confirm);
    host::set_keyboard_text("483920");
    idle();
    host::set_keyboard_text("483920");
    idle();
    ASSERT_TRUE(model_->parental().enabled());
    ASSERT_FALSE(model_->parental().unlocked());
    press(Action::page_prev);
    ASSERT_EQ(app_->tab(), 4);

    g_traced.clear();
    ptv::diag::set_forced(true);
    ptv::diag::set_sink([](const char *line) { g_traced.emplace_back(line); });
    focus_remove();
    press(Action::confirm);
    press(Action::confirm);
    ptv::diag::set_sink(nullptr);
    ptv::diag::set_forced(false);
    EXPECT_FALSE(model_->saved_source(2)->url.empty());
    EXPECT_TRUE(traced("Parent PIN required"));
    EXPECT_FALSE(traced("could not be removed"));
}

TEST_F(AppTest, SourceHttpSettingsSayWhyTheyAreRefused)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    host::set_network(true, playlist_, 3000);
    press(Action::menu, 2);
    ASSERT_TRUE(model_->refreshing());
    // HTTP settings, Edit and XMLTV guide refuse in place: a cue, the reason in the panel, and
    // the menu stays open.
    for (const int row : {4, 0, 3})
    {
        const int before = cues_;
        source_menu(row);
        EXPECT_GT(cues_, before) << row;
        EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.regular,
                          "Wait for it to finish, then edit the source."))
            << row;
        EXPECT_EQ(host::keyboard_requests(), 0) << row;
        press(Action::page_next); // The open menu owns L1/R1.
        EXPECT_EQ(app_->tab(), 4) << row;
        press(Action::back);
    }
    ASSERT_TRUE(model_->refreshing());
    for (int i = 0; i < 1000 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(model_->refreshing());
}

TEST_F(AppTest, TheStatsLineIsASwitchInSettingsOffByDefault)
{
    EXPECT_FALSE(app_->settings().stats_line);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 5);
    settings_row("Stats line");
    press(Action::confirm);
    EXPECT_TRUE(app_->settings().stats_line);
    EXPECT_TRUE(app_->take_settings_changed());
    press(Action::confirm);
    EXPECT_FALSE(app_->settings().stats_line);
    EXPECT_TRUE(app_->take_settings_changed());
}
TEST_F(AppTest, TheDiagnosticLogIsASwitchInSettingsOffByDefault)
{
    g_traced.clear();
    ptv::diag::set_forced(false);
    ptv::diag::set_sink([](const char *line) { g_traced.emplace_back(line); });
    EXPECT_FALSE(app_->settings().diagnostics);
    EXPECT_FALSE(ptv::diag::enabled());

    // Off: the viewer moves about and nothing is written.
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 5);
    EXPECT_TRUE(g_traced.empty());

    // Diagnostic log follows the channel-list switches.
    settings_row("Diagnostic log");
    press(Action::confirm);
    EXPECT_TRUE(app_->settings().diagnostics);
    EXPECT_TRUE(app_->take_settings_changed());
    EXPECT_TRUE(ptv::diag::enabled());
    EXPECT_TRUE(traced("diagnostic log turned on in Settings"));
    EXPECT_TRUE(traced("diagnostics=1"));

    // On: what the viewer does and what the app answers are both there.
    press(Action::page_prev);
    EXPECT_TRUE(traced("input L1 on Settings"));
    EXPECT_TRUE(traced("tab Sources"));
    press(Action::page_prev);
    press(Action::page_prev);
    press(Action::page_prev);
    EXPECT_EQ(app_->tab(), 1);
    move(Direction::right);
    EXPECT_TRUE(traced("input right on Live TV"));
    press(Action::confirm);
    EXPECT_TRUE(traced("play asked: "));
    EXPECT_TRUE(traced("  address: https://"));
    // No address is written whole: the path of the stream stays out of the log.
    EXPECT_FALSE(traced("index.m3u8"));

    // And off again, with its own last line.
    g_traced.clear();
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    settings_row("Diagnostic log");
    press(Action::confirm);
    EXPECT_FALSE(app_->settings().diagnostics);
    EXPECT_FALSE(ptv::diag::enabled());
    EXPECT_TRUE(traced("diagnostic log turned off in Settings"));
    g_traced.clear();
    press(Action::page_prev);
    EXPECT_TRUE(g_traced.empty());
    ptv::diag::set_sink(nullptr);
}

TEST_F(AppTest, PhoneVolumeUpdatesTheSliderWithoutOverwritingOtherSettings)
{
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::confirm); // reduce motion
    app_->take_settings_changed();
    app_->set_volume(30);
    EXPECT_FALSE(app_->take_settings_changed());
    EXPECT_TRUE(app_->settings().reduced_motion);
    move(Direction::down);
    move(Direction::down);
    move(Direction::left);
    EXPECT_EQ(app_->settings().volume, 25);
    EXPECT_TRUE(app_->take_settings_changed());
}

TEST_F(AppTest, VolumeSettingsPersistAndClamp)
{
    EXPECT_EQ(ptv::load_settings(dir_).volume, 100);
    ptv::Settings settings;
    settings.volume = 35;
    settings.live_preview = false;
    ASSERT_TRUE(ptv::save_settings(dir_, settings));
    EXPECT_EQ(ptv::load_settings(dir_).volume, 35);
    EXPECT_FALSE(ptv::load_settings(dir_).live_preview);
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt") << "volume=-20\n";
    EXPECT_EQ(ptv::load_settings(dir_).volume, 0);
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt") << "volume=200\n";
    EXPECT_EQ(ptv::load_settings(dir_).volume, 100);
}

TEST_F(AppTest, PreviewStopsForSheetsAndCanBeTurnedOff)
{
    host::set_preview(true);
    app_->configure_preview([](std::uint32_t, const ptv::ImagePixels &) { return 20u; },
                            [](std::uint32_t) {});
    idle(90);
    for (int i = 0; i < 100 && host::preview_starts() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(host::preview_starts(), 1u);
    EXPECT_EQ(model_->group_size(ptv::Group::recent), 0u);
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    for (int i = 0; i < 100 && host::preview_stops() == 0; ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(host::preview_stops(), 1u);
    press(Action::back);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Live previews");
    press(Action::confirm);
    EXPECT_FALSE(app_->settings().live_preview);
    const auto started = host::preview_starts();
    for (int i = 0; i < 4; ++i)
        press(Action::page_prev);
    idle(180);
    EXPECT_EQ(host::preview_starts(), started);
    app_->stop_preview();
    host::set_preview(false);
}

TEST_F(AppTest, ProviderCategoriesAreBrowsableAndCanBeHiddenFromTheController)
{
    const auto count = model_->visible_count();
    ASSERT_FALSE(model_->provider_categories().empty());
    const auto category = model_->provider_categories().front().value;
    press(Action::touch);
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::page_next); // Opens the number pad, never the next main tab.
    EXPECT_EQ(app_->tab(), 1);
    press(Action::back); // Return to the same provider category list.
    move(Direction::down);
    press(Action::west);
    EXPECT_TRUE(model_->category_hidden(category));
    EXPECT_LT(model_->visible_count(), count);
    press(Action::west);
    EXPECT_FALSE(model_->category_hidden(category));
    press(Action::confirm);
    EXPECT_EQ(model_->provider_category(), category);
    EXPECT_TRUE(app_->accepts_remote_search());
    press(Action::back); // up to the chips: Back never undoes the choice
    EXPECT_EQ(model_->provider_category(), category);
}

TEST_F(AppTest, FavoriteFoldersCanBeCreatedAndAssignedFromTheController)
{
    press(Action::west);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(model_->visible_count(), 1u);
    press(Action::touch);
    press(Action::north);
    EXPECT_EQ(host::keyboard_title(), "New favorite folder");
    host::set_keyboard_text("Football");
    idle(4);
    ASSERT_EQ(model_->folders(), std::vector<std::string>{"Football"});
    move(Direction::down);
    press(Action::page_next); // R1 puts the channel in the folder; Square deletes it
    press(Action::confirm);
    EXPECT_EQ(model_->folder(), "Football");
    EXPECT_EQ(model_->visible_count(), 1u);
    EXPECT_TRUE(app_->accepts_remote_search());
}

TEST_F(AppTest, DeletingAFavoriteFolderAsksFirstWithTheFocusOnCancel)
{
    press(Action::west);
    press(Action::page_next);
    press(Action::page_next);
    press(Action::touch);
    press(Action::north);
    host::set_keyboard_text("Lantern Bay");
    idle(4);
    ASSERT_EQ(model_->folders(), std::vector<std::string>{"Lantern Bay"});
    press(Action::west); // on All favorites: nothing to delete
    EXPECT_FALSE(app_->message_open());
    move(Direction::down);
    press(Action::west);
    ASSERT_TRUE(app_->message_open());
    press(Action::confirm); // Cancel
    idle();
    EXPECT_FALSE(app_->message_open());
    EXPECT_EQ(model_->folders(), std::vector<std::string>{"Lantern Bay"});
    EXPECT_TRUE(app_->library_sheet().is_open());
    press(Action::west);
    ASSERT_TRUE(app_->message_open());
    move(Direction::up);
    move(Direction::left);
    press(Action::confirm); // Delete
    idle();
    EXPECT_TRUE(model_->folders().empty());
    EXPECT_TRUE(app_->library_sheet().is_open());
    press(Action::menu); // Options closes the folders, as every sheet
    EXPECT_FALSE(app_->library_sheet().is_open());
}

TEST_F(AppTest, SubcategoriesOpenAndParentVisibilityAppliesToTheirChildren)
{
    use_playlist(
        "#EXTM3U\n#EXTINF:-1 group-title=\"US / News\",One\nhttps://example.invalid/1\n"
        "#EXTINF:-1 group-title=\"US / Sports / Football\",Two\nhttps://example.invalid/2\n"
        "#EXTINF:-1 group-title=\"US / Sports / Tennis\",Three\nhttps://example.invalid/3\n"
        "#EXTINF:-1 group-title=\"USA / Sports\",Four\nhttps://example.invalid/4\n");
    press(Action::touch);
    move(Direction::down);
    press(Action::confirm); // US
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm); // Sports
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::confirm); // Browse all in US / Sports
    EXPECT_EQ(model_->provider_category(), "US / Sports");
    EXPECT_EQ(model_->visible_count(), 2u);
    EXPECT_TRUE(app_->accepts_remote_search());
    press(Action::touch);
    move(Direction::down);
    press(Action::confirm);
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    press(Action::west); // Hide this whole branch from the first row.
    EXPECT_EQ(model_->visible_count(), 0u);
    EXPECT_TRUE(model_->category_hidden("US / Sports / Football"));
    press(Action::back); // Up to US
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::back); // Up to root
    EXPECT_FALSE(app_->accepts_remote_search());
    press(Action::back); // Close
    model_->clear_filters();
    EXPECT_EQ(model_->visible_count(), 2u);
}

TEST_F(AppTest, GuideCapturesControllerNavigationAndCanOpenAChannel)
{
    press(Action::r3);
    EXPECT_TRUE(app_->guide_open());
    EXPECT_FALSE(app_->accepts_remote_search());
    EXPECT_FALSE(frame_.overlay.empty());
    press(Action::page_next); // Tomorrow, not the next app tab.
    EXPECT_EQ(app_->tab(), 1);
    press(Action::west); // Now
    move(Direction::down);
    press(Action::confirm);
    EXPECT_FALSE(app_->guide_open());
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, model_->channel(model_->visible(1)).id);
    press(Action::r3);
    press(Action::back);
    EXPECT_FALSE(app_->guide_open());
}

// A row of hints keeps its size while it fits and shrinks as a whole when not.
TEST(HintRows, ShrinkOnlyWhenTheyWouldRunPastTheirWidth)
{
    using hui::ui::Button;
    const auto &fonts = font_set().fonts;
    const hui::ui::Hint hints[] = {
        {Button::options, "Record, remind, scheduled programs, update, match XMLTV"},
        {Button::l1, "Day", Button::r1}};
    hui::ui::HintLayout layout;
    layout.size = 30.0f;
    layout.text_size = 21.0f;
    layout.cy = 983.0f;
    const float natural = hui::ui::measure_hints(fonts, hints, 2, layout);
    const auto roomy = ptv::widgets::fit_hints(fonts, hints, layout, natural + 1.0f);
    EXPECT_EQ(roomy.size, layout.size);
    EXPECT_EQ(roomy.text_size, layout.text_size);
    const auto narrow = ptv::widgets::fit_hints(fonts, hints, layout, natural * 0.6f);
    EXPECT_LE(hui::ui::measure_hints(fonts, hints, 2, narrow), natural * 0.6f);
    EXPECT_LT(narrow.size, layout.size);
    EXPECT_LT(narrow.text_size, layout.text_size);
    EXPECT_EQ(narrow.cy, layout.cy);
}

// The sheets' legends draw the buttons' shapes, not their names, in the one bar along the
// bottom, within the safe area in a long language and right to left as well.
TEST_F(AppTest, SheetLegendsAreButtonShapesInTheOneBar)
{
    struct Reset
    {
        ~Reset()
        {
            ptv::set_console_language(1);
        }
    } reset;
    // What lies wholly between top and bottom: its shapes are counted, and
    // nothing may reach past left or right.
    const auto shapes_in = [this](float top, float bottom, float left, float right)
    {
        int shapes = 0;
        for (const hui::gfx::Instance &instance : frame_.overlay.instances())
        {
            if (instance.rect[1] < top || instance.rect[1] + instance.rect[3] > bottom)
                continue;
            EXPECT_GE(instance.rect[0], left - 8.0f);
            EXPECT_LE(instance.rect[0] + instance.rect[2], right + 8.0f);
            shapes += static_cast<int>(instance.params[3] + 0.5f) !=
                      static_cast<int>(hui::gfx::Shape::glyph);
        }
        return shapes;
    };
    for (const unsigned language : {1u, 4u, 8u}) // English, German, Arabic
    {
        ptv::set_interface_language(language);
        make_app();
        press(Action::r3);
        ASSERT_TRUE(app_->guide_open());
        EXPECT_GT(shapes_in(990.0f, 1055.0f, ptv::kMargin, ptv::kWidth - ptv::kMargin), 12)
            << language;
        press(Action::back);
        press(Action::touch); // the provider categories
        EXPECT_GT(shapes_in(990.0f, 1055.0f, ptv::kMargin, ptv::kWidth - ptv::kMargin), 6)
            << language;
        press(Action::back);
    }
}

// One hint bar on screen: the screen's, or the top layer's over its scrim, never both.
TEST_F(AppTest, OneHintBarAndItIsTheTopLayers)
{
    const auto bars = [this]
    {
        ptv::widgets::HintBar::reset_drawn();
        idle(1);
        return ptv::widgets::HintBar::drawn();
    };
    const auto &face = font_set().fonts.regular;
    EXPECT_EQ(bars(), 1u);
    EXPECT_TRUE(drawn(frame_.scene, face, "Multiview"));
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    EXPECT_EQ(bars(), 1u);
    EXPECT_TRUE(drawn(frame_.overlay, face, "Close"));
    EXPECT_FALSE(drawn(frame_.scene, face, "Multiview")) << "no stale hints under the sheet";
    press(Action::back);
    press(Action::r3);
    ASSERT_TRUE(app_->guide_open());
    EXPECT_EQ(bars(), 1u);
    EXPECT_FALSE(drawn(frame_.scene, face, "Multiview"));
    press(Action::back);
    press(Action::touch);
    ASSERT_TRUE(app_->library_open());
    EXPECT_EQ(bars(), 1u);
    press(Action::back);
}

// Triangle opens Search on the type of the screen; L1 and R1 go through the types, skipping
// one with no results.
TEST_F(AppTest, SearchStartsOnTheScreensTypeAndL1R1SkipEmptyTypes)
{
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    const ptv::SearchSheet &search = app_->search_sheet();
    EXPECT_EQ(search.types().selected(), "live");
    model_->set_query("Channel 0");
    idle();
    EXPECT_FALSE(search.shown_results().empty());
    for (const auto &result : search.shown_results())
        EXPECT_TRUE(result.kind == ptv::Model::SearchResult::Kind::channel ||
                    result.kind == ptv::Model::SearchResult::Kind::programme);
    // No movies or series in this playlist: R1 goes from Live TV to All, wrapping.
    const int movies = search.types().find("movies");
    ASSERT_GE(movies, 0);
    EXPECT_EQ(search.types().chips()[static_cast<std::size_t>(movies)].state,
              ptv::widgets::ChipState::disabled);
    press(Action::page_next);
    EXPECT_EQ(search.types().selected(), "all");
    press(Action::page_prev);
    EXPECT_EQ(search.types().selected(), "live");
    press(Action::back);
}

// A TV remote has no L1 or R1: the type chips are reached and changed with the arrows.
TEST_F(AppTest, TheTypeChipsAreReachedWithoutL1OrR1)
{
    press(Action::north);
    const ptv::SearchSheet &search = app_->search_sheet();
    model_->set_query("Channel 0");
    idle();
    ASSERT_FALSE(search.shown_results().empty());
    move(Direction::left); // the results
    move(Direction::up);   // one source: no source chips, so the types
    ASSERT_TRUE(search.on_types());
    move(Direction::left);
    EXPECT_EQ(search.types().selected(), "all");
    move(Direction::right);
    EXPECT_EQ(search.types().selected(), "live");
    move(Direction::left);
    press(Action::confirm); // down to the results, under All
    EXPECT_FALSE(search.on_types());
    EXPECT_EQ(search.types().selected(), "all");
    move(Direction::up);
    EXPECT_TRUE(search.on_types());
    press(Action::back);
}

// Before a query every type is open, each with its own prompt.
TEST_F(AppTest, WithNoQueryR1GoesThroughEveryType)
{
    press(Action::north);
    const ptv::SearchSheet &search = app_->search_sheet();
    ASSERT_TRUE(model_->query().empty());
    EXPECT_EQ(search.types().selected(), "live"); // Live TV's tab
    for (const char *type : {"movies", "series", "all", "live"})
    {
        press(Action::page_next);
        EXPECT_EQ(search.types().selected(), type);
        if (std::string_view(type) != "all")
            EXPECT_NE(search.empty_text(), model_->search_empty_text());
    }
    press(Action::back);
}

// Search covers every category, as its Category list says: its count, its results and
// Show the channels agree. A search left on replaces Live TV's category chip.
TEST_F(AppTest, SearchCoversEveryCategoryAndItsCountAgrees)
{
    ASSERT_FALSE(model_->provider_categories().empty());
    const std::string category = model_->provider_categories().front().value;
    model_->set_provider_category(category);
    const unsigned in_category = model_->visible_count();
    press(Action::north);
    EXPECT_EQ(model_->visible_count(), 60u) << "the chip does not narrow Search";
    press(Action::back); // nothing searched: the chip comes back
    EXPECT_EQ(model_->provider_category(), category);
    EXPECT_EQ(model_->visible_count(), in_category);

    press(Action::north);
    model_->set_query("Channel");
    idle();
    unsigned channels = 0;
    for (const auto &result : model_->search_results("Channel"))
        channels += result.kind == ptv::Model::SearchResult::Kind::channel ? 1u : 0u;
    EXPECT_EQ(model_->visible_count(), channels);
    press(Action::back);
    EXPECT_TRUE(model_->provider_category().empty());
    EXPECT_EQ(model_->visible_count(), channels);
}

// Saved sources besides the playlist, their lists already on disk; the model and App again.
void add_saved_sources(const std::string &dir,
                       const std::vector<std::pair<std::string, std::string>> &sources)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
    std::int64_t id = 6;
    for (const auto &[name, text] : sources)
    {
        ptv::SavedSource source{id, 1, name, "https://" + name + ".invalid/list.m3u", {},
                                {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        std::uint64_t fingerprint = 0;
        for (const auto &row : library.sources())
            if (row.id == id)
                fingerprint = row.fingerprint;
        ASSERT_NE(fingerprint, 0u);
        const auto paths = ptv::SourcePaths::of(dir, id, iptv::SourceKind::Custom);
        ASSERT_EQ(iptv::SaveCatalog(paths.catalog, iptv::ParseExtendedM3u(text, fingerprint)),
                  iptv::StoreStatus::ok);
        ++id;
    }
}

// Another source's answer joins the results held: the focused one stays, and the cap on each
// kind counts this source's and the other's together.
TEST_F(AppTest, AnotherSourcesAnswerJoinsTheHeldResults)
{
    app_.reset();
    model_->close();
    model_.reset();
    std::string text = "#EXTM3U\n";
    for (int i = 0; i < 300; ++i)
        text += "#EXTINF:-1,Channel far " + std::to_string(i) + "\nhttps://far.invalid/" +
                std::to_string(i) + "\n";
    add_saved_sources(dir_, {{"basalt", text}});
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    ASSERT_TRUE(poll_until([this] { return !model_->refreshing() && !model_->reading(); }));
    model_->set_discovery_pace(1000000); // this source's results first
    make_app();
    press(Action::north);
    model_->set_query("Channel");
    idle();
    const ptv::SearchSheet &search = app_->search_sheet();
    move(Direction::left);
    move(Direction::down);
    move(Direction::down);
    const auto before = search.focused_result();
    ASSERT_TRUE(before);
    ASSERT_TRUE(model_->search_loading());
    ASSERT_TRUE(poll_until(
        [this]
        {
            idle(1);
            return !model_->search_loading();
        }));
    idle();
    const auto after = search.focused_result();
    ASSERT_TRUE(after);
    EXPECT_EQ(after->id, before->id);
    EXPECT_EQ(after->saved_source_id, before->saved_source_id);
    unsigned channels = 0, far = 0;
    for (const auto &result : search.shown_results())
        if (result.kind == ptv::Model::SearchResult::Kind::channel)
        {
            ++channels;
            far += result.saved_source_id == 6 ? 1u : 0u; // basalt
        }
    EXPECT_EQ(channels, ptv::Model::kSearchLimit);
    EXPECT_GT(far, 0u);
    EXPECT_TRUE(search.truncated());
    press(Action::back);
}

// A chosen source with nothing of the new type goes back to All sources, never a neighbour.
TEST_F(AppTest, AChosenSourceWithNothingOfTheTypeGoesBackToAllSources)
{
    app_.reset();
    model_->close();
    model_.reset();
    add_saved_sources(dir_,
                      {{"basalt", "#EXTM3U\n#EXTINF:-1,Zebra one\nhttps://basalt.invalid/1\n"},
                       {"kestrel", "#EXTM3U\n#EXTINF:-1,Zebra two\nhttps://kestrel.invalid/1\n"
                                   "#EXTINF:-1 group-title=\"Cinema\",Zebra film\n"
                                   "https://kestrel.invalid/movie/u/p/40.mp4\n"}});
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    ASSERT_TRUE(poll_until([this] { return !model_->refreshing() && !model_->reading(); }));
    make_app();
    press(Action::north);
    model_->set_query("Zebra");
    ASSERT_TRUE(poll_until(
        [this]
        {
            idle(1);
            return !model_->search_loading();
        }));
    idle();
    const ptv::SearchSheet &search = app_->search_sheet();
    ASSERT_FALSE(search.sources().hidden());
    move(Direction::left);  // the results
    move(Direction::up);    // the source chips
    move(Direction::right); // basalt, chosen as the focus moves
    ASSERT_TRUE(search.on_sources());
    ASSERT_EQ(search.sources().selected(), "6");
    press(Action::page_next); // Live TV: basalt has some
    ASSERT_EQ(search.types().selected(), "live");
    EXPECT_EQ(search.sources().selected(), "6");
    press(Action::page_next); // Movies: basalt has none
    ASSERT_EQ(search.types().selected(), "movies");
    EXPECT_EQ(search.sources().selected(), "all");
    press(Action::back);
}

// Six hints at most on the busiest screens and sheets, and Back is always one of them.
TEST_F(AppTest, NoBarOffersMoreThanSixAndCircleStays)
{
    const auto check = [this](bool circle)
    {
        ptv::widgets::HintBar bar;
        (void)app_->fill_hints(bar);
        EXPECT_FALSE(bar.left_out());
        EXPECT_LE(bar.size(), ptv::widgets::HintBar::kMost);
        bool back = false;
        for (const auto &hint : bar.hints())
            back = back || hint.button == hui::ui::Button::circle;
        EXPECT_EQ(back, circle);
    };
    model_->set_query("Channel"); // Clear the search, Page and the rest: eight would want in
    idle();
    ASSERT_TRUE(model_->narrowed());
    check(true);
    press(Action::r3);
    ASSERT_TRUE(app_->guide_open());
    check(true);
    press(Action::back);
    model_->clear_narrowing();
    idle();
    press(Action::west); // a favorite, so Favorites has a list and its folders
    press(Action::page_next);
    press(Action::page_next);
    press(Action::touch);
    ASSERT_TRUE(app_->library_open());
    check(true);
    press(Action::back);
}

// Recent has nothing until the first channel is watched; then its chip can be chosen.
TEST_F(AppTest, RecentTurnsOnAfterTheFirstWatch)
{
    ASSERT_EQ(model_->group_size(ptv::Group::recent), 0u);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    idle();
    EXPECT_EQ(model_->group_size(ptv::Group::recent), 1u);
    move(Direction::up);    // onto the chips, at All
    move(Direction::right); // Recent, no longer skipped
    EXPECT_EQ(model_->group(), ptv::Group::recent);
}

TEST_F(AppTest, OptionsStartsAnUpdateOnce)
{
    host::set_network(true, playlist_, 200);
    const int before = host::fetch_count();
    press(Action::menu, 2);
    EXPECT_TRUE(model_->refreshing());
    press(Action::menu, 2); // a second press while it runs starts nothing more
    for (int i = 0; i < 200 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(model_->refreshing());
    EXPECT_EQ(host::fetch_count(), before + 1);
    EXPECT_EQ(model_->view.focused_channel, model_->channel(0).id);
}

// Seven channels under each of A, C, M and T, and two that start with a digit.
std::string lettered_playlist()
{
    std::string text = "#EXTM3U\n";
    int id = 0;
    for (const char *word : {"Tern", "Alder", "Moss", "Cedar"})
        for (int i = 0; i < 7; ++i, ++id)
        {
            char line[200];
            std::snprintf(line, sizeof(line),
                          "#EXTINF:-1 tvg-id=\"l%02d.xx\",%s %d\n"
                          "https://streams.example.invalid/l%02d/index.m3u8\n",
                          id, word, i, id);
            text += line;
        }
    text += "#EXTINF:-1 tvg-id=\"n1.xx\",1 Plus\nhttps://streams.example.invalid/n1/index.m3u8\n";
    text += "#EXTINF:-1 tvg-id=\"n2.xx\",24 Hours\nhttps://streams.example.invalid/n2/index.m3u8\n";
    return text;
}

TEST_F(AppTest, RightFromTheLastColumnLeadsOntoTheLetters)
{
    use_playlist(lettered_playlist());
    ASSERT_EQ(model_->visible_count(), 30u);
    EXPECT_EQ(position(), 0); // "1 Plus", under '#'
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position(), 4);
    move(Direction::right);
    EXPECT_TRUE(app_->on_letters());
    EXPECT_EQ(position(), 4); // nothing moved yet: Alder 2 is under A

    // Right goes to the next letter that has channels, C; Cross jumps there and closes.
    move(Direction::right);
    EXPECT_EQ(position(), 4); // the list waits for Cross
    press(Action::confirm);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position(), model_->letter_start(3));
    EXPECT_EQ(model_->channel(model_->visible(static_cast<unsigned>(position()))).name, "Cedar 0");

    // Down goes to the next row's nearest letter: from C to M, then T, and no further.
    for (int i = 0; i < 6 && !app_->on_letters(); ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::down);
    move(Direction::down);
    move(Direction::down); // nothing after T
    move(Direction::up);
    // Cross on a letter does not play: it hands the focus to its channels.
    press(Action::confirm);
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position(), model_->letter_start(13));
    press(Action::confirm);
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Moss 0");
}

TEST_F(AppTest, ALetterJumpSurvivesAListChangeInTheSameFrame)
{
    use_playlist(lettered_playlist());
    for (int i = 0; i < 5; ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::down); // M
    // The list is rebuilt just before the frame that jumps (a read taken in by the poll):
    // the jump stands, the old place does not come back.
    const unsigned quality = model_->quality();
    model_->set_quality((quality + 1) % ptv::kQualityCount);
    model_->set_quality(quality);
    press(Action::confirm);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position(), model_->letter_start(13));
}

TEST_F(AppTest, ARankedListHasNoRailAndNoLetterJump)
{
    use_playlist(lettered_playlist());
    EXPECT_TRUE(model_->name_ordered());
    model_->set_group(ptv::Group::recently_added);
    ASSERT_GT(model_->visible_count(), 5u);
    EXPECT_FALSE(model_->name_ordered()); // ranked: the rail is not drawn
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    hui::InputFrame input; // the last column's Right: refused, nothing opens
    input.connected = true;
    input.nav = Direction::right;
    feedback_.clear();
    app_->update(input, kDt, feedback_);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_TRUE(std::any_of(feedback_.cues.begin(), feedback_.cues.end(),
                            [](const auto &cue) { return cue.cue == hui::audio::Cue::error; }));
    EXPECT_TRUE(std::none_of(feedback_.cues.begin(), feedback_.cues.end(),
                             [](const auto &cue) { return cue.cue == hui::audio::Cue::open; }));
    model_->set_group(ptv::Group::all);
    EXPECT_TRUE(model_->name_ordered());
}

TEST_F(AppTest, OneLetterIsNoJumpAndTheEdgeRefuses)
{
    // Every channel of the test list is under C.
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    ASSERT_EQ(position(), 4);
    const int before = cues_;
    hui::InputFrame input;
    input.connected = true;
    input.nav = Direction::right;
    feedback_.clear();
    app_->update(input, kDt, feedback_);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position(), 4);
    EXPECT_TRUE(std::any_of(feedback_.cues.begin(), feedback_.cues.end(),
                            [](const auto &cue) { return cue.cue == hui::audio::Cue::error; }));
    (void)before;
}

TEST_F(AppTest, CircleLeavesTheLettersAndLeftStaysInThem)
{
    use_playlist(lettered_playlist());
    for (int i = 0; i < 5; ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::left); // '#'
    EXPECT_EQ(position(), 4);
    press(Action::back); // one layer: the list where it was, the tab kept
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(app_->tab(), 1);
    EXPECT_EQ(position(), 4);
    move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::left);
    move(Direction::left); // at '#': Left and Right never close anything
    EXPECT_TRUE(app_->on_letters());
    press(Action::back);
    EXPECT_FALSE(app_->on_letters());
    // A held Right stops at the end of the row instead of slipping onto them.
    hui::InputFrame input;
    input.connected = true;
    input.nav = Direction::right;
    input.nav_repeat = true;
    for (int i = 0; i < 8; ++i)
    {
        frame(input);
        idle(4);
    }
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(position() % 5, 4);
}

TEST_F(AppTest, AHeldTriggerKeepsTurningPages)
{
    // One press is one page of ten.
    press(Action::jump_next);
    EXPECT_EQ(position(), 10);
    press(Action::jump_prev);
    EXPECT_EQ(position(), 0);

    // Held for a second: the first page at once, a wait, then a steady run.
    hold(Action::jump_next, 60);
    const int after = position();
    EXPECT_GE(after, 40);
    EXPECT_LT(after, 60);
    // Let go: it stops where it is.
    idle(40);
    EXPECT_EQ(position(), after);

    // Held to the end of the list: it stops on the last channel and stays.
    hold(Action::jump_next, 200);
    EXPECT_EQ(position(), 59);
    // And back the same way.
    hold(Action::jump_prev, 240);
    EXPECT_EQ(position(), 0);
}

TEST_F(AppTest, AHoldEndsWhenSomethingElseTakesTheController)
{
    hold(Action::jump_next, 10);
    EXPECT_EQ(position(), 10);
    // The drawer opens with R2 still down; closing it turns no page.
    hui::InputFrame input;
    input.connected = true;
    input.held = hui::action_bit(Action::jump_next);
    input.pressed = hui::action_bit(Action::north);
    frame(input);
    ASSERT_TRUE(app_->searching());
    input.pressed = 0;
    for (int i = 0; i < 60; ++i)
        frame(input);
    input.pressed = hui::action_bit(Action::back);
    frame(input);
    input.pressed = 0;
    for (int i = 0; i < 60; ++i)
        frame(input);
    EXPECT_FALSE(app_->searching());
    EXPECT_EQ(position(), 10);
}

// Returning from a channel far down a long list: its rows are there at once,
// not after the wave of the entrance has walked down from the first row.
TEST_F(AppTest, AListOpenedDeepShowsItsTilesAtOnce)
{
    std::string text = "#EXTM3U\n";
    for (int i = 0; i < 3000; ++i)
    {
        char line[200];
        std::snprintf(line, sizeof(line),
                      "#EXTINF:-1 tvg-id=\"d%04d.xx\",Channel %04d\n"
                      "https://streams.example.invalid/d%04d/index.m3u8\n",
                      i, i, i);
        text += line;
    }
    use_playlist(text);
    ASSERT_EQ(model_->visible_count(), 3000u);
    idle(60);
    const std::size_t at_the_top = frame_.scene.instances().size();

    app_.reset();
    model_->view.focused_channel = model_->channel(model_->visible(2990)).id;
    session_.focus.clear(); // a launch: the view's channel seeds the list
    make_app();
    EXPECT_EQ(position(), 2990);
    EXPECT_GT(frame_.scene.instances().size() * 10, at_the_top * 6);
}

// A hundred and twenty thousand channels: the grid still draws one screen of
// them, the letters and a held trigger cross the whole list, and a frame
// costs what it costs with sixty.
TEST_F(AppTest, AListOfMoreThanAHundredThousandChannelsIsOneScreenAtATime)
{
    idle(60);
    const std::size_t with_sixty = frame_.scene.instances().size();
    constexpr unsigned kChannels = 120000;
    use_playlist(large_list::playlist(kChannels));
    ASSERT_EQ(model_->visible_count(), kChannels);
    idle(60);
    EXPECT_EQ(position(), 0);
    EXPECT_LT(frame_.scene.instances().size(), with_sixty * 2);

    // Deep in the list at once.
    app_.reset();
    model_->view.focused_channel = model_->channel(model_->visible(100000)).id;
    session_.focus.clear(); // a launch: the view's channel seeds the list
    make_app();
    EXPECT_EQ(position(), 100000);
    EXPECT_LT(frame_.scene.instances().size(), with_sixty * 2);

    // A held R2 turns pages for as long as it is held.
    hold(Action::jump_next, 180);
    idle(20);
    const int after_pages = position();
    EXPECT_GT(after_pages, 100000);

    // The letters: from the last column onto the letter jump, then to another letter.
    for (int i = 0; i < 6 && !app_->on_letters(); ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    const int letter = model_->letter_at(static_cast<unsigned>(position()));
    move(Direction::left);
    press(Action::confirm);
    idle(30);
    EXPECT_EQ(model_->letter_at(static_cast<unsigned>(position())), letter - 1);
    EXPECT_EQ(position(), model_->letter_start(letter - 1));

    // A search narrows it and the grid follows.
    model_->set_query("net 077777");
    idle(30);
    ASSERT_EQ(model_->visible_count(), 1u);
    EXPECT_EQ(position(), 0);
    model_->set_query("");
    idle(30);
    EXPECT_EQ(model_->visible_count(), kChannels);
}

iptv::Channel written(const char *name, const char *id = "")
{
    iptv::Channel channel;
    channel.name = name;
    channel.tvg_id = id;
    return channel;
}

// ---- the update -------------------------------------------------------------

ptv::platform::UpdateOffer newer_version()
{
    ptv::platform::UpdateOffer offer;
    offer.installable = true;
    offer.version = "01.000.020";
    offer.installed = "01.000.015";
    offer.available = "01.000.020";
    offer.size = 40u * 1024u * 1024u;
    return offer;
}

ptv::platform::UpdateProgress progress(ptv::platform::UpdatePhase phase, std::uint64_t done = 0,
                                       std::uint64_t total = 0)
{
    ptv::platform::UpdateProgress value;
    value.phase = phase;
    value.done = done;
    value.total = total;
    return value;
}

using Stage = ptv::UpdateSheet::Stage;
using ptv::platform::UpdatePhase;

TEST_F(AppTest, ANewerVersionIsOfferedAndLaterLeavesEverythingAlone)
{
    host::offer_update(newer_version());
    idle(30);
    ASSERT_EQ(app_->update_sheet().stage(), Stage::offer);
    EXPECT_FALSE(frame_.overlay.empty());
    EXPECT_TRUE(frame_.glass);
    // The offer has the controller: the tabs do not turn behind it.
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 1);
    move(Direction::right);
    EXPECT_EQ(app_->update_sheet().focus(), 1);
    press(Action::confirm);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    EXPECT_EQ(host::update_calls().begin, 0);
    EXPECT_FALSE(app_->wants_quit());
    // It is offered once a launch.
    idle(60);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
}

// Release notes as the catalog gives them: headings, list items, callouts.
const char *release_notes()
{
    return "Highlights\n"
           "- The alphabet beside every list: Right from the last column, then up and down.\n"
           "- Hold L2 or R2 and the pages keep turning.\n"
           "- A tuning screen from Cross to the channel's first picture.\n"
           "\n"
           "Warning: this version moves your sources and favorites to /data/prosperotv the first "
           "time it starts.\n"
           "\n"
           "Fixes\n"
           "- Channels play again after the menu has been drawn with OpenGL.\n"
           "- Greek channel names read as written.\n"
           "- The launch picture stays until the menu is there.\n"
           "- The player's messages no longer appear as notifications.\n"
           "\n"
           "Note: the update keeps everything you saved.\n"
           "\n"
           "Thanks\n"
           "To everyone who tested the new interface on their console and wrote back with what "
           "they saw, "
           "and to the maintainers of the public channel list.\n"
           "- More languages for channel names are next.\n"
           "- So is a way to sort a list by country.\n"
           "- And the guide, where a source provides one.";
}

TEST_F(AppTest, AReleaseWithNotesOffersWhatsNewAndTheNotesScroll)
{
    ptv::platform::UpdateOffer offer = newer_version();
    offer.notes = release_notes();
    offer.notes_truncated = true;
    host::offer_update(offer);
    idle(30);
    const ptv::UpdateSheet &sheet = app_->update_sheet();
    ASSERT_EQ(sheet.stage(), Stage::offer);
    // Three answers now: Update now, What's new, Later.
    move(Direction::right);
    move(Direction::right);
    EXPECT_EQ(sheet.focus(), 2);
    move(Direction::right); // nothing further
    EXPECT_EQ(sheet.focus(), 2);
    move(Direction::left);
    press(Action::confirm);
    ASSERT_EQ(sheet.stage(), Stage::notes);
    EXPECT_EQ(host::update_calls().begin, 0);

    // The text is longer than its window: it scrolls, and stops at its end.
    ASSERT_GT(sheet.notes_max_scroll(), 0.0f);
    EXPECT_EQ(sheet.notes_scroll(), 0.0f);
    move(Direction::up); // already at the top
    EXPECT_EQ(sheet.notes_scroll(), 0.0f);
    move(Direction::down);
    EXPECT_GT(sheet.notes_scroll(), 0.0f);
    for (int i = 0; i < 40; ++i)
        move(Direction::down, 2);
    EXPECT_EQ(sheet.notes_scroll(), sheet.notes_max_scroll());
    press(Action::jump_prev);
    EXPECT_LT(sheet.notes_scroll(), sheet.notes_max_scroll());

    // Circle goes back to the offer, on the button that led here.
    press(Action::back);
    ASSERT_EQ(sheet.stage(), Stage::offer);
    EXPECT_EQ(sheet.focus(), 1);
    EXPECT_EQ(app_->tab(), 1);

    // And the update can be started from the notes.
    press(Action::confirm);
    ASSERT_EQ(sheet.stage(), Stage::notes);
    host::set_update_progress(progress(UpdatePhase::starting));
    press(Action::confirm);
    EXPECT_EQ(sheet.stage(), Stage::working);
    EXPECT_EQ(host::update_calls().begin, 1);
}

TEST_F(AppTest, WithoutNotesTheOfferKeepsItsTwoAnswers)
{
    host::offer_update(newer_version());
    idle(30);
    move(Direction::right);
    move(Direction::right);
    EXPECT_EQ(app_->update_sheet().focus(), 1);
    press(Action::confirm); // Later
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
}

TEST_F(AppTest, TheOpeningPlaysOnceKeepsTheControllerAndEndsByItself)
{
    app_->play_intro();
    ASSERT_TRUE(app_->intro_playing());
    // The controller is not read while it plays: the tab stays.
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 1);
    // That button took it to its last moment; it is over within a second.
    idle(70);
    EXPECT_FALSE(app_->intro_playing());
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);

    // Left alone it runs its whole length, then hands over.
    app_->play_intro();
    idle(120);
    EXPECT_TRUE(app_->intro_playing());
    idle(100);
    EXPECT_FALSE(app_->intro_playing());
}

TEST_F(AppTest, WithReduceMotionThereIsNoOpening)
{
    ptv::Settings settings;
    settings.reduced_motion = true;
    app_.reset();
    app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
    app_->play_intro();
    EXPECT_FALSE(app_->intro_playing());
}

TEST_F(AppTest, CircleOnTheOfferMeansLater)
{
    host::offer_update(newer_version());
    idle(30);
    press(Action::back);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    EXPECT_EQ(host::update_calls().begin, 0);
}

TEST_F(AppTest, AnUpdateDownloadsUnpacksAndClosesTheApp)
{
    host::offer_update(newer_version());
    idle(30);
    host::set_update_progress(progress(UpdatePhase::starting));
    press(Action::confirm);
    ASSERT_EQ(app_->update_sheet().stage(), Stage::working);
    EXPECT_EQ(host::update_calls().begin, 1);
    host::set_update_progress(progress(UpdatePhase::downloading, 10u << 20, 40u << 20));
    idle(30);
    host::set_update_progress(progress(UpdatePhase::unpacking, 30u << 20, 90u << 20));
    idle(30);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::working);
    EXPECT_FALSE(app_->wants_quit());
    host::set_update_progress(progress(UpdatePhase::ready));
    idle(5);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closing);
    EXPECT_EQ(host::update_calls().apply, 1);
    // The closing picture is shown before the app goes, and nothing answers.
    EXPECT_FALSE(app_->wants_quit());
    press(Action::back);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closing);
    idle(240);
    EXPECT_TRUE(app_->wants_quit());
    EXPECT_EQ(host::update_calls().apply, 1);
    EXPECT_EQ(host::update_calls().cancel, 0);
}

TEST_F(AppTest, CancelStopsAnUpdateAndTheMenuComesBack)
{
    host::offer_update(newer_version());
    idle(30);
    host::set_update_progress(progress(UpdatePhase::downloading, 1u << 20, 40u << 20));
    press(Action::confirm);
    ASSERT_EQ(app_->update_sheet().stage(), Stage::working);
    press(Action::confirm); // the one button there is: Cancel
    EXPECT_EQ(app_->update_sheet().stage(), Stage::cancelling);
    EXPECT_EQ(host::update_calls().cancel, 1);
    host::set_update_progress(progress(UpdatePhase::cancelled));
    idle(10);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    EXPECT_EQ(host::update_calls().finish, 1);
    EXPECT_EQ(host::update_calls().apply, 0);
    EXPECT_FALSE(app_->wants_quit());
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
}

TEST_F(AppTest, AFailedUpdateSaysSoAndCanBeTriedAgain)
{
    host::offer_update(newer_version());
    idle(30);
    host::refuse_update(true, false);
    press(Action::confirm);
    ASSERT_EQ(app_->update_sheet().stage(), Stage::failed);
    host::refuse_update(false, false);
    ptv::platform::UpdateProgress broken = progress(UpdatePhase::failed);
    broken.error = "The download stopped.";
    host::set_update_progress(broken);
    press(Action::confirm); // Try again
    EXPECT_EQ(app_->update_sheet().stage(), Stage::failed);
    EXPECT_EQ(host::update_calls().begin, 2);
    move(Direction::right);
    press(Action::confirm); // Close
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    EXPECT_FALSE(app_->wants_quit());
}

TEST_F(AppTest, AStagedUpdateThatCannotBePutInPlaceFails)
{
    host::offer_update(newer_version());
    idle(30);
    host::refuse_update(false, true);
    host::set_update_progress(progress(UpdatePhase::ready));
    press(Action::confirm);
    idle(5);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::failed);
    EXPECT_FALSE(app_->wants_quit());
}

TEST_F(AppTest, AVersionTheAppCannotInstallIsOnlyAnnounced)
{
    ptv::platform::UpdateOffer offer = newer_version();
    offer.installable = false;
    host::offer_update(offer);
    idle(30);
    EXPECT_EQ(app_->update_sheet().stage(), Stage::closed);
    // Said on About, with a dot on its tab: no toast, nothing that floats.
    EXPECT_TRUE(frame_.overlay.empty());
    EXPECT_EQ(app_->messages().update_version(), offer.version);
    EXPECT_TRUE(app_->messages().update_unseen());
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
    for (int i = 0; i < 5; ++i)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 6);
    idle();
    EXPECT_FALSE(app_->messages().update_unseen());
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold,
                      ptv::locale::fill(ptv::tr("ProsperoTV %s is available"), {offer.version})));
}

// 3i1's clock: the corner and the toasts read platform::monotonic_us, which a test sets.
void advance_ms(std::uint64_t ms)
{
    host::set_monotonic_us(ptv::platform::monotonic_us() + ms * 1000u);
}

// 3i1: a toast follows the viewer's own action and nothing else; a failure is the corner's.
TEST_F(AppTest, ToastsAreOnlyConfirmationsOfOwnActions)
{
    host::set_monotonic_us(10'000'000);
    const auto settle = [&]
    {
        for (int i = 0; i < 600 && model_->refreshing(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        idle(1);
    };
    // A refresh nobody asked for fails: no toast, no dialog; the corner after a second.
    host::set_network(false, playlist_);
    model_->refresh();
    settle();
    EXPECT_FALSE(app_->messages().toast());
    EXPECT_FALSE(app_->message_open());
    advance_ms(1100);
    idle(2);
    ASSERT_NE(app_->messages().corner(), ptv::Corner::none);
    ASSERT_NE(app_->messages().corner(), ptv::Corner::refreshing);
    EXPECT_TRUE(
        drawn(frame_.scene, font_set().fonts.semibold, app_->messages().corner_view()->text));
    // Sources carries it on the source's row: opening it clears the corner.
    while (app_->tab() != 4)
        press(Action::page_next, 2);
    advance_ms(1100);
    idle(2);
    EXPECT_EQ(app_->messages().corner(), ptv::Corner::none);
    EXPECT_NE(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::none);
    // The same refresh, asked for with Options: its success is a toast, with no count.
    while (app_->tab() != 1)
        press(Action::page_prev, 2);
    host::set_network(true, playlist_);
    press(Action::menu, 1);
    settle();
    idle(2);
    const auto toast = app_->messages().toast();
    ASSERT_TRUE(toast);
    EXPECT_EQ(toast->text, "Lists refreshed");
    EXPECT_TRUE(drawn(frame_.overlay, font_set().fonts.semibold, "Lists refreshed"));
    EXPECT_EQ(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::none);
    advance_ms(ptv::Messages::kToastMs);
    idle(1);
    EXPECT_FALSE(app_->messages().toast());
}

// 3i1: the corner is the header's: over a movie's page too, never over the player.
TEST_F(AppTest, TheCornerShowsOnPagesAndNotInThePlayer)
{
    host::set_monotonic_us(10'000'000);
    use_playlist("#EXTM3U\n"
                 "#EXTINF:-1 group-title=\"News\",Channel 01\n"
                 "https://streams.example.invalid/c01/index.m3u8\n"
                 "#EXTINF:-1 group-title=\"Films\",Film 01\n"
                 "https://streams.example.invalid/movie/u/p/1.mp4\n");
    host::set_network(false, playlist_);
    model_->refresh();
    for (int i = 0; i < 600 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    advance_ms(1100);
    idle(2);
    const auto view = app_->messages().corner_view();
    ASSERT_TRUE(view);
    // A movie's page: the app opened again on the movies, the corner kept by the session.
    app_.reset();
    model_->view.tab = 2;
    model_->view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model_->view.vod_all = true;
    make_app();
    idle(2);
    press(Action::west, 2);
    EXPECT_TRUE(app_->vod_details_open());
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, view->text));
    press(Action::back, 2);
    // Multiview is a player: nothing over it.
    while (app_->tab() != 1)
        press(Action::page_prev, 2);
    press(Action::l3, 2);
    EXPECT_FALSE(drawn(frame_.scene, font_set().fonts.semibold, view->text));
}

// 3i1: in every language the corner is drawn whole: in the header past R1 when it fits there,
// otherwise at the start of the hint row.
TEST_F(AppTest, TheCornerFitsTheHeaderInEveryLanguage)
{
    host::set_monotonic_us(10'000'000);
    host::set_network(true, playlist_, 60'000);
    model_->refresh(true);
    idle(2);
    ASSERT_TRUE(model_->refreshing());
    advance_ms(1100);
    idle(2);
    ASSERT_EQ(app_->messages().corner(), ptv::Corner::refreshing);
    const auto &fonts = font_set().fonts;
    for (unsigned language = 1; language <= 9; ++language)
    {
        ptv::set_console_language(language);
        make_app();
        idle(2);
        const auto view = app_->messages().corner_view();
        ASSERT_TRUE(view) << language;
        EXPECT_TRUE(drawn(frame_.scene, fonts.semibold, view->text))
            << language << ": " << view->text;
        // The place is the language's, whichever word shows.
        bool all_fit = true;
        for (const auto &words : ptv::Messages::corner_words())
            all_fit = all_fit && ptv::widgets::corner_fits(fonts, {words, true},
                                                           app_->corner_width(fonts));
        EXPECT_EQ(app_->corner_in_header(fonts), all_fit) << language;
        if (language == 1) // English has the room in the header
            EXPECT_TRUE(app_->corner_in_header(fonts));
    }
    ptv::set_console_language(1);
}

// 3i1: the favorite star's own action says its toast, naming the channel.
TEST_F(AppTest, AFavoriteSaysItsToast)
{
    press(Action::west, 2);
    ASSERT_TRUE(app_->messages().toast());
    EXPECT_EQ(app_->messages().toast()->text, "Added to Favorites");
    EXPECT_FALSE(app_->messages().toast()->object.empty());
    press(Action::west, 2);
    EXPECT_EQ(app_->messages().toast()->text, "Removed from Favorites");
}

// 3i1: while a refresh runs, what it holds back says so and refuses with a sound and why.
TEST_F(AppTest, AnUpdateHoldsSourcesActionsInPlace)
{
    while (app_->tab() != 4)
        press(Action::page_next, 2);
    host::set_network(true, playlist_, 5000); // long enough to look
    model_->refresh(true);
    idle(2);
    ASSERT_TRUE(model_->refreshing());
    press(Action::down, 2); // into the list: the first source
    const auto &rows = app_->sources_rows();
    ASSERT_FALSE(rows.empty());
    EXPECT_EQ(rows[0].subtitle, "Refreshing");
    EXPECT_TRUE(rows[0].disabled);
    const int before = cues_;
    press(Action::confirm, 1);
    EXPECT_GT(cues_, before); // never silent
    // 3i2: the refreshing row says Refreshing once; the wait note is for the rows it holds.
    EXPECT_FALSE(drawn(frame_.scene, font_set().fonts.regular,
                       "Wait for it to finish, then choose a source."));
    EXPECT_FALSE(drawn(frame_.scene, font_set().fonts.regular, "Use source")); // Cross does nothing
}

// 3i1: the viewer's Update, stopped by playback, is asked for again on return.
TEST_F(AppTest, AnAskedUpdateStoppedByPlaybackRunsAgain)
{
    host::set_network(true, playlist_, 5000);
    model_->refresh(true);
    idle(1);
    ASSERT_TRUE(model_->refreshing());
    app_.reset();
    model_->close();
    host::set_network(true, playlist_);
    ASSERT_TRUE(model_->open());
    EXPECT_TRUE(model_->refreshing());
    for (int i = 0; i < 600 && model_->refreshing(); ++i)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    bool own = false;
    for (const auto &notice : model_->take_notices())
        own = own || (notice.code == ptv::NoticeCode::list_updated && notice.own);
    EXPECT_TRUE(own);
    make_app();
}

TEST(ShownNames, AreWrittenInTheScriptsTheFontsHold)
{
    const hui::ui::Fonts &fonts = font_set().fonts;
    // Accents, Cyrillic and Greek are baked: the name is shown as written.
    EXPECT_EQ(ptv::shown_name(fonts, written("Ni\xC3\xB1os T\xC3\xA9l\xC3\xA9 (720p)")),
              "Ni\xC3\xB1os T\xC3\xA9l\xC3\xA9");
    const char *cyrillic =
        "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB2\xD1\x8B\xD0\xB9 \xD0\xBA\xD0\xB0\xD0\xBD\xD0\xB0\xD0\xBB";
    EXPECT_EQ(ptv::shown_name(fonts, written(cyrillic)), cyrillic);
    const char *greek = "\xCE\x95\xCE\xA1\xCE\xA4 1";
    EXPECT_EQ(ptv::shown_name(fonts, written(greek)), greek);
    // Every letter of a shown name can be drawn by the face it is drawn in.
    for (const char *name : {cyrillic, greek, "Ni\xC3\xB1os"})
    {
        const hui::ui::FontRef &face = ptv::title_face(fonts, name);
        const std::string_view text(name);
        for (std::size_t index = 0; index < text.size();)
        {
            const std::uint32_t codepoint = hui::gfx::next_codepoint(text, &index);
            EXPECT_TRUE(codepoint <= 0x20 || face.font->has_glyph(codepoint)) << name;
        }
    }
}

TEST(ShownNames, ChineseJapaneseAndKoreanAreWrittenAsTheyAre)
{
    const hui::ui::Fonts &fonts = font_set().fonts;
    const char *chinese = "\xE4\xB8\xAD\xE6\x96\x87\xE9\xA2\x91\xE9\x81\x93"; // 中文频道
    const char *mixed = "CCTV-5 \xE9\xAB\x98\xE6\xB8\x85";                    // CCTV-5 高清
    const char *japanese =
        "\xE3\x83\x86\xE3\x83\xAC\xE3\x83\x93\xE6\x9C\x9D\xE6\x97\xA5";        // テレビ朝日
    const char *korean = "\xEC\x97\xB0\xED\x95\xA9\xEB\x89\xB4\xEC\x8A\xA4TV"; // 연합뉴스TV
    EXPECT_EQ(ptv::shown_name(fonts, written(chinese, "CCTV4.cn@SD")), chinese);
    EXPECT_EQ(ptv::shown_name(fonts, written(mixed, "CCTV5.cn")), mixed);
    EXPECT_EQ(ptv::shown_name(fonts, written(japanese)), japanese);
    EXPECT_EQ(ptv::shown_name(fonts, written(korean)), korean);
    // Each is written with the face that holds all of it; Latin names keep theirs.
    EXPECT_EQ(&ptv::face_for(fonts, fonts.semibold, chinese), &fonts.hand);
    EXPECT_EQ(&ptv::face_for(fonts, fonts.semibold, mixed), &fonts.hand);
    EXPECT_EQ(&ptv::face_for(fonts, fonts.semibold, japanese), &fonts.hand);
    EXPECT_EQ(&ptv::face_for(fonts, fonts.semibold, korean), &fonts.pixel);
    EXPECT_EQ(&ptv::face_for(fonts, fonts.semibold, "France 24"), &fonts.semibold);
    EXPECT_EQ(&ptv::title_face(fonts, "France 24"), &fonts.display);
    EXPECT_EQ(&ptv::title_face(fonts, mixed), &fonts.hand);
    // A name of one script only gets its first character on its screen.
    EXPECT_EQ(ptv::monogram(written(chinese)), "\xE4\xB8\xAD");
    EXPECT_EQ(ptv::monogram(written(mixed)), "C5");
    // A note in Chinese is kept too.
    std::vector<std::string> notes;
    const std::string noted = std::string("Alder [") + chinese + "] [Not 24/7]";
    EXPECT_EQ(ptv::shown_name(fonts, written(noted.c_str()), &notes), "Alder");
    ASSERT_EQ(notes.size(), 2u);
    EXPECT_EQ(notes[0], chinese);
}

TEST(ShownNames, FallBackWhenAScriptIsNotBaked)
{
    const hui::ui::Fonts &fonts = font_set().fonts;
    const char *thai = "\xE0\xB9\x84\xE0\xB8\x97\xE0\xB8\xA2\xE0\xB8\x97\xE0\xB8\xB5\xE0\xB8\xA7"
                       "\xE0\xB8\xB5"; // ไทยทีวี
    // Most of a mixed name survives: it is kept without the letters that cannot be drawn.
    EXPECT_EQ(
        ptv::shown_name(fonts, written((std::string("Thai PBS ") + thai).c_str(), "ThaiPBS.th")),
        "Thai PBS");
    // Nothing survives: the playlist's own id for the channel stands in.
    EXPECT_EQ(ptv::shown_name(fonts, written(thai, "Channel3.th@SD")), "Channel3");
    // And without an id the tile still says something.
    EXPECT_EQ(ptv::shown_name(fonts, written(thai)), "Channel");
    // Notes are filtered the same way; one that cannot be written is dropped.
    std::vector<std::string> notes;
    const std::string noted = std::string("Alder [") + thai + "] [Not 24/7]";
    EXPECT_EQ(ptv::shown_name(fonts, written(noted.c_str()), &notes), "Alder");
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_EQ(notes[0], "Not 24/7");
    EXPECT_EQ(ptv::readable(fonts.regular, std::string("News | ") + thai), "News");
}

// Whatever a player presses, in whatever order: nothing may fault, the tab
// must stay a tab and every frame must record.
TEST_F(AppTest, RandomInputNeverBreaksIt)
{
    std::mt19937 random(20261002u);
    static constexpr Action actions[] = {Action::confirm,   Action::back,      Action::north,
                                         Action::west,      Action::page_prev, Action::page_next,
                                         Action::jump_prev, Action::jump_next, Action::menu,
                                         Action::touch,     Action::r3};
    static constexpr Direction directions[] = {Direction::up, Direction::down, Direction::left,
                                               Direction::right};
    for (int step = 0; step < 4000; ++step)
    {
        hui::InputFrame input;
        input.connected = true;
        const unsigned roll = random() % 100;
        if (roll < 45)
        {
            input.nav = directions[random() % 4];
            input.nav_repeat = random() % 4 == 0;
        }
        else if (roll < 80)
        {
            input.pressed = hui::action_bit(actions[random() % std::size(actions)]);
            input.held = input.pressed;
        }
        if (random() % 40 == 0)
            host::set_keyboard_text(random() % 2 == 0 ? "1" : "nothing matches this");
        if (random() % 300 == 0)
            host::set_network(random() % 2 == 0, playlist_, 20);
        if (random() % 250 == 0)
            host::offer_update(newer_version());
        if (random() % 60 == 0)
        {
            static constexpr UpdatePhase phases[] = {
                UpdatePhase::starting, UpdatePhase::downloading, UpdatePhase::unpacking,
                UpdatePhase::failed,   UpdatePhase::cancelled,   UpdatePhase::idle};
            host::set_update_progress(
                progress(phases[random() % std::size(phases)], random() % 5000, random() % 5000));
        }
        frame(input);
        // A channel was chosen: the frame loop would play it and come back.
        ptv::PlayRequest request;
        if (model_->take_play_request(&request) && random() % 3 == 0)
        {
            app_.reset();
            model_->close();
            ASSERT_TRUE(model_->open());
            if (random() % 2 == 0)
                model_->report_playback_failure(request.channel_id.c_str(),
                                                request.channel_name.c_str(), -1, 1, "");
            make_app();
        }
        ASSERT_GE(app_->tab(), 0);
        ASSERT_LT(app_->tab(), 7);
        ASSERT_FALSE(frame_.scene.empty());
    }
}

TEST_F(AppTest, SourceCheckRowStartsAndCancelsWithoutChangingSource)
{
    const auto source = model_->selected_source_id();
    press(Action::page_next);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    // Every source has a row but the empty first slot.
    for (std::size_t i = 1; i < model_->saved_sources().size(); ++i)
        move(Direction::down);
    host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::unknown), 0, 1000);
    press(Action::confirm);
    EXPECT_TRUE(model_->checking_source());
    EXPECT_EQ(model_->selected_source_id(), source);
    press(Action::confirm);
    EXPECT_FALSE(model_->checking_source());
    EXPECT_EQ(host::keyboard_requests(), 0);
    host::set_preview(false);
}

// An address check let go may take a while to leave the network: nobody connects before it has.
TEST_F(AppTest, PreviewsMultiviewAndSourceChecksWaitForAnAddressCheckLetGo)
{
    app_.reset();
    model_->close();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource account{6,        2,        "Account", "https://account.example.invalid",
                                 "viewer", "secret", {},        ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&account));
    }
    for (const char *what : {"preview", "multiview", "check"})
    {
        SCOPED_TRACE(what);
        const bool preview = std::string_view(what) == "preview";
        const bool check = std::string_view(what) == "check";
        host::set_preview(true);
        if (check)
            host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::unknown), 0, 1000);
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(model_->open());
        model_->view.tab = preview ? 4 : 1; // no preview yet, so the address check may begin
        ptv::Settings settings;
        settings.live_preview = preview;
        app_ =
            std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
        app_->configure_preview([](unsigned old, const ptv::ImagePixels &)
                                { return old ? old : 91u; }, [](unsigned) {});
        const auto until = [&](const auto &done)
        {
            for (int i = 0; i < 1000 && !done(); ++i)
            {
                idle(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return done();
        };
        host::hold_worker("iptv-probe", host::HoldAt::transfer);
        ASSERT_TRUE(model_->check_source_hosts(6));
        ASSERT_TRUE(until(host::worker_held));
        ASSERT_EQ(host::preview_starts(), 0u);
        if (preview)
            for (int i = 0; i < 3; ++i)
                press(Action::page_prev);
        else if (check)
            model_->toggle_source_check();
        else
            press(Action::l3);
        for (int i = 0; i < 100; ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_TRUE(model_->releasing());
        EXPECT_EQ(model_->checking_source(), check);
        EXPECT_EQ(host::preview_starts(), 0u);
        host::release_workers();
        EXPECT_TRUE(until([] { return host::preview_starts() != 0; }));
        EXPECT_FALSE(model_->releasing());
        app_->stop_preview();
        app_.reset();
        model_->close();
        host::set_preview(false);
    }
}

// P-S1: a source check let go holds a decoder and a connection until it has ended.
TEST_F(AppTest, PreviewsAndMultiviewWaitForASourceCheckLetGo)
{
    for (const char *what : {"preview", "multiview"})
    {
        SCOPED_TRACE(what);
        const bool preview = std::string_view(what) == "preview";
        app_.reset();
        model_->close();
        host::set_preview(true);
        host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::unknown), 0, 1000);
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(model_->open());
        model_->view.tab = preview ? 4 : 1;
        ptv::Settings settings;
        settings.live_preview = preview;
        app_ =
            std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
        app_->configure_preview([](unsigned old, const ptv::ImagePixels &)
                                { return old ? old : 91u; }, [](unsigned) {});
        const auto until = [&](const auto &done)
        {
            for (int i = 0; i < 1000 && !done(); ++i)
            {
                idle(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return done();
        };
        host::hold_worker("ptv-check", host::HoldAt::start);
        model_->toggle_source_check();
        ASSERT_TRUE(model_->checking_source());
        ASSERT_TRUE(until(host::worker_held));
        const auto before = host::preview_starts();
        if (preview)
            for (int i = 0; i < 3; ++i)
                press(Action::page_prev);
        else
            press(Action::l3);
        for (int i = 0; i < 100; ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_FALSE(model_->checking_source()); // let go, still alive
        EXPECT_TRUE(model_->source_check_alive());
        EXPECT_EQ(host::preview_starts(), before);
        host::release_workers();
        EXPECT_TRUE(until([&] { return host::preview_starts() != before; }));
        EXPECT_FALSE(model_->source_check_alive());
        app_->stop_preview();
        app_.reset();
        model_->close();
        host::set_preview(false);
    }
}

} // namespace

TEST_F(AppTest, AudioNormalizationIsOptionalAndPersists)
{
    EXPECT_EQ(app_->settings().audio_normalization, 0);
    EXPECT_EQ(ptv::load_settings(dir_).audio_normalization, 0);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Normalize channel volume");
    press(Action::confirm);
    EXPECT_EQ(app_->settings().audio_normalization, 1);
    EXPECT_TRUE(app_->take_settings_changed());
    ASSERT_TRUE(ptv::save_settings(dir_, app_->settings()));
    EXPECT_EQ(ptv::load_settings(dir_).audio_normalization, 1);
    app_->set_volume(35);
    EXPECT_EQ(app_->settings().audio_normalization, 1);
    app_->set_audio_normalization(0);
    EXPECT_EQ(app_->settings().audio_normalization, 0);
    press(Action::confirm);
    EXPECT_EQ(app_->settings().audio_normalization, 1);
    EXPECT_TRUE(app_->take_settings_changed());
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt")
        << "volume=60\naudio_normalization=99\n";
    EXPECT_EQ(ptv::load_settings(dir_).audio_normalization, 1);
}

TEST_F(AppTest, SurroundOutputIsOptInPersistsAndRequiresParent)
{
    EXPECT_FALSE(app_->settings().audio_surround);
    EXPECT_FALSE(ptv::load_settings(dir_).audio_surround);
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Audio output");
    move(Direction::right);
    EXPECT_TRUE(app_->settings().audio_surround);
    EXPECT_TRUE(app_->take_settings_changed());
    ASSERT_TRUE(ptv::save_settings(dir_, app_->settings()));
    EXPECT_TRUE(ptv::load_settings(dir_).audio_surround);
    app_->set_audio_surround(false);
    EXPECT_FALSE(app_->settings().audio_surround);
    move(Direction::right);
    EXPECT_TRUE(app_->settings().audio_surround);
    app_->set_volume(35);
    EXPECT_TRUE(app_->settings().audio_surround);
    app_->take_settings_changed();

    settings_row("Set or change parent PIN");
    press(Action::confirm);
    host::set_keyboard_text("483920");
    idle();
    host::set_keyboard_text("483920");
    idle();
    ASSERT_TRUE(model_->parental().enabled());
    ASSERT_FALSE(model_->parental().unlocked());
    settings_row("Audio output");
    move(Direction::left);
    EXPECT_TRUE(app_->settings().audio_surround);
    EXPECT_FALSE(app_->take_settings_changed());
    idle();
    ASSERT_TRUE(app_->message_open()); // Parent PIN required: Unlock
    press(Action::confirm);
    host::set_keyboard_text("483920");
    idle();
    ASSERT_TRUE(model_->parental().unlocked());
    settings_row("Audio output");
    move(Direction::left);
    EXPECT_FALSE(app_->settings().audio_surround);
    EXPECT_TRUE(app_->take_settings_changed());
    ASSERT_TRUE(ptv::save_settings(dir_, app_->settings()));
    EXPECT_FALSE(ptv::load_settings(dir_).audio_surround);
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt") << "volume=60\n";
    EXPECT_FALSE(ptv::load_settings(dir_).audio_surround);
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt") << "audio_surround=2\n";
    EXPECT_FALSE(ptv::load_settings(dir_).audio_surround);
}

TEST_F(AppTest, AppearanceSettingsPersistAndScreensaverConsumesWakeButton)
{
    ptv::Settings settings;
    settings.theme = 2;
    settings.larger_text = settings.high_contrast = true;
    settings.screensaver_minutes = 1;
    ASSERT_TRUE(ptv::save_settings(dir_, settings));
    EXPECT_EQ(ptv::load_settings(dir_), settings);
    app_.reset();
    app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
    for (int i = 0; i < 61; ++i)
        app_->update({}, 1, feedback_);
    ASSERT_TRUE(app_->screensaver_active());
    app_->draw(frame_);
    ASSERT_EQ(frame_.scene.instances().size(), 1u);
    EXPECT_TRUE(frame_.overlay.empty());
    EXPECT_FALSE(frame_.glass);
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(frame_.scene.instances()[0].color_top[i], 0);
    press(Action::confirm);
    EXPECT_FALSE(app_->screensaver_active());
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    press(Action::confirm);
    EXPECT_TRUE(model_->take_play_request(&request));
    std::ofstream(dir_ + "/prosperotv-interface-v1.txt") << "theme=999\nscreensaver_minutes=-1\n";
    const auto invalid = ptv::load_settings(dir_);
    EXPECT_EQ(invalid.theme, 0);
    EXPECT_EQ(invalid.screensaver_minutes, 5);
}

TEST_F(AppTest, AppearanceChoicesAreReachableAndChangeTheRenderedPalette)
{
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    for (int i = 0; i < 60 && app_->settings_row() != "Theme"; ++i)
        move(Direction::down);
    ASSERT_EQ(app_->settings_row(), "Theme");
    move(Direction::right);
    EXPECT_EQ(app_->settings().theme, 1);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_TRUE(app_->settings().larger_text);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_TRUE(app_->settings().high_contrast);
    EXPECT_EQ(frame_.backdrop.mode, ptv::gfx::BackdropMode::gradient);
    EXPECT_EQ(frame_.backdrop.colors[0].r, 0);
    move(Direction::down);
    move(Direction::left);
    EXPECT_EQ(app_->settings().screensaver_minutes, 1);
    move(Direction::left);
    EXPECT_EQ(app_->settings().screensaver_minutes, 0);
    for (int i = 0; i < 61; ++i)
        app_->update({}, 10, feedback_);
    EXPECT_FALSE(app_->screensaver_active());
}

TEST_F(AppTest, PictureInPictureKeepsSelectedStreamAndReleasesOtherTiles)
{
    host::set_preview(true);
    ptv::UiSession ui_session;
    ptv::Shared shared(*model_, ui_session, font_set().fonts, {});
    ptv::Multiview view(shared);
    unsigned created = 0, released = 0;
    view.configure([&](unsigned old, const ptv::ImagePixels &) { return old ? old : ++created; },
                   [&](unsigned) { ++released; });
    view.open(std::string(model_->channel(0).id));
    hui::InputFrame input;
    input.nav = Direction::right;
    view.handle(input, feedback_);
    ASSERT_TRUE(view.choose(std::string(model_->channel(1).id)));
    const auto settle = [&]
    {
        for (int i = 0; i < 30; ++i)
        {
            view.update(kDt);
            EXPECT_LE(view.audible_count(), 1u);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    settle();
    EXPECT_EQ(host::preview_starts(), 2u);
    input = {};
    input.pressed = hui::action_bit(Action::touch);
    view.handle(input, feedback_);
    ASSERT_TRUE(view.pinned());
    EXPECT_FALSE(view.is_open());
    EXPECT_FALSE(view.choosing());
    settle();
    EXPECT_EQ(host::preview_starts(), 2u);
    EXPECT_EQ(host::preview_stops(), 1u);
    EXPECT_EQ(view.audible_count(), 1u);
    hui::gfx::DrawList list;
    hui::ui::Canvas canvas{list, font_set().fonts, 0, 0};
    view.draw_picture_in_picture(canvas);
    EXPECT_FALSE(list.empty());
    view.stop();
    EXPECT_FALSE(view.pinned());
    ASSERT_TRUE(poll_until([&] { return host::preview_stops() == 2u; }));
    EXPECT_EQ(created, released);
    EXPECT_EQ(view.audible_count(), 0u);
    host::set_preview(false);
}

TEST_F(AppTest, PictureInPictureAllowsBrowsingAndGuideWithoutForegroundPlayback)
{
    most_decoders_ = 1;
    host::set_preview(true);
    app_->configure_preview([](unsigned old, const ptv::ImagePixels &) { return old ? old : 91u; },
                            [](unsigned) {});
    press(Action::l3);
    press(Action::touch);
    move(Direction::right);
    EXPECT_EQ(position(), 1);
    press(Action::r3);
    EXPECT_TRUE(app_->guide_open());
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    press(Action::back);
    press(Action::l3);
    move(Direction::right);
    EXPECT_EQ(position(), 2);
    app_->stop_preview(); // lets it go: it stops on its own thread
    ASSERT_TRUE(poll_until([&] { return host::preview_starts() == host::preview_stops(); }));
    host::set_preview(false);
}

TEST_F(AppTest, AudioPresetsPreserveLegacySettingsAndPersistAllChoices)
{
    const auto path = dir_ + "/prosperotv-interface-v1.txt";
    for (int preset = 0; preset <= 3; ++preset)
    {
        std::ofstream(path) << "audio_normalization=" << preset << "\n";
        auto settings = ptv::load_settings(dir_);
        EXPECT_EQ(settings.audio_normalization, preset);
        ASSERT_TRUE(ptv::save_settings(dir_, settings));
        EXPECT_EQ(ptv::load_settings(dir_).audio_normalization, preset);
        app_->set_audio_normalization(preset);
        EXPECT_EQ(app_->settings().audio_normalization, preset);
    }
    std::ofstream(path) << "audio_normalization=99\n";
    EXPECT_EQ(ptv::load_settings(dir_).audio_normalization, 1);
    app_->set_audio_normalization(99); // Unknown presets mean Standard everywhere.
    EXPECT_EQ(app_->settings().audio_normalization, 1);
}

// 3d: the session belongs to main and outlives every App.
class UiSession : public AppTest
{
};

TEST_F(UiSession, OutlivesTwoApps)
{
    ASSERT_TRUE(session_.attached());
    EXPECT_EQ(session_.menus(), 1u);
    app_.reset();
    EXPECT_FALSE(session_.attached());
    make_app();
    EXPECT_TRUE(session_.attached());
    EXPECT_EQ(session_.menus(), 2u);
    idle(5);
    app_.reset();
    EXPECT_FALSE(session_.attached());
}

TEST_F(UiSession, StateSurvivesAPlaybackRoundTrip)
{
    const ptv::UiSession *before = &session_;
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    // The player starts: the App goes, the session stays, and the next menu finds it.
    app_.reset();
    EXPECT_FALSE(session_.attached());
    EXPECT_EQ(session_.menus(), 1u);
    make_app();
    EXPECT_EQ(&session_, before);
    EXPECT_TRUE(session_.attached());
    EXPECT_EQ(session_.menus(), 2u);
    EXPECT_EQ(model_->view.focused_channel, request.channel_id);
}

// 3f: one ring, and the place in a list, after playback too.
class FocusRing : public AppTest
{
  protected:
    unsigned rings() const
    {
        return ptv::count_focus_rings(frame_.scene) + ptv::count_focus_rings(frame_.overlay);
    }
    // The brightest ring's outline: 1 once it has fully arrived.
    float ring_alpha() const
    {
        float alpha = 0.0f;
        for (const auto *list : {&frame_.scene, &frame_.overlay})
            for (const auto &item : list->instances())
                if (ptv::is_focus_ring(item))
                    alpha = std::max(alpha, item.border_color[3]);
        return alpha;
    }
    // Where they are, for a failure's message.
    std::string where() const
    {
        std::string out;
        for (const auto *list : {&frame_.scene, &frame_.overlay})
            for (const auto &item : list->instances())
                if (ptv::is_focus_ring(item))
                    out += " [" + std::to_string(static_cast<int>(item.rect[0])) + "," +
                           std::to_string(static_cast<int>(item.rect[1])) + " " +
                           std::to_string(static_cast<int>(item.rect[2])) + "x" +
                           std::to_string(static_cast<int>(item.rect[3])) + "]";
        return out;
    }
    // The memory's key for the list on screen: source, group, category.
    std::string row() const
    {
        return std::to_string(model_->selected_source_id()) + "/" +
               std::to_string(static_cast<int>(model_->group())) + "/" +
               model_->provider_category();
    }
    int offset() const
    {
        const ptv::FocusSpot *spot = session_.focus.find("live", row());
        return spot ? spot->offset : -1;
    }
    // The player starts and stops: the App goes, the session stays.
    void play_and_return()
    {
        press(Action::confirm);
        ptv::PlayRequest request;
        ASSERT_TRUE(model_->take_play_request(&request));
        make_app();
        idle(30);
    }
};

TEST_F(FocusRing, ExactlyOneRingPerFrame)
{
    // Every tab with its screen focused, then with the tab bar focused. A favorite keeps the
    // Favorites tab from its empty state, which has nothing to focus (3i2).
    model_->toggle_favorite(model_->visible(3));
    for (int tab = 0; tab < 6; ++tab)
    {
        model_->view.tab = tab;
        make_app();
        idle(40);
        EXPECT_EQ(rings(), 1u) << "tab " << tab << where();
        for (int i = 0; i < 6 && !app_->tabs_focused(); ++i)
            move(Direction::up);
        idle(40);
        ASSERT_TRUE(app_->tabs_focused()) << "tab " << tab;
        EXPECT_EQ(rings(), 1u) << "tab bar over tab " << tab << where();
    }
    // A source's menu takes the ring from the list beside it.
    model_->view.tab = 4;
    make_app();
    idle(40);
    press(Action::north);
    idle(40);
    EXPECT_EQ(rings(), 1u) << "source menu" << where();
    // The search drawer over Live TV keeps the one ring for itself.
    model_->view.tab = 1;
    make_app();
    press(Action::north);
    idle(40);
    ASSERT_TRUE(app_->searching());
    EXPECT_EQ(rings(), 1u) << "search" << where();
    // The library and the guide hold the ring; an update offer over either takes it.
    press(Action::back);
    ASSERT_FALSE(app_->searching());
    for (const Action sheet : {Action::touch, Action::r3})
    {
        make_app();
        press(sheet, 40);
        ASSERT_TRUE(sheet == Action::touch ? app_->library_open() : app_->guide_open());
        EXPECT_FALSE(app_->screen_focused());
        EXPECT_TRUE(app_->sheet_focused());
        EXPECT_EQ(rings(), 1u) << "sheet " << static_cast<int>(sheet) << where();
        host::offer_update(newer_version());
        idle(40);
        ASSERT_EQ(app_->update_sheet().stage(), Stage::offer);
        EXPECT_FALSE(app_->sheet_focused());
        EXPECT_EQ(rings(), 1u) << "update offer over sheet " << static_cast<int>(sheet) << where();
        press(Action::back);
    }
    // The guide's Scheduled programmes holds the ring alone, on its job, not beside a
    // programme.
    {
        const auto now = static_cast<std::int64_t>(ptv::platform::unix_time());
        ptv::Programme later;
        later.start = now + 3600;
        later.end = now + 7200;
        later.title = "Later";
        ASSERT_TRUE(model_->schedule_programme(model_->visible(0), later, false));
    }
    make_app();
    press(Action::r3, 40);
    ASSERT_TRUE(app_->guide_open());
    press(Action::menu);
    for (int i = 0; i < 4 && app_->guide_sheet().action_row() != 2; ++i)
        move(Direction::down);
    press(Action::confirm, 40);
    ASSERT_TRUE(app_->guide_sheet().in_jobs());
    EXPECT_EQ(rings(), 1u) << "scheduled programmes" << where();
    press(Action::back, 40); // up one level: Programme actions, on Scheduled programmes
    EXPECT_TRUE(app_->guide_open());
    EXPECT_TRUE(app_->guide_sheet().in_actions());
    EXPECT_EQ(app_->guide_sheet().action_row(), 2u);
    EXPECT_EQ(rings(), 1u) << "programme actions" << where();
    // On demand's Filter and sort panel: its row's ring, none on the poster behind.
    model_->view.tab = 2;
    make_app();
    press(Action::confirm, 40);
    press(Action::r3, 40);
    EXPECT_EQ(rings(), 1u) << "filter and sort" << where();
    // The search drawer with a list open: the list's ring, not the field's too.
    model_->view.tab = 1;
    make_app();
    press(Action::north, 40);
    ASSERT_TRUE(app_->searching());
    move(Direction::down);
    press(Action::confirm, 40);
    EXPECT_EQ(rings(), 1u) << "search with a list open" << where();
    press(Action::back, 40);
    press(Action::back, 40);
    // The letters: the ring goes round the plate, off the tile.
    use_playlist(lettered_playlist()); // more than one letter: the jump opens
    for (int i = 0; i < 6 && !app_->on_letters(); ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    EXPECT_EQ(rings(), 1u) << "letters" << where();
    // The chips.
    make_app();
    move(Direction::up);
    ASSERT_FALSE(app_->tabs_focused());
    EXPECT_EQ(rings(), 1u) << "chips" << where();
    // Reduce motion: the same one ring.
    ptv::Settings settings;
    settings.reduced_motion = true;
    app_.reset();
    app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
    idle(2);
    EXPECT_EQ(rings(), 1u) << "reduce motion" << where();
}

TEST_F(FocusRing, APressCutsThePopAndABlockedArrowStartsNone)
{
    move(Direction::right, 0);
    ASSERT_TRUE(app_->focus_pop().running());
    press(Action::touch, 0); // any press, here the one that opens the library
    EXPECT_FALSE(app_->focus_pop().running());
    press(Action::back);
    // Against the left edge: the refusal cue, and the ring stays where it is, still.
    move(Direction::left);
    ASSERT_EQ(position(), 0);
    move(Direction::left, 0);
    ASSERT_FALSE(feedback_.cues.empty());
    EXPECT_EQ(feedback_.cues.back().cue, hui::audio::Cue::error);
    EXPECT_FALSE(app_->focus_pop().running());
    EXPECT_EQ(app_->focus_pop().value(), 1.0f);
}

TEST_F(FocusRing, ReduceMotionStopsThePop)
{
    ptv::Settings settings;
    settings.reduced_motion = true;
    app_.reset();
    app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
    idle(30);
    move(Direction::right, 0);
    ASSERT_EQ(position(), 1);
    EXPECT_FALSE(app_->focus_pop().running());
    EXPECT_EQ(app_->focus_pop().value(), 1.0f);
}

TEST_F(FocusRing, ARefreshThatDropsTheChannelLandsOnItsNeighbour)
{
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    ASSERT_EQ(position(), 4);
    const std::string name(model_->channel(model_->visible(4)).name);
    const std::string next(model_->channel(model_->visible(5)).id);
    // The same list without the focused channel, read again under the open App.
    std::string text = playlist_text();
    const auto at = text.find("," + name + "\n");
    ASSERT_NE(at, std::string::npos);
    const auto start = text.rfind("#EXTINF", at);
    const auto end = text.find('\n', text.find('\n', at) + 1);
    text.erase(start, end + 1 - start);
    std::ofstream(playlist_) << text;
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    idle(30);
    ASSERT_EQ(model_->visible_count(), 59u);
    EXPECT_EQ(model_->view.focused_channel, next);
    EXPECT_EQ(position(), 4);
}

TEST_F(FocusRing, AListEmptiedAndFilledAgainKeepsItsPlace)
{
    move(Direction::down);
    move(Direction::right);
    move(Direction::right);
    const std::string item = model_->view.focused_channel;
    const int place = position();
    ASSERT_GT(place, 0);
    model_->set_query("nothing is called this");
    idle(30);
    ASSERT_EQ(model_->visible_count(), 0u);
    model_->set_query("");
    idle(30);
    EXPECT_EQ(model_->view.focused_channel, item);
    EXPECT_EQ(position(), place);
}

TEST_F(FocusRing, ReduceMotionSettlesTheTabRingAtOnce)
{
    ptv::Settings settings;
    settings.reduced_motion = true;
    app_.reset();
    app_ = std::make_unique<ptv::App>(*model_, session_, font_set().fonts, 7u, settings, "test");
    idle(30);
    const float settled = ring_alpha();
    ASSERT_GT(settled, 0.5f);
    move(Direction::up, 0);
    move(Direction::up, 0);
    ASSERT_TRUE(app_->tabs_focused());
    EXPECT_EQ(rings(), 1u) << where();
    const float arrived = ring_alpha(); // the frame it arrives: no fade
    idle(40);
    EXPECT_NEAR(arrived, ring_alpha(), 0.01f);
    move(Direction::down, 0);
    move(Direction::down, 0);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(rings(), 1u) << where();
    EXPECT_NEAR(ring_alpha(), settled, 0.01f);
}

TEST_F(FocusRing, BackFromACategoryKeepsTheChip)
{
    // A category's grid: Back goes to its chip, then the tab bar; the chip stays chosen.
    move(Direction::up); // the chips
    move(Direction::right);
    move(Direction::right);
    const std::string chip = row();
    const auto count = model_->visible_count();
    move(Direction::down);
    move(Direction::right);
    const int place = position();
    press(Action::back);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(row(), chip);
    EXPECT_EQ(model_->visible_count(), count);
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_EQ(row(), chip);
    // Back on the tab bar does nothing.
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_EQ(app_->tab(), 1);
    EXPECT_EQ(row(), chip);
    move(Direction::down);
    move(Direction::down);
    EXPECT_EQ(row(), chip);
    EXPECT_EQ(position(), place);
}

TEST_F(FocusRing, DeepInAllBackGoesToTheChipsAndDownReturns)
{
    for (int i = 0; i < 4; ++i)
        move(Direction::down);
    move(Direction::right);
    const int deep = position();
    const int view = offset();
    ASSERT_GT(deep, 10);
    press(Action::back);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(position(), deep);
    move(Direction::down);
    EXPECT_EQ(position(), deep);
    EXPECT_EQ(offset(), view);
}

TEST_F(FocusRing, BackOnOtherTabsGoesToTheirTabBar)
{
    model_->toggle_favorite(model_->visible(3));
    for (const int tab : {3, 4, 5})
    {
        model_->view.tab = tab;
        make_app();
        ASSERT_FALSE(app_->tabs_focused()) << tab;
        press(Action::back);
        EXPECT_EQ(app_->tab(), tab);
        EXPECT_TRUE(app_->tabs_focused()) << tab;
        press(Action::back);
        EXPECT_EQ(app_->tab(), tab);
        EXPECT_TRUE(app_->tabs_focused()) << tab;
    }
}

TEST_F(FocusRing, NothingToFocusKeepsTheTabBar)
{
    // About, and Favorites with none: Down stays on the tab bar, and Cross does nothing.
    for (const int tab : {6, 3})
    {
        model_->view.tab = tab;
        make_app();
        EXPECT_TRUE(app_->tabs_focused()) << tab;
        move(Direction::down);
        EXPECT_TRUE(app_->tabs_focused()) << tab;
        press(Action::confirm);
        EXPECT_TRUE(app_->tabs_focused()) << tab;
        EXPECT_EQ(app_->tab(), tab);
        EXPECT_EQ(rings(), 1u) << tab << where();
    }
}

TEST_F(FocusRing, EachTabKeepsItsOwnChannel)
{
    model_->toggle_favorite(model_->visible(20));
    model_->toggle_favorite(model_->visible(30));
    move(Direction::down);
    move(Direction::right);
    const std::string live = model_->view.focused_channel;
    press(Action::page_next); // On demand
    press(Action::page_next); // Favorites
    ASSERT_EQ(app_->tab(), 3);
    move(Direction::right);
    const std::string favorite = model_->view.focused_channel;
    ASSERT_NE(favorite, live);
    press(Action::page_prev);
    press(Action::page_prev);
    ASSERT_EQ(app_->tab(), 1);
    EXPECT_EQ(model_->view.focused_channel, live);
    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(model_->view.focused_channel, favorite);
}

TEST_F(FocusRing, ARefreshThatAddsChannelsAboveKeepsTheRowOnScreen)
{
    for (int i = 0; i < 3; ++i)
        move(Direction::down);
    move(Direction::up);
    const std::string item = model_->view.focused_channel;
    const int view = offset();
    std::string text = playlist_text();
    std::string extra;
    for (int i = 0; i < 12; ++i)
        extra += "#EXTINF:-1,AAA Added " + std::to_string(10 + i) +
                 "\nhttps://streams.example.invalid/added" + std::to_string(i) + "/index.m3u8\n";
    text.insert(text.find('\n') + 1, extra);
    std::ofstream(playlist_) << text;
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    idle(30);
    ASSERT_EQ(model_->visible_count(), 72u);
    EXPECT_EQ(model_->view.focused_channel, item);
    EXPECT_EQ(offset(), view);
}

TEST_F(FocusRing, HomeKeepsItsColumnAfterPlayback)
{
    for (const unsigned i : {5u, 6u, 7u})
        model_->toggle_favorite(model_->visible(i));
    model_->view.tab = 0;
    make_app();
    ASSERT_EQ(app_->tab(), 0);
    const auto play = [&]
    {
        press(Action::confirm, 120);
        ptv::PlayRequest request;
        EXPECT_TRUE(model_->take_play_request(&request));
        return request.channel_id;
    };
    move(Direction::right); // Favorites
    move(Direction::down);  // the second
    const std::string second = play();
    make_app();
    // Back in the Favorites column, on the second: Down reaches the third, which Continue
    // watching (holding only the second) has not.
    move(Direction::down);
    const std::string third = play();
    EXPECT_NE(third, second);
}

TEST_F(FocusRing, ClearingASearchReturnsToTheOldPlace)
{
    move(Direction::down);
    move(Direction::right);
    move(Direction::right);
    const std::string item = model_->view.focused_channel;
    const int place = position();
    ASSERT_GT(place, 0);
    model_->set_query("Channel 4");
    idle(30);
    ASSERT_GT(model_->visible_count(), 1u);
    EXPECT_EQ(position(), 0); // a search opens at its first result
    move(Direction::right);
    ASSERT_NE(model_->view.focused_channel, item);
    press(Action::back); // clears it
    ASSERT_TRUE(model_->query().empty());
    EXPECT_EQ(model_->view.focused_channel, item);
    EXPECT_EQ(position(), place);
}

TEST_F(FocusRing, HomesFavoritesFollowAStarGivenInLiveTv)
{
    model_->view.tab = 0;
    make_app();
    ASSERT_EQ(app_->tab(), 0);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 1);
    move(Direction::right);
    const std::string starred = model_->view.focused_channel;
    press(Action::west);
    ASSERT_TRUE(model_->is_favorite(model_->channel(model_->visible(1))));
    press(Action::page_prev);
    ASSERT_EQ(app_->tab(), 0);
    move(Direction::right); // the Favorites column
    press(Action::confirm, 120);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, starred);
}

TEST_F(FocusRing, FavoritesEmptiedByASearchLeaveTheTabBarAndBackClearsIt)
{
    model_->toggle_favorite(model_->visible(3));
    model_->set_query("nothing is called this");
    idle(30);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 3);
    ASSERT_EQ(model_->visible_count(), 0u);
    EXPECT_TRUE(app_->tabs_focused()); // nothing on the screen to hold the ring
    EXPECT_EQ(rings(), 1u) << where();
    press(Action::back);
    EXPECT_TRUE(model_->query().empty());
    EXPECT_EQ(model_->visible_count(), 1u);
    EXPECT_FALSE(app_->tabs_focused());
}

TEST_F(FocusRing, ChoosingForMultiviewIsNeverForcedOntoTheTabBar)
{
    host::set_preview(true);
    app_->configure_preview([](unsigned old, const ptv::ImagePixels &) { return old ? old : 91u; },
                            [](unsigned) {});
    press(Action::l3);           // multiview
    press(Action::west);         // choose a channel for a tile
    press(Action::page_next, 0); // choosing turns between Live TV and an empty Favorites
    for (int i = 0; i < 10; ++i)
    {
        idle(1);
        ASSERT_EQ(app_->tab(), 3);
        EXPECT_FALSE(app_->tabs_focused()) << "frame " << i;
    }
    press(Action::back);
    app_->stop_preview();
    host::set_preview(false);
}

TEST_F(FocusRing, AnEmptyAllListLeavesTheRingOnTheChips)
{
    for (const auto &facet : model_->provider_categories())
        model_->hide_category(facet.value, true);
    idle(30);
    ASSERT_EQ(model_->visible_count(), 0u);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(rings(), 1u) << where();
}

TEST_F(FocusRing, HomeKeepsItsPlacesPerSource)
{
    model_->view.tab = 0;
    make_app();
    move(Direction::right); // Favorites
    const std::string first = std::to_string(model_->selected_source_id());
    const ptv::FocusSpot *column = session_.focus.find("home", first + "/column");
    ASSERT_NE(column, nullptr);
    EXPECT_EQ(column->index, 1);
    const auto other = add_test_playlist(0);
    ASSERT_GT(other, 0);
    make_app();
    move(Direction::down);
    // The new source's Home opened at its first column and wrote its own place; the first
    // source's is kept.
    column = session_.focus.find("home", std::to_string(other) + "/column");
    ASSERT_NE(column, nullptr);
    EXPECT_EQ(column->index, 0);
    column = session_.focus.find("home", first + "/column");
    ASSERT_NE(column, nullptr);
    EXPECT_EQ(column->index, 1);
}

TEST_F(FocusRing, TheShareSheetsRingPopsOnAMoveOnly)
{
    for (int i = 0; i < 4; ++i)
        press(Action::page_next);
    settings_row("Share with another console");
    press(Action::confirm);
    ASSERT_TRUE(app_->storage_open());
    EXPECT_EQ(rings(), 1u) << where();
    move(Direction::down, 0);
    EXPECT_TRUE(app_->focus_pop().running());
    idle(30);
    move(Direction::down, 0); // the last choice: refused, no pop
    EXPECT_FALSE(app_->focus_pop().running());
    EXPECT_EQ(rings(), 1u) << where();
    press(Action::back);
}

TEST_F(FocusRing, ASearchOpensAtItsFirstResult)
{
    for (int i = 0; i < 5; ++i)
        move(Direction::down);
    move(Direction::right);
    ASSERT_GT(position(), 20);
    // Neither the remembered place nor its neighbours: the first result.
    model_->set_query("Channel 0");
    idle(30);
    ASSERT_GT(model_->visible_count(), 1u);
    EXPECT_EQ(position(), 0);
    move(Direction::right);
    move(Direction::right);
    ASSERT_EQ(position(), 2);
    model_->set_query("Channel 1");
    idle(30);
    EXPECT_EQ(position(), 0); // a changed search too
}

TEST_F(FocusRing, AHiddenChannelHandsTheFocusToItsNeighbour)
{
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    ASSERT_EQ(position(), 4);
    const std::string next(model_->channel(model_->visible(5)).id);
    ASSERT_TRUE(model_->hide_channel(model_->view.focused_channel, true));
    idle(30);
    EXPECT_EQ(model_->view.focused_channel, next); // not the first: no search changed
    EXPECT_EQ(position(), 4);
}

TEST_F(FocusRing, AnEmptySearchLeavesOneFocus)
{
    // Live TV: a search that matches nothing puts the focus on the chips, where arrows work.
    move(Direction::right);
    model_->set_query("Quillwort Nowhere");
    idle(30);
    ASSERT_EQ(model_->visible_count(), 0u);
    EXPECT_EQ(rings(), 1u) << where();
    EXPECT_FALSE(app_->tabs_focused());
    const auto group = model_->group();
    move(Direction::right);
    EXPECT_NE(model_->group(), group); // the chips answer the arrows
    move(Direction::left);
    EXPECT_EQ(rings(), 1u) << where();
    // Back clears the search; the chips the viewer used keep the focus, over a full list.
    press(Action::back, 30);
    EXPECT_FALSE(model_->narrowed());
    EXPECT_GT(model_->visible_count(), 0u);
    EXPECT_EQ(rings(), 1u) << where();
    move(Direction::down);
    EXPECT_EQ(position(), 1); // the grid, where it was before the search
    EXPECT_EQ(rings(), 1u) << where();
    // A search that matches nothing and is cleared untouched gives the grid its focus back.
    model_->set_query("Quillwort Nowhere");
    idle(30);
    model_->clear_narrowing();
    idle(30);
    EXPECT_EQ(rings(), 1u) << where();
    move(Direction::right);
    EXPECT_EQ(position(), 2);
    // Favorites: no chips there, so the tab bar has the focus, and Back there clears it.
    model_->toggle_favorite(model_->visible(3));
    model_->view.tab = 3;
    make_app();
    ASSERT_FALSE(app_->tabs_focused());
    model_->set_query("Quillwort Nowhere");
    idle(30);
    EXPECT_EQ(rings(), 1u) << where();
    EXPECT_TRUE(app_->tabs_focused());
    press(Action::back, 30);
    EXPECT_FALSE(model_->narrowed());
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(rings(), 1u) << where();
}

TEST_F(FocusRing, TriangleSearchesFromAnEmptyFavoritesList)
{
    model_->view.tab = 3;
    make_app();
    ASSERT_TRUE(app_->tabs_focused());
    press(Action::north, 40);
    EXPECT_TRUE(app_->searching());
    EXPECT_EQ(rings(), 1u) << where(); // the drawer's, not the tab bar's behind it
    press(Action::back, 40);
    ASSERT_FALSE(app_->searching());
    // After an arrow too.
    move(Direction::down);
    ASSERT_TRUE(app_->tabs_focused());
    press(Action::north, 40);
    EXPECT_TRUE(app_->searching());
    press(Action::back, 40);
    // And with the tab reached by the arrows along the tab bar.
    model_->view.tab = 1;
    make_app();
    move(Direction::up);
    move(Direction::up);
    ASSERT_TRUE(app_->tabs_focused());
    move(Direction::right);
    move(Direction::right);
    ASSERT_EQ(app_->tab(), 3);
    press(Action::north, 40);
    EXPECT_TRUE(app_->searching());
}

TEST_F(FocusRing, LiveTvsCategoryLeavesFavoritesAlone)
{
    const std::string kind(model_->channel(model_->visible(3)).group_title);
    std::string other;
    for (const auto &facet : model_->provider_categories())
        if (facet.value != kind)
            other = facet.value;
    ASSERT_FALSE(other.empty());
    model_->toggle_favorite(model_->visible(3));
    // A category holding none of the favorites: Favorites still lists them all, unsearched.
    model_->set_provider_category(other);
    idle(30);
    const auto live = model_->visible_count();
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 3);
    EXPECT_EQ(model_->visible_count(), 1u);
    EXPECT_FALSE(model_->filtering());
    EXPECT_FALSE(app_->tabs_focused());
    press(Action::page_prev);
    press(Action::page_prev);
    ASSERT_EQ(app_->tab(), 1);
    EXPECT_EQ(model_->provider_category(), other); // Live TV keeps its chip
    EXPECT_EQ(model_->visible_count(), live);
    // A category holding one of two favorites: both, still.
    model_->toggle_favorite(model_->visible(4));
    model_->set_provider_category(kind);
    idle(30);
    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(model_->visible_count(), 2u);
    EXPECT_FALSE(model_->filtering());
}

TEST_F(FocusRing, FavoritesNeitherShowNorClearLiveTvsCategory)
{
    const std::string kind(model_->channel(model_->visible(3)).group_title);
    model_->toggle_favorite(model_->visible(3));
    model_->set_provider_category(kind);
    model_->set_query("Channel");
    idle(30);
    EXPECT_NE(app_->search_summary().find(kind), std::string::npos); // Live TV says it
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 3);
    EXPECT_EQ(app_->search_summary(), "\"Channel\""); // Favorites does not
    // Reset there clears the search and keeps Live TV's chip, as Back does.
    model_->clear_filters();
    idle(30);
    EXPECT_TRUE(model_->query().empty());
    EXPECT_EQ(model_->provider_category(), kind);
    press(Action::page_prev);
    press(Action::page_prev);
    EXPECT_EQ(model_->provider_category(), kind);
    model_->clear_filters(); // in Live TV, Reset clears the chip too
    EXPECT_TRUE(model_->provider_category().empty());
}

TEST_F(FocusRing, AProgrammeOpenedFromSearchInFavoritesClearsLiveTvsCategory)
{
    // A fresh source with one programme, on Channel 03 (Kids).
    app_.reset();
    model_->close();
    model_.reset();
    std::error_code error;
    fs::remove_all(dir_, error);
    host::reset();
    char pattern[] = "/tmp/prosperotv-app-XXXXXX";
    dir_ = mkdtemp(pattern);
    playlist_ = dir_ + "/playlist.m3u";
    std::string text = playlist_text();
    text.replace(0, 7, "#EXTM3U x-tvg-url=\"https://guide.invalid/guide.xml\"");
    std::ofstream(playlist_) << text;
    std::ofstream(dir_ + "/guide.xml")
        << "<?xml version=\"1.0\"?><tv><programme channel=\"c03.xx\" start=\"20261008160000 "
           "+0000\" stop=\"20261008180000 +0000\"><title>Zebra quiz</title></programme></tv>";
    host::set_unix_time(static_cast<std::uint64_t>(ptv::xmltv_time("20261008163000 +0000")));
    host::set_network(true, playlist_);
    host::add_playlist_source(dir_);
    host::set_network_response("https://guide.invalid/guide.xml", dir_ + "/guide.xml");
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    for (int i = 0; i < 600 && (model_->refreshing() || model_->guide_refreshing()); ++i)
    {
        model_->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    model_->take_notices();
    model_->view.tab = 1;
    make_app();
    const auto found = model_->search_results("zebra");
    ASSERT_FALSE(found.empty());
    ASSERT_EQ(found[0].kind, ptv::Model::SearchResult::Kind::programme);
    model_->toggle_favorite(model_->visible(3));
    model_->set_provider_category("News");
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 3);
    press(Action::north);
    host::set_keyboard_text("zebra");
    ask_search_keyboard();
    move(Direction::left); // the results
    press(Action::confirm);
    ASSERT_TRUE(app_->guide_open());
    EXPECT_TRUE(model_->provider_category().empty()); // so Live TV's list holds the channel
}

TEST_F(FocusRing, ASearchOpensAtItsFirstResultOnTheOtherTabToo)
{
    for (const unsigned i : {3u, 13u, 23u, 33u, 43u})
        model_->toggle_favorite(model_->visible(i));
    model_->set_query("Channel");
    idle(30);
    press(Action::page_next);
    press(Action::page_next);
    ASSERT_EQ(app_->tab(), 3);
    ASSERT_EQ(model_->visible_count(), 5u);
    for (int i = 0; i < 3; ++i)
        move(Direction::right);
    ASSERT_EQ(position(), 3);
    press(Action::page_prev);
    press(Action::page_prev);
    EXPECT_EQ(position(), 0);
    press(Action::page_next);
    press(Action::page_next);
    EXPECT_EQ(position(), 0); // the same search, again on this tab: its first result
}

TEST_F(FocusRing, WithinASearchAHiddenChannelHandsTheFocusToItsNeighbour)
{
    model_->set_query("Channel");
    idle(30);
    ASSERT_GT(model_->visible_count(), 10u);
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    ASSERT_EQ(position(), 4);
    const std::string next(model_->channel(model_->visible(5)).id);
    ASSERT_TRUE(model_->hide_channel(model_->view.focused_channel, true));
    idle(30);
    EXPECT_EQ(model_->view.focused_channel, next); // the same search: its neighbour
    EXPECT_EQ(position(), 4);
}

TEST_F(FocusRing, BackAfterPlaybackKeepsTheChannel)
{
    // The 3a browser review: watch, Back to the menu, Back again: the focus stayed deep.
    move(Direction::down);
    move(Direction::down);
    move(Direction::right);
    move(Direction::right);
    const int deep = position();
    ASSERT_GT(deep, 5);
    play_and_return();
    EXPECT_EQ(position(), deep);
    press(Action::back); // the chips
    EXPECT_EQ(position(), deep);
    press(Action::back);
    EXPECT_EQ(position(), deep);
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::down);
    move(Direction::down);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(position(), deep);
}

TEST_F(FocusRing, FocusMemorySurvivesPlayback)
{
    // A row seen before opens where it was left, after the App was gone.
    move(Direction::down);
    move(Direction::down);
    move(Direction::down);
    move(Direction::up); // the focused row is now the top one in view
    move(Direction::right);
    const int place = position();
    ASSERT_EQ(offset(), 0);
    play_and_return();
    EXPECT_EQ(position(), place);
    EXPECT_EQ(offset(), 0); // as it was, not where a fresh grid would put it
}

TEST_F(FocusRing, EachListKeepsItsOwnPlace)
{
    // Along All's top row, over to another chip and a channel there, and back: All opens
    // where it was left, not at its first channel nor at the other list's.
    for (int i = 0; i < 4; ++i)
        move(Direction::right);
    const int place = position();
    ASSERT_EQ(place, 4);
    const std::string all = row();
    move(Direction::up); // to the chips
    ASSERT_FALSE(app_->tabs_focused());
    move(Direction::right);
    move(Direction::right);
    ASSERT_NE(row(), all);
    move(Direction::down);
    move(Direction::right);
    move(Direction::up);
    move(Direction::left);
    move(Direction::left);
    ASSERT_EQ(row(), all);
    move(Direction::down);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(position(), place);
}

TEST_F(FocusRing, DeepInALargeListAfterPlayback)
{
    constexpr unsigned kChannels = 55000;
    use_playlist(large_list::playlist(kChannels));
    ASSERT_EQ(model_->visible_count(), kChannels);
    app_.reset();
    model_->view.focused_channel = model_->channel(model_->visible(41005)).id;
    session_.focus.clear(); // a launch: the view's channel seeds the list
    make_app();
    ASSERT_EQ(position(), 41005);
    ASSERT_EQ(offset(), 1); // a fresh grid shows it at the bottom of the view
    move(Direction::up);
    ASSERT_EQ(position(), 41000);
    ASSERT_EQ(offset(), 0);
    const std::string item = model_->view.focused_channel;
    play_and_return();
    EXPECT_EQ(model_->view.focused_channel, item);
    EXPECT_EQ(position(), 41000);
    EXPECT_EQ(offset(), 0);
}

TEST_F(UiSession, ContextFlagsFollowTheSettings)
{
    ptv::Settings settings;
    settings.reduced_motion = true;
    ptv::UiSession other;
    ptv::Shared shared(*model_, other, font_set().fonts, settings);
    EXPECT_TRUE(shared.reduce_motion);
    EXPECT_FALSE(shared.larger_text);
    settings.reduced_motion = false;
    settings.larger_text = true;
    shared.set_settings(settings);
    EXPECT_FALSE(shared.reduce_motion);
    EXPECT_TRUE(shared.larger_text);
    EXPECT_FALSE(other.attached());
}

TEST_F(AppTest, ScheduledProgramsShowHowEachEnded)
{
    reopen(
        [&]
        {
            ptv::ProgrammeJobs jobs;
            ASSERT_TRUE(jobs.open(dir_ + "/prosperotv-programmes.sqlite3"));
            for (const auto &[title, state] :
                 {std::pair{"Morning film", 2}, std::pair{"Evening film", 3}})
            {
                ptv::ProgrammeJob job;
                job.source = 1;
                job.channel = "one";
                job.title = title;
                job.start = 1000 * state;
                job.end = job.start + 100;
                ASSERT_TRUE(jobs.save(job));
                ASSERT_TRUE(jobs.finish(job.id, state, ""));
            }
        });
    ASSERT_EQ(model_->programme_jobs().size(), 2u);
    ptv::Shared shared(*model_, session_, font_set().fonts, {});
    ptv::GuideSheet sheet(shared);
    sheet.open(model_->channel(0).id, feedback_);
    hui::InputFrame input;
    input.pressed = hui::action_bit(Action::menu);
    sheet.handle(input, feedback_);
    input = {};
    input.nav = Direction::down;
    for (int i = 0; i < 4 && sheet.action_row() != 2; ++i)
        sheet.handle(input, feedback_); // a row without a programme has its two actions off
    ASSERT_EQ(sheet.action_row(), 2u);
    input = {};
    input.pressed = hui::action_bit(Action::confirm);
    sheet.handle(input, feedback_);
    ASSERT_TRUE(sheet.in_jobs());
    hui::gfx::DrawList list;
    hui::ui::Canvas canvas{list, font_set().fonts, 0, 0};
    sheet.draw(canvas);
    const auto &font = font_set().fonts.regular;
    // The name on its row, its state at the end.
    ASSERT_EQ(sheet.menu().items().size(), 2u);
    for (const auto &item : sheet.menu().items())
        EXPECT_TRUE((item.label == "Morning film" && item.value == "Done") ||
                    (item.label == "Evening film" && item.value == "Failed"))
            << item.label << " / " << item.value;
    for (const char *text : {"Morning film", "Done", "Evening film", "Failed"})
        EXPECT_TRUE(drawn(list, font, text)) << text;
}

TEST_F(AppTest, AnAccountsConnectionLimitTellsNoneFromUnknown)
{
    // Below 0 the provider gave no number; 0 is its "no limit".
    for (const auto &[limit, words] :
         {std::pair{-1, "Not supplied"}, std::pair{0, "No limit reported"}, std::pair{2, "2"}})
    {
        reopen(
            [&]
            {
                ptv::Library library;
                ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
                ptv::SavedSource source{40,    2,        "Account", "https://provider.invalid",
                                        "one", "secret", {},        ptv::RefreshSchedule::manual};
                ASSERT_TRUE(library.save_source(&source));
                ASSERT_TRUE(library.save_account_info(source.id, {4000000000, limit, 1800000000}));
            });
        ptv::Shared shared(*model_, session_, font_set().fonts, {});
        ptv::SourcesScreen screen(shared);
        for (int i = 0; i < 60; ++i)
            screen.update(kDt);
        hui::gfx::DrawList list;
        hui::ui::Canvas canvas{list, font_set().fonts, 0, 0};
        screen.draw(canvas);
        EXPECT_TRUE(
            drawn(list, font_set().fonts.regular, "Connection limit: " + std::string(words)))
            << limit;
    }
}

TEST_F(AppTest, TheShareSummaryCountsTheUsbPlaylistsLeftOut)
{
    reopen(
        [&]
        {
            ptv::Library library;
            ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
            for (const std::int64_t id : {40, 41})
            {
                ptv::SavedSource source{
                    id, 1,  "Drive list", "/mnt/usb0/list" + std::to_string(id) + ".m3u",
                    {}, {}, {},           ptv::RefreshSchedule::manual};
                ASSERT_TRUE(library.save_source(&source));
            }
        });
    ptv::Shared shared(*model_, session_, font_set().fonts, {});
    ptv::TextInput keys(*model_);
    ptv::ShareSheet sheet(shared, keys);
    sheet.open("192.0.2.1");
    hui::InputFrame input;
    input.pressed = hui::action_bit(Action::confirm);
    sheet.handle(input, feedback_); // Send
    hui::gfx::DrawList list;
    hui::ui::Canvas canvas{list, font_set().fonts, 0, 0};
    sheet.draw(canvas);
    const auto &font = font_set().fonts.regular;
    EXPECT_TRUE(drawn(list, font, "1 network source · 0 favorites"));
    EXPECT_TRUE(drawn(list, font, "2 USB playlists skipped (not portable)."));
}

// 3m: the art is the session's. ~App lets its jobs go and releases its textures without
// waiting, and keeps the pixels in view: the next App shows them without a download.
TEST_F(AppTest, ArtComesBackAfterPlaybackWithoutADownload)
{
    std::vector<std::uint8_t> pixels(8 * 8 * 4, 200), bytes(4096);
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    png.width = png.height = 8;
    png.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = bytes.size();
    ASSERT_NE(png_image_write_to_memory(&png, bytes.data(), &size, 0, pixels.data(), 0, nullptr),
              0);
    png_image_free(&png);
    const auto logo = dir_ + "/logo.png";
    std::ofstream(logo, std::ios::binary)
        .write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(size));
    std::string text = "#EXTM3U\n";
    for (int i = 0; i < 4; ++i)
    {
        const auto url = "https://logos.example.invalid/c" + std::to_string(i) + ".png";
        host::set_network_response(url, logo);
        text += "#EXTINF:-1 tvg-logo=\"" + url + "\",Channel " + std::to_string(i) +
                "\nhttps://streams.example.invalid/c" + std::to_string(i) + "/index.m3u8\n";
    }
    use_playlist(text);
    // Shared: an early return leaves them to the fixture's ~App.
    const auto counts = std::make_shared<std::pair<unsigned, unsigned>>();
    unsigned &uploads = counts->first, &released = counts->second;
    const auto resume = [&]
    {
        app_->resume_art([counts](const ptv::ImagePixels &) { return ++counts->first; },
                         [counts](std::uint32_t) { ++counts->second; });
    };
    const auto until = [&](const std::function<bool()> &done)
    {
        for (int i = 0; i < 2000 && !done(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return done();
    };
    const auto art_alive = [&]
    {
        return model_->jobs().view().stopping(ptv::jobs::JobClass::art) +
               model_->jobs().view().running(ptv::jobs::JobClass::art);
    };
    // A player start with a download in flight.
    const auto held = host::hold({"ptv-art", "network.transfer"});
    resume();
    ASSERT_TRUE(until([&] { return uploads >= 3 && host::held(held); }));
    const auto from = std::chrono::steady_clock::now();
    app_.reset();
    EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::milliseconds(500));
    EXPECT_TRUE(host::held(held));
    EXPECT_EQ(released, uploads);
    EXPECT_GT(session_.art.kept_bytes(), 0u);
    host::release(held);
    // Back from it: every logo, the one let go included.
    make_app();
    resume();
    ASSERT_TRUE(until([&] { return uploads - released == 4 && art_alive() == 0; }));
    const auto fetched = host::art_connections().urls.size();
    EXPECT_EQ(fetched, 4u);
    // Once more: the four come back at two a frame, with nothing fetched.
    app_.reset();
    EXPECT_EQ(session_.art.kept_bytes(), 4u * 8 * 8 * 4);
    make_app();
    const auto before = uploads;
    resume();
    idle(2);
    EXPECT_EQ(uploads - before, 4u);
    EXPECT_EQ(host::art_connections().urls.size(), fetched);
}

// ---- the source forms (FormFlow): the App's keyboard, and the sheet a draft resumes on ----

using FormFlow = AppTest;

namespace
{
// The keyboard's open request, or a failure.
host::KeyboardPrompt open_prompt()
{
    host::KeyboardPrompt prompt{};
    EXPECT_TRUE(host::keyboard_prompt(&prompt));
    return prompt;
}

const ptv::SavedSource *last_of_kind(const ptv::Model &model, int kind)
{
    const ptv::SavedSource *found = nullptr;
    for (const auto &source : model.saved_sources())
        if (source.kind == kind)
            found = &source;
    return found;
}
} // namespace

TEST_F(FormFlow, XtreamAsksServerUserPasswordInOrder)
{
    const auto answer = [&](const char *title, const char *text)
    {
        EXPECT_EQ(open_prompt().title, title);
        host::set_keyboard_text(text);
        idle(2);
    };
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    // A refused step is asked again with what was typed, saying what to fix.
    answer("Xtream server (1 of 3)", "form.example.invalid:8080");
    EXPECT_EQ(model_->form().error(), ptv::NoticeCode::field_needs_scheme);
    EXPECT_EQ(open_prompt().initial, "form.example.invalid:8080");
    answer("Server: Start with http:// or https://", "http://form example.invalid");
    EXPECT_EQ(model_->form().error(), ptv::NoticeCode::field_bad_address);
    answer("Server: Check the address for typos", "http://form.example.invalid:8080");
    answer("Xtream user name (2 of 3)", "");
    EXPECT_EQ(model_->form().error(), ptv::NoticeCode::field_needs_user);
    answer("User name: Enter a user name", "viewer");
    EXPECT_FALSE(model_->form().error());
    EXPECT_TRUE(open_prompt().password);
    answer("Xtream password (3 of 3)", "secret");
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::xtream));
    const auto *saved = last_of_kind(*model_, 2);
    ASSERT_NE(saved, nullptr);
    EXPECT_NE(saved->url.find("form.example.invalid"), std::string::npos);
    EXPECT_EQ(saved->username, "viewer");
    EXPECT_EQ(saved->password, "secret");
}

TEST_F(FormFlow, BackKeepsADraftCancelDropsIt)
{
    // Untouched, a form leaves nothing.
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    press(Action::back);
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::xtream));

    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    host::set_keyboard_text("http://draft.example.invalid:8080");
    idle(2);
    host::set_keyboard_text("viewer");
    idle(2);
    ASSERT_EQ(open_prompt().title, "Xtream password (3 of 3)");

    // Back on the keyboard leaves at once, with a draft, and shows nothing.
    press(Action::back);
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(app_->form_sheet().is_open());
    EXPECT_FALSE(app_->text_pending());
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::xtream));
    EXPECT_EQ(model_->form().draft(ptv::FormKind::xtream)->step, 2u);

    // The same form again: what is kept, then Type goes on where it was left.
    cues_ = 0;
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    const auto &sheet = app_->form_sheet();
    ASSERT_TRUE(sheet.is_open());
    EXPECT_FALSE(app_->text_pending());
    EXPECT_EQ(sheet.title(), "Xtream password (3 of 3)");
    ASSERT_EQ(sheet.rows().size(), 2u);
    EXPECT_EQ(sheet.rows()[0].label, "Xtream server (1 of 3)");
    EXPECT_EQ(sheet.rows()[0].value, "http://draft.example.invalid:8080"); // redact_address()
    EXPECT_EQ(sheet.rows()[1].value, "viewer");
    EXPECT_EQ(sheet.focus(), 2); // Type
    EXPECT_GT(cues_, 0);
    press(Action::confirm);
    EXPECT_FALSE(sheet.is_open());
    EXPECT_EQ(open_prompt().title, "Xtream password (3 of 3)");
    EXPECT_EQ(model_->form().value(1), "viewer");

    // Back again keeps it; Cancel, on the sheet, throws it away.
    press(Action::back);
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::xtream));
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    ASSERT_TRUE(sheet.is_open());
    move(Direction::right);
    EXPECT_EQ(sheet.focus(), 3);
    press(Action::confirm);
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::xtream));
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    EXPECT_FALSE(sheet.is_open());
    const auto fresh = open_prompt();
    EXPECT_EQ(fresh.title, "Xtream server (1 of 3)");
    EXPECT_TRUE(fresh.initial.empty());
    press(Action::back);
}

TEST_F(FormFlow, AKeptValueIsAskedAgainToFixIt)
{
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    host::set_keyboard_text("http://typo.example.invalid:8080");
    idle(2);
    host::set_keyboard_text("viewer");
    idle(2);
    press(Action::back);
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    const auto &sheet = app_->form_sheet();
    ASSERT_TRUE(sheet.is_open());
    move(Direction::up);
    move(Direction::up);
    EXPECT_EQ(sheet.focus(), 0);
    press(Action::confirm);
    const auto asked = open_prompt();
    EXPECT_EQ(asked.title, "Xtream server (1 of 3)");
    EXPECT_EQ(asked.initial, "http://typo.example.invalid:8080");
    host::set_keyboard_text("http://fixed.example.invalid:8080");
    idle(2);
    // Back on the sheet, with the fixed value; Type goes on at the password.
    ASSERT_TRUE(sheet.is_open());
    EXPECT_NE(sheet.rows()[0].value.find("fixed.example.invalid"), std::string::npos);
    EXPECT_EQ(sheet.focus(), 2);
    press(Action::confirm);
    EXPECT_EQ(open_prompt().title, "Xtream password (3 of 3)");
    host::set_keyboard_text("secret");
    idle(2);
    const auto *saved = last_of_kind(*model_, 2);
    ASSERT_NE(saved, nullptr);
    EXPECT_NE(saved->url.find("fixed.example.invalid"), std::string::npos);
}

TEST_F(FormFlow, NothingShowsBetweenSteps)
{
    hui::InputFrame input;
    input.connected = true;
    const auto watch = [&](int frames)
    {
        for (int i = 0; i < frames; ++i)
        {
            frame(input);
            EXPECT_FALSE(app_->form_sheet().is_open());
            for (const auto &cue : feedback_.cues)
                EXPECT_NE(cue.cue, hui::audio::Cue::open);
        }
    };
    model_->add_source(iptv::SourceKind::Tvheadend);
    watch(3);
    for (const char *text : {"not an address", "http://192.0.2.20:9981", "viewer", "secret"})
    {
        ASSERT_TRUE(app_->text_pending());
        host::set_keyboard_text(text);
        watch(3);
    }
    EXPECT_FALSE(model_->form().open());
    ASSERT_NE(last_of_kind(*model_, 5), nullptr);
}

TEST_F(FormFlow, ARefusedHeaderKeepsTheSavedOnes)
{
    const auto answer = [&](const char *title, const char *text)
    {
        EXPECT_EQ(open_prompt().title, title);
        host::set_keyboard_text(text);
        idle(2);
    };
    ASSERT_TRUE(model_->edit_source_http(2));
    idle(2);
    answer("Source user agent (1 of 3)", "");
    answer("Source referrer (2 of 3)", "");
    answer("Custom HTTP header", "X-Token: kept");
    answer("Custom HTTP header", "");
    EXPECT_FALSE(model_->form().open());
    EXPECT_EQ(model_->saved_source(2)->extra_headers, "X-Token: kept");

    ASSERT_TRUE(model_->edit_source_http(2));
    idle(2);
    answer("Source user agent (1 of 3)", "");
    answer("Source referrer (2 of 3)", "");
    answer("Custom HTTP header", "not a header");
    EXPECT_EQ(open_prompt().title, "Header: Write it as Name: value");
    EXPECT_EQ(open_prompt().initial, "not a header"); // offered again until Back
    press(Action::back);
    const auto &draft = model_->form().draft(ptv::FormKind::http);
    ASSERT_TRUE(draft);
    EXPECT_EQ(draft->values[2], "X-Token: kept");
    EXPECT_EQ(draft->error, ptv::NoticeCode::field_bad_header);

    // The reason is kept across Back and the resume.
    ASSERT_TRUE(model_->edit_source_http(2));
    idle(2);
    const auto &sheet = app_->form_sheet();
    ASSERT_TRUE(sheet.is_open());
    EXPECT_EQ(sheet.title(), "Custom HTTP header");
    EXPECT_EQ(sheet.error(), "Write it as Name: value");
    // 3i1: it is the step's field message, drawn under the field.
    const auto message = app_->messages().field(ptv::FieldId::form_step);
    ASSERT_TRUE(message);
    EXPECT_EQ(message->text, "Write it as Name: value");
    EXPECT_TRUE(drawn(frame_.overlay, font_set().fonts.regular, "Write it as Name: value"));
    press(Action::confirm);
    answer("Header: Write it as Name: value", "X-Other: 1");
    answer("Custom HTTP header", "");
    EXPECT_FALSE(model_->form().open());
    EXPECT_EQ(model_->saved_source(2)->extra_headers, "X-Token: kept\nX-Other: 1");
}

TEST_F(FormFlow, APasswordIsNeverInADraft)
{
    static std::vector<std::string> wiped;
    wiped.clear();
    ptv::watch_wipes([](const std::string &text) { wiped.push_back(text); });
    {
        ptv::FormFlow flow;
        flow.set_profile("profile");
        // A saved password is never handed to the form.
        flow.start(ptv::FormKind::tvheadend, 7, {"http://192.0.2.20:9981", "viewer", "saved-pw"});
        EXPECT_TRUE(flow.value(2).empty());
        ASSERT_TRUE(flow.next("http://192.0.2.20:9981"));
        ASSERT_TRUE(flow.next("viewer"));
        ASSERT_EQ(flow.field(), ptv::TextField::tv_password);
        // A refused password is not offered again.
        flow.refuse("typed-pw", ptv::NoticeCode::field_needs_password);
        EXPECT_TRUE(flow.request().password);
        EXPECT_TRUE(flow.request().initial.empty());
        // An answered one that could not be saved goes with Back.
        EXPECT_FALSE(flow.next("answered-pw"));
        flow.leave();
        ASSERT_TRUE(flow.draft(ptv::FormKind::tvheadend));
        EXPECT_EQ(flow.draft(ptv::FormKind::tvheadend)->step, 2u);
        EXPECT_EQ(flow.draft(ptv::FormKind::tvheadend)->values[1], "viewer");
        EXPECT_TRUE(flow.draft(ptv::FormKind::tvheadend)->values[2].empty());
        // A save refused at the address goes back there, the password asked again.
        flow.start(ptv::FormKind::tvheadend, 7, {});
        flow.resume();
        EXPECT_FALSE(flow.next("second-pw"));
        flow.refuse_at(0, ptv::NoticeCode::field_check_details);
        EXPECT_EQ(flow.step(), 0u);
        EXPECT_TRUE(flow.value(2).empty());
        // Cancel wipes what was kept, user names too.
        flow.cancel();
    }
    ptv::watch_wipes(nullptr);
    for (const char *secret : {"saved-pw", "typed-pw", "answered-pw", "second-pw"})
        EXPECT_NE(std::ranges::find(wiped, secret), wiped.end()) << secret;
    EXPECT_NE(std::ranges::find(wiped, "viewer"), wiped.end());
}

TEST_F(FormFlow, OneDraftPerKindPerProfile)
{
    ptv::FormFlow flow;
    flow.set_profile("first");
    flow.start(ptv::FormKind::portal, 0, {});
    ASSERT_TRUE(flow.next("http://portal.example.invalid/c/"));
    flow.leave();
    // Another kind's draft does not replace it.
    flow.start(ptv::FormKind::xtream, 0, {});
    ASSERT_TRUE(flow.next("http://second.example.invalid"));
    flow.leave();
    ASSERT_TRUE(flow.draft(ptv::FormKind::portal));
    ASSERT_TRUE(flow.draft(ptv::FormKind::xtream));
    // A source saved another way, or removed, takes its drafts.
    flow.drop(0);
    EXPECT_FALSE(flow.draft(ptv::FormKind::portal));
    EXPECT_FALSE(flow.draft(ptv::FormKind::xtream));
    flow.start(ptv::FormKind::portal, 0, {});
    ASSERT_TRUE(flow.next("http://portal.example.invalid/c/"));
    flow.leave();
    flow.set_profile("first");
    EXPECT_TRUE(flow.draft(ptv::FormKind::portal));
    flow.set_profile("second");
    EXPECT_FALSE(flow.draft(ptv::FormKind::portal));
    flow.start(ptv::FormKind::portal, 0, {});
    EXPECT_FALSE(flow.resuming());
    EXPECT_EQ(flow.step(), 0u);
    EXPECT_TRUE(flow.value(0).empty());

    // Never written down: the profile opened again has none.
    model_->add_source(iptv::SourceKind::Portal);
    idle(2);
    host::set_keyboard_text("http://portal.example.invalid/c/");
    idle(2);
    press(Action::back);
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::portal));
    reopen([] {});
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::portal));
}

TEST_F(FormFlow, ADraftGoesWhenItsSourceIsSavedElsewhere)
{
    ASSERT_TRUE(model_->edit_source_http(2));
    idle(2);
    host::set_keyboard_text("Custom agent");
    idle(2);
    press(Action::back);
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::http));
    ASSERT_TRUE(model_->set_source_user_agent(2, "VLC/3.0.21 LibVLC/3.0.21")); // a preset
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::http));

    // And when it is removed.
    const auto id = add_test_playlist(1);
    ASSERT_NE(id, 0);
    model_->edit_saved_source(id);
    idle(2);
    host::set_keyboard_text("not an address");
    idle(2);
    press(Action::back);
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::playlist));
    EXPECT_EQ(model_->form().draft(ptv::FormKind::playlist)->values[0], "not an address");
    ASSERT_TRUE(model_->remove_source(id));
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::playlist));
}

TEST_F(FormFlow, SaveErrorsStayOnTheStep)
{
    // Answered without a frame, so any notice would still be in the Model.
    const auto answer = [&](const std::string &text)
    {
        auto asked = model_->text_wanted();
        ASSERT_TRUE(asked);
        model_->text_answered(asked->id, text);
    };
    const auto id = add_test_playlist(2);
    ASSERT_NE(id, 0);
    (void)model_->take_notices();
    model_->add_source(iptv::SourceKind::Custom);
    answer("https://lists.example.invalid/2.m3u");
    EXPECT_TRUE(model_->form().open());
    EXPECT_EQ(model_->form().error(), ptv::NoticeCode::field_already_saved);
    EXPECT_TRUE(model_->take_notices().empty());
    const auto again = model_->text_wanted();
    ASSERT_TRUE(again);
    EXPECT_EQ(again->initial, "https://lists.example.invalid/2.m3u");
    EXPECT_EQ(again->problem, ptv::NoticeCode::field_already_saved);
    model_->text_cancelled(again->id);
    EXPECT_FALSE(model_->form().open());
    EXPECT_TRUE(model_->form().draft(ptv::FormKind::playlist));
}

TEST_F(FormFlow, TheServerAddressForm)
{
    constexpr char kA[] = "http://a.example.invalid";
    constexpr char kB[] = "http://b.example.invalid:8080";
    app_.reset();
    model_->close();
    model_.reset();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3, 2, "Account", kA, "viewer", "secret", {}};
        ASSERT_TRUE(library.save_source(&source));
    }
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(model_->open());
    make_app();
    ASSERT_TRUE(model_->add_source_host(3, kB));
    const auto answer = [&](const std::string &text)
    {
        auto asked = model_->text_wanted();
        ASSERT_TRUE(asked);
        EXPECT_EQ(asked->field, ptv::TextField::server_address);
        model_->text_answered(asked->id, text);
    };
    (void)model_->take_notices();
    ASSERT_TRUE(model_->prompt_source_host(3, kA));
    // Already in the list: said on the step, no notice.
    answer(kB);
    EXPECT_EQ(model_->form().error(), ptv::NoticeCode::field_listed);
    EXPECT_TRUE(model_->take_notices().empty());
    answer("http://c.example.invalid");
    EXPECT_FALSE(model_->form().open());
    std::vector<std::string> urls;
    for (const auto &host : model_->source_hosts(3))
        if (!(host.flags & ptv::kHostRemoved))
            urls.push_back(host.url);
    EXPECT_EQ(urls, (std::vector<std::string>{"http://c.example.invalid", kB}));
}

TEST_F(FormFlow, AStaleAnswerDoesNothing)
{
    model_->add_source(iptv::SourceKind::Custom);
    auto asked = model_->text_wanted();
    ASSERT_TRUE(asked);
    model_->cancel_form();
    model_->text_answered(asked->id, "https://stale.example.invalid/a.m3u");
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->text_wanted());

    // Back on the keyboard: the same. The phone waits while a form is open.
    model_->add_source(iptv::SourceKind::Custom);
    asked = model_->text_wanted();
    ASSERT_TRUE(asked);
    std::string response;
    EXPECT_EQ(model_->remote_sources(R"({"operation":"select","id":2})", response), 409);
    model_->text_cancelled(asked->id);
    model_->text_answered(asked->id, "https://stale.example.invalid/b.m3u");
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::playlist));
    for (const auto &source : model_->saved_sources())
        EXPECT_EQ(source.url.find("stale.example.invalid"), std::string::npos);
}

TEST_F(FormFlow, DraftSurvivesPlayback)
{
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    host::set_keyboard_text("http://play.example.invalid:8080");
    idle(2);
    host::set_keyboard_text("viewer");
    idle(2);
    ASSERT_EQ(open_prompt().title, "Xtream password (3 of 3)");
    // A channel plays: the App goes with its keyboard, the menu closes, and both come back.
    app_.reset();
    model_->close();
    ASSERT_TRUE(model_->open());
    make_app();
    EXPECT_FALSE(model_->form().open());
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::xtream));
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    ASSERT_TRUE(app_->form_sheet().is_open());
    press(Action::confirm);
    EXPECT_EQ(open_prompt().title, "Xtream password (3 of 3)");
    EXPECT_EQ(model_->form().value(1), "viewer");
}

TEST_F(FormFlow, PortalAndTvheadendSteps)
{
    const auto answer = [&](const char *title, const char *text)
    {
        EXPECT_EQ(open_prompt().title, title);
        host::set_keyboard_text(text);
        idle(2);
    };
    model_->add_source(iptv::SourceKind::Portal);
    idle(2);
    answer("Portal address (1 of 2)", "http://portal.example.invalid/stalker_portal/c/");
    EXPECT_EQ(open_prompt().max_characters, 17u);
    answer("Portal MAC code (2 of 2)", "not a code");
    answer("MAC code: Use six pairs, like 00:1A:79:12:34:56", "00:1A:79:00:00:01");
    const auto *portal = last_of_kind(*model_, 3);
    ASSERT_NE(portal, nullptr);
    EXPECT_EQ(portal->mac, "00:1A:79:00:00:01");
    EXPECT_FALSE(model_->form().open());
    ASSERT_TRUE(poll_until([&] { return !model_->refreshing(); })); // no form during a refresh

    model_->add_source(iptv::SourceKind::Tvheadend);
    idle(2);
    answer("Tvheadend address (1 of 3)", "http://192.0.2.20:9981");
    answer("Tvheadend user name (2 of 3)", "viewer");
    EXPECT_TRUE(open_prompt().password);
    answer("Tvheadend password, optional (3 of 3)", "secret");
    const auto *tv = last_of_kind(*model_, 5);
    ASSERT_NE(tv, nullptr);
    EXPECT_EQ(tv->username, "viewer");
    EXPECT_EQ(tv->password, "secret");

    // No user name: no password is asked.
    ASSERT_TRUE(poll_until([&] { return !model_->refreshing(); }));
    model_->edit_saved_source(tv->id);
    idle(2);
    answer("Tvheadend address (1 of 3)", "http://192.0.2.21:9981");
    answer("Tvheadend user name (2 of 3)", "");
    EXPECT_FALSE(model_->form().open());
    EXPECT_TRUE(last_of_kind(*model_, 5)->username.empty());
    EXPECT_TRUE(last_of_kind(*model_, 5)->password.empty());
}

TEST_F(FormFlow, RemoteTypingFillsTheCurrentStep)
{
    const int tab = app_->tab();
    model_->add_source(iptv::SourceKind::Xtream);
    idle(2);
    ASSERT_TRUE(app_->accepts_remote_search());
    EXPECT_TRUE(app_->remote_search("http://phone.example.invalid:8080"));
    idle(2);
    EXPECT_EQ(open_prompt().title, "Xtream user name (2 of 3)");
    EXPECT_NE(model_->form().value(0).find("phone.example.invalid"), std::string::npos);
    EXPECT_TRUE(app_->remote_search("viewer"));
    idle(2);
    EXPECT_EQ(open_prompt().title, "Xtream password (3 of 3)");
    // Never a password: the phone's text is not masked.
    EXPECT_FALSE(app_->accepts_remote_search());
    EXPECT_FALSE(app_->remote_search("secret"));
    EXPECT_EQ(model_->form().step(), 2u);
    EXPECT_EQ(app_->tab(), tab);
    press(Action::back);

    // A refused MAC longer than the step takes is offered cut to fit.
    model_->add_source(iptv::SourceKind::Portal);
    idle(2);
    EXPECT_TRUE(app_->remote_search("http://portal.example.invalid/c/"));
    idle(2);
    EXPECT_TRUE(app_->remote_search("00:1A:79:00:00:01:99:99"));
    idle(2);
    const auto asked = open_prompt();
    EXPECT_EQ(asked.title, "MAC code: Use six pairs, like 00:1A:79:12:34:56");
    EXPECT_EQ(asked.initial, "00:1A:79:00:00:01");
    press(Action::back);
}

TEST_F(FormFlow, BackFromAFixIsBackOnTheSheet)
{
    model_->add_source(iptv::SourceKind::Portal);
    idle(2);
    host::set_keyboard_text("http://portal.example.invalid/c/");
    idle(2);
    host::set_keyboard_text("00:1A:79:00:00:0G");
    idle(2);
    ASSERT_EQ(model_->form().error(), ptv::NoticeCode::field_bad_mac);
    press(Action::back);
    model_->add_source(iptv::SourceKind::Portal);
    idle(2);
    const auto &sheet = app_->form_sheet();
    ASSERT_TRUE(sheet.is_open());
    // The refused text beside why, a MAC code to its last two pairs.
    const std::string why = "Use six pairs, like 00:1A:79:12:34:56 \xc2\xb7 "
                            "\xe2\x80\xa2\xe2\x80\xa2:\xe2\x80\xa2\xe2\x80\xa2:"
                            "\xe2\x80\xa2\xe2\x80\xa2:\xe2\x80\xa2\xe2\x80\xa2:00:0G";
    EXPECT_EQ(sheet.error(), why);
    move(Direction::up);
    press(Action::confirm);
    EXPECT_EQ(open_prompt().title, "Portal address (1 of 2)");
    // Back on that keyboard: the sheet again, the draft and its reason kept.
    press(Action::back);
    ASSERT_TRUE(sheet.is_open());
    EXPECT_TRUE(model_->form().open());
    EXPECT_EQ(sheet.title(), "Portal MAC code (2 of 2)");
    EXPECT_EQ(sheet.error(), why);
    // A fixed row: back on the sheet, still saying why the step was refused.
    move(Direction::up);
    press(Action::confirm);
    host::set_keyboard_text("http://fixed.example.invalid/c/");
    idle(2);
    ASSERT_TRUE(sheet.is_open());
    EXPECT_EQ(sheet.error(), why);
    press(Action::confirm);
    EXPECT_EQ(open_prompt().title, "MAC code: Use six pairs, like 00:1A:79:12:34:56");
    EXPECT_EQ(open_prompt().initial, "00:1A:79:00:00:0G");
    press(Action::back);
}

TEST_F(FormFlow, DraftsAreKeptPerFormAndFew)
{
    ptv::FormFlow flow;
    flow.set_profile("profile");
    const auto keep = [&](ptv::FormKind kind, std::int64_t source, const char *text)
    {
        flow.start(kind, source, {});
        flow.resume();
        flow.refuse(text, ptv::NoticeCode::field_needs_scheme);
        flow.leave();
    };
    // Adding a playlist and changing one are two drafts.
    keep(ptv::FormKind::playlist, 0, "added");
    keep(ptv::FormKind::playlist, 5, "edited");
    ASSERT_TRUE(flow.draft(ptv::FormKind::playlist, 0));
    ASSERT_TRUE(flow.draft(ptv::FormKind::playlist, 5));
    EXPECT_EQ(flow.draft(ptv::FormKind::playlist, 0)->values[0], "added");
    EXPECT_EQ(flow.draft(ptv::FormKind::playlist, 5)->values[0], "edited");
    // At most four: the oldest goes.
    keep(ptv::FormKind::xtream, 0, "third");
    keep(ptv::FormKind::portal, 0, "fourth");
    keep(ptv::FormKind::tvheadend, 0, "fifth");
    EXPECT_FALSE(flow.draft(ptv::FormKind::playlist, 0));
    EXPECT_TRUE(flow.draft(ptv::FormKind::playlist, 5));
    EXPECT_TRUE(flow.draft(ptv::FormKind::tvheadend, 0));
    flow.cancel();
}

TEST_F(FormFlow, AKeyboardThatWillNotOpenSaysSo)
{
    (void)model_->take_notices();
    model_->add_source(iptv::SourceKind::Custom);
    const auto asked = model_->text_wanted();
    ASSERT_TRUE(asked);
    model_->text_unavailable(asked->id);
    EXPECT_FALSE(model_->form().open());
    EXPECT_FALSE(model_->text_wanted());
    EXPECT_FALSE(model_->form().draft(ptv::FormKind::playlist));
    bool said = false;
    for (const auto &notice : model_->take_notices())
        said = said || notice.code == ptv::NoticeCode::keyboard_unavailable;
    EXPECT_TRUE(said);
}

TEST_F(FormFlow, AnAddRowWithADraftSaysSo)
{
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    const auto shows = [&](std::string_view text)
    {
        idle(2);
        return drawn(frame_.scene, font_set().fonts.regular, text) ||
               drawn(frame_.scene, font_set().fonts.semibold, text);
    };
    EXPECT_FALSE(shows("Draft"));
    model_->add_source(iptv::SourceKind::Custom);
    idle(2);
    host::set_keyboard_text("not an address");
    idle(2);
    press(Action::back);
    ASSERT_TRUE(model_->form().draft(ptv::FormKind::playlist, 0));
    EXPECT_TRUE(shows("Draft"));
    // An address refused for its scheme is shown as typed, without a user or path.
    model_->add_source(iptv::SourceKind::Custom);
    idle(2);
    ASSERT_TRUE(app_->form_sheet().is_open());
    EXPECT_EQ(app_->form_sheet().error(), "Start with http:// or https:// \xc2\xb7 not an address");
    press(Action::back);
}

// 3i2: a first list is nothing for a second, then its skeleton, then past 10 s a bar named by
// its object with Cancel. Back leaves at once and the work goes on; Cancel says so in place.
TEST_F(AppTest, AFirstListWaitsThenCancelsInPlace)
{
    host::set_monotonic_us(10'000'000);
    host::set_network(true, playlist_, 60'000);
    std::string response;
    ASSERT_EQ(model_->remote_sources(
                  R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/0.m3u","name":"Test playlist"})",
                  response),
              200);
    idle(2);
    ASSERT_TRUE(model_->refreshing());
    ASSERT_FALSE(model_->has_catalog());
    ASSERT_EQ(app_->tab(), 1);
    const auto &semibold = font_set().fonts.semibold;
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Getting channels"));
    advance_ms(2000);
    idle(2);
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Getting channels"));
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Couldn't get Test playlist's channels"));
    advance_ms(9000);
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Getting channels"));
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Cancel"));
    // The wait is the Model's: a new App, as after playback, finds it as it was.
    make_app();
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Getting channels"));
    press(Action::back, 2);
    EXPECT_TRUE(app_->tabs_focused());
    EXPECT_TRUE(model_->refreshing());
    move(Direction::down, 2);
    press(Action::confirm, 2);
    EXPECT_FALSE(model_->refreshing());
    EXPECT_FALSE(model_->has_catalog());
    // A cancel is no failure: worded as on its Sources row, with Refresh.
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Not refreshed yet"));
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Refresh"));
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Couldn't get Test playlist's channels"));
    EXPECT_EQ(model_->source_title(), "Not refreshed yet");
    EXPECT_EQ(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::not_refreshed);
    EXPECT_FALSE(app_->messages().toast()); // canceled: nothing more is said
    // Movies and Home say the same, never "has no movies" or the usual tips.
    press(Action::page_next, 2);
    ASSERT_EQ(app_->tab(), 2);
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Not refreshed yet"));
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Test playlist has no movies or series"));
    press(Action::page_prev, 2);
    press(Action::page_prev, 2);
    ASSERT_EQ(app_->tab(), 0);
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Not refreshed yet"));
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Continue watching"));
    press(Action::confirm, 2);
    EXPECT_TRUE(model_->refreshing());
    // While it comes, Movies waits: never "has no movies" before the list is in.
    press(Action::page_next, 2);
    press(Action::page_next, 2);
    ASSERT_EQ(app_->tab(), 2);
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Test playlist has no movies or series"));
    press(Action::confirm, 2); // the cards are not there to choose
    EXPECT_LT(model_->view.vod_kind, 0);
    advance_ms(11'000);
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Getting channels"));
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Cancel"));
}

// 3i2: a refresh past 10 s puts the bar and Cancel on its Sources row; the list stays.
TEST_F(AppTest, ARefreshPastTenSecondsCancelsFromItsRow)
{
    host::set_monotonic_us(10'000'000);
    while (app_->tab() != 4)
        press(Action::page_next, 2);
    host::set_network(true, playlist_, 60'000);
    const std::string title = model_->source_title(), detail = model_->source_detail();
    model_->refresh(true);
    idle(2);
    press(Action::down, 2);
    const auto &rows = app_->sources_rows();
    ASSERT_FALSE(rows.empty());
    EXPECT_EQ(rows[0].subtitle, "Refreshing");
    EXPECT_TRUE(rows[0].disabled);
    advance_ms(11'000);
    idle(2);
    EXPECT_EQ(rows[0].value, "Cancel");
    EXPECT_FALSE(rows[0].disabled);
    EXPECT_EQ(app_->messages().corner(), ptv::Corner::refreshing);
    press(Action::confirm, 2);
    EXPECT_FALSE(model_->refreshing());
    advance_ms(1'100);
    idle(2);
    EXPECT_EQ(app_->messages().corner(), ptv::Corner::none); // a cancel is no failure
    EXPECT_EQ(model_->source_title(), title); // the shown list's words, not "Downloading"
    EXPECT_EQ(model_->source_detail(), detail);
    EXPECT_TRUE(model_->has_catalog());
    EXPECT_EQ(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::none);
    EXPECT_FALSE(app_->messages().toast());
}

// 3i2: Favorites with none is the filtered-out state, with how to add one.
TEST_F(AppTest, FavoritesWithNoneSaysHowToAddOne)
{
    while (app_->tab() != 3)
        press(Action::page_next, 2);
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, "No favorites yet"));
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.regular, "Press Square on a channel to add it"));
}

// 3i2: a search with nothing is said once final; a filter with nothing offers Clear filters.
TEST_F(AppTest, AnEmptyListSaysWhyAndClears)
{
    model_->set_query("zzzz");
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold,
                      "No results for \xe2\x80\x9czzzz\xe2\x80\x9d"));
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.regular, "Check the spelling"));
    model_->clear_narrowing();
    model_->set_country("ZZ");
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, "Nothing here with these filters"));
    move(Direction::down, 2); // the emptied search left the focus on the chips; the button is below
    press(Action::confirm, 2);
    EXPECT_FALSE(model_->narrowed());
    EXPECT_GT(model_->visible_count(), 0u);
}

// 3i2: a Cancel that lands as the refresh ends takes the list in: a finished refresh wins.
TEST_F(AppTest, ACancelAtCompletionKeepsTheRefresh)
{
    const auto ended = [&]
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!model_->refresh_ended() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return model_->refresh_ended();
    };
    // A list already shown.
    ASSERT_TRUE(model_->has_catalog());
    host::set_network(true, playlist_, 200);
    const auto finished = model_->sources_health().finished;
    model_->refresh(true);
    ASSERT_TRUE(ended());
    model_->cancel_refresh();
    EXPECT_FALSE(model_->refreshing());
    EXPECT_EQ(model_->sources_health().finished, finished + 1); // taken in, not thrown away
    EXPECT_EQ(model_->source_title().rfind("Downloading", 0), std::string::npos);
    EXPECT_NE(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::not_refreshed);
    // A first list.
    std::string response;
    ASSERT_EQ(model_->remote_sources(
                  R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/1.m3u","name":"Test playlist"})",
                  response),
              200);
    // Admitted (a poll's work), then left to end with no poll to take it in.
    ASSERT_TRUE(poll_until([&]
                           { return model_->refresh_admitted(); }));
    ASSERT_FALSE(model_->has_catalog());
    ASSERT_TRUE(ended());
    model_->cancel_refresh();
    EXPECT_FALSE(model_->refreshing());
    EXPECT_TRUE(model_->has_catalog());
    EXPECT_FALSE(model_->channels_cancelled());
    EXPECT_NE(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::not_refreshed);
}

// 3i2: a refresh asked for again while one runs starts its own wait, not the old one's.
TEST_F(AppTest, AChainedRefreshWaitsAfresh)
{
    host::set_monotonic_us(10'000'000);
    host::set_network(true, playlist_, 300);
    model_->refresh(true);
    const auto first = model_->refresh_started_ms();
    ASSERT_TRUE(first);
    advance_ms(11'000);
    model_->refresh(true); // chained
    ASSERT_TRUE(poll_until([&] { return model_->refresh_started_ms() != first; }));
    ASSERT_TRUE(model_->refreshing());
    EXPECT_EQ(*model_->refresh_started_ms(), ptv::platform::monotonic_us() / 1000u);
}

// 3i2: a list shown is searched while a newer one downloads: no "aren't in yet".
TEST_F(AppTest, SearchDuringARefreshUsesTheListShown)
{
    host::set_network(true, playlist_, 60'000);
    model_->set_query("zzzz");
    model_->refresh(true);
    ASSERT_TRUE(model_->refreshing());
    EXPECT_NE(model_->search_empty(), ptv::ModelStatus::search_wait_channels);
}

// 3i2: Recent with nothing says so, with no Clear filters; a button that appears is one Down away.
TEST_F(AppTest, NothingWatchedAndAButtonOneDownFromTheChips)
{
    model_->set_group(ptv::Group::recent);
    idle(2);
    const auto &semibold = font_set().fonts.semibold;
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Nothing watched yet"));
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.regular, "Channels you watch show here"));
    EXPECT_FALSE(drawn(frame_.scene, semibold, "Clear filters"));
    model_->set_group(ptv::Group::all);
    idle(2);
    press(Action::up, 2); // to the chips
    model_->set_country("ZZ");
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, semibold, "Clear filters"));
    press(Action::confirm, 2); // the focus stayed on its chip: Cross there only goes down
    EXPECT_TRUE(model_->narrowed());
    press(Action::confirm, 2); // and on the button, clears

    EXPECT_FALSE(model_->narrowed());
    EXPECT_GT(model_->visible_count(), 0u);
}

// 3i2: a list that comes with nothing to play is a source with none, not a failure.
TEST_F(AppTest, AnEmptyPlaylistHasNoneAndIsNoFailure)
{
    const std::string empty = dir_ + "/empty.m3u";
    std::ofstream(empty) << "#EXTM3U\n";
    host::set_network(true, empty, 0);
    std::string response;
    ASSERT_EQ(model_->remote_sources(
                  R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/2.m3u","name":"Test playlist"})",
                  response),
              200);
    ASSERT_TRUE(poll_until([&] { return model_->source_empty(); }));
    idle(2);
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, "Test playlist has no channels"));
    EXPECT_FALSE(drawn(frame_.scene, font_set().fonts.semibold, "Try again"));
    press(Action::page_prev, 2); // Home says it too
    EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, "Test playlist has no channels"));
    EXPECT_EQ(model_->source_row_state(model_->selected_source_id()).kind,
              ptv::Model::SourceRowState::Kind::no_channels);
    EXPECT_FALSE(model_->sources_health().failed);
}

// 3i2: an answer that is no playlist, or one whose every entry fails, is a failure, not "none".
TEST_F(AppTest, ABadPlaylistIsAFailureNotNone)
{
    const auto check = [&](const std::string &body, int n)
    {
        const std::string file = dir_ + "/bad" + std::to_string(n) + ".m3u";
        std::ofstream(file) << body;
        host::set_network(true, file, 100);
        std::string response;
        ASSERT_EQ(model_->remote_sources(
                      R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/bad)" +
                          std::to_string(n) + R"(.m3u","name":"Test playlist"})",
                      response),
                  200);
        ASSERT_TRUE(poll_until([&] { return model_->refreshing(); }));
        ASSERT_TRUE(poll_until([&] { return model_->catalog_failed() && !model_->refreshing(); }));
        idle(2);
        EXPECT_FALSE(model_->source_empty()) << n;
        EXPECT_TRUE(drawn(frame_.scene, font_set().fonts.semibold, "Try again")) << n;
        EXPECT_NE(model_->source_row_state(model_->selected_source_id()).kind,
                  ptv::Model::SourceRowState::Kind::no_channels)
            << n;
    };
    check("<html><body>Sign in</body></html>\n", 1);                    // a login page with 200
    check("#EXTM3U\n#EXTINF:-1,Broken\nnot an address\n", 2);           // every entry fails
}
