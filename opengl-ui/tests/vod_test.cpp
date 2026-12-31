// ProsperoTV - Provider VOD, saved copies, controller navigation and playback.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
#include "tv/locale_format.hpp"
#include "tv/title_text.hpp"
#include "tv/vod.hpp"
#include "tv/vod_screen.hpp"
#include "tv/playback_osd.hpp"
#include "iptv_input.h"
#include "host_platform.hpp"
#include "ui_thread_check.hpp"
#include "iptv_store.h"
#include "typing.hpp"
#include <gtest/gtest.h>
#include <type_traits>
#include <sqlite3.h>
#include <chrono>
#include <algorithm>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
class VodTest : public UiThreadChecked
{
  protected:
    static constexpr std::int64_t kServer = 5;
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-vod-XXXXXX";
        dir = mkdtemp(pattern);
        host::set_network(true, "");
        host::set_network_piece(1);
        response(
            "get_vod_categories",
            R"([{"category_id":1,"category_name":"US"},{"category_id":2,"category_name":"Movies","parent_id":1},{"category_id":3,"category_name":"Kids","parent_id":2}])");
        response(
            "get_vod_streams",
            R"([{"stream_id":10,"name":"Alpha movie","container_extension":"mkv","category_id":3,"stream_icon":"https://image.invalid/10.png"},{"stream_id":11,"name":"Beta movie","container_extension":"mp4","category_id":2},{"stream_id":10,"name":"Duplicate"}])");
        response("get_series_categories", R"([{"category_id":4,"category_name":"Comedy"}])");
        response(
            "get_series",
            R"([{"series_id":20,"name":"A show","cover":"https://image.invalid/show.jpg","category_id":4}])");
        std::string series;
        iptv::BuildXtreamSeriesUrl(account, "20", &series);
        reply(
            series,
            R"({"info":{"name":"A show"},"episodes":{"10":[{"id":200,"title":"Finale","episode_num":1,"container_extension":"mp4"}],"2":[{"id":201,"title":"Later","episode_num":10,"container_extension":"mkv"},{"id":202,"title":"Earlier","episode_num":2,"container_extension":"mp4"}]}})");
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3,
                                2,
                                "Test account",
                                account.server_url,
                                account.username,
                                account.password,
                                {},
                                ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        // A second source with nothing on demand, to switch to.
        ptv::SavedSource server{kServer,
                                5,
                                "Test server",
                                "http://tvheadend.invalid:9981",
                                {},
                                {},
                                {},
                                ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&server));
        ASSERT_TRUE(library.select_source(3));
        auto catalog =
            iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Live\nhttps://stream.invalid/live.ts\n",
                                   iptv::XtreamSourceId(account));
        ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", catalog),
                  iptv::StoreStatus::ok);
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    void reply(const std::string &url, std::string_view body)
    {
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path) << body;
        host::set_network_response(url, path);
    }
    void response(std::string_view action, std::string_view body)
    {
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, action, &url));
        reply(url, body);
    }
    bool settle(ptv::Model &model)
    {
        for (int i = 0; i < 500; ++i)
        {
            model.poll();
            if (!model.vod().busy() && !model.vod().requested() && !model.refreshing() &&
                !model.reading())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    // The menu's counts come from summaries read on the worker.
    void settle_counts(ptv::Model &model)
    {
        for (int i = 0; i < 500 && model.search_loading(); ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    // Home's resume reads a show's episodes on the worker before it asks for playback.
    bool await_play(ptv::Model &model, ptv::PlayRequest *request)
    {
        for (int i = 0; i < 500; ++i)
        {
            if (model.take_play_request(request))
                return true;
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    // The live refresh answers with one channel.
    void live_answers()
    {
        response("", R"({"user_info":{"auth":1}})");
        response("get_live_categories", "[]");
        response("get_live_streams", R"([{"stream_id":1,"name":"Live"}])");
    }
    // Saved times are whole seconds: what follows is saved in a later one.
    static void next_second()
    {
        const auto now = std::time(nullptr);
        while (std::time(nullptr) == now)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    bool settle_refetch(ptv::Model &model)
    {
        for (int i = 0; i < 2000; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.refetching_on_demand() && !model.vod().busy() &&
                !model.vod().requested() && !model.search_loading())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    // The Xtream actions asked for since request `from`, in order.
    static std::vector<std::string> actions_since(std::size_t from)
    {
        std::vector<std::string> actions;
        const auto requests = host::requests();
        for (std::size_t i = from; i < requests.size(); ++i)
        {
            const auto at = requests[i].url.find("action=");
            if (at == std::string::npos)
                continue;
            auto action = requests[i].url.substr(at + 7);
            action.resize(std::min(action.size(), action.find('&')));
            actions.push_back(std::move(action));
        }
        return actions;
    }
    static long count_of(const std::vector<std::string> &actions, std::string_view action)
    {
        return std::count(actions.begin(), actions.end(), action);
    }
    static constexpr char kThreeMovies[] =
        R"([{"stream_id":10,"name":"Alpha movie","container_extension":"mkv","category_id":3},{"stream_id":11,"name":"Beta movie","container_extension":"mp4","category_id":2},{"stream_id":12,"name":"Gamma movie","container_extension":"mp4","category_id":2}])";
    const iptv::XtreamCredentials account{"https://provider.invalid/sub", "user@home", "p&ss"};
    std::string dir;
    int number = 0;
};

TEST_F(VodTest, HomeResumesOfflineWithoutLoadingVodAndRechecksHiddenAndParentalRules)
{
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
        model.close();
    }
    host::set_network(false, "");
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    EXPECT_EQ(model.vod().catalog().size(), 0u);
    auto rows = model.home_items();
    ASSERT_EQ(rows[0].size(), 1u);
    EXPECT_EQ(rows[0][0].title, "Alpha movie");
    EXPECT_EQ(rows[0][0].position_us, 12000000u);
    ASSERT_TRUE(model.play_home(id, true));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.start_position_us, 12000000u);
    EXPECT_EQ(request.urls[0], "https://provider.invalid/sub/movie/user%40home/p%26ss/10.mkv");
    ASSERT_TRUE(model.hide_category("US / Movies", true));
    EXPECT_TRUE(model.home_items()[0].empty());
    EXPECT_FALSE(model.play_home(id, true));
    ASSERT_TRUE(model.hide_category("US / Movies", false));
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    model.parental_action(ptv::Model::ParentalAction::unlock);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    ASSERT_TRUE(model.set_category_rule("US / Movies", 1));
    model.parental_action(ptv::Model::ParentalAction::lock);
    EXPECT_TRUE(model.home_items()[0].empty());
    EXPECT_FALSE(model.play_home(id, true));
    model.parental_action(ptv::Model::ParentalAction::unlock);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    EXPECT_FALSE(model.home_items()[0].empty());
    EXPECT_FALSE(model.finish_vod(request, 100000000, 100000000, true));
    EXPECT_TRUE(model.home_items()[0].empty());
    model.close();
}

TEST_F(VodTest, HomeEpisodesRetainTheirShowsParentalPolicyAcrossRestart)
{
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.view.vod_series_group = "Comedy";
        model.view.vod_series_adult = true;
        model.view.vod_series_name = "Adult show";
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_FALSE(model.finish_vod(request, 10000000, 100000000, false));
        model.close();
    }
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    ASSERT_EQ(model.home_items()[0].size(), 1u);
    const auto id = model.home_items()[0][0].id;
    model.view.vod_series_group = "Another category";
    model.view.vod_series_adult = false;
    ASSERT_TRUE(model.play_home(id, true));
    EXPECT_EQ(model.view.vod_series_group, "Another category");
    EXPECT_FALSE(model.view.vod_series_adult);
    ptv::PlayRequest resumed;
    ASSERT_TRUE(await_play(model, &resumed));
    EXPECT_EQ(resumed.series_id, "20");
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    EXPECT_TRUE(model.home_items()[0].empty());
    EXPECT_FALSE(model.play_home(id, true));
    model.close();
}

TEST_F(VodTest, ColdHomeEpisodeAutoplayUsesIndependentSavedSeries)
{
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.view.vod_series_group = "Comedy";
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(2)); // Season 2, episode 2.
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        model.close();
    }
    host::set_network(false, "");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model)); // the saved list is read on the worker
    ASSERT_EQ(model.vod().catalog().size(), 2u);
    ASSERT_TRUE(model.play_home(id, true));
    ptv::PlayRequest request;
    ASSERT_TRUE(await_play(model, &request));
    EXPECT_EQ(request.start_position_us, 12000000u);
    EXPECT_EQ(model.vod().catalog()[0].name, "Alpha movie");
    model.close(); // Foreground playback closes the menu workers.
    ASSERT_TRUE(model.finish_vod(request, 100000000, 100000000, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_NE(request.channel_id, id);
    EXPECT_EQ(request.series_id, "20");
    EXPECT_EQ(request.start_position_us, 0u);
    ASSERT_TRUE(model.hide_category("Comedy", true));
    EXPECT_FALSE(model.finish_vod(request, 100000000, 100000000, true));
    ASSERT_TRUE(model.hide_category("Comedy", false));
    auto stale = request;
    stale.source_id++;
    EXPECT_FALSE(model.finish_vod(stale, 100000000, 100000000, true));
    ASSERT_TRUE(model.finish_vod(request, 100000000, 100000000, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_FALSE(model.finish_vod(request, 100000000, 100000000, true));
    EXPECT_EQ(model.vod().catalog()[0].name, "Alpha movie");
}

TEST_F(VodTest, MissingHomeSeriesFetchCanCancelAndFallsBackToSavedEpisode)
{
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(2)); // Season 2, episode 2.
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    const auto series_cache = dir + "/prosperotv-xtream-catalog.sqlite3.vod-2-" +
                              std::to_string(iptv::CustomSourceId("20")) + ".sqlite3";
    ASSERT_TRUE(std::filesystem::remove(series_cache));
    host::set_network(true, "", 15000);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(model.play_home(id, true));
    ptv::PlayRequest request;
    model.poll(); // Cancellation must also stop an active worker.
    EXPECT_FALSE(model.take_play_request(&request));
    std::string phone_response;
    EXPECT_EQ(model.remote_browse(R"({"operation":"list"})", phone_response), 409);
    EXPECT_NE(phone_response.find("episode loading"), phone_response.npos);
    ASSERT_TRUE(model.cancel_home_play());
    model.poll();
    EXPECT_FALSE(model.take_play_request(&request));
    ASSERT_TRUE(model.play_home(id, true));
    model.poll();
    model.use_saved_source(kServer);
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
    model.use_saved_source(3);
    ASSERT_TRUE(model.open()); // nothing is let in while closed
    ASSERT_TRUE(model.play_home(id, true));
    const auto started = std::chrono::steady_clock::now();
    bool ready = false;
    for (int i = 0; i < 2500 && !ready; ++i)
    {
        model.poll();
        ready = model.take_play_request(&request);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(ready);
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(12));
    EXPECT_EQ(request.channel_id, id);
    EXPECT_FALSE(model.finish_vod(request, 100000000, 100000000, true));
    EXPECT_TRUE(model.vod().catalog().empty());
    model.save_vod_progress(id, 12000000, 100000000);
    host::set_network(true, "");
    ASSERT_TRUE(model.play_home(id, true));
    ready = false;
    for (int i = 0; i < 500 && !ready; ++i)
    {
        model.poll();
        ready = model.take_play_request(&request);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(ready);
    model.close();
    EXPECT_TRUE(model.finish_vod(request, 100000000, 100000000, true));
    EXPECT_TRUE(model.take_play_request(&request));
    EXPECT_NE(request.channel_id, id);
}

TEST_F(VodTest, HomeSnapshotBoundAndSourceFingerprintSurviveRestart)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
    for (int i = 0; i < 55; ++i)
    {
        iptv::Channel item;
        item.id = "movie-" + std::to_string(i);
        item.name = item.id;
        item.url = "https://stream.invalid/movie.mkv";
        item.group_title = "General";
        item.alternate_group_titles = {"Restricted", "US"};
        item.http_user_agent = "Test player";
        item.alternate_urls = {"https://backup.invalid/movie.mkv"};
        ASSERT_TRUE(library.remember_vod(3, 42, item, "series-1", 1000 + i));
        ASSERT_TRUE(library.save_playback_progress(item.id, 10, 100));
    }
    ASSERT_TRUE(library.close());
    ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
    auto rows = library.unfinished_vod(3, 42);
    ASSERT_EQ(rows.size(), 50u);
    EXPECT_EQ(rows.front().channel.id, "movie-54");
    EXPECT_EQ(rows.back().channel.id, "movie-5");
    EXPECT_EQ(rows.front().channel.alternate_group_titles[0], "Restricted");
    EXPECT_EQ(rows.front().channel.http_user_agent, "Test player");
    EXPECT_EQ(rows.front().channel.alternate_urls.size(), 1u);
    EXPECT_EQ(rows.front().series, "series-1");
    const auto started = library.last_series_episode(3, 42, "series-1");
    ASSERT_TRUE(started.has_value());
    EXPECT_EQ(started->channel.id, "movie-54");
    EXPECT_EQ(started->position_us, 10u);
    EXPECT_FALSE(library.last_series_episode(3, 42, "series-2").has_value());
    EXPECT_FALSE(library.last_series_episode(3, 43, "series-1").has_value());
    EXPECT_FALSE(library.last_series_episode(2, 42, "series-1").has_value());
    EXPECT_FALSE(library.last_series_episode(3, 42, "").has_value());
    EXPECT_TRUE(library.unfinished_vod(3, 43).empty());
    EXPECT_TRUE(library.unfinished_vod(2, 42).empty());
    iptv::Channel bad = rows.front().channel;
    EXPECT_FALSE(library.remember_vod(3, 42, bad, "group\nshow\nextra", 2000));
    EXPECT_FALSE(library.remember_vod(3, 42, bad, "group\nshow\r", 2000));
    EXPECT_FALSE(library.remember_vod(3, 42, bad, "group\n" + std::string(2049, 'x'), 2000));
    bad.url = "file:///secret";
    EXPECT_FALSE(library.remember_vod(3, 42, bad, "", 2000));
    ASSERT_TRUE(library.save_playback_progress("movie-54", 0, 100));
    EXPECT_EQ(library.unfinished_vod(3, 42).size(), 49u);
    // Watched to its end: still the show's last episode, now without a position.
    const auto finished = library.last_series_episode(3, 42, "series-1");
    ASSERT_TRUE(finished.has_value());
    EXPECT_EQ(finished->channel.id, "movie-54");
    EXPECT_EQ(finished->position_us, 0u);
    EXPECT_EQ(finished->duration_us, 0u);
    auto source = library.sources().front();
    ASSERT_EQ(source.id, 3);
    source.password = "changed";
    ASSERT_TRUE(library.save_source(&source));
    EXPECT_TRUE(library.unfinished_vod(3, 42).empty());
    EXPECT_FALSE(library.last_series_episode(3, 42, "series-1").has_value());
    library.close();
}

TEST_F(VodTest, UnifiedSearchLoadsBothKindsWithoutChangingBrowseAndRoutesSafely)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    const auto browse_id = std::string(model.vod().catalog()[0].id);
    model.begin_search();
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading()) << model.search_status();
    EXPECT_EQ(model.vod().catalog()[0].id, browse_id);
    auto movies = model.search_results("movie");
    ASSERT_EQ(movies.size(), 2u);
    EXPECT_EQ(movies[0].kind, ptv::Model::SearchResult::Kind::movie);
    auto shows = model.search_results("show");
    ASSERT_EQ(shows.size(), 1u);
    EXPECT_EQ(shows[0].kind, ptv::Model::SearchResult::Kind::show);
    ASSERT_TRUE(model.activate_search_vod(movies[0]));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.urls[0], "https://provider.invalid/sub/movie/user%40home/p%26ss/10.mkv");
    ASSERT_TRUE(model.hide_category("US / Movies", true));
    EXPECT_TRUE(model.search_results("movie").empty());
    EXPECT_FALSE(model.activate_search_vod(movies[0]));
    auto stale = shows[0];
    ++stale.source_id;
    EXPECT_FALSE(model.activate_search_vod(stale));
    ASSERT_TRUE(model.activate_search_vod(shows[0]));
    EXPECT_EQ(model.view.vod_series, "20");
    EXPECT_EQ(model.view.vod_kind, static_cast<int>(ptv::VodKind::episodes));
    model.end_search();
    EXPECT_TRUE(model.search_results("show").empty());
    EXPECT_FALSE(model.activate_search_vod(shows[0]));
    model.close();
}

TEST_F(VodTest, CrossSaysWatchOnlyWhereItStartsTheVideo)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    const auto cross = [&](int kind, bool all)
    {
        model.view.vod_kind = kind;
        model.view.vod_all = all;
        model.view.vod_focus = 0;
        screen.enter();
        EXPECT_TRUE(settle(model));
        screen.update();
        hui::ui::Hint hint{};
        EXPECT_EQ(screen.hints(&hint, 1), 1);
        EXPECT_EQ(hint.button, hui::ui::Button::cross);
        return std::string(hint.label);
    };
    EXPECT_EQ(cross(-1, false), "Open");                                     // the Movies row
    EXPECT_EQ(cross(static_cast<int>(ptv::VodKind::movies), false), "Open"); // Browse all
    EXPECT_EQ(cross(static_cast<int>(ptv::VodKind::movies), true), "Watch");
    EXPECT_EQ(cross(static_cast<int>(ptv::VodKind::series), true), "Open"); // a show's episodes
    model.view.vod_series = "20";
    EXPECT_EQ(cross(static_cast<int>(ptv::VodKind::episodes), true), "Watch");
    model.close();
}

TEST_F(VodTest, SourceCountsCoverChannelsFilmsAndShows)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.counts().channels, 1u);
    EXPECT_FALSE(model.counts().movies.has_value()); // no saved lists yet
    EXPECT_FALSE(model.counts().shows.has_value());
    model.set_vod_overview(true);
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading()) << model.search_status();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.counts().movies, 2u);
    EXPECT_EQ(model.counts().shows, 1u);
    model.close();
    // The saved lists count on the next start, without being read in full.
    ptv::Model again(dir);
    ASSERT_TRUE(again.open());
    ASSERT_TRUE(settle(again));
    EXPECT_EQ(again.counts().movies, 2u);
    EXPECT_EQ(again.counts().shows, 1u);
    again.close();
}
TEST_F(VodTest, PlaylistCountsItsLiveChannelsFilmsAndShows)
{
    const std::string playlist = dir + "/plus.m3u";
    std::ofstream(playlist) << "#EXTM3U\n"
                               "#EXTINF:-1 group-title=\"News\",Live\n"
                               "https://provider.invalid/sub/user/pass/1.ts\n"
                               "#EXTINF:-1 group-title=\"Movies\",Film one\n"
                               "https://provider.invalid/sub/movie/user/pass/42.mkv\n"
                               "#EXTINF:-1 group-title=\"Movies\",Film two\n"
                               "https://provider.invalid/sub/movie/user/pass/43.mkv\n"
                               "#EXTINF:-1 group-title=\"Series\",Show A S01E01\n"
                               "https://provider.invalid/sub/series/user/pass/501.mkv\n"
                               "#EXTINF:-1 group-title=\"Series\",Show A S01E02\n"
                               "https://provider.invalid/sub/series/user/pass/502.mkv\n"
                               "#EXTINF:-1 group-title=\"Series\",Show B S01E01\n"
                               "https://provider.invalid/sub/series/user/pass/601.mkv\n";
    const std::string url = "https://provider.invalid/sub/get.php?username=user&password=pass";
    host::set_network_response(url, playlist);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{4, 1, "Plus", url, {}, {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(4));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.channel_count(), 6u);
    EXPECT_EQ(model.counts().channels, 1u);
    EXPECT_EQ(model.counts().movies, 2u);
    EXPECT_EQ(model.counts().shows, 2u);
    model.close();
}
TEST_F(VodTest, OpenSearchFollowsInitialAndReplacementPlaylistDownloads)
{
    const std::string url = "https://provider.invalid/list.m3u";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{2, 1, "Playlist", url, {}, {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(2));
    }
    reply(url, "#EXTM3U\n#EXTINF:120,First film\nhttps://stream.invalid/movie/first.mp4\n");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search(); // The playlist has not reached the UI thread yet.
    ASSERT_TRUE(settle(model));
    auto results = model.search_results("film");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].title, "First film");
    reply(url, "#EXTM3U\n#EXTINF:120,Replacement film\nhttps://stream.invalid/movie/second.mp4\n");
    model.refresh();
    model.begin_search(); // Reopen the sheet while the replacement is downloading.
    ASSERT_TRUE(settle(model));
    results = model.search_results("film");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].title, "Replacement film");
    ASSERT_TRUE(model.activate_search_vod(results[0]));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.urls[0], "https://stream.invalid/movie/second.mp4");
    model.close();
}

TEST_F(VodTest, ParentalPolicyAppliesToProviderFlagsAndEpisodesOfTheSelectedShow)
{
    response(
        "get_vod_categories",
        R"([{"category_id":3,"category_name":"Kids","is_adult":1},{"category_id":2,"category_name":"General"}])");
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.vod().catalog().size(), 2u);
    EXPECT_TRUE(model.vod().catalog()[0].adult);
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    model.begin_search();
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        test::typing_frame(keys, model);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    EXPECT_TRUE(model.search_results("Alpha").empty());
    EXPECT_EQ(model.search_results("Beta").size(), 1u);
    model.end_search();
    EXPECT_FALSE(model.vod_allowed(0));
    EXPECT_FALSE(model.play_vod(0));
    EXPECT_TRUE(model.vod_allowed(1));
    model.parental_action(ptv::Model::ParentalAction::unlock);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    ASSERT_TRUE(model.parental().unlocked());
    EXPECT_TRUE(model.play_vod(0));
    model.view.vod_series_group = "Kids";
    model.view.vod_series_adult = true;
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.vod().catalog().size(), 3u);
    model.parental_action(ptv::Model::ParentalAction::lock);
    EXPECT_FALSE(model.vod_allowed(0));
    EXPECT_FALSE(model.play_vod(0));
    model.parental_action(ptv::Model::ParentalAction::unlock);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    model.parental_action(ptv::Model::ParentalAction::kids);
    EXPECT_FALSE(model.vod_allowed(0));
    model.view.vod_series_adult = false;
    EXPECT_TRUE(model.vod_allowed(0));
    model.view.vod_series_group = "Comedy";
    EXPECT_FALSE(model.play_vod(0));
    model.close();
}

TEST_F(VodTest, DownloadsNestedCategoriesAndEscapesMovieAndEpisodeCredentials)
{
    const host::NetworkScope network; // as the worker brings it up
    iptv::Catalog catalog;
    std::string error;
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error))
        << error;
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(catalog[0].group_title, "US / Movies / Kids");
    EXPECT_EQ(catalog[0].url, "https://provider.invalid/sub/movie/user%40home/p%26ss/10.mkv");
    EXPECT_EQ(catalog[1].url, "https://provider.invalid/sub/movie/user%40home/p%26ss/11.mp4");
    EXPECT_EQ(catalog[0].tvg_logo, "https://image.invalid/10.png");
    const std::string movie_id(catalog[0].id);
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::episodes, "20", &catalog, nullptr, &error))
        << error;
    ASSERT_EQ(catalog.size(), 3u);
    EXPECT_EQ(catalog[2].url, "https://provider.invalid/sub/series/user%40home/p%26ss/202.mp4");
    EXPECT_EQ(catalog[2].group_title, "Season 2");
    EXPECT_EQ(catalog[2].source_line, 200002u);
    EXPECT_NE(catalog[0].id, movie_id);
}

TEST_F(VodTest, KeepsTheFirstTitlesOfAListLongerThanTheLimit)
{
    const host::NetworkScope network; // as the worker brings it up
    response("get_vod_categories", R"([{"category_id":3,"category_name":"Movies"}])");
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"First","category_id":3},{"stream_id":11,"name":"Second","category_id":3},{"stream_id":12,"name":"Third","category_id":3}])");
    iptv::Catalog catalog;
    std::string error;
    bool truncated = true;
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error, nullptr,
                              nullptr, &truncated, 2))
        << error;
    EXPECT_TRUE(truncated);
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(catalog[0].name, "First");
    EXPECT_EQ(catalog[1].name, "Second");
    EXPECT_TRUE(error.empty());
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error, nullptr,
                              nullptr, &truncated, 3))
        << error;
    EXPECT_FALSE(truncated);
    EXPECT_EQ(catalog.size(), 3u);
}

TEST_F(VodTest, LeavesOutAnEntryTheReaderRefusesAndKeepsTheRest)
{
    const host::NetworkScope network; // as the worker brings it up
    response("get_vod_categories", R"([{"category_id":3,"category_name":"Movies"}])");
    const std::string oversized(iptv::kDefaultMaxFieldBytes + 1, 'k');
    response("get_vod_streams", R"([{"stream_id":10,"name":"First","category_id":3},)"
                                R"({"stream_id":11,"name":")" +
                                    oversized + R"(","category_id":3},)" +
                                    R"({"stream_id":12,"name":"Third","category_id":3}])");
    iptv::Catalog catalog;
    std::string error;
    bool truncated = true;
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error, nullptr,
                              nullptr, &truncated))
        << error;
    EXPECT_FALSE(truncated);
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(catalog[0].name, "First");
    EXPECT_EQ(catalog[1].name, "Third");
}

TEST_F(VodTest, CancellingDownloadDoesNotReportAProviderFailure)
{
    host::set_network(true, "", 60000);
    ptv::VodLibrary library;
    library.configure(account, dir + "/cancel.sqlite3", ptv::RefreshSchedule::manual);
    library.select(ptv::VodKind::movies);
    for (int i = 0; i < 1000 && library.loading(); ++i)
    {
        library.poll(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_FALSE(library.loading());
    library.poll(true);
    ASSERT_TRUE(library.busy());
    library.stop();
    EXPECT_FALSE(library.busy());
    EXPECT_FALSE(library.loaded());
    EXPECT_TRUE(library.status().empty());
}

TEST_F(VodTest, CountsComeFromTheSavedSummaryAndTheListIsReadOnTheWorker)
{
    response("get_vod_categories", R"([{"category_id":3,"category_name":"Movies"}])");
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"First","category_id":3},{"stream_id":11,"name":"Second","category_id":3,"is_adult":"1"}])");
    const auto settle = [](ptv::VodLibrary &library)
    {
        for (int i = 0; i < 2000 && (library.busy() || library.requested()); ++i)
        {
            library.poll(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return !library.busy() && !library.requested();
    };
    ptv::VodLibrary counts;
    counts.configure(account, dir + "/prosperotv-xtream-catalog.sqlite3",
                     ptv::RefreshSchedule::manual);
    counts.select_counts(ptv::VodKind::movies);
    EXPECT_FALSE(counts.summary().valid); // nothing saved yet: the download brings the counts
    ASSERT_TRUE(settle(counts));
    ASSERT_TRUE(counts.summary().valid);
    EXPECT_EQ(counts.summary().titles, 2u);
    ASSERT_EQ(counts.summary().categories.size(), 1u);
    EXPECT_EQ(counts.summary().categories[0].name, "Movies");
    EXPECT_EQ(counts.summary().categories[0].adult, 1u);
    EXPECT_TRUE(counts.catalog().empty()); // the list itself is not held
    EXPECT_TRUE(counts.loaded());
    // Another library finds the summary in the cache without reading the list.
    ptv::VodLibrary again;
    again.configure(account, dir + "/prosperotv-xtream-catalog.sqlite3",
                    ptv::RefreshSchedule::manual);
    again.select_counts(ptv::VodKind::movies);
    EXPECT_TRUE(again.loading()); // the summary is a file read too: the worker
    ASSERT_TRUE(settle(again));
    EXPECT_TRUE(again.summary().valid);
    EXPECT_EQ(again.summary().titles, 2u);
    EXPECT_FALSE(again.requested());
    // The list itself is read on the worker: loading() first, then in place.
    again.select(ptv::VodKind::movies);
    EXPECT_TRUE(again.loading());
    EXPECT_FALSE(again.loaded());
    ASSERT_TRUE(settle(again));
    EXPECT_TRUE(again.loaded());
    ASSERT_EQ(again.catalog().size(), 2u);
    EXPECT_EQ(again.catalog()[1].name, "Second");
    EXPECT_EQ(again.summary().titles, 2u);
    // Back to the counts: the list goes, the summary stays.
    again.select_counts(ptv::VodKind::movies);
    EXPECT_TRUE(again.catalog().empty());
    EXPECT_EQ(again.summary().titles, 2u);
    EXPECT_FALSE(again.requested());
    // Films, then shows, then films again: the films were parked and come back at once.
    response("get_series_categories", R"([{"category_id":5,"category_name":"Shows"}])");
    response("get_series", R"([{"series_id":20,"name":"A show","category_id":5}])");
    again.select_counts(ptv::VodKind::series); // the shows' cache, so no download follows
    ASSERT_TRUE(settle(again));
    EXPECT_EQ(again.summary().titles, 1u);
    again.select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(again));
    ASSERT_EQ(again.catalog().size(), 2u);
    again.select(ptv::VodKind::series);
    EXPECT_TRUE(again.loading());
    ASSERT_TRUE(settle(again));
    ASSERT_EQ(again.catalog().size(), 1u);
    EXPECT_EQ(again.catalog()[0].name, "A show");
    again.select(ptv::VodKind::movies);
    EXPECT_FALSE(again.loading());
    EXPECT_TRUE(again.loaded());
    ASSERT_EQ(again.catalog().size(), 2u);
    EXPECT_EQ(again.catalog()[0].name, "First");
    again.select(ptv::VodKind::series);
    EXPECT_FALSE(again.loading());
    ASSERT_EQ(again.catalog().size(), 1u);
}

TEST_F(VodTest, LoadsBomPrefixedListsAndIndexedSeasonArrays)
{
    const host::NetworkScope network; // as the worker brings it up
    response("get_vod_categories",
             "\xef\xbb\xbf"
             R"([{"category_id":3,"category_name":"Movies","parent_id":null}])");
    response(
        "get_vod_streams",
        "\xef\xbb\xbf"
        R"({"data":[{"stream_id":10,"name":"A\u0009movie","container_extension":null,"stream_icon":null,"category_id":3},{"stream_id":null,"name":"Missing"}]})");
    iptv::Catalog catalog;
    std::string error;
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error))
        << error;
    ASSERT_EQ(catalog.size(), 1u);
    EXPECT_EQ(catalog[0].name, "A movie");
    EXPECT_TRUE(catalog[0].tvg_logo.empty());
    EXPECT_EQ(catalog[0].url, "https://provider.invalid/sub/movie/user%40home/p%26ss/10.mp4");
    std::string series;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &series));
    reply(
        series,
        "\xef\xbb\xbf"
        R"({"episodes":[[],[{"id":200,"title":"Pilot","episode_num":1,"container_extension":null}],[{"id":201,"title":"Return","episode_num":1,"season":5}]]})");
    ASSERT_TRUE(ptv::load_vod(account, ptv::VodKind::episodes, "20", &catalog, nullptr, &error))
        << error;
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(catalog[0].group_title, "Season 1");
    EXPECT_EQ(catalog[0].source_line, 100001u);
    EXPECT_EQ(catalog[1].group_title, "Season 5");
    EXPECT_TRUE(catalog[0].url.ends_with("/200.mp4"));
    reply(series, R"({"episodes":[[],[{"id":200,"title":"Pilot"}],false]})");
    EXPECT_FALSE(ptv::load_vod(account, ptv::VodKind::episodes, "20", &catalog, nullptr, &error));
    EXPECT_TRUE(catalog.empty());
}

TEST_F(VodTest, LongProviderTextIsCutShortInsteadOfFailingTheList)
{
    const host::NetworkScope network; // as the worker brings it up
    // One show of thousands with a cast list longer than is kept used to fail the whole list.
    std::string cast;
    for (int i = 0; cast.size() < 1268; ++i)
        cast += (cast.empty() ? "" : ", ") + std::string("Actor Number ") + std::to_string(i);
    response("get_series_categories", R"([{"category_id":4,"category_name":"Comedy"}])");
    response("get_series", R"([{"series_id":21,"name":"Long cast","category_id":4,"cast":")" +
                               cast + R"(","genre":")" + std::string(300, 'g') +
                               R"(","cover":"data:image/png;base64,)" + std::string(5000, 'A') +
                               R"("},{"series_id":22,"name":"Next show","category_id":4}])");
    iptv::Catalog catalog;
    ptv::VodMetadata metadata;
    std::string error;
    ASSERT_TRUE(
        ptv::load_vod(account, ptv::VodKind::series, {}, &catalog, nullptr, &error, &metadata))
        << error;
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(catalog[1].name, "Next show");
    const auto &details = metadata[std::string(catalog[0].id)];
    EXPECT_LE(details.cast.size(), 1024u);
    EXPECT_GT(details.cast.size(), 900u);
    EXPECT_EQ(cast.compare(0, details.cast.size(), details.cast), 0);
    EXPECT_NE(details.cast.back(), ' ');
    EXPECT_LE(details.genre.size(), 256u);
    EXPECT_TRUE(catalog[0].tvg_logo.empty());
}

TEST_F(VodTest, OverviewCountsTitlesAndDisablesOnlyConfirmedEmptyLists)
{
    response("get_series", "[]");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    screen.enter();
    EXPECT_FALSE(model.vod_count(ptv::VodKind::movies).has_value());
    EXPECT_FALSE(model.vod_count(ptv::VodKind::series).has_value());
    for (int i = 0; i < 500 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    screen.update();
    EXPECT_EQ(model.vod_count(ptv::VodKind::movies), 2u);
    EXPECT_EQ(model.vod_count(ptv::VodKind::series), 0u);
    hui::InputFrame input;
    input.nav = hui::Direction::down;
    screen.handle(input, feedback);
    input.nav = hui::Direction::none;
    input.pressed = hui::action_bit(hui::Action::confirm);
    screen.handle(input, feedback);
    EXPECT_EQ(model.view.vod_kind, -1);
    ASSERT_TRUE(model.hide_category("US", true));
    screen.update();
    EXPECT_EQ(model.vod_count(ptv::VodKind::movies), 0u);
    model.view.vod_focus = 0;
    screen.handle(input, feedback);
    EXPECT_EQ(model.view.vod_kind, -1);
    ASSERT_TRUE(model.hide_category("US", false));
    screen.update();
    screen.handle(input, feedback);
    EXPECT_EQ(model.view.vod_kind, static_cast<int>(ptv::VodKind::movies));
    ASSERT_TRUE(settle(model));
    // A refresh from inside Movies must be reflected when returning to the root.
    response("get_vod_streams", "[]");
    screen.refresh();
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.vod().catalog().empty()) << model.vod().status();
    ASSERT_TRUE(screen.back()); // Poster grid back to categories.
    EXPECT_FALSE(model.view.vod_all);
    ASSERT_TRUE(screen.back()); // Categories back to Movies or Series.
    ASSERT_EQ(model.view.vod_kind, -1);
    settle_counts(model);
    EXPECT_EQ(model.vod_count(ptv::VodKind::movies), 0u);
    model.use_saved_source(kServer);
    screen.update();
    EXPECT_EQ(model.vod_count(ptv::VodKind::movies), 0u);
    EXPECT_EQ(model.vod_count(ptv::VodKind::series), 0u);
    screen.handle(input, feedback);
    EXPECT_EQ(model.view.vod_kind, -1);
    model.close();
}

TEST_F(VodTest, OverviewFailureIsUnknownAndRefreshCanRecoverFromEmpty)
{
    response("get_vod_streams", "not json");
    response("get_series", "[]");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    screen.enter();
    const auto wait = [&]
    {
        for (int i = 0; i < 500 && model.search_loading(); ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_FALSE(model.search_loading());
        screen.update();
    };
    wait();
    EXPECT_FALSE(model.vod_count(ptv::VodKind::movies).has_value());
    EXPECT_EQ(model.vod_count(ptv::VodKind::series), 0u);
    response("get_vod_streams",
             R"([{"stream_id":12,"name":"New film","container_extension":"mp4"}])");
    response("get_series", R"([{"series_id":21,"name":"New show"}])");
    screen.refresh();
    wait();
    EXPECT_EQ(model.vod_count(ptv::VodKind::movies), 1u);
    EXPECT_EQ(model.vod_count(ptv::VodKind::series), 1u);
    // Opening and closing search must not cancel the overview's shared loader.
    model.begin_search();
    model.end_search();
    EXPECT_FALSE(model.searching());
    settle_counts(model);
    EXPECT_EQ(model.vod_count(ptv::VodKind::series), 1u);
    model.close();
}

TEST_F(VodTest, ControllerBrowsesChildrenAndStartsAMovieWithoutChangingLiveHistory)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_FALSE(model.refreshing());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    const auto press = [&](hui::Action action)
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(action);
        screen.handle(input, feedback);
    };
    const auto right = [&]
    {
        hui::InputFrame input;
        input.nav = hui::Direction::right;
        screen.handle(input, feedback);
    };
    screen.enter();
    press(hui::Action::confirm);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.vod().loaded());
    screen.update();
    EXPECT_TRUE(model.view.vod_all);
    press(hui::Action::touch); // Categories are a secondary view beside the poster grid.
    right();
    press(hui::Action::confirm);
    EXPECT_EQ(model.view.vod_category, "US");
    right();
    press(hui::Action::confirm);
    EXPECT_EQ(model.view.vod_category, "US / Movies");
    press(hui::Action::confirm); // Browse all below Movies, including Kids.
    press(hui::Action::confirm); // Alphabetical first movie.
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Alpha movie");
    EXPECT_FALSE(request.record_channel_result);
    EXPECT_FALSE(request.reconnect_live);
    EXPECT_FALSE(request.live);
    EXPECT_TRUE(model.find(request.channel_id).has_value());
    EXPECT_EQ(model.group_size(ptv::Group::recent), 0u);
    ASSERT_TRUE(model.hide_category("US", true));
    screen.update();
    press(hui::Action::confirm);
    EXPECT_FALSE(model.take_play_request(&request));
    ASSERT_TRUE(model.hide_category("US", false));
    screen.update();
    ASSERT_TRUE(screen.back());
    EXPECT_FALSE(model.view.vod_all);
    ASSERT_TRUE(screen.back());
    EXPECT_EQ(model.view.vod_category, "US");
    model.close();
}

TEST_F(VodTest, KeepsManualCachesAcrossRestartAndRetainsThemAfterMalformedRefresh)
{
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        ASSERT_EQ(model.vod().catalog().size(), 2u);
        model.close();
    }
    // The programme guide may download once the list is in place; only on-demand requests count.
    const auto vod_requests = []
    {
        std::size_t count = 0;
        for (const auto &record : host::requests())
            if (record.url.find("xmltv") == std::string::npos)
                ++count;
        return count;
    };
    const auto requests = vod_requests();
    ptv::Model again(dir);
    ASSERT_TRUE(again.open());
    again.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(again)); // the saved list is read on the worker
    EXPECT_FALSE(again.vod().requested());
    EXPECT_EQ(again.vod().catalog().size(), 2u);
    EXPECT_EQ(vod_requests(), requests);
    response("get_vod_streams", "[{\"stream_id\":1,");
    again.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(settle(again));
    EXPECT_EQ(again.vod().catalog().size(), 2u);
    EXPECT_NE(again.vod().status().find("saved titles"), std::string::npos);
    again.close();
}

TEST_F(VodTest, OpensARealSeasonAndOrdersEpisodesNumerically)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::series);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    const auto confirm = [&]
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(hui::Action::confirm);
        screen.handle(input, feedback);
    };
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    confirm(); // Browse all shows.
    confirm(); // A show.
    EXPECT_EQ(model.view.vod_kind, static_cast<int>(ptv::VodKind::episodes));
    ASSERT_TRUE(settle(model));
    screen.update();
    hui::InputFrame down;
    down.nav = hui::Direction::down;
    screen.handle(down, feedback);
    confirm(); // Season 2 before Season 10.
    EXPECT_EQ(model.view.vod_category, "Season 2");
    confirm(); // All episodes in season 2.
    confirm(); // Episode 2 before Episode 10.
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.urls.front(),
              "https://provider.invalid/sub/series/user%40home/p%26ss/202.mp4");
    EXPECT_EQ(request.channel_name, "Episode 2 · Earlier");
    model.close();
}

// Worded where it is drawn; what is saved, compared and handed to the player stays as it was.
TEST_F(VodTest, SeasonsAndEpisodesAreWordedAndTheirKeysStay)
{
    ptv::set_console_language(4);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::series);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    const auto confirm = [&]
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(hui::Action::confirm);
        screen.handle(input, feedback);
    };
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    confirm(); // Browse all shows.
    confirm(); // A show.
    ASSERT_TRUE(settle(model));
    screen.update();
    EXPECT_EQ(screen.category_titles(), (std::vector<std::string>{"Staffel 2", "Staffel 10"}));
    confirm(); // All its episodes.
    EXPECT_EQ(
        screen.result_titles(),
        (std::vector<std::string>{"Folge 2 · Earlier", "Folge 10 · Later", "Folge 1 · Finale"}));
    model.view.vod_query = "folge 10"; // what the screen says can be searched for
    screen.enter();
    EXPECT_EQ(screen.result_titles(), std::vector<std::string>{"Folge 10 · Later"});
    model.view.vod_query = "episode 10";
    screen.enter();
    EXPECT_EQ(screen.result_titles(), std::vector<std::string>{"Folge 10 · Later"});
    model.view.vod_query.clear();
    model.view.vod_category = "Season 2";
    screen.enter();
    EXPECT_EQ(screen.result_count(), 2u);
    ASSERT_TRUE(model.play_vod(2));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Episode 2 · Earlier");
    EXPECT_TRUE(request.numbered_episode);
    EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
    const auto rows = model.home_items();
    ASSERT_EQ(rows[0].size(), 1u);
    EXPECT_TRUE(rows[0][0].numbered_episode);
    EXPECT_NE(rows[0][0].title.find("Episode 2 · Earlier"), std::string::npos);
    EXPECT_NE(ptv::saved_episode_text(rows[0][0].title, true).find("Folge 2 · Earlier"),
              std::string::npos);
    model.close();
    ptv::set_console_language(1);
}

TEST_F(VodTest, EpisodesAreSearchedAsShownAndSortedAsSavedInRtl)
{
    const auto titles = [](const ptv::VodScreen &screen)
    {
        auto shown = screen.result_titles();
        for (auto &title : shown)
            title = ptv::locale::without_isolates(title);
        return shown;
    };
    const struct
    {
        unsigned language;
        std::string episode;
    } languages[] = {{8, "الحلقة"}, {9, "פרק"}};
    for (const auto &[language, episode] : languages)
    {
        ptv::set_interface_language(language);
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.view.vod_kind = static_cast<int>(ptv::VodKind::episodes);
        model.view.vod_series = "20";
        model.view.vod_series_group = "Comedy";
        model.view.vod_all = true;
        const hui::ui::Fonts fonts{};
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::VodScreen screen(shared);
        screen.enter();
        ASSERT_TRUE(settle(model));
        model.view.vod_query = episode + " 10 · la";
        screen.enter();
        EXPECT_EQ(titles(screen), std::vector<std::string>{episode + " 10 · Later"});
        model.view.vod_query.clear();
        // By title: "1 " before "10", as saved. The isolates would turn them round.
        model.view.vod_sort = 1;
        screen.enter();
        EXPECT_EQ(titles(screen),
                  (std::vector<std::string>{episode + " 1 · Finale", episode + " 10 · Later",
                                            episode + " 2 · Earlier"}));
        model.view.vod_sort = 2;
        screen.enter();
        EXPECT_EQ(titles(screen),
                  (std::vector<std::string>{episode + " 2 · Earlier", episode + " 10 · Later",
                                            episode + " 1 · Finale"}));
        model.close();
    }
    ptv::set_interface_language(0);
}

TEST_F(VodTest, ATitleInNoCategoryIsUnderOtherInTheInterfacesLanguage)
{
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"Alpha movie","container_extension":"mkv","category_id":99}])");
    ptv::set_console_language(4);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    screen.enter();
    ASSERT_TRUE(settle(model));
    model.view.vod_all = false;
    screen.enter();
    EXPECT_EQ(screen.category_titles(), std::vector<std::string>{"Sonstige"});
    EXPECT_EQ(model.vod().catalog()[0].group_title, "Other");
    model.view.vod_category = "Other";
    screen.enter();
    EXPECT_EQ(screen.result_count(), 1u);
    model.close();
    ptv::set_console_language(1);
}

TEST_F(VodTest, AnUnnumberedEpisodesOwnTitleIsNotTakenForTheApps)
{
    std::string series;
    iptv::BuildXtreamSeriesUrl(account, "20", &series);
    reply(
        series,
        R"({"info":{"name":"A show"},"episodes":{"0":[{"id":200,"title":"Episode 5 · Special","container_extension":"mp4"}]}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.vod().catalog().size(), 1u);
    EXPECT_EQ(model.vod().catalog()[0].name, "Episode 5 · Special");
    ASSERT_TRUE(model.play_vod(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_FALSE(request.numbered_episode);
    model.close();
}

TEST_F(VodTest, ResumeSurvivesRestartAndCompletedEpisodesAdvanceInNumericOrder)
{
    std::string movie;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_TRUE(request.on_demand);
        movie = request.channel_id;
        EXPECT_EQ(request.start_position_us, 0u);
        EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
        EXPECT_FALSE(model.save_vod_progress(request.channel_id, 100000001, 100000000));
        EXPECT_FALSE(model.save_vod_progress("", 12000000, 100000000));
        model.close();
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_id, movie);
    EXPECT_EQ(request.start_position_us, 12000000u);
    EXPECT_FALSE(model.finish_vod(request, 99000000, 100000000, true));
    ASSERT_TRUE(model.play_vod(0));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.start_position_us, 0u);
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(2)); // Season 2, episode 2.
    ASSERT_TRUE(model.take_play_request(&request));
    ASSERT_TRUE(model.finish_vod(request, 99000000, 100000000, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_TRUE(request.urls[0].ends_with("/201.mkv")); // Season 2, episode 10.
    ASSERT_TRUE(model.finish_vod(request, 99000000, 100000000, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_TRUE(request.urls[0].ends_with("/200.mp4")); // Season 10.
    EXPECT_FALSE(model.finish_vod(request, 99000000, 100000000, true));
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
}

iptv_player_audio_state_t episode_audio()
{
    iptv_player_audio_state_t audio{};
    audio.count = 2;
    audio.selected_pid = audio.tracks[0].pid = 101;
    audio.tracks[1].pid = 102;
    std::snprintf(audio.tracks[0].language, 4, "eng");
    std::snprintf(audio.languages[1], 32, "FRA");
    std::snprintf(audio.titles[1], 128, "French");
    return audio;
}

iptv::SubtitleState episode_subtitles()
{
    iptv::SubtitleState state;
    state.tracks = {{7, iptv::SubtitleCodec::text, "fre", "French", true, false},
                    {8, iptv::SubtitleCodec::text, "fre", "French", false, false}};
    return state;
}

void select_episode_tracks(ptv::PlaybackOsd &osd)
{
    osd.set_audio_state(episode_audio());
    osd.set_subtitle_state(episode_subtitles());
    // Audio 1 -> 2, then down past Sound delay and Subtitles Off -> 2.
    std::uint64_t time = 0;
    for (auto action :
         {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN,
          IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(osd.input(action, ++time), 1);
    EXPECT_EQ(osd.take_audio_selection(), 102u);
    EXPECT_EQ(osd.take_subtitle_selection(), 8u);
}

TEST_F(VodTest, PausedVodShowsTheRequestedAudioAndAllowsReplacingItBeforeResume)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.channel_id = "movie";
    ptv::PlaybackOsd osd(model, request);
    iptv_player_media_state_t media{};
    media.available = media.paused = 1;
    osd.set_media_state(media);
    auto audio = episode_audio();
    osd.set_audio_state(audio);
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(osd.input(action, 1), 1);
    const auto initial = osd.menu();
    EXPECT_EQ(initial.rows.at(initial.selected).value, "French (FRA)");
    ASSERT_EQ(osd.take_audio_selection(), 102u);
    // The full queues can keep the worker on the old PID until playback resumes.
    audio.pending = 1;
    audio.pending_pid = 102;
    osd.set_audio_state(audio);
    const auto value = [&]
    {
        const auto sheet = osd.menu();
        return sheet.rows.at(sheet.selected).value;
    };
    EXPECT_EQ(value(), "French (FRA)");
    ASSERT_EQ(osd.input(IPTV_INPUT_CROSS, 2), 1);
    const auto picker = osd.menu();
    EXPECT_EQ(picker.selected, 2u);
    EXPECT_TRUE(picker.rows.at(2).checked);
    EXPECT_FALSE(picker.rows.at(1).checked);
    for (auto action : {IPTV_INPUT_UP, IPTV_INPUT_UP, IPTV_INPUT_CROSS})
        ASSERT_EQ(osd.input(action, 3), 1);
    EXPECT_EQ(osd.take_audio_selection(), 0u);
    audio.pending_pid = 0;
    osd.set_audio_state(audio);
    EXPECT_EQ(value(), "Off");
    EXPECT_FALSE(osd.take_media_pause());
    EXPECT_FALSE(osd.take_media_seek());
    media.paused = 0;
    osd.set_media_state(media);
    EXPECT_EQ(value(), "Changing audio…");
    audio.pending = 0;
    audio.disabled = 1;
    audio.selected_pid = 0;
    osd.set_audio_state(audio);
    EXPECT_EQ(value(), "Off");
    model.close();
}

TEST_F(VodTest, PausedEpisodeAudioUsesTheLatestRequestAndReportsFailure)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ptv::PlaybackOsd osd(model, request);
    iptv_player_media_state_t media{};
    media.available = media.paused = 1;
    osd.set_media_state(media);
    auto audio = episode_audio();
    audio.pending = 1;
    audio.pending_pid = 102;
    osd.set_audio_state(audio);
    ASSERT_EQ(osd.input(IPTV_INPUT_OPTIONS, 1), 1);
    auto sheet = osd.menu();
    EXPECT_EQ(sheet.rows.at(sheet.selected).value, "French (FRA)");
    const auto resume = osd.resume_state();
    EXPECT_EQ(resume.audio.selected_pid, 102u);
    EXPECT_FALSE(resume.audio.pending);
    // A provider can remove the requested PID before the decoder switches.
    audio.count = 1;
    osd.set_audio_state(audio);
    sheet = osd.menu();
    EXPECT_NE(sheet.rows.at(sheet.selected).value, "French (FRA)");
    audio.pending = 0;
    audio.result = IPTV_STREAM_INVALID_ARGUMENT;
    osd.set_audio_state(audio);
    sheet = osd.menu();
    EXPECT_EQ(sheet.rows.at(sheet.selected).value, "Could not switch. Choose another track.");
    EXPECT_EQ(osd.resume_state().audio.selected_pid, 101u);
    model.close();
}

TEST_F(VodTest, MovieTracksSurviveRestartHomeResumeAndReplayFromTheBeginning)
{
    ptv::PlayRequest request;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(0));
        ASSERT_TRUE(model.take_play_request(&request));
        ASSERT_TRUE(request.series_id.empty());
        ptv::PlaybackOsd first(model, request);
        select_episode_tracks(first);
        EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
        model.close();
    }

    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto id = request.channel_id;
    ASSERT_TRUE(model.play_home(id, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.start_position_us, 12000000u);
    ptv::PlaybackOsd resumed(model, request);
    auto audio = episode_audio();
    audio.tracks[1].pid = 251;
    resumed.set_audio_state(audio);
    auto subs = episode_subtitles();
    std::swap(subs.tracks[0], subs.tracks[1]);
    subs.tracks[0].id = 48;
    resumed.set_subtitle_state(subs);
    EXPECT_EQ(resumed.take_audio_selection(), 251u);
    EXPECT_EQ(resumed.take_subtitle_selection(), 48u);
    EXPECT_FALSE(model.finish_vod(request, 100000000, 100000000, true));

    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(1));
    ASSERT_TRUE(model.take_play_request(&request));
    ASSERT_NE(request.channel_id, id);
    ptv::PlaybackOsd other(model, request);
    other.set_audio_state(episode_audio());
    other.set_subtitle_state(episode_subtitles());
    EXPECT_FALSE(other.take_audio_selection());
    EXPECT_FALSE(other.take_subtitle_selection());

    ASSERT_TRUE(model.play_vod(0));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_id, id);
    EXPECT_EQ(request.start_position_us, 0u);
    ptv::PlaybackOsd replay(model, request);
    replay.set_audio_state(episode_audio());
    replay.set_subtitle_state(episode_subtitles());
    EXPECT_EQ(replay.take_audio_selection(), 102u);
    EXPECT_EQ(replay.take_subtitle_selection(), 8u);
    model.close();
}

TEST_F(VodTest, MovieTracksKeepSubtitlesOffAndAudioAfterManualOverrideAndRestart)
{
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.channel_id = "movie";
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ptv::PlaybackOsd first(model, request);
        select_episode_tracks(first);
        ptv::PlaybackOsd next(model, request);
        host::set_monotonic_us(1000000);
        next.set_subtitle_state(episode_subtitles());
        ASSERT_EQ(next.take_subtitle_selection(), 8u);
        // The player has not confirmed the selection. Choose Off before the retry.
        for (auto action :
             {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_CROSS})
            ASSERT_EQ(next.input(action, 1), 1);
        EXPECT_EQ(next.take_subtitle_selection(), 0u);
        host::set_monotonic_us(2000000);
        next.set_subtitle_state(episode_subtitles());
        EXPECT_FALSE(next.take_subtitle_selection());
        model.close();
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlaybackOsd reopened(model, request);
    auto subs = episode_subtitles();
    subs.selected = 7;
    reopened.set_subtitle_state(subs);
    reopened.set_audio_state(episode_audio());
    EXPECT_EQ(reopened.take_subtitle_selection(), 0u);
    EXPECT_EQ(reopened.take_audio_selection(), 102u);
    model.close();
}

TEST_F(VodTest, MovieTracksStaySeparateFromSeriesSourcesAndLiveWithTheSameId)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest movie;
    movie.record_channel_result = false;
    movie.on_demand = true;
    movie.source_id = iptv::XtreamSourceId(account);
    movie.channel_id = "20";
    ptv::PlaybackOsd first(model, movie);
    select_episode_tracks(first);
    const auto unchanged = [&](const ptv::PlayRequest &request)
    {
        ptv::PlaybackOsd osd(model, request);
        osd.set_audio_state(episode_audio());
        osd.set_subtitle_state(episode_subtitles());
        EXPECT_FALSE(osd.take_audio_selection());
        EXPECT_FALSE(osd.take_subtitle_selection());
    };
    auto other = movie;
    other.series_id = movie.channel_id;
    unchanged(other);
    ASSERT_TRUE(model.save_vod_track(movie.source_id, other.series_id,
                                     ptv::VodTrackKind::series_subtitles, {"fr", "French", 1, 1}));
    other = movie;
    ++other.source_id;
    unchanged(other);
    other = movie;
    other.on_demand = false;
    other.record_channel_result = true;
    unchanged(other);
    ptv::PlaybackOsd same(model, movie);
    same.set_subtitle_state(episode_subtitles());
    EXPECT_EQ(same.take_subtitle_selection(), 8u);
    model.close();
}

TEST_F(VodTest, SeriesTracksFollowAutoplayAcrossSeasonsAndReorderedStreams)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(2));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    model.close();
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);

    for (unsigned index : {1u, 0u})
    {
        ASSERT_TRUE(model.finish_vod(request, 100000000, 100000000, true));
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_EQ(request.channel_id, model.vod().catalog()[index].id);
        ptv::PlaybackOsd next(model, request);
        next.set_audio_state({});
        next.set_subtitle_state({});
        EXPECT_FALSE(next.take_audio_selection());
        EXPECT_FALSE(next.take_subtitle_selection());
        auto audio = episode_audio();
        audio.tracks[0].pid = 205;
        audio.selected_pid = audio.tracks[1].pid;
        std::snprintf(audio.tracks[0].language, 4, "fre");
        std::snprintf(audio.languages[1], 32, "fr");
        audio.tracks[1].audio_type = 3; // French audio description is a different role.
        audio.pending = 1;
        next.set_audio_state(audio);
        EXPECT_FALSE(next.take_audio_selection());
        audio.pending = 0;
        next.set_audio_state(audio);
        EXPECT_EQ(next.take_audio_selection(), 205u);
        auto subs = episode_subtitles();
        std::swap(subs.tracks[0], subs.tracks[1]);
        subs.tracks[0].language = "fr-FR";
        subs.tracks[0].id = 32;
        subs.tracks[1].id = 8; // Old ID is now forced.
        next.set_subtitle_state(subs);
        EXPECT_EQ(next.take_subtitle_selection(), 32u);
        next.set_audio_state(audio);
        next.set_subtitle_state(subs);
        EXPECT_FALSE(next.take_audio_selection());
        EXPECT_FALSE(next.take_subtitle_selection());
    }
}

TEST_F(VodTest, SeriesTracksFollowTheXtreamAccountAcrossAddressEdits)
{
    ptv::Library library;
    ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
    const auto sources = library.sources();
    const auto row = std::find_if(sources.begin(), sources.end(),
                                  [](const auto &source) { return source.id == 3; });
    ASSERT_NE(row, sources.end());
    auto source = *row;
    const auto identity = source.fingerprint;
    const auto kind = ptv::VodTrackKind::series_subtitles;
    ASSERT_TRUE(library.save_vod_track(source.id, identity, "20", kind, {"fr", "fr forced", 1, 1}));
    source.url = "https://moved.example.invalid/sub";
    ASSERT_TRUE(library.save_source(&source));
    ASSERT_EQ(source.fingerprint, identity);
    const auto saved = library.vod_track(source.id, identity, "20", kind);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->title, "fr forced");
    source.password = "changed";
    ASSERT_TRUE(library.save_source(&source));
    EXPECT_FALSE(library.vod_track(source.id, identity, "20", kind));
    EXPECT_FALSE(library.vod_track(source.id, source.fingerprint, "20", kind));
}

TEST_F(VodTest, SeriesTracksSurviveRestartAndMissingTracksWithoutChangingOtherShows)
{
    ptv::PlayRequest request;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(2));
        ASSERT_TRUE(model.take_play_request(&request));
        ptv::PlaybackOsd first(model, request);
        select_episode_tracks(first);
        model.close();
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(1));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd missing(model, request);
    auto audio = episode_audio();
    std::snprintf(audio.languages[1], 32, "es");
    missing.set_audio_state(audio);
    auto subs = episode_subtitles();
    subs.tracks[1].hearing_impaired = true;
    missing.set_subtitle_state(subs);
    EXPECT_FALSE(missing.take_audio_selection());
    EXPECT_FALSE(missing.take_subtitle_selection());

    ASSERT_TRUE(model.play_vod(0));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd available(model, request);
    available.set_audio_state(episode_audio());
    available.set_subtitle_state(episode_subtitles());
    EXPECT_EQ(available.take_audio_selection(), 102u);
    EXPECT_EQ(available.take_subtitle_selection(), 8u);

    auto other = request;
    const auto unchanged = [&]
    {
        ptv::PlaybackOsd osd(model, other);
        osd.set_audio_state(episode_audio());
        osd.set_subtitle_state(episode_subtitles());
        EXPECT_FALSE(osd.take_audio_selection());
        EXPECT_FALSE(osd.take_subtitle_selection());
    };
    ++other.source_id;
    unchanged();
    other = request;
    other.series_id = "21";
    unchanged();
    other.series_id.clear(); // Movie.
    unchanged();
    other = request;
    other.record_channel_result = true;
    other.on_demand = false;
    unchanged();
    model.close(); // Join the guide worker before destroying the reopened model.
}

TEST_F(VodTest, SeriesTracksRememberOffIndependentlyAndRespectQualityReopen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "Drama\nShow"; // Playlist series key.
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);

    ptv::PlaybackOsd second(model, request);
    auto subs = episode_subtitles();
    subs.selected = 8;
    second.set_subtitle_state(subs);
    EXPECT_FALSE(second.take_subtitle_selection()); // Already selected.
    // No audio tracks yet, so Sound delay is the first row.
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_UP,
                        IPTV_INPUT_UP, IPTV_INPUT_CROSS})
        ASSERT_EQ(second.input(action, 1), 1);
    EXPECT_EQ(second.take_subtitle_selection(), 0u);

    ptv::PlaybackOsd next(model, request);
    next.set_audio_state(episode_audio());
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_audio_selection(), 102u);
    EXPECT_EQ(next.take_subtitle_selection(), 0u);

    ptv::PlaybackOsd reopened(model, request);
    ptv::PlaybackResume current;
    current.audio = episode_audio();
    current.subtitles = subs;
    reopened.restore_playback(current);
    reopened.set_audio_state(episode_audio());
    reopened.set_subtitle_state(subs);
    EXPECT_EQ(reopened.take_audio_selection(), 101u);
    EXPECT_EQ(reopened.take_subtitle_selection(), 8u);
}

TEST_F(VodTest, SeriesTracksNeverReuseUnlabelledPositionAndStillRememberOff)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    auto audio = episode_audio();
    audio.languages[1][0] = audio.titles[1][0] = 0;
    ptv::PlaybackOsd first(model, request);
    first.set_audio_state(audio);
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    EXPECT_EQ(first.take_audio_selection(), 102u);

    ptv::PlaybackOsd next(model, request);
    audio.tracks[1].pid = 222;
    std::snprintf(audio.languages[1], 32, "deu");
    next.set_audio_state(audio);
    EXPECT_FALSE(next.take_audio_selection());
    std::snprintf(audio.languages[1], 32, "und");
    next.set_audio_state(audio);
    EXPECT_FALSE(next.take_audio_selection()); // Same position alone cannot identify a track.
    audio.selected_pid = 222;
    next.set_audio_state(audio);
    for (auto action :
         {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_UP, IPTV_INPUT_UP, IPTV_INPUT_CROSS})
        ASSERT_EQ(next.input(action, 2), 1);
    EXPECT_EQ(next.take_audio_selection(), 0u);
    ptv::PlaybackOsd muted(model, request);
    muted.set_audio_state(episode_audio());
    EXPECT_EQ(muted.take_audio_selection(), 0u);
}

TEST_F(VodTest, SeriesTracksMatchNamedMixesAndWaitForLateMetadata)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);

    ptv::PlaybackOsd next(model, request);
    auto audio = episode_audio();
    audio.selected_pid = 102;
    std::snprintf(audio.languages[0], 32, "fr");
    std::snprintf(audio.titles[0], 128, "Stereo");
    std::snprintf(audio.titles[1], 128, "Surround");
    next.set_audio_state(audio);
    EXPECT_FALSE(next.take_audio_selection()); // Two different mixes, neither matches.
    std::snprintf(audio.titles[0], 128, "FRENCH");
    next.set_audio_state(audio);
    EXPECT_EQ(next.take_audio_selection(), 101u);

    std::snprintf(audio.titles[1], 128, "FRENCH");
    ptv::PlaybackOsd identical(model, request);
    identical.set_audio_state(audio);
    EXPECT_EQ(identical.take_audio_selection(), 101u); // First exact match, not the saved slot.

}

TEST_F(VodTest, SeriesTracksRankSimilarAudioTitlesAndPreferExactMatches)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    auto audio = episode_audio();
    std::snprintf(audio.titles[1], 128, "French 5.1");
    ptv::PlaybackOsd first(model, request);
    first.set_audio_state(audio);
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    ASSERT_EQ(first.take_audio_selection(), 102u);

    std::snprintf(audio.languages[0], 32, "fr");
    std::snprintf(audio.titles[0], 128, "French 5.0"); // 90%
    std::snprintf(audio.titles[1], 128, "French 2.0"); // 80%
    audio.selected_pid = 102;
    ptv::PlaybackOsd next(model, request);
    next.set_audio_state(audio);
    EXPECT_EQ(next.take_audio_selection(), 101u);

    std::snprintf(audio.titles[1], 128, "French 5.1");
    audio.selected_pid = 101;
    ptv::PlaybackOsd exact(model, request);
    exact.set_audio_state(audio);
    EXPECT_EQ(exact.take_audio_selection(), 102u);

    std::snprintf(audio.titles[1], 128, "French 5.2");
    audio.selected_pid = 102;
    ptv::PlaybackOsd tied(model, request);
    tied.set_audio_state(audio);
    EXPECT_EQ(tied.take_audio_selection(), 101u); // First of two 90% matches.
    audio.selected_pid = 101;
    std::snprintf(audio.languages[0], 32, "eng");
    std::snprintf(audio.titles[0], 128, "French 5.1");
    audio.tracks[1].audio_type = 3;
    ptv::PlaybackOsd incompatible(model, request);
    incompatible.set_audio_state(audio);
    EXPECT_FALSE(incompatible.take_audio_selection());
}

TEST_F(VodTest, SeriesTracksUseInclusiveSimilarityThresholdForSubtitlesWithoutLanguage)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    iptv::SubtitleState subs;
    subs.tracks = {{7, iptv::SubtitleCodec::text, "", "Français A"}};
    ptv::PlaybackOsd first(model, request);
    first.set_subtitle_state(subs);
    for (auto action :
         {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    ASSERT_EQ(first.take_subtitle_selection(), 7u);

    subs.tracks = {{8, iptv::SubtitleCodec::text, "", "Français A", true, false},
                   {9, iptv::SubtitleCodec::text, "", "Autre nom"}};
    ptv::PlaybackOsd next(model, request);
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection()); // Below threshold or forced.
    subs.tracks[1].title = "FRANCAIS B";          // Two edits in ten Unicode characters.
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 9u);
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());
}

TEST_F(VodTest, SeriesTracksPreferExactAudioTitleBeforeLanguageAndKeepFuzzyFallback)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);

    auto audio = episode_audio();
    audio.tracks[0].language[0] = 0;
    std::snprintf(audio.titles[0], 128, "French");
    std::snprintf(audio.titles[1], 128, "Stereo");
    audio.selected_pid = 102;
    ptv::PlaybackOsd unique(model, request);
    unique.set_audio_state(audio);
    EXPECT_EQ(unique.take_audio_selection(), 101u); // Exact title wins even without a language tag.

    std::snprintf(audio.titles[0], 128, "French 5.1");
    audio.selected_pid = 101;
    ptv::PlaybackOsd language(model, request);
    language.set_audio_state(audio);
    EXPECT_EQ(language.take_audio_selection(), 102u); // Language still beats a fuzzy title.

    // Neither track has a language. "French" vs "French 5.1" is exactly 60%.
    audio.languages[1][0] = 0;
    std::snprintf(audio.titles[0], 128, "French 5.10");
    audio.selected_pid = 102;
    ptv::PlaybackOsd fallback(model, request);
    fallback.set_audio_state(audio);
    EXPECT_FALSE(fallback.take_audio_selection()); // 6/11 is below the cutoff.
    std::snprintf(audio.titles[0], 128, "French 5.1");
    fallback.set_audio_state(audio);
    EXPECT_EQ(fallback.take_audio_selection(), 101u);

    auto subs = episode_subtitles();
    subs.tracks[1].language.clear();
    subs.tracks[1].title = "French 5.1";
    fallback.set_subtitle_state(subs);
    EXPECT_EQ(fallback.take_subtitle_selection(), 8u); // Forced exact title is incompatible.
    subs.tracks[0].forced = false;
    subs.tracks[0].language.clear();
    subs.tracks[0].title = "French 2.0";
    ptv::PlaybackOsd ambiguous(model, request);
    ambiguous.set_subtitle_state(subs);
    EXPECT_EQ(ambiguous.take_subtitle_selection(), 7u); // First of two 60% matches.
}

TEST_F(VodTest, SeriesTracksPreferExactSubtitleTitleThenLanguageWithinExactMatches)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles,
                                     {"fr-fr", "fr forced", 1, 1}));
    iptv::SubtitleState subs;
    subs.tracks = {{5, iptv::SubtitleCodec::text, "fr-FR", "VFF Forced", true},
                   {6, iptv::SubtitleCodec::text, "eng", "FR Forced", true},
                   {7, iptv::SubtitleCodec::text, "fr-FR", "FR Forced", true, true},
                   {8, iptv::SubtitleCodec::text, "und", "  FR FORCED  ", true}};
    ptv::PlaybackOsd next(model, request);
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 8u);
    subs.tracks.push_back({9, iptv::SubtitleCodec::text, "fre", "FR Forced", true});
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 9u);
    subs.tracks.push_back({10, iptv::SubtitleCodec::text, "fr-FR", "FR Forced", true});
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 10u);
}

TEST_F(VodTest, SeriesTracksMatchFrForcedToVffForcedWithInconsistentFlags)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    for (bool saved_flag : {false, true})
    {
        // Use the raw profile fields stored by older versions for S01E01.
        ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                         ptv::VodTrackKind::series_subtitles,
                                         {"fr", "fr forced", saved_flag ? 1u : 0u, 1}));
        for (bool current_flag : {false, true})
        {
            SCOPED_TRACE(testing::Message() << saved_flag << " -> " << current_flag);
            ptv::PlaybackOsd next(model, request);
            iptv::SubtitleState subs;
            subs.tracks = {{7, iptv::SubtitleCodec::text, "fre", "VFF Full"},
                           {31, iptv::SubtitleCodec::text, "fre", "VFF Forced", current_flag}};
            next.set_subtitle_state(subs);
            EXPECT_EQ(next.take_subtitle_selection(), 31u);
        }
    }
}

TEST_F(VodTest, SeriesTracksDoNotSubstituteFullOrIncompatibleSubtitlesForFrForced)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles,
                                     {"fr", "fr forced", 0, 1}));
    ptv::PlaybackOsd next(model, request);
    iptv::SubtitleState subs;
    subs.tracks = {{7, iptv::SubtitleCodec::text, "fre", "VFF Full"},
                   {8, iptv::SubtitleCodec::text, "eng", "FR Forced", true},
                   {9, iptv::SubtitleCodec::text, "fre", "FR Forced", true, true},
                   {11, iptv::SubtitleCodec::text, "fre", "FR Non-Forced"},
                   {12, iptv::SubtitleCodec::text, "fre", "FR Unforced"}};
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());
    subs.tracks.push_back({10, iptv::SubtitleCodec::text, "fre", "VFF Forced", true});
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 10u);

    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles, {"fr", "fr full", 0, 1}));
    ptv::PlaybackOsd full(model, request);
    subs.tracks = {{31, iptv::SubtitleCodec::text, "fre", "VFF Forced"}};
    full.set_subtitle_state(subs);
    EXPECT_FALSE(full.take_subtitle_selection());
}

TEST_F(VodTest, SeriesTracksBreakForcedSubtitleTiesByEpisodeOrder)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    request.channel_id = "S01E01";
    ptv::PlaybackOsd first(model, request);
    iptv::SubtitleState subs;
    subs.tracks = {{7, iptv::SubtitleCodec::text, "fre", "FR Forced"}};
    first.set_subtitle_state(subs);
    for (auto action :
         {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    ASSERT_EQ(first.take_subtitle_selection(), 7u);

    request.channel_id = "S05E01";
    subs.tracks = {{7, iptv::SubtitleCodec::text, "fre", "VFQ Forced"},
                   {8, iptv::SubtitleCodec::text, "fre", "VFF"},
                   {9, iptv::SubtitleCodec::text, "fre", "VFF SDH"},
                   {10, iptv::SubtitleCodec::text, "fre", "VFQ"},
                   {31, iptv::SubtitleCodec::text, "fre", "VFF Forced"}};
    for (bool flagged : {false, true})
    {
        subs.tracks.front().forced = subs.tracks.back().forced = flagged;
        ptv::PlaybackOsd next(model, request);
        next.set_subtitle_state(subs);
        EXPECT_EQ(next.take_subtitle_selection(), subs.tracks.front().id);
        std::swap(subs.tracks.front(), subs.tracks.back());
    }
    // A later exact or higher-scoring title still wins.
    ptv::PlaybackOsd exact(model, request);
    subs.tracks.push_back({33, iptv::SubtitleCodec::text, "fre", "FR Forced", true});
    exact.set_subtitle_state(subs);
    EXPECT_EQ(exact.take_subtitle_selection(), 33u);
    ptv::PlaybackOsd closer(model, request);
    subs.tracks.back().title = "FR-Forced";
    closer.set_subtitle_state(subs);
    EXPECT_EQ(closer.take_subtitle_selection(), 33u);
    subs.tracks.pop_back();
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles,
                                     {"fr", "vfq forced", 1, 1}));
    ptv::PlaybackOsd quebec(model, request);
    quebec.set_subtitle_state(subs);
    EXPECT_EQ(quebec.take_subtitle_selection(), 7u);
}

TEST_F(VodTest, SeriesTracksPickFirstCompatibleExactMatchInMenuOrder)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles,
                                     {"ja", "dialogue", 0, 3}));
    iptv::SubtitleState subs;
    subs.tracks = {{19, iptv::SubtitleCodec::text, "eng", "Dialogue"},
                   {27, iptv::SubtitleCodec::text, "jpn", "Dialogue"},
                   {11, iptv::SubtitleCodec::text, "ja", "Dialogue"},
                   {3, iptv::SubtitleCodec::text, "ja", "Dialogue"}};
    ptv::PlaybackOsd next(model, request);
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 27u);
    std::swap(subs.tracks[1], subs.tracks[3]);
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 3u);
    // A title below 60% or in another language remains ineligible.
    subs.tracks[1].title = "Mix";
    subs.tracks[2].title = "Other";
    subs.tracks[3].title = "Third";
    ptv::PlaybackOsd unmatched(model, request);
    unmatched.set_subtitle_state(subs);
    EXPECT_FALSE(unmatched.take_subtitle_selection());
}

TEST_F(VodTest, SeriesTracksSkipWeakerTitlesBeforeTiedBestSubtitles)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_subtitles,
                                     {"en", "english 5.1", 0, 3}));
    iptv::SubtitleState subs;
    subs.tracks = {{1, iptv::SubtitleCodec::text, "eng", "English 2.0"},
                   {35, iptv::SubtitleCodec::text, "eng", "English 5.2"},
                   {12, iptv::SubtitleCodec::text, "eng", "English 5.0"}};
    ptv::PlaybackOsd next(model, request);
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 35u);
}

TEST_F(VodTest, SeriesTracksBreakLanguageTiesWithoutASavedTitle)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ASSERT_TRUE(model.save_vod_track(request.source_id, request.series_id,
                                     ptv::VodTrackKind::series_audio, {"de", "", 0, 2}));
    auto audio = episode_audio();
    std::snprintf(audio.languages[0], 32, "deu");
    std::snprintf(audio.languages[1], 32, "de");
    audio.selected_pid = 102;
    ptv::PlaybackOsd ordered(model, request);
    ordered.set_audio_state(audio);
    EXPECT_EQ(ordered.take_audio_selection(), 101u);
}

ptv::PlayRequest episode_request(std::uint64_t source)
{
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = source;
    request.series_id = "20";
    return request;
}

TEST_F(VodTest, SavedAudioThatCannotOpenReturnsToTheTrackThatPlayed)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    const auto kind = ptv::VodTrackKind::series_audio;
    ASSERT_TRUE(model.save_vod_track(request.source_id, "20", kind, {"fr", "french", 0, 2}));
    // The decoder can refuse the track at once, or only when it opens later.
    for (const int result : {int(IPTV_STREAM_NATIVE_ERROR), 0})
    {
        ptv::PlaybackOsd next(model, request);
        auto audio = episode_audio();
        next.set_audio_state(audio);
        ASSERT_EQ(next.take_audio_selection(), 102u);
        audio.selected_pid = 102;
        audio.disabled = 1;
        audio.result = result;
        next.set_audio_state(audio);
        EXPECT_EQ(next.take_audio_selection(), 101u);
        audio.selected_pid = 101;
        audio.disabled = 0;
        audio.result = 0;
        next.set_audio_state(audio);
        next.set_audio_state({});
        next.set_audio_state(audio);
        EXPECT_FALSE(next.take_audio_selection()); // Not tried again in this episode.
    }
    EXPECT_TRUE(model.vod_track(request.source_id, "20", kind)); // Another episode may play it.
    model.close();
}

TEST_F(VodTest, FailedAudioPickKeepsThePreviousChoice)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    const auto kind = ptv::VodTrackKind::series_audio;
    const auto pick_second = [&](int result)
    {
        ptv::PlaybackOsd osd(model, request);
        auto audio = episode_audio();
        osd.set_audio_state(audio);
        (void)osd.take_audio_selection();
        for (auto action :
             {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
            ASSERT_EQ(osd.input(action, 1), 1);
        ASSERT_EQ(osd.take_audio_selection(), 102u);
        audio.pending = 1;
        audio.pending_pid = 102;
        osd.set_audio_state(audio);
        EXPECT_EQ(model.vod_track(request.source_id, "20", kind)->title, "french");
        audio.pending = audio.pending_pid = 0;
        audio.selected_pid = 102;
        audio.disabled = result < 0;
        audio.result = result;
        osd.set_audio_state(audio);
    };
    pick_second(IPTV_STREAM_NATIVE_ERROR);
    EXPECT_FALSE(model.vod_track(request.source_id, "20", kind));
    ASSERT_TRUE(model.save_vod_track(request.source_id, "20", kind, {"en", "english", 0, 1}));
    pick_second(IPTV_STREAM_NATIVE_ERROR);
    ASSERT_TRUE(model.vod_track(request.source_id, "20", kind));
    EXPECT_EQ(model.vod_track(request.source_id, "20", kind)->title, "english");
    pick_second(0);
    EXPECT_EQ(model.vod_track(request.source_id, "20", kind)->title, "french");
    model.close();
}

TEST_F(VodTest, SavedTracksSurviveAQualityChangeBeforeTheyAreApplied)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);
    for (const bool listed : {false, true})
    {
        SCOPED_TRACE(listed);
        ptv::PlaybackOsd before(model, request);
        if (listed)
        {
            // Requested, but the player has not switched yet.
            before.set_audio_state(episode_audio());
            before.set_subtitle_state(episode_subtitles());
        }
        ptv::PlaybackOsd after(model, request);
        after.restore_playback(before.resume_state());
        after.set_audio_state(episode_audio());
        after.set_subtitle_state(episode_subtitles());
        EXPECT_EQ(after.take_audio_selection(), 102u);
        EXPECT_EQ(after.take_subtitle_selection(), 8u);
    }
    model.close();
}

TEST_F(VodTest, SavedAudioIsMatchedAgainOnTheNextAddress)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    ASSERT_TRUE(model.save_vod_track(request.source_id, "20", ptv::VodTrackKind::series_audio,
                                     {"fr", "french", 0, 2}));
    host::set_monotonic_us(1000000);
    ptv::PlaybackOsd osd(model, request);
    auto audio = episode_audio();
    osd.set_audio_state(audio);
    ASSERT_EQ(osd.take_audio_selection(), 102u);
    // The first address fails; the second publishes its own list.
    osd.set_audio_state({});
    audio.tracks[1].pid = 202;
    osd.set_audio_state(audio);
    EXPECT_EQ(osd.take_audio_selection(), 202u);
    // The request was lost: ask again, but not for ever.
    osd.set_audio_state(audio);
    EXPECT_FALSE(osd.take_audio_selection());
    for (unsigned attempt = 2; attempt <= 4; ++attempt)
    {
        host::set_monotonic_us(attempt * 1000000);
        osd.set_audio_state(audio);
        EXPECT_EQ(osd.take_audio_selection().has_value(), attempt <= 3);
    }
    model.close();
}

TEST_F(VodTest, SavedTracksMatchEveryFormOfALanguageCode)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    const std::pair<const char *, const char *> codes[] = {
        {"swe", "sv"}, {"cze", "ces"}, {"gre", "ell"}, {"rum", "ro"}, {"nob", "nor"},
        {"iw", "heb"}, {"UKR", "uk-UA"}, {"yue", "yue"}};
    for (const auto &[picked, offered] : codes)
    {
        SCOPED_TRACE(picked);
        iptv::SubtitleState subs;
        subs.tracks = {{7, iptv::SubtitleCodec::text, picked, "Full"}};
        ptv::PlaybackOsd first(model, request);
        first.set_subtitle_state(subs);
        (void)first.take_subtitle_selection();
        for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN,
                            IPTV_INPUT_CROSS})
            ASSERT_EQ(first.input(action, 1), 1);
        subs.tracks = {{8, iptv::SubtitleCodec::text, "eng", "Full"},
                       {9, iptv::SubtitleCodec::text, offered, "Full"}};
        ptv::PlaybackOsd next(model, request);
        next.set_subtitle_state(subs);
        EXPECT_EQ(next.take_subtitle_selection(), 9u);
    }
    model.close();
}

TEST_F(VodTest, SavedTrackTitlesMayContainControlCharacters)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto request = episode_request(iptv::XtreamSourceId(account));
    auto audio = episode_audio();
    std::snprintf(audio.titles[1], 128, "\tFrench\n5.1\x7f");
    ptv::PlaybackOsd first(model, request);
    first.set_audio_state(audio);
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    const auto saved =
        model.vod_track(request.source_id, "20", ptv::VodTrackKind::series_audio);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->title, "french 5.1");
    ptv::PlaybackOsd next(model, request);
    next.set_audio_state(audio);
    EXPECT_EQ(next.take_audio_selection(), 102u);
    model.close();
}

TEST_F(VodTest, SeriesTracksRetryUnconfirmedFrenchForcedSelectionAndStopAfterConfirmation)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    auto subs = episode_subtitles();
    subs.tracks[0].title = "French Forced";
    ptv::PlaybackOsd first(model, request);
    first.set_subtitle_state(subs);
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_DOWN,
                        IPTV_INPUT_CROSS})
        ASSERT_EQ(first.input(action, 1), 1);
    ASSERT_EQ(first.take_subtitle_selection(), 7u);

    host::set_monotonic_us(1000000);
    ptv::PlaybackOsd next(model, request);
    subs.tracks[0].id = 32;
    next.set_subtitle_state(subs);
    ASSERT_EQ(next.take_subtitle_selection(), 32u);
    // The player still shows Off even though the track remains listed.
    host::set_monotonic_us(1499999);
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());
    host::set_monotonic_us(1500000);
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 32u);
    subs.selected = 32;
    next.set_subtitle_state(subs);
    host::set_monotonic_us(3000000);
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());

    // A stream reopen can replace the whole list after a successful selection.
    next.set_subtitle_state({});
    subs.tracks[0].id = 42;
    subs.selected = 0;
    next.set_subtitle_state(subs);
    EXPECT_EQ(next.take_subtitle_selection(), 42u);
    // Explicitly choosing Off must cancel even an unconfirmed retry.
    for (auto action : {IPTV_INPUT_OPTIONS, IPTV_INPUT_DOWN, IPTV_INPUT_CROSS, IPTV_INPUT_CROSS})
        ASSERT_EQ(next.input(action, 2), 1);
    EXPECT_EQ(next.take_subtitle_selection(), 0u);
    host::set_monotonic_us(4000000);
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());
    next.set_subtitle_state({});
    next.set_subtitle_state(subs);
    EXPECT_FALSE(next.take_subtitle_selection());
}

TEST_F(VodTest, SeriesTracksBoundSubtitleRetriesWhenDecoderCannotOpen)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    request.source_id = iptv::XtreamSourceId(account);
    request.series_id = "20";
    ptv::PlaybackOsd first(model, request);
    select_episode_tracks(first);
    auto subs = episode_subtitles();
    ptv::PlaybackOsd next(model, request);
    for (unsigned attempt = 1; attempt <= 4; ++attempt)
    {
        host::set_monotonic_us(attempt * 1000000);
        next.set_subtitle_state(subs);
        if (attempt <= 3)
            EXPECT_EQ(next.take_subtitle_selection(), 8u);
        else
            EXPECT_FALSE(next.take_subtitle_selection());
        subs.selected = 8;
        subs.error = iptv::SubtitleError::unavailable;
    }
}

TEST_F(VodTest, ContinueAtTheTopOfAShowOpensTheEpisodeAndTimeWatchedLast)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::series);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    const auto confirm = [&]
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(hui::Action::confirm);
        screen.handle(input, feedback);
    };
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    confirm(); // Browse all shows.
    confirm(); // A show.
    ASSERT_EQ(model.view.vod_kind, static_cast<int>(ptv::VodKind::episodes));
    ASSERT_TRUE(settle(model));
    screen.update();
    // Nothing watched yet, so the first row is still Browse all.
    confirm();
    ASSERT_TRUE(model.view.vod_all);
    ASSERT_TRUE(screen.back());
    ASSERT_TRUE(model.play_vod(2)); // Season 2, episode 2.
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
    screen.update();
    confirm();
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Episode 2 · Earlier");
    EXPECT_EQ(request.start_position_us, 12000000u);
    // Finishing it starts the next episode, which Continue then offers from its start.
    ASSERT_TRUE(model.finish_vod(request, 99000000, 100000000, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Episode 10 · Later");
    screen.update();
    confirm();
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Episode 10 · Later");
    EXPECT_EQ(request.start_position_us, 0u);
    // A locked show keeps its episodes, and Continue, out of reach: the first
    // row is Browse all again.
    ASSERT_TRUE(model.hide_category("Comedy", true));
    screen.update();
    confirm();
    EXPECT_TRUE(model.view.vod_all);
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
}

TEST_F(VodTest, FilmControlsClampSkipsPauseAndSelectChapters)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.on_demand = true;
    request.record_channel_result = false;
    ptv::PlaybackOsd controls(model, request);
    iptv_player_media_state_t state{};
    state.available = state.seekable = 1;
    state.position_us = 30000000;
    state.duration_us = 100000000;
    state.chapter_count = 2;
    state.chapter_positions[1] = 50000000;
    controls.set_media_state(state);
    // Seeking reopens the video: presses add up, and one seek is asked for once they stop.
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 1), 1);
    EXPECT_FALSE(controls.take_media_seek());
    controls.input(-1, 600000);
    EXPECT_FALSE(controls.take_media_seek());
    controls.input(-1, 700001);
    EXPECT_EQ(controls.take_media_seek(), 40000000u);
    EXPECT_FALSE(controls.take_media_seek());
    // The next press goes on from there, though the picture has not got there yet.
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 800000), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 900000), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_LEFT, 1000000), 1);
    controls.input(-1, 1700001);
    EXPECT_EQ(controls.take_media_seek(), 50000000u);
    EXPECT_EQ(controls.input(IPTV_INPUT_L1, 2000000), 1);
    controls.input(-1, 2700001);
    EXPECT_EQ(controls.take_media_seek(), 0u);
    EXPECT_EQ(controls.input(IPTV_INPUT_R1, 3000000), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_R1, 3100000), 1);
    controls.input(-1, 3800001);
    EXPECT_EQ(controls.take_media_seek(), 99999999u); // clamped to the end
    // Once the picture is where it was sent, presses go on from the picture again.
    state.position_us = state.duration_us - 1;
    state.presented = 1;
    controls.set_media_state(state);
    state.position_us = 30000000;
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_PLAY_PAUSE, 5), 1);
    EXPECT_EQ(controls.take_media_pause(), true);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1); // Cross is pause too.
    EXPECT_EQ(controls.take_media_pause(), true);
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 5), 0); // No channel list on demand.
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 6), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 7), 1);    // Chapters, the last row.
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 7), 1); // At the chapter playing.
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 8), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 9), 1);
    EXPECT_EQ(controls.take_media_seek(), 50000000u);
    EXPECT_EQ(controls.input(IPTV_INPUT_SQUARE, 10), 1);
    EXPECT_EQ(controls.take_media_seek(), 0u);
    for (const unsigned speed : {125u, 150u, 200u, 50u, 75u, 100u})
    {
        EXPECT_EQ(controls.input(IPTV_INPUT_GO_LIVE, 10), 1);
        EXPECT_EQ(controls.take_media_speed(), speed);
        EXPECT_FALSE(controls.take_media_speed());
    }
    state.seekable = 0;
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 10), 0);
    EXPECT_FALSE(controls.take_media_seek());
    model.close();
}

TEST_F(VodTest, R2SpeedRequiresDeepTravelAndReleaseBeforeRepeating)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    ptv::PlaybackOsd controls(model, request);
    iptv_player_media_state_t state{};
    state.available = state.seekable = 1;
    state.duration_us = 60000000;
    controls.set_media_state(state);

    bool armed = false;
    std::uint64_t now = 0;
    const auto sample = [&](unsigned travel)
    {
        if (iptv_input_r2_speed_press(&armed, travel))
        {
            EXPECT_EQ(controls.input(IPTV_INPUT_PAD_R2_DEEP, ++now), 1);
        }
        return controls.take_media_speed();
    };
    EXPECT_FALSE(sample(0));
    EXPECT_EQ(controls.input(IPTV_INPUT_PAD_R2, ++now), 1);
    EXPECT_FALSE(controls.take_media_speed());
    for (unsigned travel = 1; travel < 230; ++travel)
        EXPECT_FALSE(sample(travel)) << travel;
    EXPECT_EQ(sample(230), 125u); // First 8-bit value at or above 90%.
    for (unsigned travel : {255u, 229u, 230u, 65u, 255u})
        EXPECT_FALSE(sample(travel));
    // The player reopens at the new speed while the trigger may still be down.
    armed = false;
    EXPECT_EQ(controls.input(IPTV_INPUT_PAD_R2, ++now), 1);
    EXPECT_FALSE(sample(255));
    EXPECT_FALSE(sample(64));
    EXPECT_EQ(sample(255), 150u);
    EXPECT_FALSE(sample(255));
    model.close();
}

TEST_F(VodTest, R2KeepsDigitalAudioDelayAndRemoteSpeed)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.record_channel_result = false;
    request.on_demand = true;
    ptv::PlaybackOsd controls(model, request);
    iptv_player_media_state_t state{};
    state.available = state.seekable = 1;
    state.duration_us = 60000000;
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_PAD_R2, 2), 1);
    EXPECT_EQ(controls.take_audio_delay(), 50);
    EXPECT_EQ(controls.input(IPTV_INPUT_PAD_R2_DEEP, 3), 1);
    EXPECT_FALSE(controls.take_audio_delay());
    EXPECT_FALSE(controls.take_media_speed());
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_GO_LIVE, 5), 1);
    EXPECT_EQ(controls.take_media_speed(), 125u);
    state.seekable = 0;
    controls.set_media_state(state);
    controls.input(IPTV_INPUT_PAD_R2_DEEP, 6);
    EXPECT_FALSE(controls.take_media_speed());
    model.close();
}

TEST_F(VodTest, R2KeepsDigitalLiveAndCatchUpControls)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlaybackOsd live(model, {});
    EXPECT_EQ(live.input(IPTV_INPUT_PAD_R2, 1), 0); // Back to live belongs to the player.
    EXPECT_EQ(live.input(IPTV_INPUT_PAD_R2_DEEP, 2), 1);
    EXPECT_FALSE(live.take_media_speed());

    ptv::PlayRequest request;
    request.record_channel_result = false;
    ptv::PlaybackOsd replay(model, request);
    iptv_player_media_state_t state{};
    state.available = state.seekable = 1;
    state.duration_us = 60000000;
    replay.set_media_state(state);
    EXPECT_EQ(replay.input(IPTV_INPUT_PAD_R2, 3), 1);
    EXPECT_EQ(replay.take_media_speed(), 125u);
    EXPECT_EQ(replay.input(IPTV_INPUT_PAD_R2_DEEP, 4), 1);
    EXPECT_FALSE(replay.take_media_speed());
    model.close();
}

TEST_F(VodTest, SeekInsideTheOpenFilmShowsTheTargetUntilThePictureGetsThere)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlayRequest request;
    request.on_demand = true;
    request.record_channel_result = false;
    ptv::PlaybackOsd controls(model, request);
    iptv_player_media_state_t state{};
    state.available = state.seekable = state.presented = 1;
    state.position_us = 30000000;
    state.duration_us = 100000000;
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 1), 1);
    controls.input(-1, 700001);
    EXPECT_EQ(controls.take_media_seek(), 40000000u);
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 800000), 1);
    controls.input(-1, 1500001);
    EXPECT_EQ(controls.take_media_seek(), 50000000u);
    state.position_us = 50000000;
    controls.set_media_state(state);
    state.position_us = 55000000;
    controls.set_media_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 2000000), 1);
    controls.input(-1, 2700001);
    EXPECT_EQ(controls.take_media_seek(), 65000000u);
    model.close();
}

TEST_F(VodTest, SoundDelayChangesOnlyInsideAudioMenuAndIsBounded)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::PlaybackOsd controls(model, {});
    EXPECT_FALSE(controls.take_audio_delay());
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_GO_LIVE, 2), 1);
    EXPECT_EQ(controls.take_audio_delay(), 50);
    EXPECT_FALSE(controls.take_audio_delay());
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 3), 1);
    EXPECT_EQ(controls.take_audio_delay(), 0);
    for (unsigned i = 0; i < 45; ++i)
        controls.input(IPTV_INPUT_L2, 4 + i);
    EXPECT_EQ(controls.take_audio_delay(), -2000);
    for (unsigned i = 0; i < 90; ++i)
        controls.input(IPTV_INPUT_GO_LIVE, 50 + i);
    EXPECT_EQ(controls.take_audio_delay(), 2000);
    EXPECT_EQ(controls.input(IPTV_INPUT_SQUARE, 150), 1);
    EXPECT_EQ(controls.take_audio_delay(), 0);
    // Left and Right on Sound delay are fine steps; L2 and R2 coarse ones.
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 151), 1);
    EXPECT_EQ(controls.take_audio_delay(), 10);
    controls.input(IPTV_INPUT_LEFT, 152);
    controls.input(IPTV_INPUT_LEFT, 153);
    EXPECT_EQ(controls.take_audio_delay(), -10);
    controls.input(IPTV_INPUT_L2, 154);
    EXPECT_EQ(controls.take_audio_delay(), -60);
    // Play pauses through the open menu and leaves the delay alone.
    EXPECT_EQ(controls.input(IPTV_INPUT_PLAY_PAUSE, 154), 0);
    EXPECT_FALSE(controls.take_audio_delay());
    EXPECT_EQ(controls.input(IPTV_INPUT_SQUARE, 155), 1);
    EXPECT_EQ(controls.take_audio_delay(), 0);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 156), 1);
    controls.input(IPTV_INPUT_GO_LIVE, 157);
    EXPECT_FALSE(controls.take_audio_delay());
    model.close();
}

TEST_F(VodTest, EmptyListsAreValidAndCancellationStopsTheWorker)
{
    response("get_vod_streams", "[]");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.vod().loaded());
    EXPECT_EQ(model.vod().catalog().size(), 0u);
    std::string series;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &series));
    reply(series, "{\"episodes\":[]}");
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.vod().loaded());
    EXPECT_EQ(model.vod().catalog().size(), 0u);
    host::set_network(true, "", 5000);
    model.vod().select(ptv::VodKind::movies, {}, true);
    model.poll();
    ASSERT_TRUE(model.vod().busy());
    const auto began = std::chrono::steady_clock::now();
    model.use_saved_source(kServer);
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(2));
    EXPECT_FALSE(model.vod().available());
    EXPECT_FALSE(model.vod().busy());
    model.close();
}
// The suite fails a test whose UI thread waits (ui_thread_check.hpp).
static_assert(std::is_base_of_v<UiThreadChecked, VodTest>);
} // namespace

TEST_F(VodTest, ProviderMetadataSurvivesCacheAndSeriesInfoInheritsIntoEpisodes)
{
    const host::NetworkScope network; // as the worker brings it up
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"Alpha","genre":"Drama / Mystery","releaseDate":"2024-03-09","rating":"8.2","rating_5based":1,"plot":"Provider synopsis","cast":["One","Two"]}])");
    iptv::Catalog catalog;
    ptv::VodMetadata metadata;
    std::string error;
    ASSERT_TRUE(
        ptv::load_vod(account, ptv::VodKind::movies, {}, &catalog, nullptr, &error, &metadata));
    ASSERT_EQ(catalog.size(), 1u);
    const auto id = std::string(catalog[0].id);
    ASSERT_EQ(metadata.at(id).year, "2024");
    EXPECT_EQ(catalog[0].media_kind, iptv::MediaKind::movie);
    EXPECT_EQ(metadata.at(id).cast, "One, Two");
    EXPECT_EQ(ptv::vod_genres(metadata.at(id).genre).size(), 2u);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/details.sqlite3", catalog), iptv::StoreStatus::ok);
    ASSERT_TRUE(ptv::save_vod_metadata(dir + "/details.sqlite3", metadata));
    const auto cached = ptv::load_vod_metadata(dir + "/details.sqlite3", catalog);
    EXPECT_EQ(cached.at(id).plot, "Provider synopsis");
    EXPECT_EQ(cached.at(id).rating, "8.2");
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &url));
    reply(
        url,
        R"({"episodes":{"1":[{"id":200,"title":"Pilot","info":{"plot":"Episode synopsis"}},{"id":201,"title":"Return","info":null}]},"info":{"plot":"Show synopsis","cast":"Actor","genre":"Comedy","rating_5based":4.5,"releaseDate":"2022-01-01","cover":"https://image.invalid/show.png"}})");
    ASSERT_TRUE(
        ptv::load_vod(account, ptv::VodKind::episodes, "20", &catalog, nullptr, &error, &metadata));
    ASSERT_EQ(catalog.size(), 2u);
    EXPECT_EQ(metadata.at(std::string(catalog[0].id)).plot, "Episode synopsis");
    EXPECT_EQ(metadata.at(std::string(catalog[1].id)).plot, "Show synopsis");
    EXPECT_EQ(metadata.at(std::string(catalog[1].id)).year, "2022");
    EXPECT_EQ(metadata.at(std::string(catalog[1].id)).rating, "9");
    EXPECT_EQ(catalog[1].media_kind, iptv::MediaKind::episode);
    EXPECT_EQ(metadata.at(std::string(catalog[1].id)).poster, "https://image.invalid/show.png");
}
TEST_F(VodTest, MovieDetailsFetchLazilyAndRemainAvailableOfflineAfterRefresh)
{
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(
        info + "&vod_id=10",
        R"({"info":{"plot":"Full plot","cast":"Actor A","genre":"Drama","releasedate":"2023-05-02","rating":7.5,"movie_image":"https://image.invalid/poster.jpg"},"movie_data":{"stream_id":10}})");
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        id = model.vod().catalog()[0].id;
        EXPECT_FALSE(model.vod().details(id).complete);
        model.vod().request_details(0);
        ASSERT_TRUE(settle(model));
        EXPECT_TRUE(model.vod().details(id).complete);
        EXPECT_EQ(model.vod().details(id).plot, "Full plot");
        model.vod().select(ptv::VodKind::movies, {}, true);
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(model.vod().details(id).plot, "Full plot");
        model.close();
    }
    host::set_network(false, "");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().details(id).genre, "Drama");
    EXPECT_EQ(model.vod().details(id).year, "2023");
    EXPECT_EQ(model.vod().details(id).poster, "https://image.invalid/poster.jpg");
    model.close();
}
TEST_F(VodTest, DetailsALockKeptOffTheDiskAreSavedWithTheNext)
{
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=10", R"({"info":{"plot":"First"}})");
    reply(info + "&vod_id=11", R"({"info":{"plot":"Second"}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(file.c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr), SQLITE_OK);
    model.vod().request_details(0);
    ASSERT_TRUE(settle(model) || settle(model)); // the save waits for the lock, then gives up
    sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    const auto &catalog = model.vod().catalog();
    const std::string first(catalog[0].id), second(catalog[1].id);
    EXPECT_TRUE(model.vod().details(first).complete);
    EXPECT_EQ(ptv::load_vod_metadata(file, catalog).count(second), 0u);
    EXPECT_FALSE(ptv::load_vod_metadata(file, catalog)[first].complete);
    model.vod().request_details(1);
    ASSERT_TRUE(settle(model));
    auto saved = ptv::load_vod_metadata(file, catalog);
    EXPECT_EQ(saved[first].plot, "First");
    EXPECT_EQ(saved[second].plot, "Second");
    model.close();
}
TEST_F(VodTest, DetailsAskedWhileTheListUpdatesArriveInsteadOfBeingDropped)
{
    // Issue 67: details asked for while the list was due an update, or while it or the guide
    // downloaded, were dropped, and the panel said the provider gave no synopsis.
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=10",
          R"({"info":{"plot":"Arrives anyway"},"movie_data":{"stream_id":10}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    const std::string id(model.vod().catalog()[0].id);
    model.vod().select(ptv::VodKind::movies, {}, true); // an update of the list is now due
    ASSERT_TRUE(model.vod().requested());
    model.vod().request_details(0);
    EXPECT_TRUE(model.vod().details_loading(id));
    EXPECT_FALSE(model.vod().details_loading(std::string(model.vod().catalog()[1].id)));
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.vod().details(id).complete);
    EXPECT_EQ(model.vod().details(id).plot, "Arrives anyway");
    EXPECT_FALSE(model.vod().details_loading(id));
    EXPECT_EQ(model.vod().catalog().size(), 2u); // and the list update ran too
    // Asked for again while a download runs: still kept, and fetched after it.
    std::string other(model.vod().catalog()[1].id);
    reply(info + "&vod_id=11", R"({"info":{"plot":"Second"}})");
    model.vod().select(ptv::VodKind::movies, {}, true);
    for (int i = 0; i < 200 && !model.vod().busy(); ++i)
        model.poll();
    model.vod().request_details(1);
    EXPECT_TRUE(model.vod().details_loading(other));
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().details(other).plot, "Second");
    model.close();
}
TEST_F(VodTest, PlaylistFilmsFromAnXtreamServerGetTheirDetailsFromIt)
{
    // M3U Plus from an Xtream server names each film <server>/movie/<user>/<password>/<id>.<ext>;
    // the same server answers get_vod_info for it with that account.
    const std::string playlist = dir + "/plus.m3u";
    std::ofstream(playlist) << "#EXTM3U\n"
                               "#EXTINF:-1 group-title=\"Movies\",Film\n"
                               "https://provider.invalid/sub/movie/user%40home/p%26ss/42.mkv\n"
                               "#EXTINF:-1 group-title=\"Movies\",Elsewhere\n"
                               "https://cdn.invalid/films/elsewhere.mp4\n";
    const std::string url =
        "https://provider.invalid/sub/get.php?username=user%40home&password=p%26ss&type=m3u_plus";
    host::set_network_response(url, playlist);
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=42", R"({"info":{"plot":"From the server","genre":"Drama"}})");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{4, 1, "Plus", url, {}, {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(4));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    auto &vod = model.vod();
    vod.select(ptv::VodKind::movies);
    ASSERT_EQ(vod.catalog().size(), 2u);
    for (unsigned i = 0; i < vod.catalog().size(); ++i)
    {
        const std::string id(vod.catalog()[i].id);
        const bool from_server = vod.catalog()[i].name == std::string_view("Film");
        vod.request_details(i);
        EXPECT_EQ(vod.details_loading(id), from_server);
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(vod.details(id).plot, from_server ? "From the server" : "");
        EXPECT_EQ(vod.details(id).complete, from_server);
    }
    model.close();
}
TEST_F(VodTest, ControllerFiltersByProviderGenreAndYearSortsAndOpensDetails)
{
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"Alpha","genre":"Drama","year":"2020","rating":"5"},{"stream_id":11,"name":"Beta","genre":"Comedy","year":"2024","rating":"9"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    hui::gfx::Font font;
    std::ifstream font_file(std::string(std::getenv("KIT_FONTS")) + "/inter-regular.huifont",
                            std::ios::binary);
    const std::string font_bytes{std::istreambuf_iterator<char>(font_file), {}};
    ASSERT_TRUE(font.load(font_bytes));
    hui::ui::Fonts fonts{};
    fonts.regular.font = &font;
    fonts.regular.texture = 1;
    fonts.semibold = fonts.display = fonts.mono = fonts.hand = fonts.pixel = fonts.regular;
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    const auto press = [&](hui::Action action)
    {
        hui::InputFrame input;
        input.pressed = hui::action_bit(action);
        screen.handle(input, feedback);
    };
    const auto move = [&](hui::Direction direction)
    {
        hui::InputFrame input;
        input.nav = direction;
        screen.handle(input, feedback);
    };
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    ASSERT_EQ(screen.result_count(), 2u);
    press(hui::Action::r3);
    ASSERT_TRUE(screen.filters_open());
    hui::gfx::DrawList list;
    hui::ui::Canvas canvas{list, fonts, 0, 0};
    screen.draw(canvas);
    EXPECT_FALSE(list.empty());
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_genre, "Comedy");
    EXPECT_EQ(screen.result_count(), 1u);
    press(hui::Action::west);
    move(hui::Direction::down);
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_year, "2020");
    EXPECT_EQ(screen.result_count(), 1u);
    press(hui::Action::west);
    move(hui::Direction::down);
    move(hui::Direction::right);
    move(hui::Direction::right);
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_sort, 3); // Newest year
    EXPECT_EQ(screen.result_titles().front(), "Beta");
    press(hui::Action::confirm);
    press(hui::Action::west);
    EXPECT_TRUE(screen.details_open());
    screen.draw(canvas);
    ASSERT_TRUE(screen.back());
    EXPECT_FALSE(screen.details_open());
    press(hui::Action::confirm);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Alpha"); // each sort kept the focused title
    model.close();
}

TEST_F(VodTest, NewestAdditionsComeFirstAndUndatedTitlesFollowByTitle)
{
    response("get_vod_streams",
             R"([{"stream_id":1,"name":"Undated","category_id":3},)"
             R"({"stream_id":2,"name":"Old","added":"1500000000","category_id":3},)"
             R"({"stream_id":3,"name":"Newest","added":1700000000,"category_id":2},)"
             R"({"stream_id":4,"name":"Zed tie","added":"1600000000","category_id":3},)"
             R"({"stream_id":5,"name":"Words","added":"yesterday","category_id":3},)"
             R"({"stream_id":6,"name":"Ace tie","added":"1600000000.0","category_id":3},)"
             R"({"stream_id":7,"name":"Negative","added":-5,"category_id":3},)"
             R"({"stream_id":8,"name":"Far off","added":"99999999999","category_id":3},)"
             R"({"stream_id":9,"name":"Null","added":null,"category_id":3},)"
             R"({"stream_id":10,"name":"Object","added":{"at":1},"category_id":3},)"
             R"({"stream_id":11,"name":"Overlong","added":"1600000000000000000000000000000000",)"
             R"("category_id":3},)"
             R"({"stream_id":12,"name":"Middle","added":"1650000000","category_id":3}])");
    response("get_series",
             R"([{"series_id":20,"name":"Old show","last_modified":"1500000000","category_id":4},)"
             R"({"series_id":21,"name":"Added only","added":"1600000000","category_id":4},)"
             R"({"series_id":22,"name":"New show","last_modified":1690000000,"added":"1",)"
             R"("category_id":4},{"series_id":23,"name":"A undated show","category_id":4}])");
    const std::vector<std::string> newest{"Newest", "Middle",   "Zed tie",  "Ace tie",
                                          "Old",    "Far off",  "Negative", "Null",
                                          "Object", "Overlong", "Undated",  "Words"};
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        const hui::ui::Fonts fonts{};
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::VodScreen screen(shared);
        model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
        model.view.vod_all = true;
        screen.enter();
        ASSERT_TRUE(settle(model));
        screen.update();
        // The catalog keeps the provider's order; only the list shown is sorted.
        const auto &catalog = model.vod().catalog();
        ASSERT_EQ(catalog.size(), 12u);
        EXPECT_EQ(catalog[0].name, "Undated");
        EXPECT_EQ(model.vod().added(0), 0u);
        EXPECT_EQ(model.vod().added(1), 1500000000u);
        EXPECT_EQ(model.vod().added(2), 1700000000u);
        EXPECT_EQ(model.vod().added(5), 1600000000u);
        for (const unsigned undated : {4u, 6u, 7u, 8u, 9u, 10u})
            EXPECT_EQ(model.vod().added(undated), 0u) << catalog[undated].name;
        EXPECT_EQ(model.vod().added(99), 0u);
        EXPECT_EQ(model.view.vod_sort, 0);
        EXPECT_EQ(screen.result_titles(), newest);
        // One category, and a search, are in the same order.
        model.view.vod_all = false;
        model.view.vod_category = "US / Movies / Kids";
        screen.enter();
        auto kids = newest;
        kids.erase(kids.begin());
        EXPECT_EQ(screen.result_titles(), kids);
        model.view.vod_category.clear();
        model.view.vod_query = "tie";
        screen.enter();
        EXPECT_EQ(screen.result_titles(), (std::vector<std::string>{"Zed tie", "Ace tie"}));
        model.view.vod_query.clear();
        // Title order is still one choice away.
        model.view.vod_all = true;
        model.view.vod_sort = 1;
        screen.enter();
        auto titles = newest;
        std::sort(titles.begin(), titles.end());
        EXPECT_EQ(screen.result_titles(), titles);
        model.view.vod_sort = 0;
        // A show's date is when its list entry last changed, or else when it was added.
        model.view.vod_kind = static_cast<int>(ptv::VodKind::series);
        screen.enter();
        ASSERT_TRUE(settle(model));
        screen.update();
        EXPECT_EQ(screen.result_titles(), (std::vector<std::string>{"New show", "Added only",
                                                                    "Old show", "A undated show"}));
        model.close();
    }
    // The dates are kept with the saved list.
    host::set_network(false, "");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    EXPECT_EQ(screen.result_titles(), newest);
    model.close();
}
TEST_F(VodTest, MalformedMovieDetailsKeepPreviousMetadataAndDoNotComplete)
{
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    const std::string id(model.vod().catalog()[0].id);
    std::string deep;
    for (int i = 0; i < 2000; ++i)
        deep += "{\"info\":";
    deep += "{\"plot\":\"Too deep\"}";
    deep += std::string(2000, '}');
    const std::string oversized = "{\"info\":{\"cast\":[\"" + std::string(257, 'x') +
                                  "\",\"Other actor\"],\"plot\":\"Invalid\"}}";
    for (const auto &payload :
         {deep, oversized, std::string(R"({"info":{"cast":["bad\q"],"plot":"Invalid"}})")})
    {
        reply(info + "&vod_id=10", payload);
        model.vod().request_details(0);
        ASSERT_TRUE(settle(model));
        EXPECT_FALSE(model.vod().details(id).complete);
        EXPECT_TRUE(model.vod().details(id).plot.empty());
        EXPECT_TRUE(model.vod().details(id).cast.empty());
    }
    reply(info + "&vod_id=10", R"({"info":{"cast":[{},["ignored"],"Good actor"],"plot":"Good"}})");
    model.vod().request_details(0);
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.vod().details(id).complete);
    EXPECT_EQ(model.vod().details(id).cast, "Good actor");
    model.close();
}

TEST_F(VodTest, AccountInfoComesFromNormalRefreshAndSurvivesOfflineCachedStartup)
{
    const auto expiry = std::time(nullptr) + 3 * 86400;
    response("", std::string(R"({"user_info":{"auth":1,"exp_date":)") + std::to_string(expiry) +
                     R"(,"max_connections":"4"}})");
    response("get_live_categories", R"([])");
    response("get_live_streams", R"([{"stream_id":1,"name":"Live"}])");
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.refresh();
        ASSERT_TRUE(settle(model));
        ASSERT_NE(model.saved_source(3), nullptr);
        EXPECT_EQ(model.saved_source(3)->account.expires_unix, expiry);
        EXPECT_EQ(model.saved_source(3)->account.max_connections, 4);
        std::string auth_url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "", &auth_url));
        const auto requests = host::requests();
        EXPECT_EQ(std::count_if(requests.begin(), requests.end(),
                                [&](const auto &request) { return request.url == auth_url; }),
                  1);
        const auto notices = model.take_notices();
        EXPECT_TRUE(std::any_of(notices.begin(), notices.end(), [](const auto &notice)
                                { return notice.title == "Account expires within a week"; }));
        const auto checked = model.saved_source(3)->account.checked_unix;
        host::set_unix_time(static_cast<std::uint64_t>(checked + 60));
        response("", R"({"user_info":{"auth":0}})");
        model.refresh();
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(model.saved_source(3)->account.checked_unix, checked);
        host::set_unix_time(0);
        model.close();
    }
    host::set_network(false, "");
    const auto downloads = host::fetch_count();
    ptv::Model offline(dir);
    ASSERT_TRUE(offline.open());
    EXPECT_FALSE(offline.refreshing());
    EXPECT_EQ(offline.saved_source(3)->account.expires_unix, expiry);
    EXPECT_EQ(offline.saved_source(3)->account.max_connections, 4);
    EXPECT_EQ(host::fetch_count(), downloads);
    const auto notices = offline.take_notices();
    EXPECT_TRUE(std::any_of(notices.begin(), notices.end(), [](const auto &notice)
                            { return notice.title == "Account expires within a week"; }));
    offline.close();
}

TEST_F(VodTest, SourceHttpDefaultsReachAccountCatalogGuideAndVodRequestsAndPlayback)
{
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        auto source = library.sources()[0];
        source.user_agent = "AccountPlayer/2";
        source.extra_headers = "X-Key: account-secret";
        source.referrer = "https://provider.invalid/watch";
        ASSERT_TRUE(library.save_source(&source));
    }
    response("", R"({"user_info":{"auth":1}})");
    response("get_live_categories", R"([])");
    response("get_live_streams", R"([{"stream_id":1,"name":"Live"}])");
    std::string details_url;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &details_url));
    reply(details_url + "&vod_id=10", R"({"info":{"plot":"Protected details"}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.refresh();
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.extra_headers, "X-Key: account-secret");
    EXPECT_EQ(request.user_agent, "AccountPlayer/2");
    EXPECT_EQ(request.referrer, "https://provider.invalid/watch");
    ASSERT_TRUE(model.set_schedule(model.selected_source_id(), ptv::RefreshSchedule::manual));
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    model.vod().request_details(0);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().details(model.vod().catalog()[0].id).plot, "Protected details");
    ASSERT_TRUE(model.play_vod(0));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.extra_headers, "X-Key: account-secret");
    EXPECT_EQ(request.user_agent, "AccountPlayer/2");
    EXPECT_EQ(request.referrer, "https://provider.invalid/watch");
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    model.close();
    auto requests = host::requests();
    ASSERT_GE(requests.size(), 7u);
    bool guide = false, series = false, details = false;
    for (const auto &fetched : requests)
    {
        EXPECT_EQ(fetched.extra_headers, "X-Key: account-secret");
        EXPECT_EQ(fetched.user_agent, "AccountPlayer/2") << fetched.url;
        EXPECT_EQ(fetched.referrer, "https://provider.invalid/watch") << fetched.url;
        guide = guide || fetched.url.find("xmltv.php") != std::string::npos;
        series = series || fetched.url.find("get_series_info") != std::string::npos;
        details = details || fetched.url.find("get_vod_info") != std::string::npos;
    }
    EXPECT_TRUE(guide);
    EXPECT_TRUE(series);
    EXPECT_TRUE(details);
}

TEST_F(VodTest, HomeUsesFreshEpisodeUrlAndCurrentSourceHeadersAfterColdFetch)
{
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.view.vod_series_group = "Comedy";
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(2));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        ASSERT_TRUE(request.urls[0].ends_with("202.mp4"));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    ASSERT_TRUE(std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3.vod-2-" +
                                        std::to_string(iptv::CustomSourceId("20")) + ".sqlite3"));
    std::string series;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &series));
    reply(
        series,
        R"({"episodes":{"2":[{"id":202,"title":"Earlier","episode_num":2,"container_extension":"mkv"}]}})");
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        const auto sources = library.sources();
        auto source =
            *std::find_if(sources.begin(), sources.end(), [](const auto &s) { return s.id == 3; });
        source.user_agent = "CurrentAgent";
        source.extra_headers = "X-Key: current";
        ASSERT_TRUE(library.save_source(&source));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(model.play_home(id, true));
    ptv::PlayRequest resumed;
    bool ready = false;
    for (int i = 0; i < 500 && !ready; ++i)
    {
        model.poll();
        ready = model.take_play_request(&resumed);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(ready);
    if (ready)
    {
        EXPECT_TRUE(resumed.urls[0].ends_with("202.mkv"));
        EXPECT_EQ(resumed.user_agent, "CurrentAgent");
        EXPECT_EQ(resumed.extra_headers, "X-Key: current");
        EXPECT_EQ(resumed.start_position_us, 12000000u);
    }
    ASSERT_TRUE(model.hide_category("Comedy", true));
    EXPECT_FALSE(model.play_home(id, true));
    model.close();
}

TEST_F(VodTest, HomeMovieUsesMatchingLoadedUrlWithoutAnotherDownload)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    const auto id = request.channel_id;
    ASSERT_TRUE(request.urls[0].ends_with("10.mkv"));
    model.finish_vod(request, 12000000, 100000000, false);
    response(
        "get_vod_streams",
        R"([{"stream_id":10,"name":"Alpha movie","container_extension":"mp4","category_id":3}])");
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(settle(model));
    // A background guide request may start when the movie list finishes loading.
    // Wait for it before counting requests made by play_home.
    for (int i = 0; i < 500 && model.guide_refreshing(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.guide_refreshing());
    const auto downloads = host::fetch_count();
    ASSERT_TRUE(model.play_home(id, true));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_TRUE(request.urls[0].ends_with("10.mp4"));
    EXPECT_EQ(request.start_position_us, 12000000u);
    EXPECT_EQ(host::fetch_count(), downloads);
    model.close();
}

TEST_F(VodTest, HomeInheritsNewLoadedParentPolicyAndKeepsItOffline)
{
    std::string id;
    {
        ptv::Model model(dir);
        ptv::TextInput keys(model);
        ASSERT_TRUE(model.open());
        model.view.vod_series_group = "Comedy";
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.play_vod(2));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        response("get_series_categories", R"([{"category_id":8,"category_name":"Restricted"}])");
        response("get_series",
                 R"([{"series_id":20,"name":"A show","category_id":8,"is_adult":1}])");
        model.vod().select(ptv::VodKind::series);
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.hide_category("Restricted", true));
        EXPECT_FALSE(model.play_home(id, true));
        ASSERT_TRUE(model.hide_category("Restricted", false));
        model.parental_action(ptv::Model::ParentalAction::set_pin);
        test::typing_frame(keys, model);
        host::set_keyboard_text("123456");
        test::typing_frame(keys, model);
        host::set_keyboard_text("123456");
        test::typing_frame(keys, model);
        EXPECT_FALSE(model.play_home(id, true));
        model.parental_action(ptv::Model::ParentalAction::unlock);
        test::typing_frame(keys, model);
        host::set_keyboard_text("123456");
        test::typing_frame(keys, model);
        ASSERT_TRUE(model.play_home(id, true));
        ASSERT_TRUE(await_play(model, &request));
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    host::set_network(false, "");
    ptv::Model offline(dir);
    ASSERT_TRUE(offline.open());
    EXPECT_TRUE(offline.vod().catalog().empty());
    EXPECT_TRUE(offline.home_items()[0].empty());
    EXPECT_FALSE(offline.play_home(id, true));
    offline.close();
}

TEST_F(VodTest, HomeParentPolicyWithLargeLoadedShowCatalog)
{
    constexpr unsigned count = 100000;
    host::set_network_piece(65536);
    std::string shows = "[";
    for (unsigned i = 0; i < count; ++i)
        shows += (i ? "," : "") + std::string(R"({"series_id":)") + std::to_string(i) +
                 R"(,"name":"Show","category_id":4})";
    shows += "]";
    response("get_series", shows);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        for (unsigned i = 0; i < 50; ++i)
        {
            iptv::Channel item;
            item.id = "resume-" + std::to_string(i);
            item.name = "Saved episode";
            item.url = "https://provider.invalid/episode.mp4";
            item.source_id = iptv::XtreamSourceId(account);
            item.media_kind = iptv::MediaKind::episode;
            ASSERT_TRUE(
                library.remember_vod(3, item.source_id, item, std::to_string(count - 1 - i), 1));
            ASSERT_TRUE(library.save_playback_progress(item.id, 10000000, 100000000));
        }
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::series);
    for (unsigned i = 0; i < 5000 && (model.vod().requested() || model.vod().busy()); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(model.vod().catalog().size(), count);
    EXPECT_EQ(model.vod().find_series("99999", iptv::XtreamSourceId(account) + 1),
              iptv::Catalog::npos);
    EXPECT_EQ(model.vod().find_series("missing", iptv::XtreamSourceId(account)),
              iptv::Catalog::npos);
    std::vector<long long> elapsed;
    for (unsigned trial = 0; trial < 5; ++trial)
    {
        const auto began = std::chrono::steady_clock::now();
        const auto home = model.home_items();
        elapsed.push_back(std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - began)
                              .count());
        EXPECT_EQ(home[0].size(), 50u);
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::printf("Home 100000 shows / 50 resumes median=%lld us min=%lld us max=%lld us\n",
                elapsed[2], elapsed.front(), elapsed.back());
    EXPECT_TRUE(model.hide_category("Comedy", true));
    EXPECT_TRUE(model.home_items()[0].empty());
    model.close();
}

TEST(VodLibrary, PlaylistParentLookupUsesExactGroupingKeyAndSource)
{
    auto catalog = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1 group-title=\"Kids\",Show S01E01\nhttps://host/series/1.mp4\n", 123);
    ASSERT_EQ(catalog.size(), 1u);
    ptv::VodLibrary vod;
    vod.configure_playlist(&catalog);
    vod.select(ptv::VodKind::series);
    ASSERT_EQ(vod.catalog().size(), 1u);
    EXPECT_EQ(vod.find_series("Kids\nShow", 123), 0u);
    EXPECT_EQ(vod.find_series("Kids\nShow", 124), iptv::Catalog::npos);
    EXPECT_EQ(vod.find_series("Show", 123), iptv::Catalog::npos);
}

TEST_F(VodTest, ViewingLimitStopsFontlessControlsQualityReopenHomeAndNextEpisode)
{
    const auto wall = ptv::platform::unix_time();
    host::set_unix_time(wall);
    host::set_monotonic_us(1000000);
    ptv::Parental pin;
    ASSERT_TRUE(pin.load(dir + "/prosperotv-parental-v1.txt"));
    ASSERT_TRUE(pin.set_pin("1234"));
    ASSERT_TRUE(pin.unlock("1234", wall));
    ASSERT_TRUE(pin.set_limits(1, -1, 0));
    ASSERT_TRUE(pin.set_kids(true));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(0));
    ptv::PlayRequest movie;
    ASSERT_TRUE(model.take_play_request(&movie));
    EXPECT_FALSE(model.finish_vod(movie, 12000000, 100000000, false));
    model.view.vod_series_group = "Kids";
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(2));
    ptv::PlayRequest episode;
    ASSERT_TRUE(model.take_play_request(&episode));
    // The native callback invokes this before touching fonts or quality controls.
    EXPECT_EQ(model.viewing_control(), 0);
    host::set_unix_time(wall + 60);
    host::set_monotonic_us(61000000);
    EXPECT_EQ(model.viewing_control(), 2);
    EXPECT_FALSE(model.finish_vod(episode, 100000000, 100000000, true));
    EXPECT_FALSE(model.take_play_request(&episode));
    EXPECT_FALSE(model.play_home(movie.channel_id, true));
    // A quality reopen reuses the current request but must acquire the same meter again.
    EXPECT_FALSE(model.viewing_tick(true));
    EXPECT_EQ(model.viewing_control(), 2);
    model.close();
}

TEST_F(VodTest, SavedSourcesAnswerASearchOneByOne)
{
    for (const int id : {6, 7})
    {
        const std::string url = "https://s" + std::to_string(id) + ".invalid/list.m3u";
        const auto cached = iptv::ParseExtendedM3u(
            "#EXTINF:-1 group-title=\"Cinema\",Kestrel movie " + std::to_string(id) +
                "\nhttps://s.invalid/movie/u/p/" + std::to_string(id) + ".mp4\n",
            iptv::CustomSourceId(url));
        ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-" + std::to_string(id) + ".sqlite3",
                                    cached),
                  iptv::StoreStatus::ok);
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{id, 1, id == 6 ? "Willow" : "Basalt", url, {},
                                {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.set_discovery_pace(1000000); // wide enough for a sanitizer build
    model.begin_search();
    model.set_query("Kestrel");
    size_t first = 0;
    for (int i = 0; i < 3000 && first == 0; ++i)
    {
        model.poll();
        first = model.search_results("Kestrel").size();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_EQ(first, 1u);
    EXPECT_TRUE(model.search_loading()); // the second source is still to come
    for (int i = 0; i < 3000 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto results = model.search_results("Kestrel");
    ASSERT_EQ(results.size(), 2u);
    EXPECT_NE(results[0].saved_source_id, results[1].saved_source_id);
}

TEST_F(VodTest, SearchFindsSavedProvidersWithoutSwitchingAndRoutesMovieToItsSource)
{
    const std::string url = "https://second.invalid/list.m3u";
    const auto fingerprint = iptv::CustomSourceId(url);
    const auto cached = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1 group-title=\"Cinema\",Second movie\n"
        "https://second.invalid/movie/u/p/40.mp4\n"
        "#EXTINF:-1 group-title=\"Drama\",Second show "
        "S01E01\nhttps://second.invalid/series/u/p/51.mp4\n"
        "#EXTINF:-1 group-title=\"Drama\",Second show "
        "S01E02\nhttps://second.invalid/series/u/p/52.mp4\n"
        "#EXTINF:-1 group-title=\"News\",Second live\nhttps://second.invalid/live/u/p/1.ts\n",
        fingerprint);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3", cached),
              iptv::StoreStatus::ok);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{6,  1,  "Second provider",           url, {},
                                {}, {}, ptv::RefreshSchedule::manual};
        source.user_agent = "SecondAgent";
        ASSERT_TRUE(library.save_source(&source));
    }
    ptv::Guide guide;
    guide.source_id = fingerprint;
    const auto live = std::find_if(cached.begin(), cached.end(), [](const auto &item)
                                   { return item.media_kind == iptv::MediaKind::live; });
    ASSERT_NE(live, cached.end());
    guide.channels[std::string((*live).id)].push_back(
        {1800000000, 1800003600, "Second programme", {}, {}});
    ASSERT_TRUE(guide.save(dir + "/prosperotv-source-6.sqlite3.guide.sqlite3"));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search();
    model.set_query("Second");
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading()) << model.search_status();
    EXPECT_EQ(model.selected_source_id(), 3);
    const auto results = model.search_results("Second");
    ASSERT_EQ(results.size(), 4u);
    for (const auto &result : results)
    {
        EXPECT_EQ(result.saved_source_id, 6);
        EXPECT_EQ(result.source_id, fingerprint);
        EXPECT_EQ(result.source_name, "Second provider");
    }
    const auto movie = std::find_if(results.begin(), results.end(), [](const auto &row)
                                    { return row.kind == ptv::Model::SearchResult::Kind::movie; });
    ASSERT_NE(movie, results.end());
    ASSERT_TRUE(model.activate_search_result(*movie));
    EXPECT_EQ(model.selected_source_id(), 6);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.urls.front(), "https://second.invalid/movie/u/p/40.mp4");
    EXPECT_EQ(request.source_id, fingerprint);
    EXPECT_EQ(request.user_agent, "SecondAgent");
    model.close();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ASSERT_TRUE(library.select_source(3));
    }
    ptv::Model again(dir);
    ASSERT_TRUE(again.open());
    again.begin_search();
    again.set_query("Second");
    for (int i = 0; i < 600 && again.search_loading(); ++i)
    {
        again.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto found = again.search_results("Second");
    const auto show = std::find_if(found.begin(), found.end(), [](const auto &row)
                                   { return row.kind == ptv::Model::SearchResult::Kind::show; });
    ASSERT_NE(show, found.end());
    ASSERT_TRUE(again.activate_search_result(*show));
    EXPECT_EQ(again.selected_source_id(), 6);
    EXPECT_EQ(again.view.vod_kind, static_cast<int>(ptv::VodKind::episodes));
    EXPECT_EQ(again.view.vod_series_name, "Second show");
    EXPECT_EQ(again.vod().catalog().size(), 2u);
    again.close();
}

TEST_F(VodTest, SearchRespectsInactiveProviderPolicyAndRejectsChangedCredentials)
{
    const std::string url = "https://second.invalid/list.m3u";
    const auto fingerprint = iptv::CustomSourceId(url);
    auto catalog =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1 group-title=\"Hidden / Films\",Second hidden\n"
                               "https://second.invalid/movie/u/p/40.mp4\n"
                               "#EXTINF:-1 group-title=\"Cinema\",Second "
                               "allowed\nhttps://second.invalid/movie/u/p/41.mp4\n",
                               fingerprint);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3", catalog),
              iptv::StoreStatus::ok);
    ptv::SavedSource source{6, 1, "Second provider", url, {}, {}, {}, ptv::RefreshSchedule::manual};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.hide_category(fingerprint, "Hidden", true));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search();
    model.set_query("Second");
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    const auto results = model.search_results("Second");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].title, "Second allowed");
    auto forged = results[0];
    ++forged.source_id;
    EXPECT_FALSE(model.activate_search_result(forged));
    std::string response;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":6,"kind":1,"name":"Changed","url":"https://changed.invalid/list.m3u","schedule":2})",
            response),
        200);
    EXPECT_FALSE(model.activate_search_result(results[0]));
    ptv::PlayRequest request;
    EXPECT_FALSE(model.take_play_request(&request));
    model.close();
}

TEST_F(VodTest, PosterGridNavigatesRowsAndIncompleteLastRow)
{
    std::string titles = "[";
    for (int i = 0; i < 13; ++i)
    {
        if (i)
            titles += ",";
        titles += "{\"stream_id\":" + std::to_string(i + 100) + ",\"name\":\"" +
                  (i < 7 ? "Fen " : "Gorse ") + std::to_string(i) +
                  "\",\"container_extension\":\"mp4\"}";
    }
    response("get_vod_streams", titles + "]");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    model.view.vod_sort = 1; // the letter jump is for a list sorted by title
    hui::ui::Fonts fonts;
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    ASSERT_EQ(screen.result_count(), 13u);
    hui::ui::Feedback feedback;
    const auto move = [&](hui::Direction direction, bool repeat = false)
    {
        hui::InputFrame input;
        input.nav = direction;
        input.nav_repeat = repeat;
        screen.handle(input, feedback);
    };
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_focus, 1);
    EXPECT_TRUE(screen.at_top());
    move(hui::Direction::down);
    EXPECT_EQ(model.view.vod_focus, 6);
    EXPECT_FALSE(screen.at_top());
    move(hui::Direction::down);
    EXPECT_EQ(model.view.vod_focus, 11);
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_focus, 12);
    move(hui::Direction::right, true);
    EXPECT_FALSE(screen.on_letters());
    move(hui::Direction::right);
    EXPECT_EQ(model.view.vod_focus, 12);
    EXPECT_TRUE(screen.on_letters());
    move(hui::Direction::left); // inside the letter jump: Left never closes it
    EXPECT_TRUE(screen.on_letters());
    ASSERT_TRUE(screen.back());
    EXPECT_FALSE(screen.on_letters());
    EXPECT_EQ(model.view.vod_focus, 12);
    move(hui::Direction::up);
    EXPECT_EQ(model.view.vod_focus, 7);
    model.close();
}

TEST_F(VodTest, AlphabetRailWorksForMoviesAndShowsAndSkipsEmptyLetters)
{
    const std::array<std::string, 6> names{"Zulu",  "bravo",       "Éclair",
                                           "alpha", "007 Mission", "日本ドラマ"};
    for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series})
    {
        SCOPED_TRACE(static_cast<int>(kind));
        std::string records = "[";
        for (unsigned i = 0; i < names.size(); ++i)
        {
            if (i)
                records += ",";
            records +=
                "{\"" + std::string(kind == ptv::VodKind::movies ? "stream_id" : "series_id") +
                "\":" + std::to_string(100 + i) + ",\"name\":\"" + names[i] +
                "\",\"added\":" + std::to_string(1000 - i) + ",\"container_extension\":\"mp4\"}";
        }
        response(kind == ptv::VodKind::movies ? "get_vod_streams" : "get_series", records + "]");
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.view.vod_kind = static_cast<int>(kind);
        model.view.vod_all = true;
        hui::ui::Fonts fonts;
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::VodScreen screen(shared);
        screen.enter();
        ASSERT_TRUE(settle(model));
        screen.update();
        ASSERT_EQ(screen.result_count(), names.size());
        EXPECT_EQ(screen.result_titles().front(), "Zulu"); // newest first
        // Newest first: no rail, the letters are not together. The edge still opens the
        // letter jump, over the list in title order; Back leaves it newest first again.
        EXPECT_FALSE(screen.rail_shown());
        hui::ui::Feedback probe;
        for (int i = 0; i < 5; ++i)
        {
            hui::InputFrame input;
            input.nav = hui::Direction::right;
            screen.handle(input, probe);
        }
        ASSERT_TRUE(screen.on_letters());
        EXPECT_EQ(model.view.vod_sort, 1);
        EXPECT_TRUE(screen.rail_shown());
        EXPECT_EQ(screen.result_titles().front(), "007 Mission");
        ASSERT_TRUE(screen.back());
        EXPECT_EQ(model.view.vod_sort, 0);
        EXPECT_EQ(screen.result_titles().front(), "Zulu");
        model.view.vod_sort = 1;
        model.view.vod_focus = 0;
        screen.enter();
        screen.update();
        hui::ui::Feedback feedback;
        const auto move = [&](hui::Direction direction)
        {
            hui::InputFrame input;
            input.nav = direction;
            screen.handle(input, feedback);
        };
        EXPECT_EQ(screen.result_titles(),
                  (std::vector<std::string>{"007 Mission", "日本ドラマ", "alpha", "bravo", "Éclair",
                                            "Zulu"}));
        for (int i = 0; i < 5; ++i)
            move(hui::Direction::right);
        ASSERT_TRUE(screen.on_letters());
        EXPECT_FALSE(screen.at_top());
        EXPECT_EQ(model.view.vod_sort, 1);
        EXPECT_EQ(model.view.vod_focus, 4);  // Éclair: the list stays where it was
        EXPECT_EQ(screen.letter_focus(), 5); // E, including accented letters
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 2); // B
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 1); // A
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 0); // '#' is the first group
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 0);
        move(hui::Direction::right);
        move(hui::Direction::right);
        move(hui::Direction::right);
        EXPECT_EQ(screen.letter_focus(), 5);
        move(hui::Direction::right); // Z is on another row: the row's end stops here
        EXPECT_EQ(screen.letter_focus(), 5);
        move(hui::Direction::down);
        EXPECT_EQ(screen.letter_focus(), 26); // Z
        EXPECT_EQ(model.view.vod_focus, 4);   // the list waits for Cross
        hui::InputFrame confirm;
        confirm.pressed = hui::action_bit(hui::Action::confirm);
        screen.handle(confirm, feedback);
        EXPECT_FALSE(screen.on_letters());
        EXPECT_EQ(model.view.vod_focus, 5); // Zulu
        EXPECT_EQ(model.view.vod_kind, static_cast<int>(kind));
        ptv::PlayRequest request;
        EXPECT_FALSE(model.take_play_request(&request));
        model.close();
    }
}

TEST_F(VodTest, AlphabetRailStaysWithinNestedMovieAndShowCategories)
{
    const std::string categories =
        R"([{"category_id":1,"category_name":"Genres"},{"category_id":2,"category_name":"Comedy","parent_id":1},{"category_id":3,"category_name":"Drama","parent_id":1},{"category_id":4,"category_name":"Hidden","parent_id":1},{"category_id":5,"category_name":"Other"}])";
    response("get_vod_categories", categories);
    response("get_series_categories", categories);
    for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series})
    {
        const std::string id = kind == ptv::VodKind::movies ? "stream_id" : "series_id";
        response(kind == ptv::VodKind::movies ? "get_vod_streams" : "get_series",
                 "[{\"" + id +
                     "\":100,\"name\":\"Alpha\",\"category_id\":2},"
                     "{\"" +
                     id +
                     "\":101,\"name\":\"Beta\",\"category_id\":2},"
                     "{\"" +
                     id +
                     "\":102,\"name\":\"Zulu\",\"category_id\":2},"
                     "{\"" +
                     id +
                     "\":103,\"name\":\"Delta\",\"category_id\":3},"
                     "{\"" +
                     id +
                     "\":104,\"name\":\"Forbidden\",\"category_id\":4},"
                     "{\"" +
                     id + "\":105,\"name\":\"Omega\",\"category_id\":5}]");
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(model.hide_category("Genres / Hidden", true));
        model.view.vod_kind = static_cast<int>(kind);
        model.view.vod_category = "Genres";
        model.view.vod_sort = 1;
        hui::ui::Fonts fonts;
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::VodScreen screen(shared);
        screen.enter();
        ASSERT_TRUE(settle(model));
        screen.update();
        hui::ui::Feedback feedback;
        const auto move = [&](hui::Direction direction)
        {
            hui::InputFrame input;
            input.nav = direction;
            screen.handle(input, feedback);
        };
        const auto confirm = [&]
        {
            hui::InputFrame input;
            input.pressed = hui::action_bit(hui::Action::confirm);
            screen.handle(input, feedback);
        };
        move(hui::Direction::right);
        move(hui::Direction::right);
        move(hui::Direction::right);
        move(hui::Direction::right); // Hidden remains available for restoring the category.
        ASSERT_TRUE(screen.on_letters());
        EXPECT_EQ(model.view.vod_focus, 3);  // the list stays on the hidden category
        EXPECT_EQ(screen.letter_focus(), 3); // which is no letter's: the jump opens on C
        move(hui::Direction::right);
        EXPECT_EQ(screen.letter_focus(), 4); // Drama
        move(hui::Direction::right);
        EXPECT_EQ(screen.letter_focus(), 4);
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 3); // Comedy
        confirm();                           // Return to the category without opening it yet.
        EXPECT_FALSE(screen.on_letters());
        EXPECT_EQ(model.view.vod_focus, 1);
        EXPECT_EQ(model.view.vod_category, "Genres");
        confirm();
        ASSERT_EQ(model.view.vod_category, "Genres / Comedy");
        EXPECT_EQ(screen.result_titles(), (std::vector<std::string>{"Alpha", "Beta", "Zulu"}));
        for (int i = 0; i < 4; ++i)
            move(hui::Direction::right);
        ASSERT_TRUE(screen.on_letters());
        EXPECT_EQ(screen.letter_focus(), 26); // Zulu
        move(hui::Direction::up);
        EXPECT_EQ(screen.letter_focus(), 2); // Beta; nothing from Drama or Other.
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 1); // Alpha; Browse all is not indexed.
        move(hui::Direction::left);
        EXPECT_EQ(screen.letter_focus(), 1);
        EXPECT_TRUE(screen.back());
        EXPECT_FALSE(screen.on_letters());
        EXPECT_EQ(model.view.vod_category, "Genres / Comedy");
        model.close();
    }
}

TEST_F(VodTest, AlphabetRailUsesFilteredTitlesAndDoesNotReorderEpisodes)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    model.view.vod_query = "Alpha";
    hui::ui::Fonts fonts;
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    ASSERT_EQ(screen.result_count(), 1u);
    hui::ui::Feedback feedback;
    const auto move = [&](hui::Direction direction)
    {
        hui::InputFrame input;
        input.nav = direction;
        screen.handle(input, feedback);
    };
    model.view.vod_sort = 1;
    screen.enter();
    screen.update();
    move(hui::Direction::right);
    EXPECT_FALSE(screen.on_letters()); // one letter, Alpha's: Beta is outside the search
    EXPECT_EQ(model.view.vod_focus, 0);
    ASSERT_TRUE(model.hide_category("US", true));
    screen.update();
    EXPECT_EQ(screen.result_count(), 0u);
    EXPECT_FALSE(screen.on_letters());
    move(hui::Direction::right);
    EXPECT_FALSE(screen.on_letters());
    ASSERT_TRUE(model.hide_category("US", false));
    model.view.vod_kind = static_cast<int>(ptv::VodKind::episodes);
    model.view.vod_series = "20";
    model.view.vod_series_group = "Comedy";
    model.view.vod_query.clear();
    model.view.vod_sort = 0;
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    const auto episodes = screen.result_titles();
    ASSERT_EQ(episodes.size(), 3u);
    move(hui::Direction::right);
    EXPECT_FALSE(screen.on_letters());
    EXPECT_EQ(model.view.vod_sort, 0);
    EXPECT_EQ(screen.result_titles(), episodes);
    model.close();
}

// Thirty invented films, five under each of A to F, in two categories taken in turn.
// dated: each film has a date added, so newest first is not the order of titles.
std::string lettered_films(bool dated = false)
{
    std::string titles = "[";
    const char *words[] = {"Aspen", "Birch", "Cedar", "Dune", "Elm", "Fern"};
    for (int i = 0; i < 30; ++i)
    {
        if (i)
            titles += ",";
        titles += "{\"stream_id\":" + std::to_string(300 + i) + ",\"name\":\"" + words[i / 5] +
                  " " + std::to_string(i % 5) +
                  "\",\"category_id\":" + std::to_string(i % 2 == 0 ? 2 : 3) +
                  (dated ? ",\"added\":" + std::to_string(2000 + (i * 7) % 30) : std::string()) +
                  ",\"container_extension\":\"mp4\"}";
    }
    return titles + "]";
}

class VodLists : public VodTest
{
  protected:
    void SetUp() override
    {
        VodTest::SetUp();
        response(
            "get_vod_categories",
            R"([{"category_id":2,"category_name":"Coast"},{"category_id":3,"category_name":"Inland"}])");
        response("get_vod_streams", lettered_films(dated_));
        model = std::make_unique<ptv::Model>(dir);
        ASSERT_TRUE(model->open());
        model->view.vod_kind = static_cast<int>(ptv::VodKind::movies);
        model->view.vod_all = true;
        model->view.vod_sort = sort_;
        shared = std::make_unique<ptv::Shared>(*model, ui_session, fonts, ptv::Settings{});
        screen = std::make_unique<ptv::VodScreen>(*shared);
        screen->enter();
        ASSERT_TRUE(settle(*model));
        frame();
        ASSERT_EQ(screen->result_count(), 30u);
    }
    void TearDown() override
    {
        screen.reset();
        shared.reset();
        model->close();
        model.reset();
        VodTest::TearDown();
    }
    void frame(int frames = 1)
    {
        for (int i = 0; i < frames; ++i)
            screen->update(1.0f / 60.0f);
    }
    void input(const hui::InputFrame &in)
    {
        feedback.clear();
        screen->handle(in, feedback);
        frame();
    }
    void move(hui::Direction direction)
    {
        hui::InputFrame in;
        in.nav = direction;
        input(in);
    }
    void press(hui::Action action)
    {
        hui::InputFrame in;
        in.pressed = hui::action_bit(action);
        in.held = in.pressed;
        input(in);
    }
    std::string focused_title() const
    {
        return screen->result_titles()[static_cast<std::size_t>(model->view.vod_focus)];
    }
    bool played(hui::audio::Cue cue) const
    {
        return std::any_of(feedback.cues.begin(), feedback.cues.end(),
                           [&](const auto &event) { return event.cue == cue; });
    }
    // The edge of the grid at the end of the second row, settled.
    void last_column_of_row_two()
    {
        for (int i = 0; i < 4; ++i)
            move(hui::Direction::right);
        move(hui::Direction::down);
        frame(90);
    }
    void bump_the_model()
    {
        const unsigned quality = model->quality();
        model->set_quality((quality + 1) % ptv::kQualityCount);
        model->set_quality(quality);
    }
    bool dated_ = false;
    int sort_ = 1;
    hui::ui::Fonts fonts;
    ptv::UiSession ui_session;
    std::unique_ptr<ptv::Model> model;
    std::unique_ptr<ptv::Shared> shared;
    std::unique_ptr<ptv::VodScreen> screen;
    hui::ui::Feedback feedback;
};

// Newest first: each film has a date.
class DatedVodLists : public VodLists
{
  protected:
    void SetUp() override
    {
        dated_ = true;
        sort_ = 0;
        VodLists::SetUp();
    }
};

// A list without dates under the default sort: already in title order.
class UndatedVodLists : public VodLists
{
  protected:
    void SetUp() override
    {
        sort_ = 0;
        VodLists::SetUp();
    }
};

TEST_F(VodLists, TheLetterJumpLeavesTheScrollAndAListChangeLeavesAGlide)
{
    // The last column, row 2 at the top of the view (down to row 3, then up a row).
    for (int i = 0; i < 4; ++i)
        move(hui::Direction::right);
    for (int i = 0; i < 3; ++i)
        move(hui::Direction::down);
    move(hui::Direction::up);
    frame(90);
    const int focus = model->view.vod_focus;
    const float scroll = screen->grid_top();
    move(hui::Direction::right); // the last column: the letter jump
    ASSERT_TRUE(screen->on_letters());
    frame(90);
    EXPECT_EQ(screen->grid_top(), scroll);
    ASSERT_TRUE(screen->back());
    frame(90);
    EXPECT_FALSE(screen->on_letters());
    EXPECT_EQ(model->view.vod_focus, focus);
    EXPECT_EQ(screen->grid_top(), scroll);
    EXPECT_EQ(model->view.vod_sort, 1);

    // A glide under way, then the model changes (a sync): the glide goes on, not snapped.
    move(hui::Direction::down); // row 3: still in view
    frame(90);
    move(hui::Direction::down); // row 4: the view scrolls
    const float gliding = screen->grid_top();
    const unsigned quality = model->quality();
    model->set_quality((quality + 1) % ptv::kQualityCount);
    model->set_quality(quality);
    frame();
    const float after = screen->grid_top();
    frame(90);
    const float settled = screen->grid_top();
    ASSERT_NE(gliding, settled);
    EXPECT_NE(after, settled);
    EXPECT_LT(std::abs(after - gliding), std::abs(settled - gliding));
}

TEST_F(VodLists, ClearingASearchReturnsToTheSameTitleOrItsNeighbour)
{
    for (int i = 0; i < 2; ++i)
        move(hui::Direction::down);
    move(hui::Direction::right);
    move(hui::Direction::right);
    const std::string title = focused_title();
    ASSERT_EQ(title, "Cedar 2");
    // A search, cleared some other way than Back: the same title, by what it is, not where.
    model->view.vod_query = "Birch";
    screen->enter();
    frame();
    EXPECT_EQ(model->view.vod_focus, 0); // a search opens at its first result
    model->view.vod_query.clear();
    ASSERT_TRUE(model->hide_category("Inland", true)); // the list shrinks above it
    screen->enter();
    frame();
    EXPECT_EQ(focused_title(), title);
    ASSERT_TRUE(model->hide_category("Inland", false));
    screen->enter();
    frame();
    ASSERT_EQ(focused_title(), title);

    // The title gone while the search was on: its neighbour, not the first title.
    model->view.vod_query = "Dune";
    screen->enter();
    frame();
    model->view.vod_query.clear();
    ASSERT_TRUE(model->hide_category("Coast", true)); // Cedar 2 is on the coast
    screen->enter();
    frame();
    const std::string neighbour = focused_title();
    EXPECT_TRUE(neighbour == "Cedar 1" || neighbour == "Cedar 3") << neighbour;
}

TEST_F(VodLists, KeepsItsPlaceLeavingTheListAndComingBack)
{
    for (int i = 0; i < 3; ++i)
        move(hui::Direction::down);
    move(hui::Direction::right);
    const std::string title = focused_title();
    ASSERT_TRUE(screen->back()); // to the categories, Browse all in focus
    frame();
    EXPECT_FALSE(model->view.vod_all);
    EXPECT_EQ(model->view.vod_focus, 0);
    press(hui::Action::confirm); // Browse all again
    frame();
    ASSERT_TRUE(model->view.vod_all);
    EXPECT_EQ(focused_title(), title);
}

TEST_F(VodLists, PagesSoundAsLiveTvsDo)
{
    press(hui::Action::jump_next);
    EXPECT_EQ(model->view.vod_focus, 10);
    EXPECT_TRUE(played(hui::audio::Cue::tab));
    EXPECT_FALSE(played(hui::audio::Cue::focus)); // one cue, the grid's
    press(hui::Action::jump_next);
    press(hui::Action::jump_next);
    ASSERT_EQ(model->view.vod_focus, 29);
    press(hui::Action::jump_next); // at the end: a refusal
    EXPECT_EQ(model->view.vod_focus, 29);
    EXPECT_TRUE(played(hui::audio::Cue::error));
    // The bottom row's Down refuses too, as in Live TV.
    move(hui::Direction::down);
    EXPECT_TRUE(played(hui::audio::Cue::error));
}

TEST_F(VodLists, AJumpAndAMoveSurviveAListChangeInTheSameFrame)
{
    last_column_of_row_two();
    move(hui::Direction::right);
    ASSERT_TRUE(screen->on_letters());
    move(hui::Direction::right); // B to D
    move(hui::Direction::right);
    const int letter = screen->letter_focus();
    // The list is rebuilt in the frame that jumps: the jump stands.
    bump_the_model();
    press(hui::Action::confirm);
    EXPECT_FALSE(screen->on_letters());
    EXPECT_EQ(focused_title()[0], ptv::letter_char(letter));
    // And a plain move, the same way.
    const int focus = model->view.vod_focus;
    bump_the_model();
    move(hui::Direction::right);
    EXPECT_EQ(model->view.vod_focus, focus + 1);
}

TEST_F(VodLists, AListReplacedBeforeTheFrameIsNotReadThroughItsOldRows)
{
    for (int i = 0; i < 3; ++i)
        press(hui::Action::jump_next);
    ASSERT_EQ(model->view.vod_focus, 29);
    // The library takes in a shorter list; the screen's rows still name the old one's titles
    // when the next input comes, before the frame that would sync.
    response("get_vod_streams",
             R"([{"stream_id":901,"name":"Gale 0","category_id":2,"container_extension":"mp4"},)"
             R"({"stream_id":902,"name":"Gale 1","category_id":3,"container_extension":"mp4"}])");
    model->vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(settle(*model));
    ASSERT_EQ(model->vod().catalog().size(), 2u) << model->vod().status();
    for (const auto direction : {hui::Direction::left, hui::Direction::up})
    {
        hui::InputFrame in;
        in.nav = direction;
        screen->handle(in, feedback);
    }
    frame();
    EXPECT_EQ(screen->result_count(), 2u);
    EXPECT_LT(model->view.vod_focus, 2);
}

TEST_F(DatedVodLists, TheLetterJumpListsByTitleAndBackRestoresTheSortAndThePlace)
{
    EXPECT_FALSE(screen->rail_shown());
    EXPECT_NE(screen->result_titles().front(), "Aspen 0");
    last_column_of_row_two();
    const int focus = model->view.vod_focus;
    const std::string title = focused_title();
    const float scroll = screen->grid_top();
    move(hui::Direction::right);
    ASSERT_TRUE(screen->on_letters());
    // Title order while it is open, on the same title.
    EXPECT_EQ(model->view.vod_sort, 1);
    EXPECT_TRUE(screen->rail_shown());
    EXPECT_EQ(screen->result_titles().front(), "Aspen 0");
    EXPECT_EQ(focused_title(), title);
    EXPECT_EQ(ptv::letter_char(screen->letter_focus()), title[0]);
    ASSERT_TRUE(screen->back());
    frame(90);
    EXPECT_FALSE(screen->on_letters());
    EXPECT_EQ(model->view.vod_sort, 0);
    EXPECT_FALSE(screen->rail_shown());
    EXPECT_EQ(model->view.vod_focus, focus);
    EXPECT_EQ(focused_title(), title);
    EXPECT_EQ(screen->grid_top(), scroll);
}

TEST_F(DatedVodLists, CrossJumpsAndKeepsTheTitleSort)
{
    last_column_of_row_two();
    move(hui::Direction::right);
    ASSERT_TRUE(screen->on_letters());
    move(hui::Direction::right);
    const int letter = screen->letter_focus();
    press(hui::Action::confirm);
    EXPECT_FALSE(screen->on_letters());
    EXPECT_EQ(model->view.vod_sort, 1); // the subtitle says Title A-Z
    EXPECT_TRUE(screen->rail_shown());
    EXPECT_EQ(focused_title()[0], ptv::letter_char(letter));
    EXPECT_EQ(screen->result_titles().front(), "Aspen 0");
}

TEST_F(DatedVodLists, ASortChangeKeepsTheFocusedTitle)
{
    last_column_of_row_two();
    const std::string title = focused_title();
    press(hui::Action::r3); // Filter and sort: down to the sort, Title A-Z
    move(hui::Direction::down);
    move(hui::Direction::down);
    move(hui::Direction::right);
    press(hui::Action::confirm);
    ASSERT_EQ(model->view.vod_sort, 1);
    EXPECT_EQ(focused_title(), title);
}

TEST_F(UndatedVodLists, AListWithoutDatesIsInTitleOrderWithoutASwitch)
{
    EXPECT_TRUE(screen->rail_shown());
    EXPECT_EQ(screen->result_titles().front(), "Aspen 0");
    last_column_of_row_two();
    move(hui::Direction::right);
    ASSERT_TRUE(screen->on_letters());
    EXPECT_EQ(model->view.vod_sort, 0);
    ASSERT_TRUE(screen->back());
    EXPECT_EQ(model->view.vod_sort, 0);
}

TEST_F(VodTest, SearchChecksInactiveParentalRulesBeforeCappingAndReadsVodWithoutLiveCache)
{
    const iptv::XtreamCredentials other{"https://other.invalid", "viewer", "secret"};
    const auto fingerprint = iptv::XtreamSourceId(other);
    ptv::SavedSource source{6,
                            2,
                            "Other account",
                            other.server_url,
                            other.username,
                            other.password,
                            {},
                            ptv::RefreshSchedule::manual};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.set_category_rule(fingerprint, "Restricted", 1));
    }
    ptv::Parental parent;
    ASSERT_TRUE(parent.load(dir + "/prosperotv-parental-v1.txt"));
    ASSERT_TRUE(parent.set_pin("1234"));
    iptv::Catalog catalog;
    catalog.source_id = fingerprint;
    for (int i = 0; i < 260; ++i)
    {
        iptv::Channel item;
        item.id = "locked-" + std::to_string(i);
        item.source_id = fingerprint;
        item.name = "Shared restricted movie";
        item.group_title = "Restricted / Films";
        item.media_kind = iptv::MediaKind::movie;
        item.url = "https://other.invalid/movie/viewer/secret/" + std::to_string(i) + ".mp4";
        catalog.Add(item);
    }
    iptv::Channel allowed;
    allowed.id = "allowed";
    allowed.source_id = fingerprint;
    allowed.name = "Shared permitted movie";
    allowed.group_title = "Films";
    allowed.media_kind = iptv::MediaKind::movie;
    allowed.url = "https://other.invalid/movie/viewer/secret/999.mp4";
    catalog.Add(allowed);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3.vod-0-" +
                                    std::to_string(iptv::CustomSourceId("")) + ".sqlite3",
                                catalog),
              iptv::StoreStatus::ok);
    // A provider with no shows still has a valid saved list, not a missing one.
    iptv::Catalog no_shows;
    no_shows.source_id = fingerprint;
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3.vod-1-" +
                                    std::to_string(iptv::CustomSourceId("")) + ".sqlite3",
                                no_shows, {.allow_empty = true}),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.parental().enabled());
    EXPECT_FALSE(model.parental().unlocked());
    model.begin_search();
    model.set_query("Shared");
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    bool truncated = false;
    const auto results = model.search_results("Shared", &truncated);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_FALSE(truncated);
    EXPECT_EQ(results[0].title, allowed.name);
    EXPECT_EQ(results[0].source_name, "Other account");
    EXPECT_EQ(model.selected_source_id(), 3);
    // Only this provider's live list and the fixture's other live server are absent.
    EXPECT_NE(model.search_status().find("2 saved lists unavailable"), std::string::npos);
    model.end_search();
    EXPECT_TRUE(model.search_results("Shared").empty());
    EXPECT_FALSE(model.activate_search_result(results[0]));
    model.close();
}

TEST_F(VodTest, AnAddressEditKeepsWhatTheAccountSavedAndANewPasswordDoesNot)
{
    const auto identity = iptv::XtreamSourceId(account);
    auto live = iptv::ParseExtendedM3u(
        "#EXTM3U\n"
        "#EXTINF:-1 group-title=\"Open\",Channel one\nhttps://stream.example.invalid/1.ts\n"
        "#EXTINF:-1 group-title=\"Open\",Channel two\nhttps://stream.example.invalid/2.ts\n"
        "#EXTINF:-1 group-title=\"Locked\",Channel three\nhttps://stream.example.invalid/3.ts\n",
        identity);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", live),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    ASSERT_EQ(model.channel_count(), 3u);
    const std::string one(model.channel(0).id), two(model.channel(1).id),
        three(model.channel(2).id);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play_vod(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    const auto movie = request.channel_id;
    EXPECT_FALSE(model.finish_vod(request, 12000000, 100000000, false));
    EXPECT_EQ(model.toggle_favorite(0), ptv::Model::Starred::added);
    ASSERT_TRUE(model.rename_channel(one, "Renamed"));
    ASSERT_TRUE(model.hide_channel(two, true));
    ASSERT_EQ(model.position_of(three), 0); // by name
    ASSERT_TRUE(model.move_channel(three, 1));
    ASSERT_EQ(model.position_of(three), 1);
    const auto answer = [&](const char *text)
    {
        test::typing_frame(keys, model);
        test::typing_frame(keys, model);
        host::set_keyboard_text(text);
        test::typing_frame(keys, model);
    };
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    answer("836295");
    answer("836295");
    ASSERT_TRUE(model.parental().enabled());
    model.parental_action(ptv::Model::ParentalAction::unlock);
    answer("836295");
    ASSERT_TRUE(model.parental().unlocked());
    ASSERT_TRUE(model.set_category_rule("Locked", 1));

    // Only the address changes: nothing is downloaded again and nothing is lost.
    const auto before = host::requests().size();
    model.edit_saved_source(3);
    answer("https://moved.example.invalid/sub");
    answer(account.username.c_str());
    answer(account.password.c_str());
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.saved_source(3)->url, "https://moved.example.invalid/sub");
    EXPECT_EQ(model.saved_source(3)->fingerprint, identity);
    ASSERT_TRUE(model.has_catalog());
    ASSERT_EQ(model.channel_count(), 3u);
    EXPECT_EQ(model.channel(0).id, one);
    EXPECT_EQ(model.channel(0).name, "Renamed");
    EXPECT_TRUE(model.is_favorite(model.channel(0)));
    EXPECT_EQ(model.hidden_channels(), std::vector<unsigned>{1u});
    EXPECT_EQ(model.position_of(three), 1);
    EXPECT_EQ(model.category_rule("Locked"), 1);
    settle_counts(model);
    EXPECT_TRUE(model.counts().movies.has_value()); // counted from the saved list
    auto rows = model.home_items();
    ASSERT_EQ(rows[0].size(), 1u);
    EXPECT_EQ(rows[0][0].position_us, 12000000u);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_FALSE(model.vod().catalog().empty());
    EXPECT_EQ(model.vod().catalog()[0].id, movie);
    EXPECT_EQ(model.vod().catalog().source_id, identity);
    EXPECT_TRUE(actions_since(before).empty());
    const auto requests = host::requests();
    // Only the guide, which had never been saved, is asked for again.
    EXPECT_TRUE(std::all_of(requests.begin() + static_cast<std::ptrdiff_t>(before), requests.end(),
                            [](const auto &r) { return r.url.find("/xmltv.php") != r.url.npos; }));
    model.parental_action(ptv::Model::ParentalAction::lock);
    EXPECT_FALSE(model.parental().unlocked());
    EXPECT_FALSE(model.play(2)); // the PIN lock still holds
    EXPECT_TRUE(model.play(0));
    EXPECT_TRUE(model.take_play_request(&request));

    // A new password is another account: a new identity, and the old one's data stays behind.
    model.parental_action(ptv::Model::ParentalAction::unlock);
    answer("836295");
    host::set_network(false, "");
    model.edit_saved_source(3);
    answer("https://moved.example.invalid/sub");
    answer(account.username.c_str());
    answer("changed");
    ASSERT_TRUE(settle(model));
    const auto renewed =
        iptv::XtreamSourceId({"https://moved.example.invalid/sub", account.username, "changed"});
    EXPECT_EQ(model.saved_source(3)->fingerprint, renewed);
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.home_items()[0].empty());
    EXPECT_EQ(model.category_rule("Locked"), 1); // PIN rules carry over
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.vod().catalog().empty());
    model.close();
}

TEST_F(VodTest, SearchStillFindsAnInactiveAccountAfterItsAddressChanged)
{
    const iptv::XtreamCredentials other{"https://old.example.invalid", "viewer", "secret"};
    const auto fingerprint = iptv::XtreamSourceId(other);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{6,  2, "Other account", other.server_url, other.username,
                                other.password, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        source.url = "https://new.example.invalid";
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_EQ(source.fingerprint, fingerprint);
    }
    iptv::Catalog catalog;
    catalog.source_id = fingerprint;
    iptv::Channel item;
    item.id = "kept";
    item.source_id = fingerprint;
    item.name = "Shared kept movie";
    item.group_title = "Films";
    item.media_kind = iptv::MediaKind::movie;
    item.url = "https://old.example.invalid/movie/viewer/secret/1.mp4";
    catalog.Add(item);
    ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-source-6.sqlite3.vod-0-" +
                                    std::to_string(iptv::CustomSourceId("")) + ".sqlite3",
                                catalog),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search();
    model.set_query("Shared");
    for (int i = 0; i < 600 && model.search_loading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_FALSE(model.search_loading());
    const auto results = model.search_results("Shared");
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].source_id, fingerprint);
    ASSERT_TRUE(model.activate_search_result(results[0]));
    EXPECT_EQ(model.selected_source_id(), 6);
    model.close();
}

TEST_F(VodTest, ManualRefreshFetchesSavedOnDemandListsAgainAndSkipsUnopenedOnes)
{
    live_answers();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.vod().catalog().size(), 2u);
    next_second();
    response("get_vod_streams", kThreeMovies);
    const auto from = host::requests().size();
    model.refresh();
    ASSERT_TRUE(settle_refetch(model));
    auto actions = actions_since(from);
    EXPECT_EQ(count_of(actions, "get_vod_streams"), 1);
    // Shows were never opened: nothing saved, nothing fetched.
    EXPECT_EQ(count_of(actions, "get_series"), 0);
    EXPECT_EQ(count_of(actions, "get_series_categories"), 0);
    // The browse copy was let go for the download and comes back from the new cache.
    EXPECT_TRUE(model.vod().catalog().empty());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().catalog().size(), 3u);
    actions = actions_since(from);
    EXPECT_EQ(count_of(actions, "get_vod_streams"), 1);
    model.close();
}

TEST_F(VodTest, OverviewUpdateRereadsTheHeldAndParkedBrowseLists)
{
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    model.vod().select(ptv::VodKind::series); // movies parked, shows held
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.vod().catalog().size(), 1u);
    response("get_vod_streams", kThreeMovies);
    response("get_series", R"([{"series_id":20,"name":"A show"},{"series_id":21,"name":"B show"}])");
    model.view.vod_kind = -1;
    screen.enter();
    settle_counts(model);
    screen.refresh();
    settle_counts(model);
    ASSERT_EQ(model.vod_count(ptv::VodKind::movies), 3u);
    const auto from = host::requests().size();
    model.view.vod_kind = static_cast<int>(ptv::VodKind::series);
    screen.enter();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().catalog().size(), 2u);
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    screen.enter();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().catalog().size(), 3u);
    // Both came from the cache the overview saved.
    EXPECT_TRUE(actions_since(from).empty());
    model.close();
}

TEST_F(VodTest, RestartAfterAnInterruptedRefetchStillFetchesTheList)
{
    live_answers();
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        next_second();
        response("get_vod_streams", kThreeMovies);
        model.refresh();
        for (int i = 0; i < 1000 && model.refreshing(); ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_FALSE(model.refreshing());
        EXPECT_TRUE(model.refetching_on_demand());
        model.close();
    }
    const auto from = host::requests().size();
    ptv::Model again(dir);
    ASSERT_TRUE(again.open());
    ASSERT_FALSE(again.refreshing());
    again.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(again));
    EXPECT_EQ(again.vod().catalog().size(), 3u);
    EXPECT_EQ(count_of(actions_since(from), "get_vod_streams"), 1);
    again.close();
}

TEST_F(VodTest, OpeningOnDemandPreemptsTheRefetchWhichResumesAfterIt)
{
    live_answers();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    next_second();
    response("get_vod_streams", kThreeMovies);
    host::set_network(true, "", 150);
    const auto from = host::requests().size();
    model.refresh();
    for (int i = 0; i < 2000 && count_of(actions_since(from), "get_vod_categories") == 0; ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_EQ(count_of(actions_since(from), "get_vod_categories"), 1);
    // The person opens a show while the background list is on its way.
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle_refetch(model));
    EXPECT_EQ(model.vod().catalog().size(), 3u);
    const auto actions = actions_since(from);
    const auto episodes = std::find(actions.begin(), actions.end(), "get_series_info");
    ASSERT_NE(episodes, actions.end());
    // The list came after the show, not before it.
    EXPECT_EQ(std::find(actions.begin(), episodes, "get_vod_streams"), episodes);
    EXPECT_NE(std::find(episodes, actions.end(), "get_vod_streams"), actions.end());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.vod().catalog().size(), 3u);
    EXPECT_EQ(count_of(actions_since(from), "get_vod_streams"), 1);
    model.close();
}

// 3i2: Cancel stops a download, and the list then says it was not refreshed, with Refresh.
TEST_F(VodTest, ACancelledDownloadSaysNotRefreshedYet)
{
    host::set_monotonic_us(10'000'000);
    host::set_network(true, "", 60'000);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    hui::ui::Feedback feedback;
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    model.view.vod_focus = 0;
    screen.enter();
    for (int i = 0; i < 500 && !model.vod().downloading(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(model.vod().downloading());
    std::uint64_t now_ms = 10'000;
    const auto cross = [&]
    {
        shared.messages.update(model.sources_health(), now_ms);
        screen.update();
        hui::ui::Hint hints[6]{};
        const int count = screen.hints(hints, 6);
        for (int i = 0; i < count; ++i)
            if (hints[i].button == hui::ui::Button::cross)
                return std::string(hints[i].label);
        return std::string();
    };
    EXPECT_NE(cross(), "Cancel"); // under 10 s
    host::set_monotonic_us(21'000'000);
    now_ms = 21'000;
    EXPECT_EQ(cross(), "Cancel");
    hui::InputFrame input;
    input.pressed = hui::action_bit(hui::Action::confirm);
    screen.handle(input, feedback);
    EXPECT_FALSE(model.vod().downloading());
    EXPECT_EQ(cross(), "Refresh");
    // The Model keeps it: a screen made afresh, as after playback, says it too.
    ptv::VodScreen again(shared);
    again.update();
    hui::ui::Hint hints[6]{};
    const int count = again.hints(hints, 6);
    std::string label;
    for (int i = 0; i < count; ++i)
        if (hints[i].button == hui::ui::Button::cross)
            label = hints[i].label;
    EXPECT_EQ(label, "Refresh");
    // Leaving the tab and coming back asks for nothing: still canceled, still Refresh.
    host::set_network(true, "", 0);
    again.enter();
    for (int i = 0; i < 20; ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(model.vod().downloading());
    EXPECT_FALSE(model.vod().requested());
    EXPECT_TRUE(model.vod_cancelled(model.view.vod_kind, model.view.vod_series));
    again.update();
    EXPECT_EQ(again.inline_state().empty.title, "Not refreshed yet");
    model.close();
}

// 3i2: a locked PIN on a source with nothing on demand is no parental rule at work.
TEST_F(VodTest, ALockedPinIsNotHiddenTitlesOnASourceWithNone)
{
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    model.parental_action(ptv::Model::ParentalAction::lock);
    ASSERT_TRUE(model.parental().enabled());
    ASSERT_FALSE(model.parental().unlocked());
    model.use_saved_source(kServer);
    ASSERT_TRUE(settle(model));
    EXPECT_FALSE(model.vod_narrowed(ptv::VodKind::movies).parental);
    EXPECT_FALSE(model.vod_narrowed(ptv::VodKind::series).parental);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_kind = -1;
    screen.enter();
    screen.update();
    EXPECT_EQ(screen.inline_state().empty.title, "Test server has no movies or series");
    model.close();
}

// 3i2: only a playlist's on-demand titles come with its channel list; an account's still load
// after its live list was canceled.
TEST_F(VodTest, AnAccountsMoviesLoadAfterACanceledLiveList)
{
    std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3");
    host::set_network(true, "", 60'000);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.refresh(true);
    for (int i = 0; i < 500 && !model.refresh_admitted(); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(model.refresh_admitted());
    model.cancel_refresh();
    ASSERT_TRUE(model.channels_cancelled());
    ASSERT_FALSE(model.has_catalog());
    host::set_network(true, "", 0);
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
    model.view.vod_all = true;
    model.view.vod_focus = 0;
    screen.enter();
    ASSERT_TRUE(settle(model));
    screen.update();
    EXPECT_TRUE(model.vod().loaded());
    EXPECT_NE(screen.inline_state().empty.title, "Not refreshed yet");
    EXPECT_EQ(screen.inline_state().show, ptv::InlineState::Show::list);
    model.close();
}

// 3i2: titles taken out by the viewer's hidden categories, or by parental rules, say which.
TEST_F(VodTest, HiddenCategoriesAndParentalRulesSayWhichTookTitlesOut)
{
    ptv::Model model(dir);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::VodScreen screen(shared);
    model.view.vod_all = true;
    model.view.vod_focus = 0;
    // The movies list, and the overview with both kinds counted.
    const auto list = [&]
    {
        model.view.vod_kind = static_cast<int>(ptv::VodKind::movies);
        screen.enter();
        EXPECT_TRUE(settle(model));
        screen.update();
        return screen.inline_state().empty.title;
    };
    const auto overview = [&]
    {
        model.view.vod_kind = -1;
        screen.enter();
        settle_counts(model);
        screen.update();
        return screen.inline_state().empty.title;
    };
    ASSERT_EQ(list(), "");
    // The viewer hid them, from the Library: no parental rule is said.
    ASSERT_TRUE(model.hide_category("US", true));
    ASSERT_TRUE(model.hide_category("Comedy", true));
    EXPECT_EQ(list(), "Some categories are hidden");
    EXPECT_EQ(overview(), "Some categories are hidden");
    EXPECT_TRUE(model.vod_narrowed(ptv::VodKind::movies).viewer);
    EXPECT_FALSE(model.vod_narrowed(ptv::VodKind::movies).parental);
    ASSERT_TRUE(model.hide_category("US", false));
    ASSERT_TRUE(model.hide_category("Comedy", false));
    // Locked categories: the parental wording.
    model.parental_action(ptv::Model::ParentalAction::set_pin);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    model.parental_action(ptv::Model::ParentalAction::unlock);
    test::typing_frame(keys, model);
    host::set_keyboard_text("123456");
    test::typing_frame(keys, model);
    ASSERT_TRUE(model.set_category_rule("US", 1));
    ASSERT_TRUE(model.set_category_rule("Comedy", 1));
    model.parental_action(ptv::Model::ParentalAction::lock);
    EXPECT_EQ(list(), "Hidden by parental controls");
    EXPECT_EQ(overview(), "Hidden by parental controls");
    EXPECT_TRUE(model.vod_narrowed(ptv::VodKind::movies).parental);
    model.close();
}
