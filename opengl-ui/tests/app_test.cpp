// ProsperoTV - Tests of the interface: it is driven like a controller would, without OpenGL.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "host_platform.hpp"
#include "host_preview.hpp"
#include "io_vfs.hpp"
#include "large_list.hpp"
#include "list_shown.hpp"
#include "tv/app.hpp"
#include "tv/settings.hpp"
#include "tv/backup.hpp"
#include "tv/i18n.hpp"
#include "tv/draw.hpp"
#include "tv/diag.hpp"
#include "tv/remote_input.hpp"
#include "tv/tv_remote_input.hpp"
#include "tv/playback_osd.hpp"
#include "iptv_input.h"
#include "iptv_store.h"
#include "iptv_xtream.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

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
        ASSERT_TRUE(opened(*model_));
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

    void make_app()
    {
        app_ = std::make_unique<ptv::App>(*model_, font_set().fonts, 7u, ptv::Settings{}, "test");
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
        error_cues_ += static_cast<int>(
            std::count_if(feedback_.cues.begin(), feedback_.cues.end(),
                          [](const auto &event) { return event.cue == hui::audio::Cue::error; }));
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
        if (!list_shown(*model_))
            return 0;
        for (int i = 0; i < 400 && model_->refreshing(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return model_->refreshing() || !model_->has_catalog() ? 0 : model_->selected_source_id();
    }
    // Runs the focused source's menu row with that label.
    void source_menu(const std::string &label)
    {
        press(Action::north);
        for (int i = 0; i < 12 && app_->sources_menu_row() != label; ++i)
            move(Direction::down, 0);
        ASSERT_EQ(app_->sources_menu_row(), label);
        idle();
        press(Action::confirm);
    }
    // Focuses the source's menu and moves to its last row, Remove.
    void focus_remove()
    {
        press(Action::north);
        for (int i = 0; i < 12; ++i)
            move(Direction::down, 0);
        idle();
    }
    // Remove, with one Cross.
    void remove_focused_source()
    {
        focus_remove();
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
    std::unique_ptr<ptv::App> app_;
    unsigned most_decoders_ = 4; // what frame() allows open at once
    ptv::Frame frame_;
    hui::ui::Feedback feedback_;
    int cues_ = 0;
    int error_cues_ = 0;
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
    ptv::Shared shared(*model_, font_set().fonts, {});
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

TEST_F(AppTest, HomeStartsFirstRoutesFavoritesAndKeepsLiveAndVodAdjacent)
{
    model_->view.tab = 0;
    ASSERT_EQ(model_->toggle_favorite(3), ptv::Model::Starred::added);
    model_->report_watch(model_->selected_source_id(), model_->channel(3).id);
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
    make_app();
    move(Direction::right);
    move(Direction::right);
    move(Direction::right); // From the incomplete last row to the letter bar.
    ASSERT_EQ(model_->view.vod_sort, 1);
    ASSERT_EQ(model_->view.vod_focus, 2);
    move(Direction::up); // G -> B, even though the posters are in the first row.
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(model_->view.vod_focus, 1);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_TRUE(model_->view.vod_all); // Circle only exits the letters.
    press(Action::back);
    EXPECT_FALSE(model_->view.vod_all); // The next Circle returns to categories.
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
                if (point > 0x20)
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
    frame(ptv::remote_input(IPTV_INPUT_CROSS));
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
    frame(ptv::remote_input(IPTV_INPUT_CROSS));
    host::set_keyboard_text("cancelled by Back");
    frame(ptv::remote_input(IPTV_INPUT_CIRCLE));
    idle();
    EXPECT_FALSE(app_->searching());
    EXPECT_TRUE(model_->query().empty());
    frame(ptv::remote_input(IPTV_INPUT_R1));
    EXPECT_EQ(app_->tab(), 2);
    EXPECT_FALSE(app_->remote_search("Channel")); // On demand is not the live channel search.
    frame(ptv::remote_input(IPTV_INPUT_R1));
    EXPECT_EQ(app_->tab(), 3);
    EXPECT_TRUE(app_->remote_search("Channel")); // Favorites remains a channel list.
    frame(ptv::remote_input(IPTV_INPUT_L1));
    EXPECT_EQ(app_->tab(), 2);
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
    ASSERT_TRUE(opened(*model_));
    make_app();
    EXPECT_EQ(model_->view.focused_channel, focused);
    press(Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_id, focused);
}

TEST_F(AppTest, ShouldersTurnTheTabsAndCircleLeadsLiveTv)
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
    press(Action::back);
    EXPECT_EQ(app_->tab(), 1);
    EXPECT_EQ(model_->group(), ptv::Group::all);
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
    move(Direction::down);
    EXPECT_FALSE(app_->tabs_focused());
    move(Direction::up); // an empty Favorites list is its own top
    EXPECT_TRUE(app_->tabs_focused());
    move(Direction::left);
    move(Direction::left);
    EXPECT_EQ(app_->tab(), 1);
    press(Action::confirm);
    EXPECT_FALSE(app_->tabs_focused());
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request)); // OK only went back into the list

    // Back on Live TV with nothing left to undo goes to the bar, and back again.
    press(Action::back);
    EXPECT_TRUE(app_->tabs_focused());
    press(Action::back);
    EXPECT_FALSE(app_->tabs_focused());
    EXPECT_EQ(app_->tab(), 1);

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
    // An empty list offers the way back to Live TV.
    press(Action::confirm);
    EXPECT_EQ(app_->tab(), 1);
}

TEST_F(AppTest, TheListsAreReachedFromTheTopRow)
{
    move(Direction::up);    // onto the chips
    move(Direction::right); // Recent (empty)
    EXPECT_EQ(model_->group(), ptv::Group::recent);
    EXPECT_EQ(model_->visible_count(), 0u);
    move(Direction::right);
    EXPECT_EQ(model_->group(), ptv::Group::recently_added);
    EXPECT_EQ(model_->visible_count(), 60u);
    move(Direction::right);
    EXPECT_EQ(model_->group(), ptv::Group::most_watched);
    EXPECT_EQ(model_->visible_count(), 0u);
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

TEST_F(AppTest, BackGoesToTheTopThenToTheFirstList)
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
    EXPECT_EQ(model_->view.focused_channel, model_->channel(model_->visible(6)).id);
    for (int presses = 0; presses < 4 && !model_->provider_category().empty(); ++presses)
        press(Action::back); // to the top of the list, onto the chips, to All
    EXPECT_TRUE(model_->provider_category().empty());
    EXPECT_EQ(model_->group(), ptv::Group::all);
    EXPECT_EQ(model_->visible_count(), 60u);
}

TEST_F(AppTest, TheSearchDrawerNarrowsTheListBehindIt)
{
    press(Action::north);
    ASSERT_TRUE(app_->searching());
    EXPECT_TRUE(frame_.glass);

    host::set_keyboard_text("channel 0");
    press(Action::confirm); // the keyboard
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

TEST_F(AppTest, UnifiedSearchResultsOpenTheSelectedLiveChannel)
{
    press(Action::north);
    host::set_keyboard_text("channel 03");
    press(Action::confirm);
    press(Action::page_prev);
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
    press(Action::confirm);
    move(Direction::left); // from the field to the results
    press(Action::confirm);
    EXPECT_FALSE(app_->searching());
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Channel 03 (576p)");
}

TEST_F(AppTest, SquareInTheDrawerResetsAndCircleClosesIt)
{
    press(Action::north);
    host::set_keyboard_text("news");
    press(Action::confirm);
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
    ASSERT_TRUE(opened(*model_));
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
    ASSERT_TRUE(opened(*model_));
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
    ASSERT_TRUE(list_shown(*model_));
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
    source_menu("HTTP settings");
    press(Action::page_next); // The chooser owns input until selected or cancelled.
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(host::keyboard_requests(), 0);
    EXPECT_TRUE(model_->saved_source(2)->user_agent.empty());
    source_menu("HTTP settings");
    move(Direction::down);
    move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "IPTVSmartersPro");
    EXPECT_EQ(model_->selected_source_id(), selected);
    EXPECT_EQ(host::keyboard_requests(), 0);
    source_menu("HTTP settings");
    for (unsigned i = 0; i < 3; ++i)
        move(Direction::down);
    press(Action::confirm);
    EXPECT_EQ(model_->saved_source(2)->user_agent, "VLC/3.0.21 LibVLC/3.0.21");
    source_menu("HTTP settings");
    move(Direction::down);
    press(Action::confirm);
    EXPECT_TRUE(model_->saved_source(2)->user_agent.empty());
    source_menu("HTTP settings");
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
    source_menu("Guide timing");
    move(Direction::right);
    EXPECT_EQ(model_->guide_timing(source), (std::pair{30, 0}));
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 4);
    press(Action::back);
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_EQ(host::keyboard_requests(), 0);
    source_menu("Guide timing");
    press(Action::confirm);
    EXPECT_EQ(model_->guide_timing(source), (std::pair{0, 0}));
    press(Action::back);
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 5);
}

// Health is kept per row: a second playlist neither shares nor overwrites the first one's.
TEST_F(AppTest, TwoPlaylistsHaveTheirOwnHealth)
{
    const auto playlist = model_->selected_source_id();
    ASSERT_EQ(model_->health(playlist), ptv::SourceHealth::ready);
    const auto first = add_test_playlist(0);
    ASSERT_GT(first, 4);
    EXPECT_EQ(model_->health(first), ptv::SourceHealth::ready);
    EXPECT_EQ(model_->source_prefs(first).outcome, ptv::SourceOutcome::ok);
    const auto updated = model_->source_prefs(first).ok_unix;
    EXPECT_GT(updated, 0);
    // Back on the slot's playlist, offline: only that row fails.
    model_->use_saved_source(playlist);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    host::set_network(false, playlist_);
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model_->refreshing());
    EXPECT_EQ(model_->health(playlist), ptv::SourceHealth::stale);
    // No address could be reached: No internet, not just a failed refresh.
    EXPECT_EQ(model_->source_prefs(playlist).outcome, ptv::SourceOutcome::offline);
    EXPECT_GT(model_->source_prefs(playlist).ok_unix, 0); // the list it shows
    EXPECT_EQ(model_->health(first), ptv::SourceHealth::ready);
    EXPECT_EQ(model_->source_prefs(first).outcome, ptv::SourceOutcome::ok);
    EXPECT_EQ(model_->source_prefs(first).ok_unix, updated);
}

// Move up keeps the menu on the source and on Move up, so Cross moves it again; an arrow leaves.
TEST_F(AppTest, SourcesMoveUpKeepsFocusUntilTheNextArrow)
{
    const auto first = add_test_playlist(0);
    const auto second = add_test_playlist(1);
    ASSERT_EQ(model_->selected_source_id(), second);
    const auto order = [&]
    {
        std::vector<std::int64_t> ids;
        for (const auto &source : model_->saved_sources())
            if (source.kind != 0)
                ids.push_back(source.id);
        return ids;
    };
    ASSERT_EQ(order(), (std::vector<std::int64_t>{2, 3, 4, first, second}));
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    for (int row = 0; row < 3; ++row)
        move(Direction::down);
    source_menu("Move up");
    EXPECT_EQ(order(), (std::vector<std::int64_t>{2, 3, first, 4, second}));
    EXPECT_EQ(app_->sources_menu_row(), "Move up");
    EXPECT_EQ(model_->view.focused_source, 2);
    press(Action::confirm);
    EXPECT_EQ(order(), (std::vector<std::int64_t>{2, first, 3, 4, second}));
    EXPECT_EQ(app_->sources_menu_row(), "Move up");
    EXPECT_EQ(model_->view.focused_source, 1);
    move(Direction::down);
    EXPECT_EQ(app_->sources_menu_row(), "Move down");
    EXPECT_EQ(model_->view.focused_source, 1);
    // At the top, Move up stays focused and does nothing more.
    move(Direction::up);
    press(Action::confirm);
    EXPECT_EQ(order(), (std::vector<std::int64_t>{first, 2, 3, 4, second}));
    EXPECT_EQ(app_->sources_menu_row(), "Move up");
    EXPECT_EQ(model_->view.focused_source, 0);
    const int errors = error_cues_;
    press(Action::confirm);
    EXPECT_EQ(order(), (std::vector<std::int64_t>{first, 2, 3, 4, second}));
    EXPECT_EQ(app_->sources_menu_row(), "Move up");
    EXPECT_FALSE(app_->sources_menu_row_available());
    EXPECT_EQ(error_cues_, errors + 1);
    // The order is saved, and the playlist in use stays in use.
    EXPECT_EQ(model_->selected_source_id(), second);
    {
        ptv::Library saved;
        ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
        std::vector<std::int64_t> ids;
        for (const auto &source : saved.sources())
            if (source.kind != 0)
                ids.push_back(source.id);
        EXPECT_EQ(ids, order());
    }
    press(Action::back);
    EXPECT_EQ(app_->sources_menu_row(), "");
    EXPECT_EQ(model_->view.focused_source, 0);
}

// Turn off: the row says Off, Cross turns it on again, and the source in use has no such row.
TEST_F(AppTest, SourcesTurnOffAndOn)
{
    const auto first = add_test_playlist(0);
    const auto second = add_test_playlist(1);
    ASSERT_EQ(model_->selected_source_id(), second);
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    for (int row = 0; row < 3; ++row)
        move(Direction::down);
    source_menu("Turn off");
    EXPECT_TRUE(app_->sources_menu_row_available());
    EXPECT_FALSE(model_->source_prefs(first).enabled);
    EXPECT_EQ(app_->sources_menu_row(), "Turn on");
    press(Action::back);
    // Off, it cannot be used; Cross turns it on.
    model_->use_saved_source(first);
    ASSERT_TRUE(list_shown(*model_));
    EXPECT_EQ(model_->selected_source_id(), second);
    press(Action::confirm);
    EXPECT_TRUE(model_->source_prefs(first).enabled);
    EXPECT_EQ(model_->selected_source_id(), second);
    EXPECT_FALSE(model_->set_source_enabled(second, false));
    // The source in use keeps its Turn off row, unavailable: Cross leaves it on.
    move(Direction::down);
    const int errors = error_cues_;
    source_menu("Turn off");
    EXPECT_TRUE(model_->source_prefs(second).enabled);
    EXPECT_EQ(app_->sources_menu_row(), "Turn off");
    EXPECT_FALSE(app_->sources_menu_row_available());
    EXPECT_EQ(error_cues_, errors + 1);
}

// An Off account's addresses rest: no probe is due, and Check now says to turn it on.
TEST_F(AppTest, AnOffAccountChecksNothing)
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
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
    make_app();
    ASSERT_NE(model_->selected_source_id(), 6);
    EXPECT_FALSE(model_->source_hosts_resting(6));
    const auto until = [&](const auto &done)
    {
        for (int i = 0; i < 1000 && !done(); ++i)
        {
            idle(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return done();
    };
    // A check in flight is stopped by Turn off, and the checks queued behind it go.
    host::hold_worker("iptv-probe", host::HoldAt::silent);
    ASSERT_TRUE(model_->check_source_hosts(6));
    ASSERT_TRUE(until(host::worker_held));
    ASSERT_TRUE(model_->set_source_enabled(6, false));
    EXPECT_TRUE(model_->source_hosts_resting(6));
    EXPECT_TRUE(until([] { return !host::worker_held(); })); // cancelled, never released
    host::release_workers();
    EXPECT_TRUE(until([&] { return !model_->source_hosts_check(6).running; }));
    EXPECT_EQ(model_->source_hosts_check(6).total, 0u);
    // Off, nothing is probed however long it waits.
    host::hold_worker("iptv-probe", host::HoldAt::start);
    for (int i = 0; i < 200; ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_FALSE(host::worker_held());
    host::release_workers();
    model_->take_notices();
    EXPECT_FALSE(model_->check_source_hosts(6));
    const auto notices = model_->take_notices();
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].code, ptv::NoticeCode::source_off_no_check);
    ASSERT_TRUE(model_->set_source_enabled(6, true));
    EXPECT_FALSE(model_->source_hosts_resting(6));
}

// Removing a slot that is Off resets it, on, through the library's trigger.
TEST_F(AppTest, RemovingAnOffSlotTurnsItOn)
{
    const auto playlist = model_->selected_source_id();
    ASSERT_EQ(playlist, 2);
    const auto first = add_test_playlist(0);
    ASSERT_EQ(model_->selected_source_id(), first);
    ASSERT_TRUE(model_->set_source_enabled(playlist, false));
    ASSERT_TRUE(model_->remove_source(playlist));
    EXPECT_TRUE(model_->saved_source(playlist)->url.empty());
    EXPECT_TRUE(model_->source_prefs(playlist).enabled);
    ptv::Library saved;
    ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
    for (const auto &prefs : saved.source_prefs())
        if (prefs.source == playlist)
            EXPECT_TRUE(prefs.enabled);
}

// Without its trigger, a reset slot is still turned on.
TEST_F(AppTest, RemovingAnOffSlotTurnsItOnWithoutTheTrigger)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_EQ(model_->selected_source_id(), first);
    ASSERT_TRUE(model_->set_source_enabled(playlist, false));
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open((dir_ + "/prosperotv-library.sqlite3").c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "DROP TRIGGER v2_source_changed", nullptr, nullptr, nullptr),
              SQLITE_OK);
    sqlite3_close(db);
    ASSERT_TRUE(model_->remove_source(playlist));
    EXPECT_TRUE(model_->source_prefs(playlist).enabled);
}

// Turned on only for a choice that is taken: not while a refresh runs.
TEST_F(AppTest, AnOffSourceIsNotTurnedOnForAChoiceThatIsRefused)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_EQ(model_->selected_source_id(), first);
    ASSERT_TRUE(model_->set_source_enabled(playlist, false));
    host::hold_worker("iptv-catalog", host::HoldAt::start);
    model_->refresh();
    for (int i = 0; i < 200 && !host::worker_held(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(model_->refresh_running());
    EXPECT_FALSE(model_->use_turning_on(playlist));
    EXPECT_FALSE(model_->source_prefs(playlist).enabled);
    host::release_workers();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(model_->use_turning_on(playlist));
    EXPECT_TRUE(model_->source_prefs(playlist).enabled);
}

// An Off source edited and saved says so, and stays Off and unused.
TEST_F(AppTest, SavingAnOffSourceSaysItIsOff)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_EQ(model_->selected_source_id(), first);
    ASSERT_TRUE(model_->set_source_enabled(playlist, false));
    std::string response;
    const std::string body =
        R"({"operation":"save","id":)" + std::to_string(playlist) +
        R"(,"kind":1,"schedule":2,"url":"https://lists.example.invalid/edited.m3u","name":"Edited"})";
    model_->take_notices();
    ASSERT_EQ(model_->remote_sources(body, response), 200) << response;
    EXPECT_EQ(model_->selected_source_id(), first);
    EXPECT_FALSE(model_->source_prefs(playlist).enabled);
    bool said = false;
    for (const auto &notice : model_->take_notices())
        said = said || notice.code == ptv::NoticeCode::source_saved_off;
    EXPECT_TRUE(said);
}

// The source in use never reads Off: another that is on is used, else it is turned on.
TEST_F(AppTest, AChosenSourceThatIsOffIsNotUsedOff)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_GT(first, 4);
    const auto reopen = [&](bool first_on)
    {
        app_.reset();
        model_->close();
        model_.reset();
        {
            ptv::Library saved; // as an older build leaves it: Off and chosen
            ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
            ASSERT_TRUE(saved.set_source_enabled(playlist, false));
            ASSERT_TRUE(saved.set_source_enabled(first, first_on));
            ASSERT_TRUE(saved.select_source(playlist));
        }
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(opened(*model_));
        make_app();
    };
    reopen(true);
    EXPECT_EQ(model_->selected_source_id(), first);
    EXPECT_FALSE(model_->source_prefs(playlist).enabled);
    reopen(false);
    EXPECT_EQ(model_->selected_source_id(), playlist);
    EXPECT_TRUE(model_->source_prefs(playlist).enabled);
    EXPECT_FALSE(model_->source_prefs(first).enabled);
}

// A backup whose chosen source is Off, with nothing else on: restored, the source is turned on.
TEST_F(AppTest, ARestoredBackupWithItsChosenSourceOffIsRepaired)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_EQ(model_->selected_source_id(), first);
    app_.reset();
    model_->close();
    model_.reset();
    {
        ptv::Library saved;
        ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
        ASSERT_TRUE(saved.set_source_enabled(playlist, false));
        ASSERT_TRUE(saved.set_source_enabled(first, false));
    }
    const auto drive = dir_ + "-drive";
    std::filesystem::create_directory(drive);
    std::string error;
    ASSERT_TRUE(ptv::backup_settings(dir_, drive + "/ProsperoTV-backup.sqlite3", error)) << error;
    std::filesystem::remove(dir_ + "/prosperotv-library.sqlite3");
    ASSERT_TRUE(ptv::restore_settings(dir_, drive + "/ProsperoTV-backup.sqlite3", error)) << error;
    std::filesystem::remove_all(drive);
    {
        ptv::Library restored;
        ASSERT_TRUE(restored.open(dir_ + "/prosperotv-library.sqlite3"));
        for (const auto &prefs : restored.source_prefs())
            if (prefs.source == first)
                ASSERT_FALSE(prefs.enabled); // the backup carried it Off
    }
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
    make_app();
    EXPECT_EQ(model_->selected_source_id(), first);
    EXPECT_TRUE(model_->source_prefs(first).enabled);
    EXPECT_FALSE(model_->source_prefs(playlist).enabled);
    ptv::Library saved;
    ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
    for (const auto &prefs : saved.source_prefs())
        if (prefs.source == first)
            EXPECT_TRUE(prefs.enabled);
}

// Two sources with saved lists, the second one's open held: what the controller, the phone's
// buttons and the TV's remote do meanwhile, and in the frame the list changes.
class SwitchingApp : public AppTest
{
  protected:
    static constexpr std::int64_t kOther = 6;
    void SetUp() override
    {
        AppTest::SetUp();
        ASSERT_FALSE(HasFatalFailure());
        app_.reset();
        model_->close();
        model_.reset();
        const std::string url = "https://other.example.invalid/list.m3u";
        {
            ptv::Library library;
            ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
            ptv::SavedSource source{kOther, 1,  "Other list", url,
                                    {},     {}, {},           ptv::RefreshSchedule::manual};
            ASSERT_TRUE(library.save_source(&source));
        }
        std::string text = "#EXTM3U\n";
        for (int i = 0; i < 12; ++i)
            text += "#EXTINF:-1,Other " + std::to_string(i) + "\nhttps://other.example.invalid/" +
                    std::to_string(i) + ".m3u8\n";
        ASSERT_EQ(
            iptv::SaveCatalog(ptv::SourcePaths::of(dir_, kOther, iptv::SourceKind::Custom).catalog,
                              iptv::ParseExtendedM3u(text, iptv::CustomSourceId(url))),
            iptv::StoreStatus::ok);
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(opened(*model_));
        ASSERT_TRUE(poll_until([&] { return !model_->refreshing() && !model_->reading(); }));
        first_ = model_->selected_source_id();
        ASSERT_NE(first_, kOther);
        model_->view.tab = 1;
        make_app();
        ptv::PlayRequest ignored;
        (void)model_->take_play_request(&ignored);
    }
    void TearDown() override
    {
        host::release(held_); // the model waits for its jobs as it goes
        AppTest::TearDown();
    }
    void hold_open()
    {
        held_ = host::hold({"ptv-open", "read.open"});
    }
    void choose_other()
    {
        hold_open();
        model_->use_saved_source(kOther);
        ASSERT_TRUE(poll_until([&] { return host::held(held_); }));
    }
    // Read, but not on screen yet: the next frame's poll shows it.
    void read_other()
    {
        host::release(held_);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (model_->jobs().view().running(ptv::jobs::JobClass::source_open) != 0 &&
               std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
        ASSERT_TRUE(model_->opening());
    }
    // One press of OK as each device sends it, the way main.cpp merges them.
    static std::vector<std::pair<const char *, hui::InputFrame>> confirms()
    {
        hui::InputFrame pad;
        pad.connected = true;
        pad.pressed = pad.held = hui::action_bit(Action::confirm);
        hui::InputTracker tracker;
        const hui::PadSample samples[] = {ptv::tv_remote_sample(IPTV_TV_REMOTE_CROSS, 1000),
                                          ptv::tv_remote_sample(0, 1000)};
        hui::InputFrame tv; // the controller is off
        ptv::merge_tv_remote(tv, tracker.update(samples, 1000));
        return {
            {"controller", pad}, {"phone", ptv::remote_input(IPTV_INPUT_CROSS)}, {"TV remote", tv}};
    }
    // The app started again on this tab, with its source's list still on its way.
    void restart(int tab)
    {
        app_.reset();
        model_->close();
        model_ = std::make_unique<ptv::Model>(dir_);
        hold_open();
        ASSERT_TRUE(model_->open());
        ASSERT_TRUE(poll_until([&] { return host::held(held_); }));
        model_->view.tab = tab;
        make_app();
        ASSERT_TRUE(model_->opening() && !model_->has_catalog());
    }
    // Where the last frame says this, found by its letters in any face.
    std::vector<float> lines_saying(const std::string &text) const
    {
        const auto letters = [](const hui::gfx::DrawList &list)
        {
            std::vector<hui::gfx::Instance> found;
            for (const auto &instance : list.instances())
                if (static_cast<int>(instance.params[3] + 0.5f) ==
                    static_cast<int>(hui::gfx::Shape::glyph))
                    found.push_back(instance);
            return found;
        };
        std::vector<float> lines;
        const auto &fonts = font_set().fonts;
        for (const auto *face : {&fonts.regular, &fonts.semibold})
        {
            hui::gfx::DrawList alone;
            hui::ui::text(alone, *face, text, 100, 100, 24, hui::gfx::Color::rgb(0xffffff));
            const auto wanted = letters(alone);
            EXPECT_FALSE(wanted.empty());
            for (const auto *layer : {&frame_.scene, &frame_.overlay})
            {
                const auto drawn = letters(*layer);
                const auto same = [](const auto &a, const auto &b)
                { return std::equal(std::begin(a.extra), std::end(a.extra), std::begin(b.extra)); };
                for (auto at = drawn.begin(); (at = std::search(at, drawn.end(), wanted.begin(),
                                                                wanted.end(), same)) != drawn.end();
                     ++at)
                    lines.push_back(at->rect[1]);
            }
        }
        return lines;
    }
    bool says(const std::string &text) const
    {
        return !lines_saying(text).empty();
    }
    std::int64_t first_ = 0;
    unsigned held_ = 0;
};

TEST_F(SwitchingApp, OkWhileAnotherSourceOpensPlaysWhatIsOnScreen)
{
    choose_other();
    for (const auto &[device, input] : confirms())
    {
        SCOPED_TRACE(device);
        ASSERT_TRUE(input.is_pressed(Action::confirm));
        frame(input);
        ptv::PlayRequest request;
        ASSERT_TRUE(model_->take_play_request(&request));
        EXPECT_EQ(request.library_source, first_);
        EXPECT_TRUE(model_->channel(0).name.starts_with("Channel"));
        idle();
    }
    EXPECT_TRUE(model_->opening());
}

TEST_F(SwitchingApp, OkInTheFrameTheListChangesPlaysNothing)
{
    for (const auto &[device, input] : confirms())
    {
        SCOPED_TRACE(device);
        ASSERT_NO_FATAL_FAILURE(choose_other());
        ASSERT_NO_FATAL_FAILURE(read_other());
        frame(input);
        ASSERT_EQ(model_->selected_source_id(), kOther);
        ptv::PlayRequest request;
        EXPECT_FALSE(model_->take_play_request(&request));
        model_->use_saved_source(first_);
        ASSERT_TRUE(list_shown(*model_));
        idle();
    }
}

// Cross and Options on a list that could not be read read it again. The drive failing that too,
// they download.
TEST_F(SwitchingApp, TryAgainReadsTheSavedList)
{
    const auto count = [](const char *name)
    {
        const auto started = host::started_threads();
        return std::ranges::count(started, name, &host::StartedThread::name);
    };
    std::uint64_t clock = 1000000;
    const auto ended = [&]
    {
        return poll_until(
            [&]
            {
                host::set_monotonic_us(clock += 50000);
                return !model_->opening();
            });
    };
    host::set_monotonic_us(clock); // before a read that fails says when it is asked for again
    io_vfs::Refusing refusing;
    for (const auto button : {Action::confirm, Action::menu})
        for (const bool recovers : {true, false})
        {
            SCOPED_TRACE(testing::Message() << (button == Action::menu ? "Options" : "Cross")
                                            << (recovers ? ", recovers" : ""));
            const auto file = ptv::SourcePaths::of(dir_, kOther, iptv::SourceKind::Custom).catalog;
            io_vfs::Refusing::on_open = [file](const std::string &name)
            { return name == file ? SQLITE_IOERR : SQLITE_OK; };
            const auto downloads = count("iptv-catalog");
            model_->use_saved_source(kOther);
            ASSERT_TRUE(ended());
            idle();
            ASSERT_FALSE(model_->has_catalog());
            EXPECT_FALSE(lines_saying("Other list: The drive could not be read").empty());
            if (recovers)
                io_vfs::Refusing::on_open = nullptr;
            const auto reads = count("ptv-open");
            press(button, 0);
            EXPECT_TRUE(model_->opening());
            press(button, 0); // once is enough
            ASSERT_TRUE(ended());
            EXPECT_EQ(count("ptv-open"), reads + (recovers ? 1 : 4));
            EXPECT_FALSE(model_->refreshing());
            EXPECT_EQ(count("iptv-catalog"), downloads);
            EXPECT_EQ(model_->has_catalog(), recovers);
            if (!recovers)
            {
                idle();
                press(button, 0);
                EXPECT_TRUE(model_->refreshing());
                EXPECT_FALSE(model_->opening());
                ASSERT_TRUE(poll_until([&] { return !model_->refreshing(); }));
                EXPECT_EQ(count("iptv-catalog"), downloads + 1);
                io_vfs::Refusing::on_open = nullptr;
            }
            model_->use_saved_source(first_);
            ASSERT_TRUE(ended());
            ASSERT_TRUE(poll_until([&] { return !model_->refreshing() && !model_->reading(); }));
            idle();
        }
    host::set_monotonic_us(0);
}

// Pressed while a list is read as usual, Options updates it once it is shown.
TEST_F(SwitchingApp, OptionsDuringAnOpenUpdatesAfterwards)
{
    ASSERT_NO_FATAL_FAILURE(restart(1));
    const auto requests = host::requests().size();
    press(Action::menu);
    EXPECT_TRUE(model_->opening());
    EXPECT_TRUE(model_->refreshing()); // owed
    EXPECT_FALSE(model_->refresh_running());
    EXPECT_EQ(host::requests().size(), requests);
    host::release(held_);
    ASSERT_TRUE(poll_until([&] { return !model_->opening(); }));
    EXPECT_TRUE(model_->has_catalog());
    EXPECT_TRUE(model_->refreshing());
    ASSERT_TRUE(poll_until([&] { return !model_->refreshing(); }));
    EXPECT_GT(host::requests().size(), requests);
}

TEST_F(SwitchingApp, ASearchResultWaitsForItsSourceUnlessSomethingElseIsPressed)
{
    for (const bool pressed : {false, true})
    {
        SCOPED_TRACE(pressed);
        model_->begin_search();
        model_->set_query("Other 7");
        ASSERT_TRUE(poll_until([&] { return !model_->search_loading(); }));
        const auto results = model_->search_results("Other 7");
        ASSERT_EQ(results.size(), 1u);
        ASSERT_EQ(results[0].saved_source_id, kOther);
        hold_open();
        ASSERT_TRUE(model_->activate_search_result(results[0]));
        idle();
        ptv::PlayRequest request;
        EXPECT_FALSE(model_->take_play_request(&request)); // not before its list is there
        EXPECT_EQ(model_->selected_source_id(), first_);
        if (pressed)
            move(Direction::down);
        host::release(held_);
        ASSERT_TRUE(list_shown(*model_));
        EXPECT_EQ(model_->selected_source_id(), kOther);
        ASSERT_EQ(model_->take_play_request(&request), !pressed);
        if (!pressed)
        {
            EXPECT_EQ(request.channel_id, results[0].id);
            EXPECT_EQ(request.library_source, kOther);
        }
        model_->set_query("");
        model_->use_saved_source(first_);
        ASSERT_TRUE(list_shown(*model_));
        idle();
    }
}

TEST_F(SwitchingApp, TheSourceChosenSaysSoBeforeItsListIsIn)
{
    model_->view.tab = 4;
    make_app();
    move(Direction::down);
    const auto in_use = [&](const std::string &name)
    {
        for (const float row : lines_saying(name))
            for (const float badge : lines_saying("In use"))
                if (std::abs(row - badge) < 40)
                    return true;
        return false;
    };
    ASSERT_TRUE(says("Other list"));
    ASSERT_TRUE(says("In use"));
    ASSERT_FALSE(in_use("Other list"));
    const int focus = model_->view.focused_source;
    choose_other();
    frame({});
    EXPECT_TRUE(in_use("Other list"));
    EXPECT_EQ(lines_saying("In use").size(), 1u);
    EXPECT_TRUE(says("Loading the saved list…"));
    EXPECT_EQ(model_->view.focused_source, focus);
    model_->use_saved_source(first_); // back to the one shown: nothing else changes
    host::release(held_);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    EXPECT_FALSE(in_use("Other list"));
    EXPECT_FALSE(says("Loading the saved list…"));
    EXPECT_EQ(model_->view.focused_source, focus);
}

TEST_F(SwitchingApp, NothingIsMissingWhileAFoundChannelsSourceOpens)
{
    model_->begin_search();
    model_->set_query("Other 7");
    ASSERT_TRUE(poll_until([&] { return !model_->search_loading(); }));
    const auto results = model_->search_results("Other 7");
    ASSERT_EQ(results.size(), 1u);
    hold_open();
    ASSERT_TRUE(model_->activate_search_result(results[0]));
    idle();
    ASSERT_TRUE(model_->opening());
    EXPECT_FALSE(says("No channels match"));
    press(Action::r3); // the guide
    ASSERT_TRUE(app_->guide_open());
    EXPECT_FALSE(says("No channels match"));
    EXPECT_TRUE(says("Loading…"));
    EXPECT_EQ(model_->search_empty_text(), "No matches yet. The channel list is still loading.");
    host::release(held_);
    ASSERT_TRUE(list_shown(*model_));
    EXPECT_EQ(model_->selected_source_id(), kOther);
    make_app();
    model_->set_query("nothing like it");
    idle();
    EXPECT_TRUE(says("No channels match"));
}

TEST_F(SwitchingApp, HomeHintsOnlyOnceTheListIsIn)
{
    const std::string hint = "Favorite a channel in Live";
    model_->view.tab = 0;
    make_app();
    ASSERT_TRUE(says(hint));
    model_->toggle_favorite(3);
    ASSERT_NO_FATAL_FAILURE(restart(0));
    EXPECT_TRUE(says("Favorites"));
    EXPECT_FALSE(says(hint));
    EXPECT_FALSE(says("Watch channels to build"));
    host::release(held_);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    EXPECT_FALSE(says(hint)); // there is one
    EXPECT_TRUE(says("Watch channels to build"));
}

TEST_F(SwitchingApp, NoScreenCallsAListEmptyBeforeItIsIn)
{
    ASSERT_NO_FATAL_FAILURE(restart(2));
    EXPECT_TRUE(says("Loading…"));
    model_->view.vod_kind = 0;
    model_->view.vod_all = true;
    make_app();
    EXPECT_FALSE(says("No matching titles"));
    EXPECT_TRUE(says("Loading…"));
    model_->view.vod_kind = -1;
    model_->view.tab = 5;
    make_app();
    EXPECT_FALSE(says("None yet"));
    EXPECT_TRUE(says("Loading…"));
    model_->view.tab = 0;
    make_app();
    press(Action::north);
    ASSERT_TRUE(says("PICTURE SIZE"));
    EXPECT_FALSE(says("Not listed by this source"));
    EXPECT_FALSE(says("channels match"));
    EXPECT_TRUE(says("Loading…"));
    host::release(held_);
    ASSERT_TRUE(list_shown(*model_));
    idle(60);
    EXPECT_TRUE(says("channels match"));
}

// A grid opened on the old channels goes at the swap, and the browser under it works again.
TEST_F(SwitchingApp, MultiviewEndsWithTheSourceItWasOpenedOn)
{
    host::set_preview(true);
    app_->configure_preview([](unsigned old, const ptv::ImagePixels &) { return old ? old : 91u; },
                            [](unsigned) {});
    ASSERT_NO_FATAL_FAILURE(choose_other());
    press(Action::l3);
    idle(60);
    const auto starts = host::preview_starts();
    ASSERT_NO_FATAL_FAILURE(read_other());
    idle(60);
    ASSERT_EQ(model_->selected_source_id(), kOther);
    press(Action::confirm); // the tile, full screen
    ptv::PlayRequest request;
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.library_source, kOther);
    press(Action::menu, 0); // only the browser under the grid takes it
    EXPECT_TRUE(model_->refreshing());
    EXPECT_GT(starts, 0u);
    app_->stop_preview();
    ASSERT_TRUE(poll_until([&] { return host::preview_starts() == host::preview_stops(); }));
    host::set_preview(false);
}

// Whatever is pressed around a swap plays a channel of the source shown, and never in its frame.
TEST_F(SwitchingApp, AnyPressAroundASwapIsSafe)
{
    host::set_preview(true);
    const Action actions[] = {Action::confirm, Action::north,     Action::west,      Action::touch,
                              Action::r3,      Action::page_next, Action::jump_next, Action::l3,
                              Action::back,    Action::page_prev, Action::jump_prev};
    unsigned seed = 1;
    const auto next = [&] { return seed = seed * 1103515245u + 12345u, (seed >> 16) & 0x7fffu; };
    for (int round = 0; round < 60; ++round)
    {
        SCOPED_TRACE(round);
        const auto target = model_->chosen_source_id() == kOther ? first_ : kOther;
        hold_open();
        model_->use_saved_source(target);
        const auto poke = [&]
        {
            hui::InputFrame input;
            input.connected = true;
            if (next() % 3 == 0)
                input.nav = next() % 2 ? Direction::down : Direction::right;
            else
            {
                input.pressed = hui::action_bit(actions[next() % std::size(actions)]);
                input.held = input.pressed;
            }
            const auto shown = model_->selected_source_id();
            frame(input);
            ptv::PlayRequest request;
            if (model_->take_play_request(&request))
            {
                EXPECT_EQ(request.library_source, model_->selected_source_id());
                EXPECT_EQ(shown, model_->selected_source_id()) << "in the frame of the swap";
            }
            if (host::keyboard_requests() != 0)
                host::cancel_keyboard();
        };
        for (int i = 0; i < 12; ++i)
            poke();
        host::release(held_);
        for (int i = 0; i < 4000 && model_->opening(); ++i)
            poke();
        for (int i = 0; i < 6; ++i)
            poke();
    }
    host::set_preview(false);
}

// Without the v2 tables, order and on/off say they could not be saved.
TEST_F(AppTest, SourceOrderAndOffSayWhenTheyCannotBeSaved)
{
    const auto playlist = model_->selected_source_id();
    const auto first = add_test_playlist(0);
    ASSERT_GT(first, 4);
    model_->use_saved_source(playlist);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    app_.reset();
    model_->close();
    model_.reset();
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open((dir_ + "/prosperotv-library.sqlite3").c_str(), &db), SQLITE_OK);
    EXPECT_EQ(sqlite3_exec(db,
                           "DROP TABLE source_prefs; CREATE VIEW source_prefs AS SELECT 1 AS "
                           "source",
                           nullptr, nullptr, nullptr),
              SQLITE_OK);
    sqlite3_close(db);
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
    make_app();
    model_->take_notices();
    const auto said = [&]
    {
        bool found = false;
        for (const auto &notice : model_->take_notices())
            found = found || notice.code == ptv::NoticeCode::source_not_saved;
        return found;
    };
    EXPECT_FALSE(model_->move_source(first, -1));
    EXPECT_TRUE(said());
    EXPECT_FALSE(model_->set_source_enabled(first, false));
    EXPECT_TRUE(said());
    // A move that is not possible says nothing.
    EXPECT_FALSE(model_->move_source(first, 1));
    EXPECT_FALSE(said());
}

// After a restart the panel agrees with the row: the last refresh did not work.
TEST_F(AppTest, AFailedRefreshStillShowsAfterARestart)
{
    const auto playlist = model_->selected_source_id();
    host::set_network(false, playlist_);
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(model_->source_prefs(playlist).outcome, ptv::SourceOutcome::offline);
    ASSERT_TRUE(model_->set_schedule(playlist, ptv::RefreshSchedule::manual)); // none at open
    app_.reset();
    model_->close();
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
    make_app();
    ASSERT_FALSE(model_->refreshing());
    EXPECT_EQ(model_->health(playlist), ptv::SourceHealth::stale);
    EXPECT_EQ(model_->level(), ptv::Level::warning);
    EXPECT_NE(model_->source_detail().find("no internet at the last refresh"), std::string::npos)
        << model_->source_detail();
    // A refresh that works puts it right.
    host::set_network(true, playlist_);
    model_->refresh();
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(model_->source_prefs(playlist).outcome, ptv::SourceOutcome::ok);
    EXPECT_EQ(model_->health(playlist), ptv::SourceHealth::ready);
}

// A last channel from a source that is Off is not where the app opens; the saved choice is.
TEST_F(AppTest, StartupIgnoresALastChannelFromAnOffSource)
{
    const auto first = add_test_playlist(0);
    const auto second = add_test_playlist(1);
    ASSERT_EQ(model_->selected_source_id(), second);
    const auto reopen = [&](bool first_on)
    {
        app_.reset();
        model_->close();
        model_.reset();
        auto settings = ptv::load_settings(dir_);
        settings.resume_last = true;
        ASSERT_TRUE(ptv::save_settings(dir_, settings));
        {
            ptv::Library saved;
            ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
            ASSERT_TRUE(saved.remember_channel(first, "some-channel"));
            ASSERT_TRUE(saved.select_source(second));
            ASSERT_TRUE(saved.set_source_enabled(first, first_on));
        }
        model_ = std::make_unique<ptv::Model>(dir_);
        ASSERT_TRUE(opened(*model_));
        make_app();
    };
    reopen(true);
    EXPECT_EQ(model_->selected_source_id(), first); // resumed, as before
    reopen(false);
    EXPECT_EQ(model_->selected_source_id(), second);
}

// With no source in use and every one Off, Live TV says so; the phone marks them and refuses.
TEST_F(AppTest, EverySourceOff)
{
    const auto playlist = model_->selected_source_id();
    EXPECT_FALSE(model_->all_sources_off());
    model_->use_saved_source(1);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    ASSERT_EQ(model_->selected_source_id(), 1);
    ASSERT_TRUE(model_->set_source_enabled(playlist, false));
    EXPECT_TRUE(model_->all_sources_off());
    std::string response;
    ASSERT_EQ(model_->remote_sources("", response), 200);
    EXPECT_NE(response.find("\"id\":" + std::to_string(playlist)), std::string::npos);
    EXPECT_NE(response.find("\"off\":true"), std::string::npos) << response;
    EXPECT_EQ(model_->remote_sources(
                  R"({"operation":"select","id":)" + std::to_string(playlist) + "}", response),
              409);
    EXPECT_NE(response.find("turned off"), std::string::npos);
    EXPECT_EQ(model_->selected_source_id(), 1);
    ASSERT_TRUE(model_->set_source_enabled(playlist, true));
    EXPECT_FALSE(model_->all_sources_off());
}

// A source never refreshed says so in its row, whether or not it is in use.
TEST_F(AppTest, ASourceNeverRefreshedSaysSo)
{
    std::string response;
    const std::string body =
        R"({"operation":"save","id":0,"kind":1,"schedule":2,"url":"https://lists.example.invalid/never.m3u","name":"Never"})";
    ASSERT_EQ(model_->remote_sources(body, response), 200);
    ASSERT_TRUE(list_shown(*model_));
    for (int i = 0; i < 400 && model_->refreshing(); ++i)
    {
        idle(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::int64_t never = 0;
    for (const auto &source : model_->saved_sources())
        if (source.name == "Never")
            never = source.id;
    ASSERT_GT(never, 4);
    // Saved and refreshed on save; another source in use, and its list file gone.
    model_->use_saved_source(2);
    ASSERT_TRUE(list_shown(*model_));
    idle();
    app_.reset();
    model_->close();
    model_.reset();
    {
        ptv::Library saved;
        ASSERT_TRUE(saved.open(dir_ + "/prosperotv-library.sqlite3"));
        sqlite3 *db = nullptr;
        ASSERT_EQ(sqlite3_open((dir_ + "/prosperotv-library.sqlite3").c_str(), &db), SQLITE_OK);
        ASSERT_EQ(sqlite3_exec(db,
                               "UPDATE source_prefs SET outcome=0,outcome_unix=NULL,ok_unix=NULL",
                               nullptr, nullptr, nullptr),
                  SQLITE_OK);
        sqlite3_close(db);
    }
    std::filesystem::remove(dir_ + "/prosperotv-source-" + std::to_string(never) + ".sqlite3");
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
    make_app();
    EXPECT_EQ(model_->source_list_unix(never), 0);
    EXPECT_GT(model_->source_list_unix(2), 0); // the one in use: its saved list
    EXPECT_NE(app_->sources_row_state(never).find("Not refreshed yet"), std::string::npos)
        << app_->sources_row_state(never);
    EXPECT_EQ(app_->sources_row_state(2).find("Not refreshed yet"), std::string::npos)
        << app_->sources_row_state(2);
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
    source_menu("HTTP settings");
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
    source_menu("Edit");   // its three-step form
    EXPECT_EQ(host::keyboard_title(), "Xtream server (1 of 3)");
    host::cancel_keyboard(); // The system keyboard reports no answer.
    idle();
    move(Direction::up);
    source_menu("HTTP settings");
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
    source_menu("XMLTV guide");
    EXPECT_NE(host::keyboard_title().find("XMLTV URL"), std::string::npos);
    host::cancel_keyboard();
    idle();
    source_menu("HTTP settings");
    press(Action::confirm); // Custom user agent: the HTTP form.
    EXPECT_EQ(host::keyboard_title(), "Source user agent (1 of 3)");
    host::cancel_keyboard();
    idle();
    source_menu("HTTP settings");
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
    press(Action::back); // From the list, Circle leads to Live TV as before.
    EXPECT_NE(app_->tab(), 4);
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
    press(Action::back); // The menu closed for the form: Circle leaves the tab.
    EXPECT_NE(app_->tab(), 4);
}

TEST_F(AppTest, SourceMenuRemoveTakesOneCross)
{
    ASSERT_EQ(model_->selected_source_id(), 2);
    for (int tab = 0; tab < 3; ++tab)
        press(Action::page_next);
    ASSERT_EQ(app_->tab(), 4);
    remove_focused_source();
    ASSERT_NE(model_->saved_source(2), nullptr);
    EXPECT_TRUE(model_->saved_source(2)->url.empty());
    EXPECT_EQ(model_->selected_source_id(), 1);
    EXPECT_FALSE(model_->has_catalog());
    EXPECT_EQ(app_->tab(), 4);

    app_.reset();
    model_->close();
    model_ = std::make_unique<ptv::Model>(dir_);
    ASSERT_TRUE(opened(*model_));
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
    press(Action::back); // No panel opened: Circle leads to Live TV.
    EXPECT_NE(app_->tab(), 4);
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
    ASSERT_TRUE(opened(*model_));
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
    ASSERT_TRUE(opened(*model_));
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

    // The playlist's menu has no address row.
    move(Direction::up);
    const auto schedule = model_->saved_source(2)->schedule;
    source_menu("Refresh schedule");
    EXPECT_NE(model_->saved_source(2)->schedule, schedule);
    press(Action::back);
    move(Direction::down);

    source_menu("Server addresses"); // kA, Add address, the suggestion, Check all addresses.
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
    host::set_keyboard_text(kC);
    press(Action::confirm); // its menu: Edit address first
    press(Action::confirm);
    idle();
    EXPECT_EQ(host::keyboard_requests(), prompts + 1);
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
    press(Action::back);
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
    settings_row("Unlock parental controls");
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
    settings_row("Unlock parental controls");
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
    move(Direction::right);
    press(Action::confirm); // Next drive, then the question opens on Cancel again.
    ASSERT_TRUE(app_->storage_open());
    move(Direction::right);
    move(Direction::right);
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
    move(Direction::right);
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
    ASSERT_TRUE(opened(*model_));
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
    g_traced.clear();
    ptv::diag::set_forced(true);
    ptv::diag::set_sink([](const char *line) { g_traced.emplace_back(line); });
    host::set_network(true, playlist_, 3000);
    press(Action::menu, 2);
    ASSERT_TRUE(model_->refreshing());
    source_menu("HTTP settings");
    EXPECT_EQ(app_->tab(), 4);
    EXPECT_TRUE(traced("An update is running"));
    press(Action::back);
    // Edit and XMLTV guide say so too and keep the menu open.
    for (const char *row : {"Edit", "XMLTV guide"})
    {
        g_traced.clear();
        source_menu(row);
        EXPECT_TRUE(traced("An update is running")) << row;
        EXPECT_EQ(host::keyboard_requests(), 0) << row;
        press(Action::page_next); // The open menu owns L1/R1.
        EXPECT_EQ(app_->tab(), 4) << row;
        press(Action::back);
    }
    ASSERT_TRUE(model_->refreshing());
    ptv::diag::set_sink(nullptr);
    ptv::diag::set_forced(false);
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
    press(Action::back);
    EXPECT_TRUE(model_->provider_category().empty());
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
    press(Action::west);
    press(Action::confirm);
    EXPECT_EQ(model_->folder(), "Football");
    EXPECT_EQ(model_->visible_count(), 1u);
    EXPECT_TRUE(app_->accepts_remote_search());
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
        {Button::options, "Record / Remind / Scheduled programmes / Update / Match XMLTV"},
        {Button::l1, "Day", Button::r1}};
    hui::ui::HintLayout layout;
    layout.size = 30.0f;
    layout.text_size = 21.0f;
    layout.cy = 983.0f;
    const float natural = hui::ui::measure_hints(fonts, hints, 2, layout);
    const auto roomy = ptv::fit_hints(fonts, hints, 2, layout, natural + 1.0f);
    EXPECT_EQ(roomy.size, layout.size);
    EXPECT_EQ(roomy.text_size, layout.text_size);
    const auto narrow = ptv::fit_hints(fonts, hints, 2, layout, natural * 0.6f);
    EXPECT_LE(hui::ui::measure_hints(fonts, hints, 2, narrow), natural * 0.6f);
    EXPECT_LT(narrow.size, layout.size);
    EXPECT_LT(narrow.text_size, layout.text_size);
    EXPECT_EQ(narrow.cy, layout.cy);
}

// The sheets' legends draw the buttons' shapes, not their names, and stay
// inside their panels in a long language and right to left as well.
TEST_F(AppTest, SheetLegendsAreButtonShapesInsideTheirPanels)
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
        EXPECT_GT(shapes_in(960.0f, 1045.0f, ptv::kMargin, ptv::kWidth - ptv::kMargin), 20)
            << language;
        press(Action::back);
        press(Action::touch); // the provider categories
        EXPECT_GT(shapes_in(890.0f, 930.0f, 360.0f, 1560.0f), 6) << language;
        press(Action::back);
    }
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

    // Down goes to the next letter that has channels: C, then M, then T.
    move(Direction::down);
    EXPECT_EQ(position(), model_->letter_start(3));
    EXPECT_EQ(model_->channel(model_->visible(static_cast<unsigned>(position()))).name, "Cedar 0");
    move(Direction::down);
    EXPECT_EQ(position(), model_->letter_start(13));
    move(Direction::down);
    EXPECT_EQ(position(), model_->letter_start(20));
    move(Direction::down); // nothing after T
    EXPECT_EQ(position(), model_->letter_start(20));
    move(Direction::up);
    EXPECT_EQ(position(), model_->letter_start(13));

    // Cross on a letter does not play: it hands the focus to its channels.
    press(Action::confirm);
    ptv::PlayRequest request;
    EXPECT_FALSE(model_->take_play_request(&request));
    EXPECT_FALSE(app_->on_letters());
    press(Action::confirm);
    ASSERT_TRUE(model_->take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Moss 0");
}

TEST_F(AppTest, CircleAndLeftLeaveTheLetters)
{
    use_playlist(lettered_playlist());
    for (int i = 0; i < 5; ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::up); // '#'
    EXPECT_EQ(position(), 0);
    press(Action::back);
    EXPECT_FALSE(app_->on_letters());
    EXPECT_EQ(app_->tab(), 1);
    for (int i = 0; i < 5; ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    move(Direction::left);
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
    make_app();
    EXPECT_EQ(position(), 100000);
    EXPECT_LT(frame_.scene.instances().size(), with_sixty * 2);

    // A held R2 turns pages for as long as it is held.
    hold(Action::jump_next, 180);
    idle(20);
    const int after_pages = position();
    EXPECT_GT(after_pages, 100000);

    // The letters: from the last column onto the rail, then to another letter.
    for (int i = 0; i < 6 && !app_->on_letters(); ++i)
        move(Direction::right);
    ASSERT_TRUE(app_->on_letters());
    const int letter = model_->letter_at(static_cast<unsigned>(position()));
    move(Direction::up);
    idle(30);
    EXPECT_EQ(model_->letter_at(static_cast<unsigned>(position())), letter - 1);
    EXPECT_EQ(position(), model_->letter_start(letter - 1));
    press(Action::back);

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
    app_ = std::make_unique<ptv::App>(*model_, font_set().fonts, 7u, settings, "test");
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
    EXPECT_FALSE(frame_.overlay.empty()); // the notice at the top right
    press(Action::page_next);
    EXPECT_EQ(app_->tab(), 2);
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
            ASSERT_TRUE(opened(*model_));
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
        ASSERT_TRUE(opened(*model_));
        model_->view.tab = preview ? 4 : 1; // no preview yet, so the address check may begin
        ptv::Settings settings;
        settings.live_preview = preview;
        app_ = std::make_unique<ptv::App>(*model_, font_set().fonts, 7u, settings, "test");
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
        ASSERT_TRUE(opened(*model_));
        model_->view.tab = preview ? 4 : 1;
        ptv::Settings settings;
        settings.live_preview = preview;
        app_ = std::make_unique<ptv::App>(*model_, font_set().fonts, 7u, settings, "test");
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
    settings_row("Unlock parental controls");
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
    app_ = std::make_unique<ptv::App>(*model_, font_set().fonts, 7u, settings, "test");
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
    ptv::Shared shared(*model_, font_set().fonts, {});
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
