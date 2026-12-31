// ProsperoTV - The frame loop never waits for a list that is loading.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_platform.hpp"
#include "host_preview.hpp"
#include "ui_thread_check.hpp"
#include "iptv_store.h"
#include "tv/diag.hpp"
#include "tv/art_service.hpp"
#include "tv/model.hpp"
#include "tv/parental.hpp"
#include "tv/portal.hpp"
#include "tv/preview.hpp"
#include "tv/search_sheet.hpp"
#include "tv/source_check.hpp"
#include "tv/sources_screen.hpp"
#include "tv/vod.hpp"
#include "tv/workers.hpp"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <type_traits>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;

class UiStall : public UiThreadChecked
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-stall-XXXXXX";
        dir = mkdtemp(pattern);
        host::set_network(true, "");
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
        ptv::SavedSource other{6,
                               2,
                               "Second account",
                               second.server_url,
                               second.username,
                               second.password,
                               {},
                               ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&other));
        ASSERT_TRUE(library.select_source(3));
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    void reply(const std::string &url, std::string_view body)
    {
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path, std::ios::binary) << body;
        host::set_network_response(url, path);
    }
    void response(std::string_view action, std::string_view body)
    {
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, action, &url));
        reply(url, body);
    }
    void small_lists()
    {
        response("", R"({"user_info":{"auth":1}})");
        response("get_live_categories", "[]");
        response("get_live_streams", R"([{"stream_id":1,"name":"Channel one"}])");
        response("get_vod_categories", R"([{"category_id":1,"category_name":"Group one"}])");
        response("get_vod_streams",
                 R"([{"stream_id":10,"name":"Title one","category_id":1},
                     {"stream_id":11,"name":"Title two","category_id":1}])");
        response("get_series_categories", R"([{"category_id":2,"category_name":"Group two"}])");
        response("get_series", R"([{"series_id":20,"name":"Title three","category_id":2}])");
        iptv::Catalog live =
            iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Channel one\nhttps://stream.invalid/1.ts\n",
                                   iptv::XtreamSourceId(account));
        ASSERT_EQ(iptv::SaveCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", live),
                  iptv::StoreStatus::ok);
    }
    static bool poll_until(ptv::Model &model, const std::function<bool()> &done, int seconds = 10)
    {
        const auto until = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < until)
        {
            model.poll();
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    static bool idle(const ptv::Model &model)
    {
        return !model.refreshing() && !model.guide_refreshing() && !model.vod().busy() &&
               !model.vod().requested() && !model.search_loading() &&
               !model.refetching_on_demand() && !model.reading();
    }
    static bool hold(ptv::Model &model)
    {
        return poll_until(model, host::worker_held);
    }
    // close() waits for nothing: what it let go is taken in once it has ended.
    static bool settled(ptv::Model &model, int seconds = 10)
    {
        const auto until = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < until)
        {
            if (model.settle())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    static std::size_t saved_titles(const std::string &file)
    {
        iptv::Catalog list;
        iptv::StoreLimits limits;
        limits.allow_empty = true;
        return iptv::LoadCatalog(file, &list, limits) == iptv::StoreStatus::ok ? list.size() : 0;
    }
    // A backup or restore, the way main.cpp drives it.
    static bool storage(ptv::Model &model)
    {
        model.begin_storage();
        const auto until = Clock::now() + std::chrono::seconds(10);
        while (!model.poll_storage())
        {
            if (Clock::now() >= until)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return model.close_for_storage();
    }
    // True when the call came back with the worker still held. A call that waits for the
    // worker is let go after a second, so the test fails instead of hanging.
    static bool returns_while_held(const std::function<void()> &call)
    {
        if (!host::worker_held())
            return false;
        std::atomic<bool> finished{false}, let_go{false};
        std::thread watchdog(
            [&]
            {
                const auto until = Clock::now() + std::chrono::seconds(1);
                while (!finished.load() && Clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (finished.load())
                    return;
                let_go.store(true);
                host::release_workers();
            });
        call();
        finished.store(true);
        watchdog.join();
        return !let_go.load();
    }
    // Both lists saved, so what follows reads them.
    void save_lists()
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.begin_search();
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        model.close();
    }
    // Whatever was let go, the lists that are wanted now arrive whole.
    static void expect_both_lists(ptv::Model &model)
    {
        host::release_workers();
        model.begin_search();
        // A background refetch stays queued behind an open search: it is not waited for.
        ASSERT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
        const auto rows = model.search_results("Title");
        EXPECT_EQ(rows.size(), 3u);
    }
    // The guide of source 3: one programme, on at the clock guide_time() sets.
    static void guide_time()
    {
        host::set_unix_time(static_cast<std::uint64_t>(ptv::xmltv_time("20261008163000 +0000")));
    }
    void guide_reply()
    {
        guide_time();
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
        reply(url, "<tv><channel id=\"one\"><display-name>Channel one</display-name></channel>"
                   "<programme channel=\"one\" start=\"20261008160000 +0000\" "
                   "stop=\"20261008170000 +0000\"><title>News</title></programme></tv>");
    }
    std::string guide_file() const
    {
        return dir + "/prosperotv-xtream-catalog.sqlite3.guide.sqlite3";
    }
    static void polls(ptv::Model &model, int frames = 20)
    {
        for (int i = 0; i < frames; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    // Threads of that name started since the test began.
    static long threads_named(const std::string &name)
    {
        const auto threads = host::started_threads();
        return std::count_if(threads.begin(), threads.end(),
                             [&](const auto &thread) { return thread.name == name; });
    }
    // A USB drive under the test's own folder, for Model::set_usb_root(dir + "/mnt").
    std::string usb_drive() const
    {
        const auto drive = dir + "/mnt/usb0";
        std::filesystem::create_directories(drive);
        return drive;
    }
    // A recording of channel one, due `start` seconds after `now`, for `length` seconds.
    void schedule_recording(const std::string &drive, std::uint64_t now, std::int64_t start,
                            std::int64_t length) const
    {
        iptv::Catalog live;
        ASSERT_EQ(iptv::LoadCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", &live),
                  iptv::StoreStatus::ok);
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 3;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + start;
        job.end = job.start + length;
        job.recording = true;
        job.drive = drive;
        ASSERT_TRUE(jobs.save(job));
    }
    // As the model has it: opening the file again would mark a running one interrupted.
    static int programme_state(const ptv::Model &model)
    {
        const auto jobs = model.programme_jobs();
        return jobs.size() == 1 ? jobs[0].state : -1;
    }
    static bool soon(const std::function<bool()> &done, int seconds = 60)
    {
        const auto until = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < until)
        {
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return false;
    }
    const iptv::XtreamCredentials account{"https://provider.invalid", "user", "pass"};
    const iptv::XtreamCredentials second{"https://second.invalid", "user", "pass"};
    std::string dir;
    int number = 0;
};

// ---- search over a read of the saved lists ----

TEST_F(UiStall, OpeningSearchDoesNotWaitForASavedCountsRead)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::start);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.begin_search(); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, ClosingSearchDoesNotWaitForASavedListRead)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::start);
    model.begin_search();
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.end_search(); }));
    expect_both_lists(model);
    model.close();
}

// ---- search over a download ----

TEST_F(UiStall, OpeningSearchDoesNotWaitForTheCountsDownload)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.begin_search(); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, OpeningSearchDoesNotWaitForTheCountsToBeSaved)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.begin_search(); }));
    expect_both_lists(model);
    model.close();
}

// The player brings the network up and down on its own; a download still running keeps it.
TEST_F(UiStall, APlayerShutdownLeavesARunningDownloadConnected)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    {
        const host::NetworkScope player;
    }
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.counts().movies, 2u);
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, OpeningSearchDoesNotWaitForTheBackgroundRefetch)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::start);
    model.refresh();
    ASSERT_TRUE(hold(model));
    ASSERT_TRUE(model.refetching_on_demand());
    EXPECT_TRUE(returns_while_held([&] { model.begin_search(); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, ClosingSearchDoesNotWaitForADownload)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.begin_search();
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.end_search(); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, ClosingSearchDoesNotWaitForAListToBeSaved)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.begin_search();
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.end_search(); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, ClosingSearchDoesNotWaitForTheOtherSourcesSearch)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-search", host::HoldAt::start);
    model.begin_search();
    model.set_query("Title");
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.end_search(); }));
    expect_both_lists(model);
    model.close();
}

// ---- the other ways to the same wait ----

TEST_F(UiStall, LeavingOnDemandDoesNotWaitForTheCounts)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.set_vod_overview(false); }));
    expect_both_lists(model);
    model.close();
}

TEST_F(UiStall, ChoosingAnotherListDoesNotWaitForTheOneBeingRead)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::start);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.vod().select(ptv::VodKind::series); }));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_EQ(model.vod().catalog().size(), 1u);
    EXPECT_EQ(model.vod().catalog()[0].name, "Title three");
    model.close();
}

TEST_F(UiStall, UpdatingTheChannelListDoesNotWaitForAnOnDemandDownload)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.refresh(); }));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel_count(), 1u);
    model.close();
}

TEST_F(UiStall, AskingForAListDoesNotWaitForTheGuide)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("iptv-guide", host::HoldAt::network_end);
    ASSERT_TRUE(hold(model));
    model.vod().select(ptv::VodKind::movies);
    // The read of the saved list (there is none) comes first, then the download is asked for.
    const auto ask = [&]
    {
        EXPECT_TRUE(poll_until(model, [&] { return model.vod().requested(); }));
        model.poll();
    };
    EXPECT_TRUE(returns_while_held(ask));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.vod().catalog().size(), 2u);
    model.close();
}

// ---- what has to stay true ----

TEST_F(UiStall, ClosingTheModelDoesNotWaitForTheWorker)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.close(); }));
    EXPECT_FALSE(model.settle()); // still held
    host::release_workers();
    ASSERT_TRUE(settled(model));
    EXPECT_FALSE(std::filesystem::exists(file + ".new"));
    EXPECT_EQ(saved_titles(file), 2u); // the old list
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.refetching_on_demand()); // the list it cut is due again
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close();
}

// 1h: a preview is a job with a decoder; clearing it lets the job go.
TEST_F(UiStall, ClosingThePreviewDoesNotWaitForItsDecoder)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    host::hold_worker("ptv-preview", host::HoldAt::start);
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(preview.running());
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { preview.clear(); }));
    EXPECT_FALSE(preview.running());
    EXPECT_EQ(model.jobs().alive_with(&ptv::jobs::ClassInfo::decoder), 1u);
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; }));
    EXPECT_EQ(host::preview_stops(), host::preview_starts());
    host::set_preview(false);
    model.close();
}

// A frame made ready just before its preview was let go is never uploaded.
TEST_F(UiStall, AFrameFromAPreviewLetGoIsNotShown)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ptv::LivePreview preview;
    unsigned uploads = 0;
    preview.configure(
        [&](std::uint32_t, const ptv::ImagePixels &)
        {
            ++uploads;
            return 1u;
        },
        [](std::uint32_t) {}, false, {}, &model.jobs());
    const auto frame = host::hold({"ptv-preview", "frame"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(frame); }));
    auto other = request;
    other.channel_id = "two";
    preview.update(other, 0.0f); // the first one's frame is ready, and no longer wanted
    preview.update(other, 0.0f);
    EXPECT_EQ(uploads, 0u);
    host::release(frame);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               preview.update(other, 0.0f);
                               return model.job_stats().alive == 0;
                           }));
    EXPECT_EQ(uploads, 0u);
    EXPECT_EQ(preview.find("one").id, 0u);
    preview.clear();
    host::set_preview(false);
    model.close();
}

TEST_F(UiStall, ClearingImagesDoesNotWaitForADownload)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const std::string url = "https://logos.invalid/held.png";
    reply(url, "not a picture");
    ptv::ArtService cache;
    unsigned uploads = 0;
    cache.resume(
        [&](const ptv::ImagePixels &)
        {
            ++uploads;
            return 1u;
        },
        [](std::uint32_t) {}, &model.jobs());
    host::hold_worker("ptv-art", host::HoldAt::start);
    cache.want_each({url});
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { cache.clear(); }));
    EXPECT_EQ(model.job_stats().stopping, 1u); // let go, still held
    host::release_workers();
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               cache.want_each({url});
                               return model.job_stats().alive == 0;
                           }));
    EXPECT_EQ(uploads, 0u);
    EXPECT_EQ(cache.find(url, ptv::ArtRole::logo).id, 0u);
    model.close();
}

TEST_F(UiStall, TypingWhileAListLoadsDoesNotWaitForIt)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::SearchSheet sheet(shared);
    hui::ui::Feedback feedback;
    host::hold_worker("ptv-vod", host::HoldAt::start);
    sheet.open(feedback);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            for (const char *query : {"T", "Ti", "Tit"})
            {
                model.set_query(query);
                model.poll();
                sheet.update(0.016f);
            }
        }));
    host::release_workers();
    sheet.dismiss();
    model.close();
}

// ---- what happens to the work let go ----

// ---- the menu's disk work, on jobs ----

namespace disk
{
// Rows of a table in a saved file, read as an older build would.
int rows(const std::string &file, const char *table)
{
    sqlite3 *db = nullptr;
    int count = -1;
    if (sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK)
    {
        sqlite3_stmt *statement = nullptr;
        const auto sql = std::string("SELECT count(*) FROM ") + table;
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_ROW)
            count = sqlite3_column_int(statement, 0);
        sqlite3_finalize(statement);
    }
    sqlite3_close(db);
    return count;
}
} // namespace disk

TEST_F(UiStall, TheGuideReadDoesNotWait)
{
    small_lists();
    guide_reply();
    {
        ptv::Model saved(dir);
        ASSERT_TRUE(saved.open());
        ASSERT_TRUE(poll_until(saved, [&] { return idle(saved) && saved.guide().count() == 1u; }));
        saved.close();
        ASSERT_TRUE(settled(saved));
    }
    const auto read = host::hold({"ptv-guide-load", "read.open"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    polls(model);
    EXPECT_EQ(model.guide().count(), 0u); // read on its own thread
    EXPECT_TRUE(model.reading());
    host::release(read);
    ASSERT_TRUE(poll_until(model, [&] { return model.guide().count() == 1u; }));
    model.close();
}

TEST_F(UiStall, CountsWaitForTheirFileOnTheirThread)
{
    small_lists();
    save_lists();
    const auto films =
        ptv::SourcePaths::of(dir, 3, iptv::SourceKind::Xtream).vod(ptv::VodKind::movies, {});
    ptv::Model model(dir);
    ASSERT_TRUE(model.cache_gate().try_acquire(films));
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return model.counts().shows == 1u; }));
    polls(model);
    EXPECT_FALSE(model.counts().movies.has_value()); // only the busy one waits
    EXPECT_TRUE(model.reading());
    model.cache_gate().release(films);
    EXPECT_TRUE(poll_until(model, [&] { return model.counts().movies == 2u; }));
    model.close();
}

TEST_F(UiStall, ARecordingForAnotherSourceDoesNotReadItsListOnTheUi)
{
    small_lists();
    const auto other = ptv::SourcePaths::of(dir, 6, iptv::SourceKind::Xtream).catalog;
    const auto live =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Other one\nhttps://stream.invalid/6.ts\n",
                               iptv::XtreamSourceId(second));
    ASSERT_EQ(iptv::SaveCatalog(other, live), iptv::StoreStatus::ok);
    std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
    host::set_network(true, dir + "/stream.ts");
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 6;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 600;
        job.recording = true;
        job.drive = usb_drive();
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    std::vector<std::string> stalls;
    ptv::jobs::watch_known_stalls(&stalls);
    const auto read = host::hold({"ptv-programmes", "read.open"});
    host::set_unix_time(now + 101);
    EXPECT_TRUE(poll_until(model, [&] { return host::held(read); }));
    polls(model);
    EXPECT_FALSE(model.recording());
    EXPECT_EQ(threads_named("iptv-record"), 0);
    host::release(read);
    EXPECT_TRUE(poll_until(model, [&] { return model.recording(); }));
    ptv::jobs::watch_known_stalls(nullptr);
    EXPECT_TRUE(stalls.empty()) << stalls.front();
    model.close();
    EXPECT_TRUE(settled(model));
}

TEST_F(UiStall, TheSourcesScreenDoesNotScanUsbWhileDrawing)
{
    small_lists();
    std::ofstream(usb_drive() + "/list.m3u")
        << "#EXTM3U\n#EXTINF:-1,Alpha\nhttps://stream.invalid/live.ts\n";
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    std::vector<std::string> stalls;
    ptv::jobs::watch_known_stalls(&stalls);
    const auto scan = host::hold({"ptv-usb", "read.open"});
    {
        hui::ui::Fonts fonts;
        ptv::Settings settings;
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, settings);
        ptv::SourcesScreen screen(shared);
        ASSERT_TRUE(poll_until(model, [&] { return host::held(scan); }));
        for (int i = 0; i < 20; ++i)
        {
            model.poll();
            screen.update(0.016f);
        }
        EXPECT_TRUE(model.usb_playlists().empty());
        host::release(scan);
        ASSERT_TRUE(poll_until(model, [&] { return !model.usb_scanning(); }));
        screen.update(0.016f);
        EXPECT_EQ(model.usb_playlists(), std::vector<std::string>{"/mnt/usb0/list.m3u"});
        hui::ui::Feedback feedback;
        hui::InputFrame down;
        down.nav = hui::Direction::down;
        for (int i = 0; i < 30 && screen.focused_id() != -100; ++i)
            screen.handle(down, feedback);
        EXPECT_EQ(screen.focused_id(), -100); // its row
    }
    ptv::jobs::watch_known_stalls(nullptr);
    EXPECT_TRUE(stalls.empty()) << stalls.front();
    model.close();
}

TEST_F(UiStall, CheckResultsAreFlushedOffTheUiAndSurviveClose)
{
    small_lists();
    host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::missing), 404);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto save = host::hold({"ptv-check-flush", "save.begin", 0, 1}); // past the opening one
    model.toggle_source_check();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(save); }));
    model.close();
    polls(model);
    EXPECT_TRUE(model.reading()); // still writing, through the close
    host::release(save);
    ASSERT_TRUE(soon(
        [&]
        {
            (void)model.settle();
            return !model.reading();
        }));
    EXPECT_EQ(disk::rows(ptv::SourcePaths::of(dir, 3, iptv::SourceKind::Xtream).checks, "checks"),
              1);
}

// A list taken in while results are written reads them once written, not before.
TEST_F(UiStall, CheckResultsAreAppliedOnlyOnceWritten)
{
    small_lists();
    host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::missing), 404);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.refresh(); // the provider's ids, as the next refresh has them
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_EQ(model.channel_count(), 1u);
    const auto write = host::hold({"ptv-check-flush", "batch", 0, 1}); // past the opening one
    model.toggle_source_check();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(write); }));
    ASSERT_FALSE(model.checking_source());
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::unknown); // the new list
    host::release(write);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::failed);
    model.close();
}

// The last results, queued as close() stops the check, are applied to a list taken in after
// open() only once they are written, not read from the file before.
TEST_F(UiStall, ResultsQueuedByCloseAreAppliedOnceWritten)
{
    small_lists();
    host::set_preview_probe(static_cast<int>(ptv::ProbeOutcome::missing), 404);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.refresh(); // the provider's ids, as the next refresh has them
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto flush = host::hold({"ptv-check-flush", "start", 0, 1}); // past the opening one
    model.toggle_source_check();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(flush); })); // queued, not begun
    model.close();
    ASSERT_TRUE(model.open());
    model.refresh(); // a new list, before the results are written
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::unknown);
    host::release(flush);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel(0).playback_status, iptv::PlaybackStatus::failed);
    model.close();
}

class UiRetired : public UiStall
{
  protected:
    // 5000 programmes: past the save's first few thousand rows.
    void big_guide_reply()
    {
        guide_time();
        std::string url, xml = "<tv><channel id=\"one\"><display-name>Channel one</display-name>"
                               "</channel>";
        ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
        const auto first = ptv::xmltv_time("20261007000000 +0000");
        for (std::int64_t i = 0; i < 5000; ++i)
        {
            char start[32]{}, stop[32]{};
            for (const auto &[text, time] : {std::pair{start, first + i * 60},
                                             std::pair{stop, first + i * 60 + 60}})
            {
                const auto seconds = static_cast<std::time_t>(time);
                std::tm parts{};
                gmtime_r(&seconds, &parts);
                std::strftime(text, sizeof(start), "%Y%m%d%H%M%S +0000", &parts);
            }
            xml += std::string("<programme channel=\"one\" start=\"") + start + "\" stop=\"" +
                   stop + "\"><title>Film</title></programme>";
        }
        reply(url, xml + "</tv>");
    }
    // Downloaded and saved: one programme.
    static bool saved_guide(ptv::Model &model)
    {
        return poll_until(model, [&] { return idle(model) && model.guide().count() == 1u; });
    }
    static long passes(const char *point)
    {
        const auto all = host::checkpoints_passed();
        return std::count_if(all.begin(), all.end(), [&](const auto &pass)
                             { return pass.job == "iptv-guide" && pass.point == point; });
    }
    static bool passed(const char *point)
    {
        return passes(point) != 0;
    }
    // The guide's download, cut short at `point` by the menu closing for the player.
    void cut_short(ptv::Model &model, const char *point)
    {
        const auto held = host::hold({"iptv-guide", point});
        model.refresh_guide();
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << point;
        model.close();
        host::release(held);
        ASSERT_TRUE(settled(model)) << point;
    }
    // A check of source 3, held mid-request.
    static void check_held(ptv::Model &model)
    {
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        host::hold_worker("iptv-probe", host::HoldAt::transfer);
        ASSERT_TRUE(model.check_source_hosts(3));
        ASSERT_TRUE(hold(model));
        ASSERT_TRUE(model.probe_busy());
    }
    // After the ask: the check is let go and waited for; only then does a list download begin.
    static void expect_let_go(ptv::Model &model)
    {
        const auto early = host::hold({"ptv-vod", "network.transfer"});
        for (int i = 0; i < 20; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_FALSE(model.probe_busy());
        EXPECT_TRUE(model.releasing());
        EXPECT_FALSE(host::held(early)); // the network is the check's until it goes
        host::release_workers();
        const auto list = host::hold({"ptv-vod", "network.transfer"});
        ASSERT_TRUE(poll_until(model, [&] { return host::held(list); }));
        EXPECT_FALSE(model.releasing());
        EXPECT_FALSE(model.probe_busy());
        host::release(list);
    }
    static std::size_t asked(const std::string &action)
    {
        std::size_t count = 0;
        for (const auto &request : host::requests())
        {
            const auto at = request.url.find("action=" + action);
            const auto end = at + 7 + action.size();
            if (at != std::string::npos && (end == request.url.size() || request.url[end] == '&'))
                ++count;
        }
        return count;
    }
    // Enough films for a save that takes a while.
    void many_films(unsigned count, const iptv::XtreamCredentials &from)
    {
        std::string text = "[", url;
        for (unsigned i = 0; i < count; ++i)
            text += (i ? "," : "") + std::string(R"({"stream_id":)") + std::to_string(100 + i) +
                    R"(,"category_id":1,"plot":"Made up","name":"Long list title )" +
                    std::to_string(i) + "\"}";
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(from, "get_vod_streams", &url));
        reply(url, text + "]");
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(from, "get_vod_categories", &url));
        reply(url, R"([{"category_id":1,"category_name":"Group one"}])");
    }
    static std::size_t titles_in(const std::string &file)
    {
        iptv::Catalog list;
        iptv::StoreLimits limits;
        limits.allow_empty = true;
        return iptv::LoadCatalog(file, &list, limits) == iptv::StoreStatus::ok ? list.size() : 0;
    }
};

TEST_F(UiRetired, ADownloadIsKeptWhileSearchOpensAndCloses)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.set_vod_overview(true);
    ASSERT_TRUE(hold(model));
    for (int i = 0; i < 3; ++i)
    {
        model.begin_search();
        model.poll();
        model.end_search();
        model.poll();
    }
    expect_both_lists(model);
    EXPECT_EQ(asked("get_vod_streams"), 1u);
    EXPECT_EQ(asked("get_series"), 1u);
    model.close();
}

TEST_F(UiRetired, AClosedSearchLeavesItsDownloadToFinish)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.begin_search();
    ASSERT_TRUE(hold(model));
    model.end_search();
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.counts().movies, 2u);
    expect_both_lists(model);
    EXPECT_EQ(asked("get_vod_streams"), 1u);
    model.close();
}

TEST_F(UiRetired, ACancelledDownloadSavesNothing)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    EXPECT_TRUE(returns_while_held([&] { model.vod().select(ptv::VodKind::series); }));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_FALSE(std::filesystem::exists(file));
    EXPECT_FALSE(model.counts().movies.has_value());
    // The one let go is not aimed at the next: that one arrives, at the first try.
    ASSERT_EQ(model.vod().catalog().size(), 1u);
    EXPECT_EQ(asked("get_series"), 1u);
    const auto cancels = host::cancels();
    for (int i = 0; i < 20; ++i)
        model.poll();
    EXPECT_EQ(host::cancels(), cancels);
    model.close();
}

// The freeze as it was logged: another item chosen in On Demand while the films are saved.
TEST_F(UiRetired, ChoosingAnotherItemWhileAListIsSavedReturnsAtOnce)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    EXPECT_EQ(model.vod().status(), "Saving 2 films…");
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            model.vod().select(ptv::VodKind::series);
            EXPECT_NE(model.vod().status(), "Saving 2 films…");
            for (int i = 0; i < 5; ++i)
                model.poll();
            model.vod().select(ptv::VodKind::movies);
            for (int i = 0; i < 5; ++i)
                model.poll();
            EXPECT_EQ(model.vod().status(), "Saving 2 films…");
        }));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    // The save went on and counts: nothing is downloaded again.
    EXPECT_EQ(model.vod().catalog().size(), 2u);
    EXPECT_EQ(model.counts().movies, 2u);
    EXPECT_EQ(asked("get_vod_streams"), 1u);
    model.close();
}

TEST_F(UiRetired, SavedListsAreReadWhileADownloadLingers)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const hui::ui::Fonts fonts{};
    ptv::UiSession ui_session;
    ptv::Shared shared(model, ui_session, fonts, {});
    ptv::SearchSheet sheet(shared);
    hui::ui::Feedback feedback;
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.vod().select(ptv::VodKind::series); }));
    // It ignores its cancel for as long as the test likes; everything else goes on.
    ASSERT_TRUE(poll_until(model, [&] { return model.vod().loaded(); }));
    for (int turn = 0; turn < 3; ++turn)
    {
        sheet.open(feedback);
        sheet.update(0.016f);
        ASSERT_TRUE(poll_until(model, [&] { return model.search_results("Title").size() == 3; }));
        sheet.dismiss();
        sheet.update(0.016f);
        model.poll();
    }
    model.vod().select(ptv::VodKind::series, {}, true);
    model.poll();
    EXPECT_EQ(model.vod().status(), "Waiting for the previous download to stop");
    model.refresh(); // queued behind it, and given up when another source is chosen
    model.poll();
    EXPECT_TRUE(model.refreshing());
    model.use_saved_source(6);
    EXPECT_EQ(model.selected_source_id(), 6);
    EXPECT_FALSE(model.refresh_running());
    EXPECT_TRUE(host::worker_held());
    host::release_workers();
    model.close();
}

TEST_F(UiRetired, ASwitchedSourceNeverShowsTheOldOnesList)
{
    for (const auto at : {host::HoldAt::transfer, host::HoldAt::network_end, host::HoldAt::saving})
    {
        small_lists();
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        // The second account has no channel list: its update runs first, and fails.
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        model.use_saved_source(3);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        host::hold_worker("ptv-vod", at);
        model.vod().select(ptv::VodKind::movies, {}, true);
        ASSERT_TRUE(hold(model));
        EXPECT_TRUE(returns_while_held([&] { model.use_saved_source(6); }));
        host::release_workers();
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        EXPECT_TRUE(model.vod().catalog().empty());
        EXPECT_FALSE(model.counts().movies.has_value());
        model.close();
    }
}

TEST_F(UiRetired, ADeletedSourcesSaveIsEndedAndLeavesNoFile)
{
    small_lists();
    many_films(20000, second);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.vod().select(ptv::VodKind::movies);
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return std::filesystem::exists(file + ".new"); }, 60));
    ASSERT_TRUE(model.remove_source(6));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.removing_files(); }));
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        EXPECT_FALSE(entry.path().filename().string().starts_with("prosperotv-source-6"))
            << entry.path();
    model.close();
}

TEST_F(UiRetired, ADeletedSourceLeavesNoFilesAndItsNeighboursKeepTheirs)
{
    small_lists();
    many_films(20, second);
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(second, "get_series_categories", &url));
    reply(url, R"([{"category_id":2,"category_name":"Group two"}])");
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(second, "get_series", &url));
    reply(url, R"([{"series_id":20,"name":"Title three","category_id":2}])");
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(second, "get_series_info", &url));
    reply(url + "&series_id=20", R"({"episodes":{"1":[{"id":"30","episode_num":1}]}})");
    save_lists(); // the first account's
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto settle = [&]
    { return poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }); };
    ASSERT_TRUE(settle());
    model.use_saved_source(6);
    ASSERT_TRUE(settle());
    for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series})
    {
        model.vod().select(kind);
        ASSERT_TRUE(settle());
        ASSERT_TRUE(std::filesystem::exists(model.vod().cache_file(kind)));
    }
    model.vod().select(ptv::VodKind::episodes, "20");
    ASSERT_TRUE(settle());
    const auto base = dir + "/prosperotv-source-6.sqlite3";
    const auto films = model.vod().cache_file(ptv::VodKind::movies);
    std::vector<std::string> mine, others;
    for (const char *suffix : {"", "-journal", ".bak", ".bak-journal", ".new"})
        for (const auto &file : {base, films, base + ".guide.sqlite3"})
            mine.push_back(file + suffix);
    for (const char *name : {"prosperotv-source-60.sqlite3", "prosperotv-source-60.sqlite3.bak",
                             "prosperotv-source-60.sqlite3.vod-0-1.sqlite3",
                             "prosperotv-source-16.sqlite3", "prosperotv-custom-catalog.sqlite3"})
        others.push_back(dir + "/" + name);
    for (const auto *files : {&mine, &others})
        for (const auto &file : *files)
            std::ofstream(file, std::ios::app).flush();
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        if (const auto name = entry.path().filename().string();
            name.starts_with("prosperotv-xtream-catalog"))
            others.push_back(entry.path().string());
    ASSERT_GE(others.size(), 8u); // the first account's lists too
    ASSERT_TRUE(model.remove_source(6));
    ASSERT_TRUE(settle());
    ASSERT_TRUE(poll_until(model, [&] { return !model.removing_files(); })); // off the UI thread
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        EXPECT_FALSE(entry.path().filename().string().starts_with("prosperotv-source-6."))
            << entry.path();
    for (const auto &file : others)
        EXPECT_TRUE(std::filesystem::exists(file)) << file;
    model.close();
}

TEST_F(UiRetired, ClosingEndsASaveAndKeepsTheOldList)
{
    small_lists();
    save_lists();
    many_films(60000, account);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies, {}, true);
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return std::filesystem::exists(file + ".new"); }, 60));
    const auto from = Clock::now();
    model.close();
    EXPECT_LT(Clock::now() - from, std::chrono::seconds(1));
    ASSERT_TRUE(settled(model));
    EXPECT_FALSE(std::filesystem::exists(file + ".new"));
    EXPECT_EQ(titles_in(file), 2u);
}

// Playback closes the lists: the list whose save it ended is due again afterwards, by itself
// twice in a row and then once it is opened.
TEST_F(UiRetired, AListWhoseSaveWasEndedIsFetchedAgainAfterwards)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    const auto end_a_save = [&]
    {
        ASSERT_TRUE(hold(model));
        model.close();
        host::release_workers();
        ASSERT_TRUE(settled(model));
        ASSERT_EQ(titles_in(file), 2u); // the old list
        ASSERT_TRUE(model.open());
    };
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies, {}, true);
    end_a_save();
    for (int i = 0; i < 2; ++i)
    {
        ASSERT_TRUE(model.refetching_on_demand()) << i;
        host::hold_worker("ptv-vod", host::HoldAt::saving);
        end_a_save();
    }
    // A viewer who goes on to the next video each time: no more by itself.
    EXPECT_FALSE(model.refetching_on_demand());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto before = asked("get_vod_streams");
    for (int i = 0; i < 20; ++i)
        model.poll();
    EXPECT_EQ(asked("get_vod_streams"), before);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(asked("get_vod_streams"), before + 1);
    // Saved whole: no longer due.
    model.close();
    ASSERT_TRUE(model.open());
    EXPECT_FALSE(model.refetching_on_demand());
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(asked("get_vod_streams"), before + 1);
    model.close();
}

TEST_F(UiRetired, ARefetchEndedBeforeItsSaveIsStartedAgain)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::set_unix_time(static_cast<std::uint64_t>(std::time(nullptr)) + 60);
    host::hold_worker("ptv-vod", host::HoldAt::silent);
    model.refresh();
    ASSERT_TRUE(hold(model));
    const auto from = Clock::now();
    model.close();
    EXPECT_LT(Clock::now() - from, std::chrono::seconds(3)); // its request was aborted
    const auto before = asked("get_vod_streams");
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.refetching_on_demand());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(asked("get_vod_streams"), before + 1);
    model.close();
}

TEST_F(UiRetired, ASaveEndedAtAnyPointLeavesWhatWasThere)
{
    iptv::Catalog old, list;
    old.source_id = list.source_id = 7;
    ptv::VodMetadata before, details;
    for (unsigned i = 0; i < 3000; ++i)
    {
        iptv::Channel item;
        item.source_id = 7;
        item.id = "id" + std::to_string(i);
        item.name = "Title " + std::to_string(i);
        item.url = "https://stream.invalid/" + std::to_string(i);
        ASSERT_TRUE(list.Add(item));
        details[item.id].plot = "Made up " + std::to_string(i);
        if (i == 0)
            ASSERT_TRUE(old.Add(item));
    }
    before["id0"].plot = "Before";
    struct Countdown
    {
        long left;
        bool ended = false;
        static bool ask(void *self)
        {
            auto &countdown = *static_cast<Countdown *>(self);
            countdown.ended |= countdown.left-- <= 0;
            return countdown.ended;
        }
    };
    const auto file = dir + "/list.sqlite3";
    const auto each = [&](const std::function<bool(const iptv::StoreControl &)> &save,
                          const std::function<void()> &unchanged)
    {
        Countdown all{1L << 40};
        ASSERT_TRUE(save({Countdown::ask, &all}));
        const long asked = (1L << 40) - all.left;
        ASSERT_GT(asked, 3);
        for (const long at : {0L, 1L, asked / 4, asked / 2, asked - 3, asked - 2, asked - 1})
        {
            ASSERT_TRUE(ptv::save_vod_list(file, old, before, ptv::vod_summary(old, 5)));
            Countdown some{at};
            EXPECT_FALSE(save({Countdown::ask, &some})) << at << " of " << asked;
            unchanged();
        }
    };
    const auto details_and_summary = [&]
    {
        const auto kept = ptv::load_vod_metadata(file, old);
        ASSERT_EQ(kept.size(), 1u);
        EXPECT_EQ(kept.at("id0").plot, "Before");
        const auto summary = ptv::load_vod_summary(file);
        EXPECT_TRUE(summary.valid);
        EXPECT_EQ(summary.titles, 1u);
    };
    each(
        [&](const iptv::StoreControl &control)
        {
            return ptv::save_vod_list(file, list, details, ptv::vod_summary(list, 6), &control,
                                      nullptr, {});
        },
        [&]
        {
            EXPECT_EQ(titles_in(file), 1u);
            EXPECT_FALSE(std::filesystem::exists(file + ".new"));
            EXPECT_FALSE(std::filesystem::exists(file + ".bak"));
            details_and_summary();
        });
    each([&](const iptv::StoreControl &control)
         { return ptv::save_vod_metadata(file, details, 0, &control); },
         [&] { details_and_summary(); });
    // A read ended early never takes the .bak in the list's place, not even when nobody asks to
    // stop any more by the time the backup would be read.
    ASSERT_TRUE(ptv::save_vod_list(dir + "/older.sqlite3", old, before));
    ASSERT_TRUE(ptv::save_vod_list(file, list, details));
    struct Moment
    {
        long from, until, calls = 0;
        static bool ask(void *self)
        {
            auto &moment = *static_cast<Moment *>(self);
            const long call = moment.calls++;
            return call >= moment.from && call < moment.until;
        }
    };
    for (long length = 1; length <= 6; ++length)
    {
        std::filesystem::copy_file(dir + "/older.sqlite3", file + ".bak",
                                   std::filesystem::copy_options::overwrite_existing);
        Moment moment{2, 2 + length};
        const iptv::StoreControl control{Moment::ask, &moment};
        iptv::StoreLimits limits;
        limits.control = &control;
        iptv::Catalog read;
        EXPECT_EQ(iptv::LoadCatalog(file, &read, limits), iptv::StoreStatus::cancelled) << length;
        EXPECT_TRUE(std::filesystem::exists(file + ".bak")) << length;
        EXPECT_EQ(titles_in(file), 3000u) << length;
    }
}

TEST_F(UiRetired, DestroyingTheModelJoinsWhatWasLetGo)
{
    small_lists();
    std::thread later;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        host::hold_worker("ptv-vod", host::HoldAt::transfer);
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(hold(model));
        model.vod().select(ptv::VodKind::series);
        later = std::thread(
            []
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                host::release_workers();
            });
    }
    later.join();
}

TEST(CacheGateTest, OneAtATimeInOrderAndACancelledOneLeaves)
{
    ptv::CacheGate gate;
    const auto never = [] { return false; };
    ASSERT_TRUE(gate.try_acquire("a"));
    EXPECT_FALSE(gate.try_acquire("a"));
    EXPECT_TRUE(gate.try_acquire("b")); // another file is another matter
    gate.release("b");
    std::atomic<bool> give_up{false}, second_in{false};
    std::thread first([&] { EXPECT_FALSE(gate.acquire("a", [&] { return give_up.load(); })); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::thread second(
        [&]
        {
            EXPECT_TRUE(gate.acquire("a", never));
            second_in.store(true);
            gate.release("a");
        });
    give_up.store(true);
    first.join();
    EXPECT_FALSE(second_in.load());
    EXPECT_FALSE(gate.try_acquire("a")); // nobody goes ahead of whoever waits
    gate.release("a");
    gate.wait_until_free("a");
    second.join();
    EXPECT_FALSE(gate.held("a"));
    int inside = 0, most = 0;
    std::vector<std::thread> crowd;
    for (int i = 0; i < 6; ++i)
        crowd.emplace_back(
            [&]
            {
                for (int n = 0; n < 5; ++n)
                {
                    const ptv::CacheTurn turn(&gate, "a", never);
                    most = std::max(most, ++inside); // no lock: the gate is the lock
                    --inside;
                }
            });
    for (auto &thread : crowd)
        thread.join();
    EXPECT_EQ(most, 1);
}

TEST_F(UiRetired, SearchNeverSaysNoMatchesWhileSomethingLoads)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.set_query("nothing has this name");
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.begin_search();
    ASSERT_TRUE(hold(model));
    EXPECT_EQ(model.search_empty_text(), "No matches yet. Movies and series are still loading.");
    EXPECT_NE(model.search_status().find("Movies: Downloading films…"), std::string::npos)
        << model.search_status();
    EXPECT_NE(model.search_status().find("Series: Waiting for another list"), std::string::npos)
        << model.search_status();
    // Progress is shown without a new search of everything on each step.
    const auto revision = model.search_revision(), rows = model.revision();
    for (int i = 0; i < 20; ++i)
        model.poll();
    EXPECT_EQ(model.search_revision(), revision);
    EXPECT_EQ(model.revision(), rows);
    host::release_workers();
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               const bool pending = model.search_loading();
                               if (pending)
                                   EXPECT_NE(model.search_empty_text(),
                                             "No matches in the available lists.");
                               return !pending;
                           }));
    model.end_search();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.search_empty_text(), "No matches in the available lists.");
    model.close();
}

std::vector<std::string> g_lines;
TEST_F(UiRetired, SavesAndStallsAreLoggedWhateverTheSwitchSays)
{
    static std::mutex mutex;
    g_lines.clear();
    ptv::diag::set_log(
        [](const char *line)
        {
            const std::lock_guard lock(mutex);
            g_lines.emplace_back(line);
        });
    tv_diag_slow("just under", 249);
    tv_diag_slow("just over", 250);
    small_lists();
    save_lists();
    ptv::diag::set_log(nullptr);
    const auto has = [](std::string_view start)
    {
        return std::any_of(g_lines.begin(), g_lines.end(),
                           [&](const std::string &line) { return line.starts_with(start); });
    };
    EXPECT_FALSE(has("[stall] just under"));
    EXPECT_TRUE(has("[stall] just over: 250 ms"));
    EXPECT_TRUE(has("[save] on-demand films: done; 2 titles, "));
    EXPECT_TRUE(has("[save] on-demand shows: done; 1 titles, "));
    EXPECT_TRUE(has("[jobs] closing: running="));
    for (const auto &line : g_lines)
        EXPECT_EQ(line.find("invalid"), std::string::npos) << line;
}

// ---- what two reviews found ----

TEST_F(UiRetired, SavedTitlesStayInSearchWhileTheirUpdateRunsAndFails)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.set_vod_overview(true);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.set_vod_overview(true, true); // the counts alone, downloaded again
    ASSERT_TRUE(hold(model));
    model.begin_search();
    EXPECT_TRUE(poll_until(model, [&] { return model.search_results("Title").size() >= 2; }));
    EXPECT_TRUE(host::worker_held());
    response("get_vod_streams", "broken");
    response("get_series", "broken");
    const auto films = asked("get_vod_streams") + 1; // held before it asks for the titles
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
    EXPECT_EQ(model.search_results("Title").size(), 3u);
    EXPECT_NE(model.search_status().find("Showing the saved titles."), std::string::npos)
        << model.search_status();
    for (int i = 0; i < 20; ++i)
        model.poll();
    EXPECT_EQ(asked("get_vod_streams"), films); // a failure asks for nothing more
    model.close();
}

// The same with the download failing before the saved list could be read.
TEST_F(UiRetired, SavedTitlesAreUsedWhenTheUpdateFailsFirst)
{
    small_lists();
    save_lists();
    response("get_vod_streams", "broken");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    auto &library = model.vod();
    const auto file = library.cache_file(ptv::VodKind::movies);
    library.select_counts(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    library.select_counts(ptv::VodKind::movies, true);
    ASSERT_TRUE(hold(model));
    ASSERT_TRUE(model.cache_gate().try_acquire(file));
    library.select(ptv::VodKind::movies);
    model.poll();
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return !library.downloading(); }));
    EXPECT_TRUE(library.loading());
    const auto films = asked("get_vod_streams");
    model.cache_gate().release(file);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(library.catalog().size(), 2u);
    EXPECT_NE(library.status().find("Showing the saved titles."), std::string::npos)
        << library.status();
    EXPECT_EQ(asked("get_vod_streams"), films);
    model.close();
}

TEST_F(UiRetired, ASourceWithoutListFilesHasNoCountDue)
{
    small_lists();
    save_lists();
    constexpr std::int64_t playlist = 9;
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{playlist, 1,  "Playlist", host::kPlaylistUrl,
                                {},       {}, {},         ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        ASSERT_TRUE(library.select_source(3));
    }
    host::set_monotonic_us(5000000);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto films = model.vod().cache_file(ptv::VodKind::movies);
    ASSERT_TRUE(model.cache_gate().try_acquire(films));
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    model.use_saved_source(3); // counted again: its films are in use
    ASSERT_EQ(model.selected_source_id(), 3);
    ASSERT_FALSE(model.counts().movies.has_value());
    model.use_saved_source(playlist);
    ASSERT_EQ(model.selected_source_id(), playlist);
    const auto counts = model.counts();
    model.cache_gate().release(films);
    host::set_monotonic_us(9000000);
    model.poll();
    EXPECT_EQ(model.counts().movies, counts.movies); // the playlist's, not the last source's
    EXPECT_NE(model.counts().movies, 2u);
    host::set_monotonic_us(0);
    model.close();
}

// Fetched after the new list left the network: into that list, not the one it replaces.
TEST_F(UiRetired, DetailsFetchedJustBeforeASaveAreInTheNewList)
{
    small_lists();
    save_lists();
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=10", R"({"info":{"plot":"More of it"}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    const auto id = std::string(model.vod().catalog()[0].id);
    host::hold_worker("ptv-vod", host::HoldAt::network_left);
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(hold(model));
    model.vod().request_details(0);
    ASSERT_TRUE(poll_until(model, [&] { return model.vod().details(id).complete; }));
    EXPECT_TRUE(host::worker_held());
    host::release_workers();
    const auto on_disk = [&]
    {
        iptv::Catalog saved;
        return iptv::LoadCatalog(file, &saved) == iptv::StoreStatus::ok &&
               ptv::load_vod_metadata(file, saved)[id].plot == "More of it";
    };
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    for (int i = 0; i < 20; ++i)
        model.poll(); // what is pending is written behind the list
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_TRUE(model.vod().details(id).complete);
    model.close();
    EXPECT_TRUE(on_disk());
}

TEST_F(UiRetired, AQueuedSaveLetGoGivesUpItsPlace)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto turn = ptv::CacheGate::staging(model.vod().cache_file(ptv::VodKind::movies));
    ASSERT_TRUE(model.cache_gate().try_acquire(turn));
    host::hold_worker("ptv-vod", host::HoldAt::network_left);
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(hold(model));
    model.vod().select(ptv::VodKind::series);
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return !model.vod().retiring(); }));
    model.cache_gate().release(turn);
    EXPECT_FALSE(model.cache_gate().held(turn));
    model.close();
}

// Deleting a source waits for its files, and a list being merged has a place there.
TEST(VodDetailsMerge, StopsInEitherLoopOnceCancelled)
{
    constexpr unsigned kTitles = 100;
    ptv::VodMetadata fresh, unsaved;
    for (unsigned i = 0; i < kTitles; ++i)
    {
        fresh[std::to_string(i)].plot = "";
        unsaved[std::to_string(i)].plot = "Unsaved";
    }
    ptv::VodDetails old;
    old.cast = "Known";
    // Cancelled at the `after`th question; returns how many titles each loop filled.
    const auto merge = [&](unsigned after)
    {
        auto metadata = fresh;
        std::size_t bytes = 0;
        unsigned asked = 0, plots = 0, casts = 0;
        ptv::merge_vod_details(
            metadata, bytes, unsaved, [&](const std::string &) { return &old; },
            [&] { return ++asked >= after; });
        for (const auto &[id, detail] : metadata)
        {
            plots += !detail.plot.empty();
            casts += !detail.cast.empty();
        }
        return std::pair{plots, casts};
    };
    EXPECT_EQ(merge(1), (std::pair{0u, 0u}));
    EXPECT_EQ(merge(11), (std::pair{10u, 0u}));
    EXPECT_EQ(merge(kTitles + 11), (std::pair{kTitles, 10u}));
    EXPECT_EQ(merge(10 * kTitles), (std::pair{kTitles, kTitles}));
}

// One list on its way to the disk and one held: a third is not kept beside them.
TEST_F(UiRetired, NoListIsParkedWhileAnotherLibrarySavesOne)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.vod().select(ptv::VodKind::series);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.long_lists(), 2u); // the films are parked
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.set_vod_overview(true, true);
    ASSERT_TRUE(hold(model));
    EXPECT_EQ(model.long_lists(), 2u); // and no longer, for the list being saved
    model.set_vod_overview(false);
    unsigned most = 0;
    for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series, ptv::VodKind::movies})
    {
        model.vod().select(kind);
        ASSERT_TRUE(poll_until(model,
                               [&]
                               {
                                   most = std::max(most, model.long_lists());
                                   return model.vod().loaded();
                               }));
    }
    EXPECT_TRUE(host::worker_held());
    EXPECT_EQ(most, 2u);
    host::release_workers();
    model.close();
}

TEST_F(UiRetired, OpeningSearchFreesTheParkedList)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    for (const auto kind : {ptv::VodKind::movies, ptv::VodKind::series})
    {
        model.vod().select(kind);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    }
    ASSERT_EQ(model.vod().lists_held(), 2u);
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.vod().select(ptv::VodKind::series, {}, true);
    model.begin_search();
    EXPECT_EQ(model.vod().lists_held(), 1u);
    host::release_workers();
    model.close();
}

// "To be saved" only when somebody writes the file; two readers in line are just reading.
TEST_F(UiRetired, AReadBehindAnotherReadIsReading)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto films = model.vod().cache_file(ptv::VodKind::movies);
    for (const auto use : {ptv::CacheGate::Use::read, ptv::CacheGate::Use::write})
    {
        ASSERT_TRUE(model.cache_gate().try_acquire(films, use));
        model.vod().select(ptv::VodKind::movies);
        for (int i = 0; i < 10; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_EQ(model.vod().status(), use == ptv::CacheGate::Use::read
                                            ? "Reading the saved films…"
                                            : "Waiting for the list to be saved");
        model.cache_gate().release(films);
        model.vod().select(ptv::VodKind::series);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
        model.vod().release(); // read again next time
    }
    model.close();
}

TEST_F(UiRetired, AForcedUpdateCutShortWhileDownloadingIsStartedAgainTwice)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::silent);
    model.vod().select(ptv::VodKind::movies, {}, true);
    for (int tries = 0; tries < 3; ++tries)
    {
        ASSERT_TRUE(hold(model)) << tries;
        model.close();
        ASSERT_TRUE(settled(model)) << tries; // its request was aborted: it ends by itself
        ASSERT_TRUE(model.open());
        EXPECT_EQ(model.refetching_on_demand(), tries < 2) << tries;
        host::hold_worker("ptv-vod", host::HoldAt::silent);
    }
    host::release_workers();
    const auto before = asked("get_vod_streams");
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(asked("get_vod_streams"), before + 1); // due once opened
    model.close();
}

// A first save cut short leaves no file: updating the channels keeps the list queued.
TEST_F(UiRetired, AChannelUpdateKeepsACutListQueued)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    host::hold_worker("ptv-vod", host::HoldAt::silent);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    model.close();
    ASSERT_TRUE(settled(model)); // its request was aborted: it ends by itself
    ASSERT_FALSE(std::filesystem::exists(file));
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(model.refetching_on_demand());
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_TRUE(std::filesystem::exists(file));
    model.close();
}

TEST_F(UiRetired, ACountStaysDueOverAChannelUpdate)
{
    small_lists();
    save_lists();
    response("get_vod_streams", "broken"); // so no save brings the count
    ptv::Model model(dir);
    std::string films;
    {
        ptv::Model other(dir);
        ASSERT_TRUE(other.open());
        films = other.vod().cache_file(ptv::VodKind::movies);
        other.close();
    }
    ASSERT_TRUE(model.cache_gate().try_acquire(films));
    ASSERT_TRUE(model.open());
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    model.cache_gate().release(films);
    EXPECT_TRUE(poll_until(model, [&] { return model.counts().movies == 2u; }, 3));
    model.close();
}

// Before a recording connects, an address check let go has left the network.
TEST_F(UiRetired, ARecordingWaitsForAnAddressCheckLetGo)
{
    const auto drive = usb_drive();
    small_lists();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        iptv::Catalog live;
        ASSERT_EQ(iptv::LoadCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", &live),
                  iptv::StoreStatus::ok);
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 3;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 60;
        job.recording = true;
        job.drive = drive;
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("iptv-probe", host::HoldAt::transfer);
    ASSERT_TRUE(model.check_source_hosts(3));
    ASSERT_TRUE(hold(model));
    host::set_unix_time(now + 101);
    // The drive is looked for on the USB thread first.
    EXPECT_TRUE(poll_until(model, [&] { return model.releasing(); }));
    ASSERT_EQ(model.programme_jobs().size(), 1u);
    EXPECT_EQ(model.programme_jobs()[0].state, 0);
    EXPECT_FALSE(model.recording());
    host::release_workers();
    EXPECT_TRUE(poll_until(model, [&] { return model.programme_jobs()[0].state != 0; }));
    EXPECT_NE(model.programme_jobs()[0].result, "The selected USB drive is unavailable");
    ASSERT_TRUE(storage(model));
}

// A server that never answers: the request has to be aborted, asking to stop is not enough.
TEST_F(UiRetired, AnAbandonedRequestIsAborted)
{
    small_lists();
    for (const char *worker : {"ptv-vod", "iptv-guide"})
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        host::hold_worker(worker, host::HoldAt::silent);
        if (std::string_view(worker) == "ptv-vod")
            model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(hold(model)) << worker;
        if (std::string_view(worker) == "ptv-vod")
            model.vod().select(ptv::VodKind::series);
        else
            model.use_saved_source(6);
        EXPECT_TRUE(poll_until(model, [&] { return !host::worker_held(); }, 3)) << worker;
        host::release_workers();
        model.close();
    }
}

TEST_F(UiRetired, AnAbortLeavesAnotherOwnersRequestAlone)
{
    small_lists();
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_series", &url));
    int recording = 0, stranger = 0;
    std::atomic<bool> done{false};
    iptv::http::FetchResult answer{};
    struct Request
    {
        std::string url;
        int *owner;
        std::atomic<bool> *done;
        iptv::http::FetchResult *answer;
    } request{url, &recording, &done, &answer};
    const host::NetworkScope network;
    host::hold_worker("other", host::HoldAt::silent);
    void *thread = ptv::platform::thread_start(
        [](void *self) -> void *
        {
            auto &it = *static_cast<Request *>(self);
            char buffer[1024];
            const iptv::http::RequestControl control{nullptr, nullptr, it.owner};
            *it.answer = ptv::platform::fetch(it.url.c_str(), buffer, sizeof(buffer),
                                              sizeof(buffer) - 1, &control, nullptr);
            it.done->store(true);
            return nullptr;
        },
        &request, 512u * 1024u, "other");
    ASSERT_NE(thread, nullptr);
    ASSERT_TRUE(soon(host::worker_held));
    ptv::platform::network_cancel(&stranger);
    ptv::platform::network_cancel(nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_FALSE(done.load());
    ptv::platform::network_cancel(&recording);
    EXPECT_TRUE(soon([&] { return done.load(); }, 3));
    host::release_workers();
    {
        const ptv::jobs::AllowBlocking test("test");
        ptv::platform::thread_join(thread);
    }
    EXPECT_NE(answer.status, iptv::http::Status::ok);
}

// As on the console: with no network user, a request fails before it is made.
TEST_F(UiRetired, AFetchWithNoNetworkUserIsNotInitialized)
{
    small_lists();
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_series", &url));
    std::vector<char> buffer(1u << 20);
    std::string got;
    const iptv::http::ListSink sink{[](void *to, const char *data, std::size_t bytes)
                                    {
                                        static_cast<std::string *>(to)->append(data, bytes);
                                        return true;
                                    },
                                    &got};
    const auto fetch = [&]
    {
        return ptv::platform::fetch(url.c_str(), buffer.data(), buffer.size(), buffer.size() - 1,
                                    nullptr)
            .status;
    };
    const auto fetch_list = [&] {
        return ptv::platform::fetch_list(url.c_str(), sink, iptv::http::kMaxListBytes, nullptr)
            .status;
    };
    EXPECT_EQ(fetch(), iptv::http::Status::not_initialized);
    EXPECT_EQ(fetch_list(), iptv::http::Status::not_initialized);
    {
        const host::NetworkScope network;
        EXPECT_EQ(fetch(), iptv::http::Status::ok);
        EXPECT_EQ(fetch_list(), iptv::http::Status::ok);
    }
    EXPECT_FALSE(got.empty());
    EXPECT_EQ(fetch(), iptv::http::Status::not_initialized);
    EXPECT_EQ(fetch_list(), iptv::http::Status::not_initialized);
}

TEST_F(UiRetired, SwitchingSourceDoesNotWaitForAnAddressCheck)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("iptv-probe", host::HoldAt::transfer);
    ASSERT_TRUE(model.check_source_hosts(3));
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.use_saved_source(6); }));
    EXPECT_EQ(model.selected_source_id(), 6);
    EXPECT_FALSE(model.probe_busy());
    EXPECT_TRUE(model.releasing()); // whoever connects next waits for it
    model.vod().select(ptv::VodKind::movies);
    for (int i = 0; i < 20; ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_FALSE(model.vod().downloading());
    host::release_workers();
    EXPECT_TRUE(poll_until(model, [&] { return !model.releasing(); }));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.probe_busy(); }));
    EXPECT_EQ(host::most_networks(), 1u);
    model.close();
}

// A check, a multiview and a recording each let a running address check go, which is then
// waited for.
TEST_F(UiRetired, AnAddressCheckStopsForARecordingACheckAndMultiview)
{
    small_lists();
    const auto drive = usb_drive();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    for (const std::string what : {"check", "multiview", "recording"})
    {
        SCOPED_TRACE(what);
        if (what == "recording")
        {
            host::set_unix_time(now);
            iptv::Catalog live;
            ASSERT_EQ(iptv::LoadCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", &live),
                      iptv::StoreStatus::ok);
            ptv::ProgrammeJobs programmes;
            ASSERT_TRUE(programmes.open(dir + "/prosperotv-programmes.sqlite3"));
            ptv::ProgrammeJob job;
            job.source = 3;
            job.channel = live[0].id;
            job.title = "Programme";
            job.start = static_cast<std::int64_t>(now) + 100;
            job.end = job.start + 60;
            job.recording = true;
            job.drive = drive;
            ASSERT_TRUE(programmes.save(job));
        }
        ptv::Model model(dir);
        model.set_usb_root(dir + "/mnt");
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        host::hold_worker("iptv-probe", host::HoldAt::transfer);
        ASSERT_TRUE(model.check_source_hosts(3));
        ASSERT_TRUE(hold(model));
        EXPECT_TRUE(model.probe_busy());
        if (what == "check")
            model.toggle_source_check();
        else if (what == "multiview")
            model.block_source_check(true);
        else
            host::set_unix_time(now + 101);
        if (what == "recording")
            EXPECT_TRUE(poll_until(model, [&] { return !model.probe_busy(); }));
        for (int i = 0; i < 20; ++i)
            model.poll();
        EXPECT_FALSE(model.probe_busy());
        EXPECT_TRUE(model.releasing());
        host::release_workers();
        EXPECT_TRUE(poll_until(model, [&] { return !model.releasing(); }));
        if (what == "check")
            EXPECT_TRUE(model.checking_source());
        if (what == "multiview")
            model.block_source_check(false);
        if (what == "recording")
        {
            EXPECT_TRUE(poll_until(model, [&] { return model.programme_jobs()[0].state != 0; }));
            ASSERT_TRUE(storage(model));
        }
        else
            model.close();
        host::set_unix_time(0);
    }
}

// A check that waits its turn holds nothing back: nothing waits for it to leave.
TEST_F(UiRetired, AQueuedAddressCheckNeverHoldsBackARecording)
{
    small_lists();
    const auto drive = usb_drive();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        iptv::Catalog live;
        ASSERT_EQ(iptv::LoadCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", &live),
                  iptv::StoreStatus::ok);
        ptv::ProgrammeJobs programmes;
        ASSERT_TRUE(programmes.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 3;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 60;
        job.recording = true;
        job.drive = drive;
        ASSERT_TRUE(programmes.save(job));
    }
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::transfer);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    ASSERT_TRUE(model.check_source_hosts(3)); // queued behind the download
    for (int i = 0; i < 20; ++i)
        model.poll();
    EXPECT_FALSE(model.probe_busy());
    EXPECT_FALSE(model.releasing());
    host::set_unix_time(now + 101);
    EXPECT_TRUE(poll_until(model, [&] { return model.programme_jobs()[0].state != 0; }));
    EXPECT_TRUE(model.recording());
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_TRUE(storage(model));
}

// While a preview, multiview or share holds the address check back, App::update() blocks it every
// frame: no check is queued only to be cancelled in the same frame.
TEST_F(UiRetired, AnAddressCheckHeldBackIsNotQueuedEveryFrame)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto probes = [] { return threads_named("iptv-probe"); };
    ASSERT_TRUE(model.check_source_hosts(3)); // due at once
    const auto submitted = model.job_stats().submitted;
    for (int i = 0; i < 100; ++i)
    {
        model.block_source_check(true); // as App::update() does
        model.poll();
    }
    EXPECT_EQ(model.job_stats().submitted, submitted);
    EXPECT_EQ(model.job_stats().queued, 0u);
    EXPECT_EQ(probes(), 0);
    model.block_source_check(false);
    EXPECT_TRUE(poll_until(model, [&] { return probes() == 1; }));
    EXPECT_TRUE(
        poll_until(model, [&] { return model.job_stats().alive == 0 && !model.probe_busy(); }));
    EXPECT_EQ(model.job_stats().submitted, submitted + 1);
    model.close();
}

// What was asked for lets a running address check go (Model::cancel_running), and its own
// download begins only once the check has left the network (check_held, expect_let_go).
TEST_F(UiRetired, AnAddressCheckLetsGoForAnOnDemandList)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    model.vod().select(ptv::VodKind::movies);
    ASSERT_NO_FATAL_FAILURE(expect_let_go(model));
    EXPECT_TRUE(
        poll_until(model, [&] { return idle(model) && model.vod().catalog().size() == 2u; }));
    model.close();
}

TEST_F(UiRetired, AnAddressCheckLetsGoForAHomeEpisode)
{
    small_lists();
    std::string series;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &series));
    reply(
        series,
        R"({"info":{"name":"Title three"},"episodes":{"1":[{"id":200,"title":"First","episode_num":1,"container_extension":"mp4"}]}})");
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    // Home has to fetch the episodes again before it plays.
    ASSERT_TRUE(std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3.vod-2-" +
                                        std::to_string(iptv::CustomSourceId("20")) + ".sqlite3"));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    ASSERT_TRUE(model.play_home(id, true));
    ASSERT_NO_FATAL_FAILURE(expect_let_go(model));
    ptv::PlayRequest request;
    EXPECT_TRUE(poll_until(model, [&] { return model.take_play_request(&request); }));
    EXPECT_EQ(request.channel_id, id);
    model.close();
}

TEST_F(UiRetired, AnAddressCheckLetsGoForASearch)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    model.begin_search();
    ASSERT_NO_FATAL_FAILURE(expect_let_go(model));
    EXPECT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
    EXPECT_EQ(model.search_results("Title").size(), 3u);
    model.end_search();
    model.close();
}

// The next search of the other sources waits for the one let go, not for itself.
TEST_F(UiRetired, DiscoveryDoesNotWaitForItself)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto searches = []
    {
        const auto threads = host::started_threads();
        return std::count_if(threads.begin(), threads.end(),
                             [](const auto &thread) { return thread.name == "ptv-search"; });
    };
    const auto first = host::hold({"ptv-search", "start"});
    model.begin_search();
    model.set_query("Title");
    ASSERT_TRUE(poll_until(model, [&] { return host::held(first); })); // alone: it began
    EXPECT_EQ(searches(), 1);
    model.set_query("Titl");
    const auto until = Clock::now() + std::chrono::milliseconds(400); // past its pause
    while (Clock::now() < until)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(searches(), 1); // the next one waits for it
    EXPECT_TRUE(model.search_loading());
    host::release(first);
    EXPECT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
    EXPECT_EQ(searches(), 2);
    model.close();
}

// ---- the channel list and the guide as jobs ----

// What the download needs is copied as it begins: the menu can change everything while it runs.
TEST_F(UiRetired, TheRefreshJobTouchesNoModelField)
{
    small_lists();
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_EQ(model.channel_count(), 1u);
    ASSERT_TRUE(model.set_source_user_agent(3, "Before"));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto asked = host::requests().size();
    const auto begun = host::hold({"iptv-catalog", "start"});
    const auto parsed = host::hold({"iptv-catalog", "parse"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(begun); })); // admitted: inputs copied
    // The account, its address and its user agent cannot change while it runs.
    EXPECT_FALSE(model.set_source_user_agent(3, "After"));
    (void)model.add_source_host(3, "http://elsewhere.invalid"); // allowed; not this download's
    model.view = {};
    model.set_usb_root(dir + "/elsewhere");
    model.set_query("Channel");
    polls(model);
    host::release(begun);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(parsed); }));
    EXPECT_TRUE(model.refresh_running());
    EXPECT_EQ(model.refresh_progress(), 2u);
    const auto requests = host::requests();
    EXPECT_GT(requests.size(), asked);
    for (auto request = requests.begin() + static_cast<std::ptrdiff_t>(asked);
         request != requests.end(); ++request)
    {
        EXPECT_EQ(request->user_agent, "Before") << request->url;
        EXPECT_TRUE(request->url.starts_with(account.server_url)) << request->url;
    }
    host::release(parsed);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(model.channel_count(), 2u);
    EXPECT_EQ(model.source_title(), "Up to date");
    EXPECT_EQ(model.refresh_progress(), 0u);
    model.close();
}

// Close lets the download go: its request is cancelled at once and nothing it read is taken in.
TEST_F(UiRetired, ClosingStopsAChannelDownload)
{
    small_lists();
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto cancels = host::cancels();
    const auto silent = host::hold({"iptv-catalog", "network.silent", 0, 0, true});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(silent); }));
    const auto started = Clock::now();
    model.close();
    EXPECT_LT(Clock::now() - started, std::chrono::seconds(2));
    ASSERT_TRUE(settled(model, 2)); // the cancel ends it: the hold gives up only after 5 s
    EXPECT_FALSE(host::held(silent));
    EXPECT_GT(host::cancels(), cancels);
    EXPECT_FALSE(model.refreshing());
    EXPECT_EQ(model.channel_count(), 1u);
}

// A guide let go past stopping saves on; the download waits for it, and says so.
TEST_F(UiRetired, ARefreshWaitsForALetGoGuideAndSaysSaving)
{
    small_lists();
    guide_reply();
    const auto saving = host::hold({"iptv-guide", "save.begin"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    const auto catalogs = threads_named("iptv-catalog");
    model.refresh();
    polls(model);
    EXPECT_TRUE(model.refreshing());
    EXPECT_FALSE(model.refresh_running());
    EXPECT_EQ(threads_named("iptv-catalog"), catalogs);
    EXPECT_EQ(model.source_title(), "The update has not started yet");
    EXPECT_EQ(model.source_detail(), "Waiting for the list to be saved");
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(threads_named("iptv-catalog"), catalogs + 1);
    EXPECT_EQ(model.source_title(), "Up to date");
    model.close();
}

// A guide is never asked for while an address check runs; one let go keeps the network, and
// the guide waits for it to leave.
TEST_F(UiRetired, TheGuideWaitsForARunningAddressCheck)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    const auto guides = threads_named("iptv-guide");
    model.refresh_guide();
    EXPECT_FALSE(model.guide_refreshing()); // refused while the check runs
    model.block_source_check(true);         // lets it go
    polls(model);
    EXPECT_FALSE(model.probe_busy());
    EXPECT_TRUE(model.releasing());
    model.block_source_check(false);
    model.refresh_guide();
    polls(model);
    EXPECT_TRUE(model.guide_refreshing());
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return !model.guide_refreshing(); }));
    EXPECT_EQ(threads_named("iptv-guide"), guides + 1);
    EXPECT_EQ(model.guide().count(), 1u);
    model.close();
}

// A guide that downloads lets go for On Demand, a search and Home; a list read is no reason.
TEST_F(UiRetired, TheGuideYieldsToHomeOnDemandAndSearchButNotWhileRefreshing)
{
    small_lists();
    guide_reply();
    std::string series;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &series));
    reply(
        series,
        R"({"info":{"name":"Title three"},"episodes":{"1":[{"id":200,"title":"First","episode_num":1,"container_extension":"mp4"}]}})");
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    for (const std::string what : {"on demand", "search", "home"})
    {
        SCOPED_TRACE(what);
        std::filesystem::remove(guide_file());
        std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3.vod-2-" +
                                std::to_string(iptv::CustomSourceId("20")) + ".sqlite3");
        const auto transfer = host::hold({"iptv-guide", "network.transfer"});
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(poll_until(model, [&] { return host::held(transfer); }));
        ASSERT_TRUE(model.guide_refreshing());
        if (what == "on demand")
            model.vod().select(ptv::VodKind::movies);
        else if (what == "search")
            model.begin_search();
        else
            ASSERT_TRUE(model.play_home(id, true));
        polls(model);
        EXPECT_FALSE(model.guide_refreshing());
        host::release(transfer);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        if (what == "search")
            model.end_search();
        model.close();
    }
    // While a channel list downloads no guide starts at all, so none has to let go: it begins
    // once the list is taken in.
    const auto transfer = host::hold({"iptv-catalog", "network.transfer"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(transfer); }));
    const auto guides = threads_named("iptv-guide");
    model.refresh_guide();
    polls(model);
    EXPECT_FALSE(model.guide_refreshing());
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    host::release(transfer);
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("iptv-guide") == guides + 1; }));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.guide().count(), 1u);
    model.close();
}

// A guide that ends while a list is read waits to be taken in until the read is done.
TEST_F(UiRetired, AFinishedGuideIsNotAppliedWhileListsAreBusy)
{
    small_lists();
    save_lists();
    guide_reply();
    std::filesystem::remove(guide_file());
    const auto ending = host::hold({"iptv-guide", "network.end"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    const auto read = host::hold({"ptv-vod", "start"});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    ASSERT_TRUE(model.vod().busy());
    ASSERT_FALSE(model.vod().requested());
    host::release(ending);
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 1; })); // the read
    polls(model);
    EXPECT_TRUE(model.guide_refreshing());
    EXPECT_EQ(model.guide().count(), 0u);
    host::release(read);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.guide().count(), 1u);
    EXPECT_EQ(model.guide_status(), "Guide up to date");
    model.close();
}

// A guide let go after its save began is not taken from memory: the file it saved is read.
TEST_F(UiRetired, ALetGoGuideThatSavedIsReadFromItsFile)
{
    small_lists();
    guide_reply();
    const auto saving = host::hold({"iptv-guide", "save.begin"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_search(); // the two lists come one after the other: it lets go, and saves on
    polls(model);
    EXPECT_FALSE(model.guide_refreshing());
    EXPECT_EQ(model.guide().count(), 0u);
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
    reply(url, "not a guide"); // a second download would fail
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return model.guide().count() == 1u; }));
    EXPECT_EQ(model.guide_status(), "Guide up to date");
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    polls(model);
    EXPECT_EQ(threads_named("iptv-guide"), 1);
    EXPECT_EQ(model.guide().count(), 1u);
    model.end_search();
    model.close();
}

// The reported hang: closing for the player ended the save, whose rollback of the saved guide
// then took minutes. The new guide is written beside it: ending deletes that file alone.
TEST_F(UiRetired, AGuideSaveEndedAtAnyStageLeavesTheSavedGuideUntouched)
{
    small_lists();
    for (const char *point : {"save.begin", "batch", "save.swap"})
    {
        guide_reply();
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(saved_guide(model)) << point;
        const auto source = model.guide().source_id;
        const auto written = std::filesystem::last_write_time(guide_file());
        big_guide_reply();
        const auto held = host::hold({"iptv-guide", point});
        model.refresh_guide();
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << point;
        model.close(); // as the player starts
        host::release(held);
        ASSERT_TRUE(settled(model)) << point;
        ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; })) << point;
        EXPECT_EQ(std::filesystem::last_write_time(guide_file()), written) << point;
        EXPECT_FALSE(std::filesystem::exists(guide_file() + ".new")) << point;
        EXPECT_FALSE(std::filesystem::exists(guide_file() + "-journal")) << point;
        ptv::Guide saved;
        ASSERT_TRUE(saved.load(guide_file(), source)) << point;
        EXPECT_EQ(saved.count(), 1u) << point;
        std::filesystem::remove(guide_file());
    }
}

// As on a full drive: the new guide cannot be written. The saved file stays; the download is
// shown, and is not fetched again every hour.
TEST_F(UiRetired, AGuideThatCannotBeSavedIsShownAndNotFetchedAgainHourly)
{
    small_lists();
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3,
                                2,
                                "Test account",
                                account.server_url,
                                account.username,
                                account.password,
                                {},
                                ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&source));
    }
    guide_reply();
    const auto now = static_cast<std::uint64_t>(ptv::xmltv_time("20261008163000 +0000"));
    host::set_unix_time(now - 2 * 86400); // the saved guide is two days old
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    const auto source = model.guide().source_id;
    std::filesystem::create_directories(guide_file() + ".new/in-the-way");
    big_guide_reply(); // the clock: now
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
    const auto fetched = [&]
    {
        const auto all = host::requests();
        return std::count_if(all.begin(), all.end(), [&](const auto &r) { return r.url == url; });
    };
    const auto before = fetched();
    model.refresh_guide();
    ASSERT_TRUE(model.guide_refreshing());
    ASSERT_TRUE(poll_until(model, [&] { return !model.guide_refreshing(); }));
    EXPECT_EQ(model.guide().count(), 5000u);
    EXPECT_EQ(model.guide_status(), "Guide loaded, but could not be saved.");
    ptv::Guide saved;
    ASSERT_TRUE(saved.load(guide_file(), source));
    EXPECT_EQ(saved.count(), 1u);
    EXPECT_EQ(fetched(), before + 1);
    const auto saves = passes("save.begin");
    for (const std::uint64_t hours : {2u, 3u, 5u})
    {
        host::set_unix_time(now + hours * 3600);
        polls(model);
        EXPECT_FALSE(model.guide_refreshing()) << hours;
    }
    EXPECT_EQ(fetched(), before + 1);
    EXPECT_EQ(passes("save.begin"), saves); // nor written again
    model.close();
}

// Playback cut the save short: the downloaded guide stays in use and is saved again, with no
// download, once the menu is back; its time stays the download's.
TEST_F(UiRetired, AGuideSaveCutShortIsWrittenAgainWithoutADownload)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    const auto source = model.guide().source_id;
    model.report_watch(model.channel(0).id);
    big_guide_reply();
    const auto downloaded = static_cast<std::uint64_t>(ptv::xmltv_time("20261008163000 +0000"));
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
    const auto fetched = [&]
    {
        const auto all = host::requests();
        return std::count_if(all.begin(), all.end(), [&](const auto &r) { return r.url == url; });
    };
    ASSERT_NO_FATAL_FAILURE(cut_short(model, "batch"));
    const auto asked = fetched();
    EXPECT_EQ(model.guide().count(), 5000u); // in memory
    ptv::Guide saved;
    ASSERT_TRUE(saved.load(guide_file(), source));
    EXPECT_EQ(saved.count(), 1u); // not on disk
    host::set_unix_time(downloaded + 600);
    const auto retry = host::hold({"iptv-guide", "batch"});
    ASSERT_TRUE(model.open()); // the player has stopped
    ASSERT_TRUE(poll_until(model, [&] { return host::held(retry); }));
    // Meanwhile the guide in use has every programme, and nothing waits for it.
    EXPECT_TRUE(model.guide_saving());
    EXPECT_FALSE(model.guide_refreshing());
    EXPECT_EQ(model.guide().count(), 5000u);
    EXPECT_FALSE(model.search_results("Film").empty());
    EXPECT_NE(model.search_empty(), ptv::ModelStatus::search_wait_guide);
    ASSERT_FALSE(model.home_items()[2].empty());
    EXPECT_EQ(model.home_items()[2][0].detail, "Film");
    host::release(retry);
    ASSERT_TRUE(poll_until(model, [&] { return !model.guide_saving() && idle(model); }));
    ASSERT_TRUE(saved.load(guide_file(), source));
    EXPECT_EQ(saved.count(), 5000u);
    EXPECT_EQ(saved.saved_unix, downloaded);
    EXPECT_EQ(fetched(), asked);
    EXPECT_EQ(model.guide().count(), 5000u);
    EXPECT_EQ(model.guide_status(), "Guide up to date");
    EXPECT_FALSE(std::filesystem::exists(guide_file() + ".new"));
    model.close();
}

// Cut short each time: written again twice, then left for the next download.
TEST_F(UiRetired, AGuideSaveCutShortIsWrittenAgainTwiceAtMost)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    big_guide_reply();
    ASSERT_NO_FATAL_FAILURE(cut_short(model, "batch"));
    for (int retry = 0; retry < 2; ++retry)
    {
        const auto held = host::hold({"iptv-guide", "batch"});
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); })) << retry;
        model.close();
        host::release(held);
        ASSERT_TRUE(settled(model)) << retry;
    }
    const auto saves = passes("save.begin");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    polls(model);
    EXPECT_EQ(passes("save.begin"), saves);
    EXPECT_FALSE(model.guide_saving());
    EXPECT_EQ(model.guide().count(), 5000u);
    model.close();
}

// The guide cut short is written again only once no list or search is wanted or read.
TEST_F(UiRetired, AGuideIsWrittenAgainOnlyOnceListsAndSearchAreIdle)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    big_guide_reply();
    for (const bool search : {false, true})
    {
        if (search)
        {
            ASSERT_TRUE(model.open());
            ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.guide_saving(); }));
        }
        ASSERT_NO_FATAL_FAILURE(cut_short(model, "batch")) << search;
        const auto saves = passes("save.begin"), swaps = passes("save.swap");
        const auto list = host::hold({"ptv-vod", "network.transfer"});
        ASSERT_TRUE(model.open());
        if (search)
            model.begin_search();
        else
            model.vod().select(ptv::VodKind::movies);
        // Wanted, then read: the save waits throughout.
        for (int frame = 0; frame < 40 && !host::held(list); ++frame)
        {
            model.poll();
            EXPECT_FALSE(model.guide_saving()) << search << " " << frame;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(host::held(list)) << search;
        polls(model);
        EXPECT_FALSE(model.guide_saving()) << search;
        EXPECT_EQ(passes("save.begin"), saves) << search;
        host::release(list);
        if (search)
            model.end_search();
        ASSERT_TRUE(poll_until(model, [&]
                               { return passes("save.swap") > swaps && !model.guide_saving(); }))
            << search;
        model.close();
        ASSERT_TRUE(settled(model)) << search;
    }
}

// A save-only job let go and reaped while a download waits leaves the guide's status alone.
TEST_F(UiRetired, AGuideWrittenAgainAndLetGoKeepsADownloadsStatus)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    big_guide_reply();
    ASSERT_NO_FATAL_FAILURE(cut_short(model, "batch"));
    const auto retry = host::hold({"iptv-guide", "batch"});
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(retry); }));
    // An address check, let go: it keeps the network.
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto probe = host::hold({"iptv-probe", "network.transfer"});
    ASSERT_TRUE(model.check_source_hosts(3));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(probe); }));
    model.block_source_check(true);
    polls(model);
    ASSERT_TRUE(model.releasing());
    model.block_source_check(false);
    const auto swaps = passes("save.swap");
    ASSERT_TRUE(model.set_guide_url(3, "")); // as it was: lets the save go, asks for a download
    polls(model);
    ASSERT_TRUE(model.guide_refreshing());
    const auto status = model.guide_status();
    ASSERT_NE(status, "Guide up to date");
    host::release(retry);
    ASSERT_TRUE(poll_until(model, [&] { return passes("save.swap") > swaps; }));
    polls(model);
    EXPECT_TRUE(model.guide_refreshing());
    EXPECT_EQ(model.guide_status(), status);
    host::release(probe);
    ASSERT_TRUE(poll_until(model, [&] { return !model.guide_refreshing(); }));
    EXPECT_EQ(model.guide_status(), "Guide up to date");
    model.close();
}

// Cut short before its save began (the network just left): the download is kept all the same.
TEST_F(UiRetired, AGuideCutShortBeforeItsSaveIsKept)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(saved_guide(model));
    const auto source = model.guide().source_id;
    big_guide_reply();
    const auto saves = passes("save.begin");
    ASSERT_NO_FATAL_FAILURE(cut_short(model, "network.end"));
    EXPECT_EQ(passes("save.begin"), saves);
    EXPECT_EQ(model.guide().count(), 5000u);
    const auto swaps = passes("save.swap");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model,
                           [&] { return passes("save.swap") > swaps && !model.guide_saving(); }));
    ptv::Guide saved;
    ASSERT_TRUE(saved.load(guide_file(), source));
    EXPECT_EQ(saved.count(), 5000u);
    model.close();
}

// M1: a saved guide let go is read from its file only once no list or search is wanted.
TEST_F(UiRetired, ALetGoGuideIsNotReadWhileASearchLoads)
{
    small_lists();
    guide_reply();
    const auto saving = host::hold({"iptv-guide", "save.begin"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    const auto list = host::hold({"ptv-vod", "network.transfer"});
    model.begin_search(); // lets the guide go; it saves on
    ASSERT_TRUE(poll_until(model, [&] { return host::held(list); }));
    EXPECT_FALSE(model.guide_refreshing());
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 1; })); // the list
    polls(model);
    EXPECT_TRUE(model.search_loading());
    EXPECT_EQ(model.guide().count(), 0u); // its file waits
    host::release(list);
    ASSERT_TRUE(poll_until(model, [&] { return model.guide().count() == 1u; }));
    EXPECT_EQ(model.guide_status(), "Guide up to date");
    model.end_search();
    model.close();
}

// S3: a guide let go that has ended before it is reaped is handled as reap_guide would: what
// it saved is read from its file, not taken from what it freed.
TEST_F(UiRetired, ALetGoGuideStoppedAfterItEndedIsReadFromItsFile)
{
    small_lists();
    guide_reply();
    const auto ending = host::hold({"iptv-guide", "end"}); // saved
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    const std::unique_ptr<const void, void (*)(const void *)> let_out(
        &ending, [](const void *hold) { host::release(*static_cast<const unsigned *>(hold)); });
    model.begin_search();
    // A frame at a time: the poll that lets it go is the last before refresh(); the next reaps.
    for (int frame = 0; frame < 200 && model.guide_refreshing(); ++frame)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_FALSE(model.guide_refreshing());
    std::string url;
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
    reply(url, "not a guide"); // a second download would fail
    host::release(ending);
    const auto until = Clock::now() + std::chrono::seconds(5);
    while (model.job_stats().alive != 0 && Clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(2)); // ended, not yet seen
    model.refresh(); // stops the guide first, then the search
    model.end_search();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    polls(model);
    EXPECT_EQ(model.guide().count(), 1u);
    model.close();
}

// N1: a download whose save completed as the menu closed is read at the next open.
TEST_F(UiRetired, AListSavedAsTheMenuClosesIsReadAtTheNextOpen)
{
    small_lists();
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ASSERT_EQ(model.channel_count(), 1u);
    const auto ending = host::hold({"iptv-catalog", "end"}); // saved, not yet taken in
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    model.close();
    host::release(ending);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; })); // ended, not taken in
    EXPECT_FALSE(model.refreshing());
    ASSERT_TRUE(model.open()); // settles first: the file is read
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.channel_count(), 2u);
    model.close();
    ASSERT_TRUE(model.open()); // once: the next open takes the list from memory again
    EXPECT_EQ(model.channel_count(), 2u);
    // Open again before it ends: the list in memory first, the saved one once it has ended.
    response("get_live_streams", R"([{"stream_id":1,"name":"Channel one"},
                                    {"stream_id":2,"name":"Channel two"},
                                    {"stream_id":3,"name":"Channel three"}])");
    const auto again = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(again); }));
    model.close();
    ASSERT_TRUE(model.open());
    EXPECT_EQ(model.channel_count(), 2u);
    host::release(again);
    // P-S3: ended while browsing: not read in the middle of it, but at the next open.
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    ASSERT_TRUE(settled(model));
    polls(model);
    EXPECT_EQ(model.channel_count(), 2u);
    model.close();
    ASSERT_TRUE(model.open());
    EXPECT_EQ(model.channel_count(), 3u);
    model.close();
}

// O3: a list taken in after the save as the menu closed is newer; the next open keeps it.
TEST_F(UiRetired, AListTakenInAfterASaveAsTheMenuClosedIsKept)
{
    small_lists();
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    model.close();
    ASSERT_TRUE(model.open());
    host::release(ending);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    ASSERT_TRUE(settled(model)); // the two channels saved: read at the next open
    // A newer list, taken in from memory because its save failed.
    response("get_live_streams", R"([{"stream_id":1,"name":"Channel one"},
                                    {"stream_id":2,"name":"Channel two"},
                                    {"stream_id":3,"name":"Channel three"}])");
    std::filesystem::create_directories(dir + "/prosperotv-xtream-catalog.sqlite3.new/in-the-way");
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && model.channel_count() == 3u; }));
    ASSERT_EQ(model.source_title(), "Downloaded, but not saved");
    std::filesystem::remove_all(dir + "/prosperotv-xtream-catalog.sqlite3.new");
    model.close();
    ASSERT_TRUE(model.open());
    EXPECT_EQ(model.channel_count(), 3u);
    model.close();
}

// N1: a save cut short by close leaves the old file, and the list in memory stands.
TEST_F(UiRetired, ASaveCutShortByCloseKeepsTheOldList)
{
    small_lists();
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto saving = host::hold({"iptv-catalog", "save.begin"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    std::thread later(
        [&]
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            host::release(saving);
        });
    model.close();
    later.join();
    ASSERT_TRUE(model.open());
    EXPECT_EQ(model.channel_count(), 1u);
    model.close();
    ptv::Model fresh(dir);
    ASSERT_TRUE(fresh.open());
    EXPECT_EQ(fresh.channel_count(), 1u);
    fresh.close();
}

// ---- 1g: close, the player, storage and shutdown wait for nothing but what they must ----

// P-S5: a second close before the first has settled counts the cut list once.
TEST_F(UiRetired, TwoClosesBeforeSettlingCountOnce)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    // The films alone are fetched again after the channels: the refetch, cut while downloading.
    // Both it and its library name the films, so close() alone counts them, once.
    ASSERT_TRUE(std::filesystem::remove(model.vod().cache_file(ptv::VodKind::series)));
    host::set_unix_time(static_cast<std::uint64_t>(std::time(nullptr)) + 60);
    host::hold_worker("ptv-vod", host::HoldAt::silent);
    model.refresh();
    for (int tries = 0; tries < 3; ++tries)
    {
        ASSERT_TRUE(hold(model)) << tries;
        model.close();
        model.close();
        ASSERT_TRUE(settled(model)) << tries;
        ASSERT_TRUE(model.open());
        EXPECT_EQ(model.refetching_on_demand(), tries < 2) << tries; // as with one close each
        host::hold_worker("ptv-vod", host::HoldAt::silent);
    }
    host::release_workers();
    model.close();
}

TEST_F(UiRetired, NoJobFinishesIntoTheModelWhilePlaying)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto transfer = host::hold({"ptv-vod", "network.transfer"});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(transfer); }));
    model.close();
    const auto after_close = model.vod().revision();
    host::release(transfer);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    EXPECT_EQ(model.vod().revision(), after_close); // nobody polls: nothing was taken in
    EXPECT_TRUE(model.vod().catalog().empty());
    ASSERT_TRUE(settled(model));
    EXPECT_TRUE(model.vod().catalog().empty()); // let go: dropped, not taken in late
}

TEST_F(UiRetired, ThePlayerWaitsForACutListToFreeItself)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.close();
    constexpr std::size_t kGiB = 1024u * 1024u * 1024u, kMiB = 1024u * 1024u;
    host::set_heap(kGiB - 300 * kMiB, kGiB); // 300 MB free: short of kPlayerNeed
    EXPECT_FALSE(model.settle_for_player(50));
    EXPECT_TRUE(host::held(saving));
    host::set_heap(100 * kMiB, kGiB); // room enough: the cut list need not be waited for
    EXPECT_TRUE(model.settle_for_player(50));
    host::set_heap(kGiB - 300 * kMiB, kGiB);
    host::release(saving);
    EXPECT_TRUE(model.settle_for_player(10000));
    EXPECT_EQ(model.job_stats().alive, 0u);
}

TEST_F(UiRetired, ThePlayerStartsAfterTheBudgetAndSaysSo)
{
    static std::mutex mutex;
    static std::vector<std::string> lines;
    lines.clear();
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.close();
    ptv::diag::set_log(
        [](const char *line)
        {
            const std::lock_guard lock(mutex);
            lines.emplace_back(line);
        });
    const auto from = Clock::now();
    EXPECT_FALSE(model.settle_for_player(50));
    EXPECT_LT(Clock::now() - from, std::chrono::seconds(2));
    ptv::diag::set_log(nullptr);
    host::release(saving);
    const std::lock_guard lock(mutex);
    ASSERT_FALSE(lines.empty());
    EXPECT_TRUE(lines.front().starts_with("[stall] [jobs] player start: waited ")) << lines.front();
    EXPECT_NE(lines.front().find("alive 1 (ptv-vod)"), std::string::npos) << lines.front();
}

// 1a: a job that outlives close() keeps its own share of the network, and the player's ends
// only the player's.
TEST_F(UiRetired, AJobStillAliveAfterCloseDoesNotKeepTheNetworkFromThePlayer)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto transfer = host::hold({"ptv-vod", "network.transfer"});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(transfer); }));
    model.close();
    const auto users = host::network_users();
    ASSERT_GE(users, 1u);
    {
        const host::NetworkScope player;
        EXPECT_EQ(host::network_users(), users + 1);
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_live_categories", &url));
        std::vector<char> buffer(1u << 16);
        EXPECT_EQ(ptv::platform::fetch(url.c_str(), buffer.data(), buffer.size(), buffer.size() - 1,
                                       nullptr)
                      .status,
                  iptv::http::Status::ok);
    }
    EXPECT_EQ(host::network_users(), users); // the job's is left
    host::release(transfer);
    ASSERT_TRUE(settled(model));
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    EXPECT_EQ(host::network_users(), 0u);
}

TEST_F(UiRetired, StorageWaitsVisiblyAndStartsOnlyWhenNothingIsAlive)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_storage();
    EXPECT_TRUE(model.storage_waiting());
    for (int i = 0; i < 20; ++i)
        EXPECT_FALSE(model.poll_storage());
    EXPECT_TRUE(host::held(saving));
    host::release(saving);
    ASSERT_TRUE(soon([&] { return model.poll_storage(); }));
    EXPECT_FALSE(std::filesystem::exists(file + ".new"));
    EXPECT_EQ(titles_in(file), 2u); // the save was ended: the old list
    EXPECT_TRUE(model.close_for_storage());
    EXPECT_FALSE(model.storage_waiting());
}

// S2: Back while storage waits opens the model again, and nothing stays held back.
TEST_F(UiRetired, StorageGivenUpWhileWaitingOpensTheModelAgain)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_storage();
    EXPECT_FALSE(model.poll_storage());
    model.cancel_storage();
    EXPECT_FALSE(model.storage_waiting());
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.vod().select(ptv::VodKind::series, {}, true); // admitted again
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_FALSE(model.vod().catalog().empty());
    model.close();
}

TEST_F(UiRetired, StorageWaitsForARecordingToEnd)
{
    const auto drive = usb_drive();
    small_lists();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        iptv::Catalog live;
        ASSERT_EQ(iptv::LoadCatalog(dir + "/prosperotv-xtream-catalog.sqlite3", &live),
                  iptv::StoreStatus::ok);
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 3;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 60;
        job.recording = true;
        job.drive = drive;
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto recording = host::hold({"iptv-record", "start"});
    host::set_unix_time(now + 101);
    ASSERT_TRUE(poll_until(model, [&] { return model.recording() && host::held(recording); }));
    model.begin_storage();
    EXPECT_EQ(model.job_stats().stopping, 1u); // the recording, let go
    for (int i = 0; i < 20; ++i)
        EXPECT_FALSE(model.poll_storage());
    host::release(recording);
    ASSERT_TRUE(soon([&] { return model.poll_storage(); }));
    EXPECT_TRUE(model.close_for_storage());
    ptv::ProgrammeJobs jobs;
    ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
    ASSERT_EQ(jobs.list().size(), 1u);
    EXPECT_EQ(jobs.list()[0].state, 3); // it was stopped, and its end written down
}

// S3: Back after a backup stopped a recording: it records on, into a new file.
TEST_F(UiRetired, StorageGivenUpRestartsTheRecordingItStopped)
{
    const auto drive = usb_drive();
    small_lists();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto first = host::hold({"iptv-record", "start"});
    host::set_unix_time(now + 101);
    ASSERT_TRUE(poll_until(model, [&] { return model.recording() && host::held(first); }));
    model.begin_storage();
    EXPECT_FALSE(model.poll_storage());
    model.cancel_storage();
    host::release(first);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    const auto second = host::hold({"iptv-record", "start"});
    host::set_unix_time(now + 102);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(second); }));
    EXPECT_TRUE(model.recording());
    EXPECT_EQ(programme_state(model), 1); // running again, not failed
    EXPECT_EQ(threads_named("iptv-record"), 2);
    model.cancel_programme_job(model.programme_jobs().front().id);
    host::release(second);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    host::set_unix_time(now + 103);
    ASSERT_TRUE(poll_until(model, [&] { return !model.recording(); }));
    model.close();
}

// Back once the programme has ended: the recording keeps its result, and is not restarted.
TEST_F(UiRetired, StorageGivenUpAfterTheProgrammeEndedKeepsTheRecording)
{
    const auto drive = usb_drive();
    small_lists();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 10);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto first = host::hold({"iptv-record", "start"});
    host::set_unix_time(now + 101);
    ASSERT_TRUE(poll_until(model, [&] { return model.recording() && host::held(first); }));
    model.begin_storage();
    EXPECT_FALSE(model.poll_storage());
    host::set_unix_time(now + 120); // over
    model.cancel_storage();
    host::release(first);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    host::set_unix_time(now + 121);
    ASSERT_TRUE(poll_until(model, [&] { return !model.recording(); }));
    EXPECT_EQ(threads_named("iptv-record"), 1);
    ASSERT_EQ(model.programme_jobs().size(), 1u);
    EXPECT_EQ(model.programme_jobs()[0].state, 3);
    EXPECT_NE(model.programme_jobs()[0].result, "Missed while the app was closed");
    model.close();
}

// A removal still waiting for a job with its files is not left behind by a backup.
TEST_F(UiRetired, StorageWaitsForAQueuedRemoval)
{
    small_lists();
    many_films(20, second);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    std::ofstream(dir + "/prosperotv-source-6.sqlite3.bak") << "old";
    ASSERT_TRUE(model.remove_source(6));
    model.begin_storage();
    EXPECT_FALSE(model.poll_storage());
    const auto left = [&]
    {
        unsigned count = 0;
        for (const auto &entry : std::filesystem::directory_iterator(dir))
            count += entry.path().filename().string().starts_with("prosperotv-source-6") ? 1 : 0;
        return count;
    };
    EXPECT_GT(left(), 0u);
    host::release_workers();
    const auto until = Clock::now() + std::chrono::seconds(10);
    while (!model.poll_storage() && Clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ASSERT_FALSE(model.removing_files());
    EXPECT_EQ(left(), 0u); // gone before the USB work may start
    EXPECT_TRUE(model.close_for_storage());
}

// A recording that comes due while a backup or restore waits for a job does not start; given
// up, the storage lets it start.
TEST_F(UiRetired, ARecordingDueDuringTheStorageWaitWaitsForIt)
{
    const auto drive = usb_drive();
    small_lists();
    save_lists();
    std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
    host::set_network(true, dir + "/stream.ts");
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_storage();
    host::set_unix_time(now + 101);
    for (int i = 0; i < 50; ++i)
    {
        model.poll_programme_jobs();
        EXPECT_FALSE(model.poll_storage());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(threads_named("iptv-record"), 0); // queued at most, held back
    model.cancel_storage();
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("iptv-record") == 1; }));
    EXPECT_TRUE(model.recording());
    model.close();
    EXPECT_TRUE(settled(model));
}

// Nor is another source's list read for one while it waits: a restore may be replacing it.
TEST_F(UiRetired, AnotherSourcesListIsNotReadDuringTheStorageWait)
{
    small_lists();
    save_lists();
    const auto live =
        iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Other one\nhttps://stream.invalid/6.ts\n",
                               iptv::XtreamSourceId(second));
    ASSERT_EQ(
        iptv::SaveCatalog(ptv::SourcePaths::of(dir, 6, iptv::SourceKind::Xtream).catalog, live),
        iptv::StoreStatus::ok);
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    {
        ptv::ProgrammeJobs jobs;
        ASSERT_TRUE(jobs.open(dir + "/prosperotv-programmes.sqlite3"));
        ptv::ProgrammeJob job;
        job.source = 6;
        job.channel = live[0].id;
        job.title = "Programme";
        job.start = static_cast<std::int64_t>(now) + 100;
        job.end = job.start + 600;
        job.recording = true;
        job.drive = usb_drive();
        ASSERT_TRUE(jobs.save(job));
    }
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_storage();
    host::set_unix_time(now + 101);
    for (int i = 0; i < 50; ++i)
    {
        model.poll_programme_jobs();
        EXPECT_FALSE(model.poll_storage());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(threads_named("ptv-programmes"), 0);
    model.cancel_storage();
    host::release(saving);
    EXPECT_TRUE(poll_until(model, [&] { return threads_named("ptv-programmes") == 1; }));
    model.close();
    EXPECT_TRUE(settled(model));
}

// ---- review fixes ----

namespace review
{
bool noticed(ptv::Model &model, ptv::NoticeCode code)
{
    bool seen = false;
    for (const auto &notice : model.take_notices())
        seen |= notice.code == code;
    return seen;
}
bool exec(const std::string &file, const char *sql)
{
    sqlite3 *db = nullptr;
    const bool ok =
        sqlite3_open_v2(file.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK &&
        sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    sqlite3_close(db);
    return ok;
}
} // namespace review

// M2: a namespace root ("") stays "": the scan answers for it, and nothing asks again.
TEST_F(UiRetired, AScanOfTheNamespaceRootAnswersForIt)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto scans = threads_named("ptv-usb");
    const auto scan = model.scan_usb("");
    ASSERT_TRUE(poll_until(model, [&] { return model.usb_scanned(scan); }));
    EXPECT_EQ(model.usb_scanned_root(), "");
    EXPECT_EQ(model.scan_usb(""), scan + 1); // asked again: a new scan, of the same root
    ASSERT_TRUE(poll_until(model, [&] { return model.usb_scanned(scan + 1); }));
    polls(model);
    EXPECT_EQ(threads_named("ptv-usb"), scans + 2); // and no more
    model.close();
}

// M3: a scan cut short by close() is no answer: it is asked again, and finds the drive.
TEST_F(UiRetired, AScanCutShortByCloseIsAskedAgain)
{
    small_lists();
    const auto drive = usb_drive();
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto read = host::hold({"ptv-usb", "read.open"});
    const auto scan = model.scan_usb();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    model.close(); // cancels it
    host::release(read);
    ASSERT_TRUE(soon(
        [&]
        {
            model.poll_programme_jobs(); // as the OSD does
            return model.usb_scanned(scan);
        }));
    EXPECT_EQ(model.usb_drives(), std::vector<std::string>{drive});
    EXPECT_EQ(threads_named("ptv-usb"), 2);
    EXPECT_TRUE(settled(model));
}

// S3: a drive that never answers is let go after 10 s and taken as unavailable.
TEST_F(UiRetired, AHungScanIsLetGoAndTakenAsNoDrive)
{
    small_lists();
    (void)usb_drive();
    host::set_monotonic_us(1000000);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto read = host::hold({"ptv-usb", "read.open"});
    const auto scan = model.scan_usb();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    host::set_monotonic_us(10900000);
    polls(model);
    EXPECT_FALSE(model.usb_scanned(scan));
    host::set_monotonic_us(11100000);
    model.poll();
    EXPECT_TRUE(model.usb_scanned(scan));
    EXPECT_TRUE(model.usb_drives().empty());
    EXPECT_FALSE(model.usb_scanning());
    host::release(read);
    model.close();
    EXPECT_TRUE(settled(model));
    host::set_monotonic_us(0);
}

// S4: Record pressed twice before the drives are known takes it back: nothing is scheduled.
TEST_F(UiRetired, RecordPressedTwiceBeforeTheScanAnswersSchedulesNothing)
{
    small_lists();
    guide_reply();
    (void)usb_drive();
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && model.guide().count() == 1u; }));
    const auto read = host::hold({"ptv-usb", "read.open"});
    const auto channel = std::string(model.channel(0).id);
    model.toggle_recording(channel);
    model.toggle_recording(channel);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    host::release(read);
    ASSERT_TRUE(poll_until(model, [&] { return !model.usb_scanning(); }));
    polls(model);
    EXPECT_TRUE(model.programme_jobs().empty());
    model.close();
}

// What waited for a scan is dropped by close(): nothing is scheduled or imported in playback.
TEST_F(UiRetired, WhatWaitsForAScanIsDroppedByClose)
{
    small_lists();
    guide_reply();
    const auto drive = usb_drive();
    std::ofstream(drive + "/list.m3u") << "#EXTM3U\n#EXTINF:-1,Usb one\nhttps://usb.invalid/1.ts\n";
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && model.guide().count() == 1u; }));
    const auto sources = model.saved_sources().size();
    const auto read = host::hold({"ptv-usb", "read.open"});
    model.toggle_recording(std::string(model.channel(0).id));
    EXPECT_TRUE(model.import_usb_playlist("/mnt/usb0/list.m3u"));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    model.close();
    host::release(read);
    ASSERT_TRUE(poll_until(model, [&] { return !model.usb_scanning(); }));
    polls(model);
    EXPECT_TRUE(model.programme_jobs().empty());
    EXPECT_EQ(model.saved_sources().size(), sources);
    EXPECT_TRUE(settled(model));
}

// A drive that does not answer is asked for again, with no second scan while the first is
// alive, until it answers: the recording then starts.
TEST_F(UiRetired, ARecordingWaitsForASlowDrive)
{
    const auto drive = usb_drive();
    small_lists();
    std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
    host::set_network(true, dir + "/stream.ts");
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    host::set_monotonic_us(1000000);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto scans = threads_named("ptv-usb");
    const auto read = host::hold({"ptv-usb", "read.open"});
    host::set_unix_time(now + 75);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    host::set_monotonic_us(12000000); // let go: no drive known
    polls(model);
    EXPECT_FALSE(model.usb_scanning());
    for (std::uint64_t at = now + 100; at < now + 120; at += 2)
    {
        host::set_unix_time(at);
        polls(model, 3);
        EXPECT_FALSE(model.recording()) << at - now;
        ASSERT_EQ(model.programme_jobs().size(), 1u);
        EXPECT_EQ(model.programme_jobs()[0].state, 0) << at - now; // not failed
    }
    EXPECT_EQ(threads_named("ptv-usb"), scans + 1); // none while it is alive
    host::release(read);
    for (std::uint64_t at = now + 120; at < now + 125 && !model.recording(); ++at)
    {
        host::set_unix_time(at);
        polls(model, 10);
    }
    EXPECT_TRUE(model.recording());
    EXPECT_EQ(threads_named("ptv-usb"), scans + 2);
    model.close();
    EXPECT_TRUE(settled(model));
    host::set_monotonic_us(0);
}

// One that never answers fails the recording only once the start is kUsbLate behind; a backup
// does not wait for its scan.
TEST_F(UiRetired, ADriveThatNeverAnswersFailsTheRecordingLateAndDoesNotHoldABackup)
{
    const auto drive = usb_drive();
    small_lists();
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    host::set_monotonic_us(1000000);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto read = host::hold({"ptv-usb", "read.open"});
    host::set_unix_time(now + 75);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    host::set_monotonic_us(12000000);
    for (std::uint64_t at = now + 100; at < now + 129; at += 4)
    {
        host::set_unix_time(at);
        polls(model, 3);
    }
    EXPECT_EQ(model.programme_jobs()[0].state, 0);
    host::set_unix_time(now + 131);
    polls(model, 5);
    host::set_unix_time(now + 132);
    polls(model, 5);
    EXPECT_EQ(model.programme_jobs()[0].state, 3);
    EXPECT_EQ(model.programme_jobs()[0].result, "The selected USB drive is unavailable");
    model.begin_storage();
    EXPECT_TRUE(soon([&] { return model.poll_storage(); })); // the scan still hangs
    model.cancel_storage();
    host::release(read);
    model.close();
    EXPECT_TRUE(settled(model));
    host::set_monotonic_us(0);
}

// A saved guide's read that cannot start is asked for three times, backing off, then given up.
TEST_F(UiRetired, AGuideReadThatCannotStartIsAskedThreeTimes)
{
    small_lists();
    guide_reply();
    {
        ptv::Model saved(dir);
        ASSERT_TRUE(saved.open());
        ASSERT_TRUE(saved_guide(saved));
        saved.close();
        ASSERT_TRUE(settled(saved));
    }
    const auto reads = threads_named("ptv-guide-load");
    std::uint64_t clock = 1000000;
    host::set_monotonic_us(clock);
    const auto download = host::hold({"iptv-guide", "start"}); // the read alone
    host::fail_next_thread_start("ptv-guide-load");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    polls(model);
    for (const std::uint64_t wait : {1000000u, 2000000u, 4000000u})
    {
        host::fail_next_thread_start("ptv-guide-load");
        host::set_monotonic_us(clock += wait - 100000);
        polls(model);
        EXPECT_EQ(model.guide().count(), 0u);
        host::set_monotonic_us(clock += 200000);
        polls(model);
    }
    EXPECT_EQ(model.guide_status(), "Couldn't read the saved programs."); // not a download
    host::fail_next_thread_start({});
    host::set_monotonic_us(clock += 20000000);
    polls(model);
    EXPECT_EQ(threads_named("ptv-guide-load"), reads); // not asked again
    host::release(download);
    model.close();
    EXPECT_TRUE(settled(model));
    host::set_monotonic_us(0);
}

// S5: a recording's drives are looked for before it is due, so it starts on time.
TEST_F(UiRetired, ARecordingsDrivesAreLookedForBeforeItIsDue)
{
    const auto drive = usb_drive();
    small_lists();
    std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
    host::set_network(true, dir + "/stream.ts");
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto scans = threads_named("ptv-usb");
    host::set_unix_time(now + 60);
    polls(model);
    EXPECT_EQ(threads_named("ptv-usb"), scans); // not yet
    host::set_unix_time(now + 75);
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("ptv-usb") == scans + 1; }));
    ASSERT_TRUE(poll_until(model, [&] { return !model.usb_scanning(); }));
    host::set_unix_time(now + 100);
    model.poll_programme_jobs();
    EXPECT_TRUE(model.recording()); // at once, on the scan made 25 s before
    EXPECT_EQ(threads_named("ptv-usb"), scans + 1);
    model.close();
    EXPECT_TRUE(settled(model));
}

// S1: a guide read and the counts cut short by close() are read again, not taken as final.
TEST_F(UiRetired, ReadsCutShortByCloseAreReadAgain)
{
    small_lists();
    guide_reply();
    save_lists();
    {
        ptv::Model saved(dir);
        ASSERT_TRUE(saved.open());
        ASSERT_TRUE(poll_until(saved, [&] { return idle(saved) && saved.guide().count() == 1u; }));
        saved.close();
        ASSERT_TRUE(settled(saved));
    }
    const auto guide = host::hold({"ptv-guide-load", "read.open"});
    const auto films = host::hold({"ptv-counts", "read.open"});
    const auto shows = host::hold({"ptv-counts", "read.open"});
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(
        model, [&] { return host::held(guide) && host::held(films) && host::held(shows); }));
    model.close(); // interrupts all three
    host::release(guide);
    host::release(films);
    host::release(shows);
    ASSERT_TRUE(settled(model));
    const auto downloads = threads_named("iptv-guide");
    ASSERT_TRUE(model.open()); // back from playback: nothing is read again but these
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.guide().count(), 1u);
    EXPECT_EQ(model.counts().movies, 2u);
    EXPECT_EQ(model.counts().shows, 1u);
    EXPECT_EQ(threads_named("iptv-guide"), downloads); // read from its file, not downloaded
    model.close();
}

// The channel history is written only when the channel set changed, not on every refresh.
TEST_F(UiRetired, TheChannelHistoryIsWrittenOnlyWhenTheChannelsChange)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.refresh(); // the downloaded list: its ids are the provider's
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto rows = disk::rows(dir + "/prosperotv-library.sqlite3", "channel_history");
    std::vector<std::string> stalls;
    ptv::jobs::watch_known_stalls(&stalls);
    model.refresh(); // the same one channel
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(std::count(stalls.begin(), stalls.end(), "observe_channels"), 0);
    response("get_live_streams",
             R"([{"stream_id":1,"name":"Channel one"},{"stream_id":2,"name":"Channel two"}])");
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && model.channel_count() == 2u; }));
    ptv::jobs::watch_known_stalls(nullptr);
    EXPECT_EQ(std::count(stalls.begin(), stalls.end(), "observe_channels"), 1);
    EXPECT_EQ(disk::rows(dir + "/prosperotv-library.sqlite3", "channel_history"), rows + 1);
    model.close();
}

// A long channel list: one frame says "Saving the channel list…" before it is written.
TEST_F(UiRetired, ALongChannelListSaysSavingBeforeItsHistoryIsWritten)
{
    small_lists();
    std::string text = "#EXTM3U\n";
    for (int i = 0; i < 20001; ++i)
        text += "#EXTINF:-1,Channel " + std::to_string(i) + "\nhttps://stream.invalid/" +
                std::to_string(i) + ".ts\n";
    ASSERT_EQ(iptv::SaveCatalog(ptv::SourcePaths::of(dir, 3, iptv::SourceKind::Xtream).catalog,
                                iptv::ParseExtendedM3u(text, iptv::XtreamSourceId(account))),
              iptv::StoreStatus::ok);
    const auto library = dir + "/prosperotv-library.sqlite3";
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(review::noticed(model, ptv::NoticeCode::saving_channel_list));
    EXPECT_EQ(disk::rows(library, "channel_history"), 0); // not before that frame
    model.poll();
    EXPECT_EQ(disk::rows(library, "channel_history"), 20001);
    model.close();
}

// Fail closed: a category read that errors for a source read for the first time locks every
// category, says so once, and unlocks once a read succeeds.
TEST_F(UiRetired, AFailedFirstCategoryReadKeepsEveryCategoryLocked)
{
    small_lists();
    {
        ptv::Parental parental;
        ASSERT_TRUE(parental.load(dir + "/prosperotv-parental-v1.txt"));
        ASSERT_TRUE(parental.set_pin("836295")); // on, and locked
    }
    ASSERT_EQ(iptv::SaveCatalog(ptv::SourcePaths::of(dir, 6, iptv::SourceKind::Xtream).catalog,
                                iptv::ParseExtendedM3u(
                                    "#EXTM3U\n#EXTINF:-1 group-title=\"Grown ups\",Late one\n"
                                    "https://stream.invalid/6a.ts\n#EXTINF:-1 group-title=\"News\","
                                    "News one\nhttps://stream.invalid/6b.ts\n",
                                    iptv::XtreamSourceId(second))),
              iptv::StoreStatus::ok);
    const auto file = dir + "/prosperotv-library.sqlite3";
    host::set_monotonic_us(1000000);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(file));
        ASSERT_TRUE(library.set_category_rule(model.saved_source(6)->fingerprint, "Grown ups", 1));
    }
    (void)model.take_notices();
    ASSERT_TRUE(review::exec(file, "ALTER TABLE category_rules RENAME TO kept_rules"));
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && model.channel_count() == 2u; }));
    EXPECT_EQ(model.visible_count(), 0u); // every category locked
    EXPECT_FALSE(model.content_allowed(model.channel(1)));
    EXPECT_TRUE(review::noticed(model, ptv::NoticeCode::categories_locked));
    host::set_monotonic_us(2100000);
    polls(model);
    EXPECT_EQ(model.visible_count(), 0u);
    EXPECT_FALSE(review::noticed(model, ptv::NoticeCode::categories_locked)); // said once
    ASSERT_TRUE(review::exec(file, "ALTER TABLE kept_rules RENAME TO category_rules"));
    host::set_monotonic_us(3200000);
    polls(model);
    EXPECT_EQ(model.visible_count(), 1u); // the news; the rule still locks the other
    EXPECT_FALSE(model.content_allowed(model.channel(0)));
    model.close();
    host::set_monotonic_us(0);
}

// S2: a backup that did not wait is refused, and says so.
TEST_F(UiRetired, StorageIsRefusedBeforeItWaited)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_FALSE(model.close_for_storage()); // never begun
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    model.begin_storage();
    EXPECT_FALSE(model.close_for_storage()); // still alive
    host::release(saving);
    ASSERT_TRUE(soon([&] { return model.poll_storage(); }));
    EXPECT_TRUE(model.close_for_storage());
}

// P-M1: a recording asked for while playing (the menu closed) runs at once.
TEST_F(UiRetired, ARecordingStartedWhilePlayingRuns)
{
    const auto drive = usb_drive();
    small_lists();
    std::ofstream(dir + "/stream.ts") << std::string(188 * 400, 'G');
    host::set_network(true, dir + "/stream.ts");
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close(); // the player
    host::set_unix_time(now + 101);
    // As the OSD does; the drive is looked for on the USB thread first.
    ASSERT_TRUE(soon(
        [&]
        {
            model.poll_programme_jobs();
            return model.recording();
        }));
    EXPECT_EQ(programme_state(model), 1);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; })); // the stream's end
    host::set_unix_time(now + 102);
    model.poll_programme_jobs();
    EXPECT_FALSE(model.recording());
    EXPECT_EQ(programme_state(model), 2) << "recorded and saved";
    std::size_t bytes = 0;
    for (const auto &entry : std::filesystem::directory_iterator(drive))
        bytes += entry.file_size();
    EXPECT_EQ(bytes, 188u * 400u);
}

// Closed, a list asked for waits for the next open; a recording does not (above).
TEST_F(UiRetired, NothingButWhatRunsOnIsLetInWhileClosed)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close();
    const auto before = threads_named("ptv-vod");
    model.vod().select(ptv::VodKind::movies);
    polls(model); // polled while closed, it still waits
    EXPECT_EQ(threads_named("ptv-vod"), before);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("ptv-vod") > before; }));
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.close();
}

// M1, S1: a source check let go holds a decoder and the connection until it ends. The player
// waits for it, a preview does not start, and a recording starts only after it.
TEST_F(UiRetired, ASourceCheckLetGoIsWaitedForByThePlayerAndARecording)
{
    static std::mutex mutex;
    static std::vector<std::string> lines;
    lines.clear();
    const auto drive = usb_drive();
    small_lists();
    host::set_preview(true);
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    host::set_unix_time(now);
    schedule_recording(drive, now, 100, 600);
    ptv::Model model(dir);
    model.set_usb_root(dir + "/mnt");
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-check", host::HoldAt::start);
    model.toggle_source_check();
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(model.source_check_alive());
    EXPECT_FALSE(model.releasing());
    host::set_unix_time(now + 101); // due: the check is let go, the recording waits for it
    polls(model);
    EXPECT_FALSE(model.checking_source());
    EXPECT_TRUE(model.releasing());
    EXPECT_TRUE(model.source_check_alive());
    EXPECT_EQ(threads_named("iptv-record"), 0);
    model.close();
    ptv::diag::set_log(
        [](const char *line)
        {
            const std::lock_guard lock(mutex);
            lines.emplace_back(line);
        });
    EXPECT_FALSE(model.settle_for_player(50));
    ptv::diag::set_log(nullptr);
    {
        const std::lock_guard lock(mutex);
        ASSERT_FALSE(lines.empty());
        EXPECT_TRUE(lines.front().starts_with("[stall] [jobs] player start: ")) << lines.front();
        EXPECT_NE(lines.front().find("ptv-check"), std::string::npos) << lines.front();
    }
    EXPECT_EQ(threads_named("iptv-record"), 0);
    host::release_workers();
    EXPECT_TRUE(model.settle_for_player(10000));
    EXPECT_FALSE(model.releasing());
    const auto recording = host::hold({"iptv-record", "start"});
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return host::held(recording); }));
    EXPECT_EQ(threads_named("iptv-record"), 1);
    model.cancel_programme_job(model.programme_jobs().front().id);
    host::release(recording);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    host::set_unix_time(now + 102);
    ASSERT_TRUE(poll_until(model, [&] { return !model.recording(); }));
    host::set_preview(false);
    model.close();
}

// 1h: a preview's decoder let go as the menu closed holds the player back. Past the budget, a
// decoder that would not open is not blamed on the address while that one is still open.
TEST_F(UiRetired, APreviewDecoderStillOpenEndsTheAttempt)
{
    using Retry = ptv::Model::DecoderRetry;
    static std::mutex mutex;
    static std::vector<std::string> lines;
    lines.clear();
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    const auto start = host::hold({"ptv-preview", "start"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(start); }));
    preview.clear();
    model.close();
    EXPECT_EQ(model.retry_decoder_open(true), Retry::none); // before the player start
    ptv::diag::set_log(
        [](const char *line)
        {
            const std::lock_guard lock(mutex);
            lines.emplace_back(line);
        });
    EXPECT_FALSE(model.settle_for_player(50));
    (void)model.take_notices();
    EXPECT_EQ(model.retry_decoder_open(false), Retry::none); // another failure: the next address
    const auto from = Clock::now();
    EXPECT_EQ(model.retry_decoder_open(true), Retry::stuck);
    EXPECT_GE(Clock::now() - from, std::chrono::milliseconds(250)); // still open: all of it
    EXPECT_EQ(model.retry_decoder_open(true), Retry::none);         // once
    ptv::diag::set_log(nullptr);
    const auto notices = model.take_notices();
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].code, ptv::NoticeCode::picture_closing);
    {
        const std::lock_guard lock(mutex);
        EXPECT_EQ(lines.size(), 2u);
        lines.resize(2); // an ASSERT here would leave the preview held, and the model waiting
        EXPECT_TRUE(lines[0].starts_with("[stall] [jobs] player start: ")) << lines[0];
        EXPECT_NE(lines[0].find("ptv-preview"), std::string::npos) << lines[0];
        EXPECT_TRUE(lines[1].starts_with("[stall] [jobs] decoder retry: ")) << lines[1];
        EXPECT_NE(lines[1].find("decoders alive 1 (ptv-preview): the attempt ends"),
                  std::string::npos)
            << lines[1];
    }
    EXPECT_TRUE(host::held(start));
    host::release(start);
    EXPECT_TRUE(model.settle_for_player(10000));
    EXPECT_EQ(model.jobs().alive_with(&ptv::jobs::ClassInfo::decoder), 0u);
    EXPECT_EQ(model.retry_decoder_open(true), Retry::none); // none was left
    host::set_preview(false);
}

// The retry waits only as long as the decoder stays open, and tries the address again.
TEST_F(UiRetired, TheDecoderRetryEndsOnceThePreviewHasLetGo)
{
    using Retry = ptv::Model::DecoderRetry;
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    const auto start = host::hold({"ptv-preview", "start"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(start); }));
    model.close();
    EXPECT_FALSE(model.settle_for_player(20));
    // Released from the retry's first settle, which cancels the preview's requests again.
    host::on_next_cancel([start] { host::release(start); });
    EXPECT_EQ(model.retry_decoder_open(true), Retry::again);
    EXPECT_EQ(model.jobs().alive_with(&ptv::jobs::ClassInfo::decoder), 0u);
    EXPECT_FALSE(host::held(start));
    preview.clear();
    host::set_preview(false);
}

// A decoder that ended before the address failed: the address failed on its own.
TEST_F(UiRetired, NoDecoderRetryOnceTheLeftDecoderHasEnded)
{
    using Retry = ptv::Model::DecoderRetry;
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    const auto start = host::hold({"ptv-preview", "start"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(start); }));
    model.close();
    EXPECT_FALSE(model.settle_for_player(20));
    host::release(start);
    ASSERT_TRUE(poll_until(
        model, [&] { return model.jobs().alive_with(&ptv::jobs::ClassInfo::decoder) == 0; }));
    (void)model.take_notices();
    EXPECT_EQ(model.retry_decoder_open(true), Retry::none);
    EXPECT_TRUE(model.take_notices().empty());
    preview.clear();
    host::set_preview(false);
}

// 1h, M1: a preview cleared stays tracked until it has ended; another one, a tile's included,
// waits for its decoder, and neither gives up meanwhile.
TEST_F(UiRetired, APreviewWaitsForTheDecoderOfOneLetGo)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto upload = [](std::uint32_t, const ptv::ImagePixels &) { return 1u; };
    ptv::LivePreview main, tile;
    main.configure(upload, [](std::uint32_t) {}, false, {}, &model.jobs());
    tile.configure(upload, [](std::uint32_t) {}, true, {}, &model.jobs());
    const auto start = host::hold({"ptv-preview", "start"});
    ptv::PlayRequest one;
    one.channel_id = "one";
    one.urls = {"https://stream.invalid/1.ts"};
    auto two = one;
    two.channel_id = "two";
    main.update(one, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(start); }));
    main.clear();
    const auto decoders = [&]
    {
        const auto view = model.jobs().view();
        return view.running(ptv::jobs::JobClass::preview) +
               view.stopping(ptv::jobs::JobClass::preview);
    };
    for (int i = 0; i < 5; ++i)
    {
        model.poll();
        tile.update(two, 0.0f);
        main.update(std::nullopt, 0.0f);
    }
    EXPECT_FALSE(tile.running());
    EXPECT_FALSE(tile.finished()); // waiting, not "could not open"
    EXPECT_EQ(decoders(), 1u);
    host::release(start);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               tile.update(two, 0.0f);
                               main.update(std::nullopt, 0.0f);
                               EXPECT_LE(decoders(), 1u);
                               EXPECT_LE(host::preview_starts(), host::preview_stops() + 1u);
                               return tile.running();
                           }));
    EXPECT_EQ(decoders(), 1u);
    tile.clear();
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; }));
    EXPECT_EQ(host::preview_starts(), host::preview_stops());
    host::set_preview(false);
    model.close();
}

// 1h, N1: a preview not let in while the model is closed waits, and starts once it is open.
TEST_F(UiRetired, APreviewRefusedWhileClosedStartsOnceOpen)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    model.close();
    for (int i = 0; i < 5; ++i)
        preview.update(request, 1.2f);
    EXPECT_FALSE(preview.running());
    EXPECT_FALSE(preview.finished()); // waiting, not "could not open"
    EXPECT_EQ(threads_named("ptv-preview"), 0);
    ASSERT_TRUE(model.open());
    preview.update(request, 0.0f);
    EXPECT_TRUE(preview.running());
    preview.clear();
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; }));
    host::set_preview(false);
    model.close();
}

// 1h, S5: a source check waits for a preview's decoder, one let go included.
TEST_F(UiRetired, ASourceCheckWaitsForAPreviewLetGo)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    const auto start = host::hold({"ptv-preview", "start"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(start); }));
    preview.clear(); // as the Sources screen does before its check
    model.toggle_source_check();
    ASSERT_TRUE(model.checking_source());
    polls(model);
    EXPECT_EQ(threads_named("ptv-check"), 0);
    host::release(start);
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("ptv-check") == 1; }));
    EXPECT_EQ(model.jobs().view().stopping(ptv::jobs::JobClass::preview), 0u);
    model.cancel_source_check();
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; }));
    host::set_preview(false);
    model.close();
}

// 1h, S4: a preview or picture let go holds neither the network turn nor big results, so a
// refresh does not wait for it.
TEST_F(UiRetired, ARefreshDoesNotWaitForAPreviewOrPictureLetGo)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::LivePreview preview;
    preview.configure([](std::uint32_t, const ptv::ImagePixels &) { return 1u; },
                      [](std::uint32_t) {}, false, {}, &model.jobs());
    ptv::ArtService cache;
    cache.resume([](const ptv::ImagePixels &) { return 1u; }, [](std::uint32_t) {}, &model.jobs());
    const std::string url = "https://logos.invalid/held.png";
    reply(url, "not a picture");
    const auto previewing = host::hold({"ptv-preview", "start"});
    const auto fetching = host::hold({"ptv-art", "start"});
    ptv::PlayRequest request;
    request.channel_id = "one";
    request.urls = {"https://stream.invalid/1.ts"};
    preview.update(request, 1.2f);
    cache.want_each({url});
    ASSERT_TRUE(poll_until(model, [&] { return host::held(previewing) && host::held(fetching); }));
    preview.clear();
    cache.clear();
    EXPECT_EQ(model.job_stats().stopping, 2u);
    const auto catalog = host::hold({"iptv-catalog", "start"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(catalog); }));
    EXPECT_TRUE(host::held(previewing));
    EXPECT_TRUE(host::held(fetching));
    host::release(previewing);
    host::release(fetching);
    host::release(catalog);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               cache.want_each({});
                               return !model.refreshing() && model.job_stats().alive == 0;
                           }));
    host::set_preview(false);
    model.close();
}

// 1h, O2/O3: a fetch let go as its picture scrolled away, cut by close(), or not let in is not
// counted as tried: the picture is fetched again as soon as it can be.
TEST_F(UiRetired, APictureNotFetchedIsFetchedAgainAtOnce)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const std::string url = "https://logos.invalid/held.png";
    reply(url, "not a picture");
    ptv::ArtService cache;
    cache.resume([](const ptv::ImagePixels &) { return 1u; }, [](std::uint32_t) {}, &model.jobs());
    const auto fetches = [] { return threads_named("ptv-art"); };
    // Scrolled away, then back: the one let go is not waited for.
    const auto first = host::hold({"ptv-art", "start"});
    cache.want_each({url});
    ASSERT_TRUE(poll_until(model, [&] { return host::held(first); }));
    cache.want_each({});
    auto held = host::hold({"ptv-art", "start"});
    cache.want_each({url});
    EXPECT_EQ(fetches(), 2);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    host::release(first);
    // Cut by close().
    model.close();
    host::release(held);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               cache.want_each({url});
                               return model.job_stats().alive == 0;
                           }));
    EXPECT_EQ(fetches(), 2); // closed: not let in
    ASSERT_TRUE(model.open());
    held = host::hold({"ptv-art", "start"});
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               cache.want_each({url});
                               return host::held(held);
                           }));
    EXPECT_EQ(fetches(), 3);
    host::release(held);
    ASSERT_TRUE(poll_until(model,
                           [&]
                           {
                               cache.want_each({url});
                               return model.job_stats().alive == 0;
                           }));
    // Tried: not again for a while.
    cache.want_each({url});
    polls(model);
    EXPECT_EQ(fetches(), 3);
    model.close();
}

// 3m: the art service lets its jobs go and never waits for one, from want() to teardown.
TEST_F(UiRetired, ArtNeverJoinsOnTheUiThread)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const std::string one = "https://logos.invalid/one.png", two = "https://logos.invalid/two.png";
    reply(one, "not a picture");
    reply(two, "not a picture");
    {
        ptv::ArtService art;
        const auto resume = [&] {
            art.resume([](const ptv::ImagePixels &) { return 1u; }, [](std::uint32_t) {},
                       &model.jobs());
        };
        resume();
        const auto held = host::hold({"ptv-art", "network.transfer"});
        art.want_each({one, two});
        ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
        art.want_each({two});
        art.suspend();
        resume();
        art.want_each({one});
        art.clear();
        art.suspend();
        host::release(held);
    }
    ASSERT_TRUE(poll_until(model, [&] { return model.job_stats().alive == 0; }));
    model.close();
}

// 3m: art jobs let go at the player's start reserve their download, decode and output; the
// player waits for them only while the heap is short and ending them would make the room.
TEST_F(UiRetired, PlayerStartWithArtJobsInFlight)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::ArtService art;
    art.resume([](const ptv::ImagePixels &) { return 1u; }, [](std::uint32_t) {}, &model.jobs());
    std::vector<ptv::ArtWant> wants;
    std::vector<unsigned> holds;
    for (int i = 0; i < 3; ++i)
    {
        wants.emplace_back("https://logos.invalid/" + std::to_string(i) + ".png");
        reply(wants.back().url, "\xff\xd8\xff" + std::string(64 * 1024, 'x')); // a JPEG's start
        holds.push_back(host::hold({"ptv-art", "decode"}));
    }
    art.want_each(wants);
    ASSERT_TRUE(poll_until(model,
                           [&] {
                               return std::all_of(holds.begin(), holds.end(),
                                                  [](unsigned h) { return host::held(h); });
                           }));
    EXPECT_EQ(art.bytes(), 3 * ptv::ArtService::kJobReserveBytes); // reserved at their start
    art.suspend();                                                 // the App goes
    model.close();
    EXPECT_EQ(model.job_stats().stopping, 3u);
    constexpr std::size_t kGiB = 1024u * 1024u * 1024u, kMiB = 1024u * 1024u;
    EXPECT_EQ(model.jobs().reserved_bytes(), 3 * ptv::ArtService::kJobReserveBytes);
    const auto quick = [&]
    {
        const auto from = Clock::now();
        const bool ready = model.settle_for_player(2000);
        return ready && Clock::now() - from < std::chrono::milliseconds(500);
    };
    // Short, and ending them would make the room: waited for.
    host::set_heap(kGiB - 350 * kMiB, kGiB);
    EXPECT_FALSE(model.settle_for_player(50));
    // Short by more than they reserved: no use waiting.
    host::set_heap(kGiB - 300 * kMiB, kGiB);
    EXPECT_TRUE(quick());
    host::set_heap(100 * kMiB, kGiB); // room
    EXPECT_TRUE(quick());
    for (const auto h : holds)
        EXPECT_TRUE(host::held(h));
    for (const auto h : holds)
        host::release(h);
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    EXPECT_EQ(art.bytes(), 0u);
}

// 1h, S3: quitting reaches a portal link's request, let go or not, until it has ended.
TEST_F(UiRetired, ShutdownCancelsAPortalLinksRequests)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    ptv::PortalResolveJob link(&model.jobs());
    const auto held = host::hold({"ptv-portal-link", "start"});
    ptv::PortalCredentials credentials;
    credentials.url = "https://portal.invalid/c/";
    credentials.mac = "00:1A:79:00:00:01";
    ASSERT_TRUE(link.start(credentials, "live"));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(held); }));
    const auto before = host::cancels();
    model.close(); // not let go by its owner: close() cancels its requests
    EXPECT_GT(host::cancels(), before);
    const auto closed = host::cancels();
    model.poll();
    EXPECT_GT(host::cancels(), closed); // sent again while it is alive
    host::on_next_cancel([held] { host::release(held); });
    model.shutdown();
    EXPECT_EQ(model.job_stats().alive, 0u);
    EXPECT_TRUE(link.done());
}

TEST_F(UiRetired, ShutdownInterruptsASaveThenWaits)
{
    small_lists();
    save_lists();
    many_films(60000, account);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.vod().select(ptv::VodKind::movies, {}, true);
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return std::filesystem::exists(file + ".new"); }, 60));
    const auto from = Clock::now();
    model.shutdown();
    EXPECT_LT(Clock::now() - from, std::chrono::seconds(2)); // ended early, not saved whole
    EXPECT_EQ(model.job_stats().alive, 0u);
    EXPECT_FALSE(std::filesystem::exists(file + ".new"));
    EXPECT_EQ(titles_in(file), 2u);
}

TEST_F(UiRetired, RemovingASourceDoesNotWaitForItsFiles)
{
    small_lists();
    many_films(20, second);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::saving); // the list's file is queued for
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { ASSERT_TRUE(model.remove_source(6)); }));
    EXPECT_TRUE(model.removing_files());
    polls(model);
    EXPECT_EQ(threads_named("ptv-remove"), 0); // O1: not while a job with its files is alive
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.removing_files(); }));
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        EXPECT_FALSE(entry.path().filename().string().starts_with("prosperotv-source-6"))
            << entry.path();
    model.close();
}

TEST_F(UiRetired, CancellingASourceCheckDoesNotWait)
{
    small_lists();
    host::set_preview(true);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-check", host::HoldAt::start);
    model.toggle_source_check();
    ASSERT_TRUE(model.checking_source());
    ASSERT_TRUE(hold(model));
    EXPECT_TRUE(returns_while_held([&] { model.cancel_source_check(); }));
    EXPECT_FALSE(model.checking_source());
    // The next check waits for the one let go: one probe at a time.
    model.toggle_source_check();
    ASSERT_TRUE(model.checking_source());
    polls(model);
    EXPECT_EQ(threads_named("ptv-check"), 1);
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return threads_named("ptv-check") == 2; }));
    model.cancel_source_check();
    ASSERT_TRUE(soon([&] { return model.job_stats().alive == 0; }));
    host::set_preview(false);
    model.close();
}

// S2: with no thread to be had the download says so, and an ask made meanwhile is not left
// standing in the way of an address check.
TEST_F(UiRetired, ADownloadThatCouldNotStartSaysSoAndLeavesNothingWaiting)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::fail_next_thread_start("iptv-catalog");
    model.refresh();
    // Admitted (at once, or at a poll once the free worker is done) and failed, not yet seen.
    ASSERT_TRUE(model.refresh_running() ||
                poll_until(model, [&] { return model.refresh_running(); }));
    model.refresh(); // asked again before it was seen to fail
    polls(model);
    EXPECT_FALSE(model.refreshing());
    EXPECT_EQ(model.source_title(), "The update could not start");
    EXPECT_EQ(model.channel_count(), 1u);
    host::hold_worker("iptv-probe", host::HoldAt::transfer);
    ASSERT_TRUE(model.check_source_hosts(3));
    EXPECT_TRUE(poll_until(model, [&] { return model.probe_busy(); }, 3));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return !model.probe_busy(); }));
    model.close();
}

TEST_F(UiRetired, AGuideThatCouldNotStartSaysSo)
{
    small_lists();
    guide_reply();
    host::fail_next_thread_start("iptv-guide");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(model.guide().count(), 0u);
    EXPECT_EQ(model.guide_status(), "The guide download could not start.");
    model.close();
}

// S5: a download waits while the free worker frees what the last one left.
TEST_F(UiRetired, ADownloadWaitsForTheFreeWorker)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    const auto freeing = host::hold({"ptv-free", "start"}); // what it leaves is freed there
    host::release(ending);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(freeing); }));
    const auto catalogs = threads_named("iptv-catalog");
    model.refresh();
    polls(model);
    EXPECT_TRUE(model.refreshing());
    EXPECT_FALSE(model.refresh_running());
    EXPECT_EQ(threads_named("iptv-catalog"), catalogs);
    host::release(freeing);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(threads_named("iptv-catalog"), catalogs + 1);
    EXPECT_EQ(model.source_title(), "Up to date");
    model.close();
}

// Guide timing can change while a guide waits to start, not once it has.
TEST_F(UiRetired, GuideTimingIsRefusedOnlyOnceTheGuideStarted)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    model.block_source_check(true); // let go: it keeps the network
    polls(model);
    model.block_source_check(false);
    model.refresh_guide();
    polls(model);
    ASSERT_TRUE(model.guide_refreshing());
    EXPECT_TRUE(model.set_guide_timing(3, 30, 0)); // queued
    host::release_workers(); // every hold: the guide starts at a poll, so the next is in time
    const auto transfer = host::hold({"iptv-guide", "network.transfer"});
    ASSERT_TRUE(poll_until(model, [&] { return host::held(transfer); }));
    EXPECT_FALSE(model.set_guide_timing(3, 60, 0)); // started
    host::release(transfer);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_TRUE(model.set_guide_timing(3, 0, 0));
    model.close();
}

// A guide that waits to start is dropped when On Demand is asked for: none starts for it.
TEST_F(UiRetired, AQueuedGuideIsDroppedForOnDemand)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    model.block_source_check(true);
    polls(model);
    model.block_source_check(false);
    const auto guides = threads_named("iptv-guide");
    model.refresh_guide();
    polls(model);
    ASSERT_TRUE(model.guide_refreshing());
    model.vod().select(ptv::VodKind::movies);
    polls(model);
    EXPECT_FALSE(model.guide_refreshing());
    host::release_workers();
    const auto list = host::hold({"ptv-vod", "network.transfer"});
    ASSERT_TRUE(poll_until(model, [&] { return host::held(list); }));
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    host::release(list);
    ASSERT_TRUE(poll_until(model, [&] { return !model.vod().busy(); }));
    polls(model);
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    model.close();
}

// A guide that waits to start waits on while a list is read, and starts once it is done.
TEST_F(UiRetired, AQueuedGuideWaitsForAListReadThenStarts)
{
    small_lists();
    save_lists();
    guide_reply();
    std::filesystem::remove(guide_file());
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto probe = host::hold({"iptv-probe", "network.transfer"});
    ASSERT_TRUE(model.check_source_hosts(3));
    ASSERT_TRUE(poll_until(model, [&] { return host::held(probe); }));
    model.block_source_check(true);
    polls(model);
    model.block_source_check(false);
    const auto guides = threads_named("iptv-guide");
    model.refresh_guide();
    polls(model);
    ASSERT_TRUE(model.guide_refreshing());
    const auto read = host::hold({"ptv-vod", "start"});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(read); }));
    EXPECT_TRUE(model.vod().busy());
    EXPECT_FALSE(model.vod().requested());
    polls(model);
    EXPECT_TRUE(model.guide_refreshing());
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    host::release(probe); // the network is free; the read still runs
    ASSERT_TRUE(poll_until(model, [&] { return !model.releasing(); }));
    polls(model);
    EXPECT_TRUE(model.guide_refreshing());
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    host::release(read);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(threads_named("iptv-guide"), guides + 1);
    EXPECT_EQ(model.guide().count(), 1u);
    model.close();
}

TEST_F(UiRetired, AReadLetGoLeavesTheQueueForItsFile)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    const auto films = model.vod().cache_file(ptv::VodKind::movies);
    ASSERT_TRUE(model.cache_gate().try_acquire(films));
    model.vod().select(ptv::VodKind::movies);
    EXPECT_FALSE(poll_until(model, [&] { return model.vod().loaded(); }, 1)); // it waits its turn
    model.vod().select(ptv::VodKind::series);
    EXPECT_TRUE(poll_until(model, [&] { return model.vod().loaded(); }, 3));
    EXPECT_EQ(model.vod().catalog().size(), 1u);
    model.cache_gate().release(films);
    model.close();
}

TEST_F(UiRetired, DetailsAndEpisodesGoOnWhileAListIsSaved)
{
    small_lists();
    save_lists();
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=10", R"({"info":{"plot":"More of it"}})");
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_series_info", &info));
    reply(info + "&series_id=20",
          R"({"episodes":{"1":[{"id":"30","episode_num":1,"title":"Part one"}]}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::hold_worker("ptv-vod", host::HoldAt::saving);
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(hold(model));
    ASSERT_TRUE(poll_until(model, [&] { return model.vod().loaded(); })); // the old list
    ASSERT_EQ(model.vod().catalog().size(), 2u);
    const auto id = std::string(model.vod().catalog()[0].id);
    model.vod().request_details(0);
    EXPECT_TRUE(poll_until(model, [&] { return model.vod().details(id).complete; }));
    model.vod().select(ptv::VodKind::episodes, "20");
    EXPECT_TRUE(poll_until(model, [&] { return model.vod().catalog().size() == 1u; }));
    EXPECT_TRUE(host::worker_held()); // all that during one save
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
    EXPECT_EQ(host::most_networks(), 1u);
    // Fetched while the file was in use, written once it was free.
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
    for (int i = 0; i < 20; ++i)
        model.poll();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    model.close();
    iptv::Catalog saved;
    ASSERT_EQ(iptv::LoadCatalog(file, &saved), iptv::StoreStatus::ok);
    EXPECT_EQ(ptv::load_vod_metadata(file, saved)[id].plot, "More of it");
}

TEST_F(UiRetired, AnUpdateIsNamedWhenItKeepsAFormShut)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    host::hold_worker("iptv-catalog", host::HoldAt::start);
    model.refresh();
    ASSERT_TRUE(hold(model));
    for (const bool adding : {true, false})
    {
        (void)model.take_notices();
        if (adding)
            model.add_source(iptv::SourceKind::Xtream);
        else
            model.edit_saved_source(6);
        const auto notices = model.take_notices();
        ASSERT_EQ(notices.size(), 1u) << adding;
        EXPECT_EQ(notices[0].title, "An update is running");
    }
    host::release_workers();
    model.close();
}

TEST_F(UiRetired, SearchDoesNotSayNoMatchesBeforeTheGuideIsRead)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto file = model.guide_path();
    ASSERT_TRUE(model.cache_gate().try_acquire(file));
    model.use_saved_source(6);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    model.use_saved_source(3); // its saved guide is in use
    ASSERT_EQ(model.selected_source_id(), 3);
    model.begin_search();
    model.set_query("nothing has this name");
    ASSERT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
    EXPECT_NE(model.search_empty_text(), "No matches in the available lists.");
    model.cache_gate().release(file);
    ASSERT_TRUE(poll_until(
        model, [&] { return model.search_empty_text() == "No matches in the available lists."; }));
    model.close();
}

// Every worker takes its turn at a file: with the test holding it, none gets through.
TEST_F(UiRetired, EveryWorkerWaitsForItsFile)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    auto &gate = model.cache_gate();
    const auto films = model.vod().cache_file(ptv::VodKind::movies);
    const auto wait = [&](const std::function<bool()> &through, int longest = 150)
    {
        const auto until = Clock::now() + std::chrono::milliseconds(longest);
        while (Clock::now() < until)
        {
            model.poll();
            if (through())
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    };
    const auto written = [](const std::string &file)
    {
        std::error_code error;
        return std::filesystem::last_write_time(file, error);
    };
    // A read of the list.
    ASSERT_TRUE(gate.try_acquire(films));
    model.vod().select(ptv::VodKind::movies);
    EXPECT_TRUE(wait([&] { return model.vod().loaded(); }));
    gate.release(films);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    // A new list: written beside the old one, then put in its place.
    for (const auto &turn : {ptv::CacheGate::staging(films), films})
    {
        const auto before = written(films);
        ASSERT_TRUE(gate.try_acquire(turn));
        model.vod().select(ptv::VodKind::movies, {}, true);
        EXPECT_TRUE(wait([&] { return !model.vod().busy() && !model.vod().requested(); }));
        EXPECT_EQ(written(films), before);
        gate.release(turn);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        EXPECT_NE(written(films), before);
    }
    // One title's details: kept in memory until the file is free.
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    reply(info + "&vod_id=10", R"({"info":{"plot":"More of it"}})");
    ASSERT_TRUE(gate.try_acquire(films));
    const auto before = written(films);
    model.vod().request_details(0);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    EXPECT_EQ(written(films), before);
    gate.release(films);
    ASSERT_TRUE(poll_until(model, [&] { return written(films) != before; }));
    // The guide and the channel list.
    ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &info));
    reply(info, "<tv></tv>");
    for (const bool guide : {true, false})
    {
        const auto file = guide ? model.guide_path() : dir + "/prosperotv-xtream-catalog.sqlite3";
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        const auto old = written(file);
        ASSERT_TRUE(gate.try_acquire(file));
        if (guide)
            model.refresh_guide();
        else
            model.refresh();
        EXPECT_TRUE(wait([&] { return guide ? !model.guide_refreshing() : !model.refreshing(); }))
            << guide;
        EXPECT_EQ(written(file), old) << guide;
        gate.release(file);
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    }
    // The search of the other sources.
    const auto other = dir + "/prosperotv-source-6.sqlite3";
    ASSERT_TRUE(gate.try_acquire(other));
    model.begin_search();
    model.set_query("Title");
    EXPECT_TRUE(wait([&] { return !model.search_loading(); }, 800)); // it begins after a pause
    gate.release(other);
    EXPECT_TRUE(poll_until(model, [&] { return !model.search_loading(); }));
    model.close();
}

// ---- the on-demand libraries' jobs ----

// Queued at once, they are let in one at a time in the network's order: Home's episodes, On
// Demand, then a search's films and its shows.
TEST_F(UiRetired, HomeEpisodesThenOnDemandThenFilmsThenShows)
{
    small_lists();
    std::string home, other;
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "20", &home));
    ASSERT_TRUE(iptv::BuildXtreamSeriesUrl(account, "21", &other));
    reply(
        home,
        R"({"info":{"name":"Title three"},"episodes":{"1":[{"id":200,"title":"First","episode_num":1,"container_extension":"mp4"}]}})");
    reply(
        other,
        R"({"info":{"name":"Other"},"episodes":{"1":[{"id":210,"title":"Other one","episode_num":1,"container_extension":"mp4"}]}})");
    std::string id;
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        model.vod().select(ptv::VodKind::episodes, "20");
        ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
        ASSERT_TRUE(model.play_vod(0));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        id = request.channel_id;
        model.finish_vod(request, 12000000, 100000000, false);
        model.close();
    }
    ASSERT_TRUE(std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3.vod-2-" +
                                        std::to_string(iptv::CustomSourceId("20")) + ".sqlite3"));
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model)); // the network is the check's until released
    const auto asked_before = host::requests().size();
    const auto passed_before = host::checkpoints_passed().size();
    // Asked for in the opposite order.
    model.begin_search();
    model.vod().select(ptv::VodKind::episodes, "21");
    EXPECT_TRUE(model.play_home(id, true));
    polls(model);
    EXPECT_TRUE(model.vod().requested());
    EXPECT_FALSE(model.vod().on_network());
    EXPECT_TRUE(model.search_loading());
    EXPECT_EQ(host::requests().size(), asked_before); // nothing downloads yet
    host::release_workers();
    // While each saves its list, off the network, the next still waits its turn. Each save
    // passes "save.begin" twice, its own and the host's as it reads the clock: the next hold,
    // armed before this one lets go, skips the second.
    auto saving = host::hold({"ptv-vod", "save.begin"});
    for (int i = 0; i < 4; ++i)
    {
        ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); })) << i;
        const auto asked = host::requests().size();
        polls(model);
        EXPECT_EQ(host::requests().size(), asked) << i;
        const auto next = i < 3 ? host::hold({"ptv-vod", "save.begin", 0, 1}) : 0u;
        host::release(saving);
        saving = next;
    }
    ptv::PlayRequest request;
    ASSERT_TRUE(poll_until(model, [&] { return model.take_play_request(&request); }));
    EXPECT_EQ(request.channel_id, id);
    ASSERT_TRUE(poll_until(
        model,
        [&] { return model.vod().loaded() && !model.vod().busy() && !model.search_loading(); }));
    // What each download asked first, in the order they asked.
    const auto requests = host::requests();
    const auto first = [&](const std::string &part)
    {
        for (std::size_t i = asked_before; i < requests.size(); ++i)
            if (requests[i].url.find(part) != std::string::npos)
                return i;
        return requests.size();
    };
    const auto home_at = first("series_id=20"), other_at = first("series_id=21"),
               films_at = first("action=get_vod_"),
               shows_at = first("action=get_series_categories");
    ASSERT_LT(shows_at, requests.size());
    EXPECT_LT(home_at, other_at);
    EXPECT_LT(other_at, films_at);
    EXPECT_LT(films_at, shows_at);
    // Each began only once the one before had parsed its list and left the network.
    std::vector<std::uint64_t> downloads;
    const auto passed = host::checkpoints_passed();
    for (auto pass = passed.begin() + static_cast<std::ptrdiff_t>(passed_before);
         pass != passed.end(); ++pass)
        if (pass->job == "ptv-vod" && pass->point == "parse")
            downloads.push_back(pass->id);
    ASSERT_EQ(downloads.size(), 4u);
    const auto at = [&](std::uint64_t job, const std::string &point)
    {
        for (std::size_t i = passed_before; i < passed.size(); ++i)
            if (passed[i].id == job && passed[i].point == point)
                return i;
        return passed.size();
    };
    for (std::size_t i = 1; i < downloads.size(); ++i)
        EXPECT_GT(at(downloads[i], "start"), at(downloads[i - 1], "parse")) << i;
    model.end_search();
    model.close();
}

// A list that waits for the network is still asked for: what yields to it goes on yielding,
// and it holds no network turn while it waits.
TEST_F(UiRetired, AQueuedListCountsAsRequested)
{
    small_lists();
    guide_reply();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    const auto vod_threads = threads_named("ptv-vod");
    const auto guides = threads_named("iptv-guide");
    model.vod().select(ptv::VodKind::movies);
    polls(model);
    EXPECT_TRUE(model.releasing());                       // let go for it, and still on the network
    EXPECT_EQ(threads_named("ptv-vod"), vod_threads + 1); // the read alone
    EXPECT_TRUE(model.vod().requested());
    EXPECT_FALSE(model.vod().on_network());
    EXPECT_GE(model.job_stats().queued, 1u);
    model.refresh_guide(); // refused while a list is asked for
    polls(model);
    EXPECT_FALSE(model.guide_refreshing());
    EXPECT_FALSE(model.probe_busy());
    host::release_workers();
    ASSERT_TRUE(
        poll_until(model, [&] { return idle(model) && model.vod().catalog().size() == 2u; }));
    EXPECT_EQ(threads_named("ptv-vod"), vod_threads + 2);
    EXPECT_EQ(threads_named("iptv-guide"), guides);
    model.close();
}

// Two libraries queued at once: neither counts as on the network, nor as busy, for the other.
TEST_F(UiRetired, TwoQueuedLibrariesDoNotBlockEachOther)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_NO_FATAL_FAILURE(check_held(model));
    model.begin_search(); // its films and shows queue first
    polls(model);
    model.vod().select(ptv::VodKind::movies); // then On Demand, which goes ahead of them
    polls(model);
    EXPECT_TRUE(model.vod().requested());
    EXPECT_FALSE(model.vod().on_network());
    EXPECT_FALSE(model.vod().busy());
    EXPECT_TRUE(model.search_loading());
    EXPECT_GE(model.job_stats().queued, 2u);
    host::release_workers();
    ASSERT_TRUE(poll_until(model,
                           [&] {
                               return model.vod().catalog().size() == 2u && !model.vod().busy() &&
                                      !model.search_loading();
                           }));
    EXPECT_EQ(model.search_results("Title").size(), 3u);
    EXPECT_EQ(host::most_networks(), 1u);
    model.end_search();
    model.close();
}

// P-M4: while the free worker frees what the last one left, no list is read or downloaded.
TEST_F(UiRetired, NoSecondLongListWhileTheFreeWorkerRuns)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto ending = host::hold({"iptv-catalog", "end"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    const auto freeing = host::hold({"ptv-free", "start"});
    host::release(ending);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(freeing); }));
    const auto vod_threads = threads_named("ptv-vod");
    model.vod().select(ptv::VodKind::movies);
    polls(model);
    EXPECT_TRUE(model.vod().loading());
    EXPECT_FALSE(model.vod().loaded());
    EXPECT_EQ(threads_named("ptv-vod"), vod_threads);
    EXPECT_EQ(model.job_stats().queued, 0u); // not even queued: it waits in the library
    host::release(freeing);
    ASSERT_TRUE(
        poll_until(model, [&] { return idle(model) && model.vod().catalog().size() == 2u; }));
    EXPECT_GT(threads_named("ptv-vod"), vod_threads);
    model.close();
}

// The refetch lets go when On Demand asks for another list, and goes on for the one it fetches.
TEST_F(UiRetired, TheRefetchYieldsToOnDemandExceptForTheListItAsksFor)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    host::set_unix_time(static_cast<std::uint64_t>(std::time(nullptr)) + 60);
    const auto silent = host::hold({"ptv-vod", "network.silent", 0, 0, true});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(silent); }));
    ASSERT_TRUE(model.refetching_on_demand());
    const auto films = asked("get_vod_streams");
    model.vod().select(ptv::VodKind::movies, {}, true);
    polls(model, 40);
    EXPECT_TRUE(model.vod().list_requested());
    EXPECT_TRUE(host::held(silent)); // the films the refetch fetches: it goes on
    model.vod().select(ptv::VodKind::series, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return !host::held(silent); })); // let go: cancelled
    EXPECT_TRUE(model.refetching_on_demand());                           // and queued again
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
    EXPECT_EQ(model.vod().kind(), ptv::VodKind::series);
    EXPECT_GT(asked("get_vod_streams"), films);
    model.close();
}

// A read held as it opens its file, and again amid its rows: the frame loop goes on.
TEST_F(UiRetired, HoldInsideTheRowReadReturnsTheUi)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto opening = host::hold({"ptv-vod", "read.open"});
    const auto rows = host::hold({"ptv-vod", "read.rows"});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(opening); }));
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            model.begin_search();
            polls(model, 5);
            model.end_search();
        }));
    host::release(opening);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(rows); }));
    EXPECT_TRUE(model.vod().loading());
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            model.vod().select(ptv::VodKind::series);
            polls(model, 5);
        }));
    host::release_workers();
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
    ASSERT_EQ(model.vod().catalog().size(), 1u);
    EXPECT_EQ(model.vod().catalog()[0].name, "Title three");
    model.close();
}

// A download held once its list is parsed, and again as its save swaps the file in: the frame
// loop goes on, and the list is saved whole.
TEST_F(UiRetired, HoldInsideTheParseReturnsTheUi)
{
    small_lists();
    save_lists();
    response("get_vod_streams", R"([{"stream_id":10,"name":"Title one","category_id":1},
                                    {"stream_id":11,"name":"Title two","category_id":1},
                                    {"stream_id":12,"name":"Title four","category_id":1}])");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto file = model.vod().cache_file(ptv::VodKind::movies);
    const auto parsed = host::hold({"ptv-vod", "parse"});
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(parsed); }));
    EXPECT_TRUE(model.vod().downloading());
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            model.begin_search();
            model.set_query("Title");
            polls(model, 5);
            model.end_search();
        }));
    const auto swap = host::hold({"ptv-vod", "save.swap"});
    host::release(parsed);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(swap); }));
    EXPECT_EQ(titles_in(file), 2u); // the old list, until the swap
    EXPECT_TRUE(returns_while_held(
        [&]
        {
            model.vod().select(ptv::VodKind::series);
            polls(model, 5);
        }));
    host::release(swap);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && !model.vod().retiring(); }));
    EXPECT_EQ(titles_in(file), 3u); // let go while saving: saved whole all the same
    model.close();
}

// A long list freed between the libraries' turns and the scheduler's: no download is let in
// while it is still in memory.
TEST_F(UiRetired, NoDownloadIsLetInWhileAListTakenInIsFreed)
{
    small_lists();
    many_films(6000, account);
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search();
    auto &films = model.search_library(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return idle(model) && films.catalog().size() == 6000u; }));
    polls(model);
    const auto parsed = host::hold({"ptv-vod", "parse"});
    model.set_vod_overview(true, true); // the search's films downloaded again, the old ones held
    ASSERT_TRUE(poll_until(model, [&] { return host::held(parsed); }));
    ASSERT_TRUE(films.downloading());
    model.vod().select(ptv::VodKind::series, {}, true);
    // The saved shows are read on a job first: the download is asked for once they are in.
    ASSERT_TRUE(poll_until(model, [&] { return !model.vod().loading(); }));
    polls(model);
    EXPECT_TRUE(model.vod().requested()); // waits for the network
    const auto shows = asked("get_series");
    const auto freeing = host::hold({"ptv-free", "start"});
    host::release(parsed);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(freeing); }, 30));
    polls(model);
    EXPECT_EQ(asked("get_series"), shows);
    EXPECT_FALSE(model.vod().downloading());
    EXPECT_TRUE(model.vod().requested());
    host::release(freeing);
    ASSERT_TRUE(
        poll_until(model, [&] { return !model.vod().requested() && !model.vod().busy(); }, 30));
    EXPECT_GT(asked("get_series"), shows);
    EXPECT_EQ(model.vod().kind(), ptv::VodKind::series);
    EXPECT_TRUE(model.vod().loaded());
    model.set_vod_overview(false);
    model.end_search();
    model.close();
}

// A search's details wait behind an On Demand list asked for first, even while that list
// itself waits for another library's save.
TEST_F(UiRetired, SearchDetailsWaitBehindAWantedOnDemandList)
{
    small_lists();
    save_lists();
    std::string info;
    ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
    for (const char *id : {"10", "11"})
        reply(info + "&vod_id=" + id, R"({"info":{"plot":"More of it"}})");
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    // The shows are downloaded, and held as they are saved, off the network.
    ASSERT_TRUE(std::filesystem::remove(model.vod().cache_file(ptv::VodKind::series)));
    const auto saving = host::hold({"ptv-vod", "save.begin"});
    model.begin_search();
    auto &films = model.search_library(ptv::VodKind::movies);
    ASSERT_TRUE(
        poll_until(model, [&] { return host::held(saving) && films.catalog().size() == 2u; }));
    const auto asked_before = host::requests().size();
    model.vod().select(ptv::VodKind::movies, {}, true);
    ASSERT_TRUE(poll_until(model, [&] { return !model.vod().loading(); }));
    polls(model);
    EXPECT_TRUE(model.vod().requested()); // waits for the save
    EXPECT_EQ(asked("get_vod_streams"), 1u);
    films.request_details(0);
    polls(model);
    EXPECT_EQ(asked("get_vod_info"), 0u);
    host::release(saving);
    ASSERT_TRUE(poll_until(model,
                           [&] {
                               return asked("get_vod_info") == 1u && !films.busy() &&
                                      !films.requested() && idle(model);
                           }));
    const auto requests = host::requests();
    const auto first = [&](const std::string &part)
    {
        for (std::size_t i = asked_before; i < requests.size(); ++i)
            if (requests[i].url.find(part) != std::string::npos)
                return i;
        return requests.size();
    };
    EXPECT_LT(first("action=get_vod_streams"), first("action=get_vod_info"));
    model.end_search();
    model.close();
}

// A library job the scheduler lets go as it ends has its results freed: it is reaped, never
// taken in as an empty list.
TEST_F(UiRetired, ALibraryJobTheSchedulerLetGoIsNotTakenIn)
{
    small_lists();
    save_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto ending = host::hold({"ptv-vod", "end", 0, 0, true});
    model.vod().select(ptv::VodKind::movies);
    ASSERT_TRUE(poll_until(model, [&] { return host::held(ending); }));
    model.shutdown(); // lets every job go, and waits for them
    polls(model);
    EXPECT_FALSE(model.vod().loaded());
    EXPECT_FALSE(model.vod().busy());
}

// The selected source cannot be removed while its channel list updates: the update is not
// ended, and is saved.
TEST_F(UiRetired, TheSelectedSourceIsNotRemovedDuringItsUpdate)
{
    small_lists();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(poll_until(model, [&] { return idle(model); }));
    const auto saving = host::hold({"iptv-catalog", "save.begin"});
    model.refresh();
    ASSERT_TRUE(poll_until(model, [&] { return host::held(saving); }));
    EXPECT_FALSE(model.remove_source(3));
    polls(model);
    host::release(saving);
    ASSERT_TRUE(poll_until(model, [&] { return !model.refreshing(); }));
    EXPECT_EQ(model.status(), "Up to date");
    EXPECT_TRUE(std::filesystem::exists(dir + "/prosperotv-xtream-catalog.sqlite3"));
    model.close();
}

// ---- how long, with long lists (opt-in: --gtest_also_run_disabled_tests) ----

class UiStallBench : public UiStall
{
  protected:
    static constexpr unsigned kFilms = 200000, kShows = 40000, kChannels = 30000;
    static double ms(Clock::duration spent)
    {
        return std::chrono::duration<double, std::milli>(spent).count();
    }
    double time(const char *call, const std::function<void()> &run)
    {
        const auto from = Clock::now();
        run();
        const double spent = ms(Clock::now() - from);
        auto &[longest, count, total] = calls[call];
        longest = std::max(longest, spent);
        ++count;
        total += spent;
        return spent;
    }
    void report(const char *scenario)
    {
        for (const auto &[call, value] : calls)
            std::printf("STALL | %s | %s | longest %.1f ms | %u calls, %.0f ms\n", scenario,
                        call.c_str(), std::get<0>(value), std::get<1>(value), std::get<2>(value));
        std::fflush(stdout);
        calls.clear();
    }
    static std::string categories(unsigned count, const char *word)
    {
        std::string text = "[";
        for (unsigned i = 0; i < count; ++i)
            text += (i ? "," : "") + std::string(R"({"category_id":)") + std::to_string(i) +
                    R"(,"category_name":")" + word + " " + std::to_string(i) + "\"}";
        return text + "]";
    }
    static std::string titles(unsigned count, bool films)
    {
        std::string text = "[";
        char entry[640];
        for (unsigned i = 0; i < count; ++i)
        {
            std::snprintf(entry, sizeof(entry),
                          R"(%s{"%s":%u,"name":"%s %06u of the made-up list","category_id":%u,)"
                          R"("%s":"https://image.invalid/%u.jpg","added":"%u","rating":"6.%u",)"
                          R"("plot":"Synthetic plot %u: somebody goes somewhere and returns.",)"
                          R"("genre":"Kind %u","releaseDate":"20%02u"%s})",
                          i ? "," : "", films ? "stream_id" : "series_id", i + 1,
                          films ? "Film" : "Show", i, i % 400, films ? "stream_icon" : "cover", i,
                          1700000000 + i, i % 10, i, i % 30, i % 25,
                          films ? R"(,"container_extension":"mp4")" : "");
            text += entry;
        }
        return text + "]";
    }
    static std::string channels(unsigned count)
    {
        std::string text = "[";
        char entry[320];
        for (unsigned i = 0; i < count; ++i)
        {
            std::snprintf(entry, sizeof(entry),
                          R"(%s{"stream_id":%u,"name":"%c Channel %05u","category_id":%u,)"
                          R"("epg_channel_id":"c%u.invalid"})",
                          i ? "," : "", i + 1, 'A' + static_cast<int>(i % 26), i, i % 300, i);
            text += entry;
        }
        return text + "]";
    }
    void big_lists()
    {
        response("", R"({"user_info":{"auth":1}})");
        response("get_live_categories", categories(300, "Live group"));
        response("get_live_streams", channels(kChannels));
        response("get_vod_categories", categories(400, "Film group"));
        response("get_vod_streams", titles(kFilms, true));
        response("get_series_categories", categories(400, "Show group"));
        response("get_series", titles(kShows, false));
        std::string url;
        ASSERT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
        reply(url, "<tv></tv>");
    }
    bool settle(ptv::Model &model)
    {
        return poll_until(model, [&] { return idle(model); }, 600);
    }
    // One frame as App::update() has it.
    void frame(ptv::Model &model, ptv::SearchSheet &sheet)
    {
        time("poll", [&] { model.poll(); });
        time("sheet.update", [&] { sheet.update(0.016f); });
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    std::map<std::string, std::tuple<double, unsigned, double>> calls;
};

TEST_F(UiStallBench, DISABLED_LongLists)
{
    big_lists();
    const hui::ui::Fonts fonts{};
    hui::ui::Feedback feedback;
    const auto say = [](const char *when, const ptv::Model &model)
    { std::printf("STATUS | %s | %s\n", when, model.search_status().c_str()); };

    {
        ptv::Model model(dir);
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::SearchSheet sheet(shared);
        time("open", [&] { model.open(); });
        report("first start, nothing saved");
        // Search opened by hand while the very first lists download.
        time("refresh", [&] { model.refresh(); });
        time("sheet.open", [&] { sheet.open(feedback); });
        model.set_query("0123");
        say("channel list downloading", model);
        while (model.refreshing())
            frame(model, sheet);
        report("channel list finishes, search open, nothing on demand saved");
        say("films downloading", model);
        while (!idle(model))
            frame(model, sheet);
        report("films then shows download, search open with a query");
        ASSERT_EQ(model.vod_count(ptv::VodKind::movies), kFilms);
        ASSERT_EQ(model.vod_count(ptv::VodKind::series), kShows);
        time("sheet.dismiss", [&] { sheet.dismiss(); });
        report("search closed, both lists held");
        time("close", [&] { model.close(); });
        calls.clear();
    }
    const auto start = [&](ptv::Model &model)
    {
        time("open", [&] { model.open(); });
        ASSERT_TRUE(settle(model));
    };
    {
        ptv::Model model(dir);
        start(model);
        report("start-up with everything saved");
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::SearchSheet sheet(shared);
        time("sheet.open", [&] { sheet.open(feedback); });
        for (int i = 0; i < 10; ++i)
            frame(model, sheet);
        say("saved lists being read", model);
        time("sheet.dismiss (end_search)", [&] { sheet.dismiss(); });
        report("search closed during the saved lists' read");
        time("sheet.open", [&] { sheet.open(feedback); });
        const char *queries[] = {"f", "fi", "fil", "film", "zzzz", "0199", "made-up"};
        for (unsigned i = 0; !idle(model); ++i)
        {
            if (i % 20 == 0 && i < 140) // then a pause, or the other sources are never searched
                time("set_query", [&] { model.set_query(queries[i / 20 % 7]); });
            frame(model, sheet);
        }
        report("typing while the saved lists are read");
        for (const char *query : queries)
        {
            time("set_query", [&] { model.set_query(query); });
            time("search_results", [&] { (void)model.search_results(query); });
        }
        report("typing with everything loaded");
        model.clear_filters();
        sheet.dismiss();
        ASSERT_TRUE(settle(model));
        model.close();
        calls.clear();
    }
    // The counts download of the On Demand menu, met at three points.
    std::uintmax_t list_bytes = 0;
    for (const auto &entry : std::filesystem::directory_iterator(dir))
        if (entry.path().filename().string().starts_with("response"))
            list_bytes = std::max(list_bytes, entry.file_size());
    for (const double part : {0.5, 1.0, 1.2})
        for (const bool opening : {true, false})
        {
            ptv::Model model(dir);
            start(model);
            calls.clear();
            ptv::UiSession ui_session;
            ptv::Shared shared(model, ui_session, fonts, {});
            ptv::SearchSheet sheet(shared);
            const auto before = host::delivered_bytes();
            if (opening)
                model.set_vod_overview(true, true);
            else
            {
                model.set_vod_overview(true);
                ASSERT_TRUE(settle(model));
                sheet.open(feedback);
                ASSERT_TRUE(settle(model));
                model.set_vod_overview(true, true);
            }
            const auto wanted =
                static_cast<std::size_t>(static_cast<double>(list_bytes) * std::min(part, 1.0));
            ASSERT_TRUE(
                poll_until(model, [&] { return host::delivered_bytes() - before >= wanted; }, 600));
            if (part > 1.0) // well into the save
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
            say("films updating", model);
            if (opening)
                time("sheet.open (begin_search)", [&] { sheet.open(feedback); });
            else
                time("sheet.dismiss (end_search)", [&] { sheet.dismiss(); });
            char name[96];
            std::snprintf(name, sizeof(name), "search %s, films %s", opening ? "opened" : "closed",
                          part < 1.0    ? "half downloaded"
                          : part == 1.0 ? "just downloaded"
                                        : "being saved");
            report(name);
            model.close();
        }
    {
        ptv::Model model(dir);
        start(model);
        calls.clear();
        ptv::UiSession ui_session;
        ptv::Shared shared(model, ui_session, fonts, {});
        ptv::SearchSheet sheet(shared);
        sheet.open(feedback);
        model.set_query("0123");
        ASSERT_TRUE(settle(model));
        time("refresh", [&] { model.refresh(); });
        while (model.refreshing())
            frame(model, sheet);
        report("channel list update with search open and both lists held");
        while (model.search_loading())
            frame(model, sheet);
        report("the saved lists read again after it");
        sheet.dismiss();
        time("vod.select", [&] { model.vod().select(ptv::VodKind::movies); });
        ASSERT_TRUE(settle(model));
        calls.clear();
        std::string info;
        ASSERT_TRUE(iptv::BuildXtreamApiUrl(account, "get_vod_info", &info));
        reply(info + "&vod_id=1", R"({"info":{"plot":"More of it"}})");
        time("request_details", [&] { model.vod().request_details(0); });
        while (model.vod().requested() || model.vod().busy())
            frame(model, sheet);
        report("one film's details arrive");
        model.close();
    }
}

TEST_F(UiStallBench, DISABLED_OtherSourcesSearchIsLeft)
{
    small_lists();
    std::uint64_t fingerprint = 0;
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        for (const auto &source : library.sources())
            if (source.id == 6)
                fingerprint = source.fingerprint;
    }
    ASSERT_NE(fingerprint, 0u);
    iptv::Catalog films;
    films.source_id = fingerprint;
    for (unsigned i = 0; i < kFilms; ++i)
    {
        iptv::Channel item;
        item.source_id = fingerprint;
        item.media_kind = iptv::MediaKind::movie;
        item.id = "film:" + std::to_string(i);
        item.name = "Film " + std::to_string(i);
        item.url = "https://second.invalid/movie/u/p/" + std::to_string(i) + ".mp4";
        item.group_title = "Group " + std::to_string(i % 400);
        films.Add(item);
    }
    const auto live = dir + "/prosperotv-source-6.sqlite3";
    ASSERT_EQ(iptv::SaveCatalog(
                  live + ".vod-0-" + std::to_string(iptv::CustomSourceId({})) + ".sqlite3", films),
              iptv::StoreStatus::ok);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    model.begin_search();
    ASSERT_TRUE(settle(model));
    model.set_query("Film");
    const auto until = Clock::now() + std::chrono::milliseconds(200); // 150 ms is the typing pause
    while (Clock::now() < until)
        model.poll();
    time("end_search", [&] { model.end_search(); });
    report("search closed while another source's films are read");
    model.close();
}

// What the frame loop does with a finished list, piece by piece.
TEST_F(UiStallBench, DISABLED_Pieces)
{
    big_lists();
    iptv::Catalog films;
    ptv::VodMetadata details;
    std::string error;
    ASSERT_TRUE(
        ptv::load_vod(account, ptv::VodKind::movies, {}, &films, nullptr, &error, &details));
    const auto file = dir + "/films.sqlite3";
    time("worker: save_vod_list", [&] { (void)ptv::save_vod_list(file, films, details); });
    time("worker: LoadCatalog",
         [&]
         {
             iptv::Catalog read;
             (void)iptv::LoadCatalog(file, &read, {.quick_check = false});
         });
    ptv::VodMetadata copy;
    time("worker: load_vod_metadata", [&] { copy = ptv::load_vod_metadata(file, films); });
    ptv::VodMetadata second_copy;
    time("worker: copy the details", [&] { second_copy = copy; });
    time("ui: free the details", [&] { copy.clear(); });
    time("ui: vod_summary", [&] { (void)ptv::vod_summary(films, 1); });
    time("ui: InspectCatalog",
         [&]
         {
             iptv::StoreReport found;
             (void)iptv::InspectCatalog(file, &found, nullptr);
         });
    time("ui: note_scripts over names, groups, details",
         [&]
         {
             bool east = false, korean = false;
             for (const auto item : films)
             {
                 ptv::note_scripts(item.name, &east, &korean);
                 ptv::note_scripts(item.group_title, &east, &korean);
                 const auto &found = second_copy[std::string(item.id)];
                 ptv::note_scripts(found.plot, &east, &korean);
                 ptv::note_scripts(found.cast, &east, &korean);
                 ptv::note_scripts(found.genre, &east, &korean);
             }
         });
    time("ui: free the list", [&] { films.Clear(); });
    iptv::Catalog live;
    live.source_id = 1;
    for (unsigned i = 0; i < kChannels; ++i)
    {
        iptv::Channel item;
        item.source_id = 1;
        item.id = "channel:" + std::to_string(i);
        item.name = "Channel " + std::to_string(i);
        item.url = "https://stream.invalid/" + std::to_string(i);
        item.group_title = "Group " + std::to_string(i % 300);
        live.Add(item);
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
    time("ui: observe_channels, new", [&] { (void)library.observe_channels(3, live, 1); });
    time("ui: observe_channels, known", [&] { (void)library.observe_channels(3, live, 2); });
    time("ui: channel_history", [&] { (void)library.channel_history(3, live); });
    ptv::CatalogIndex index;
    time("ui (start-up): index build", [&] { index.build(live); });
    report("pieces");
}
// The suite fails a test whose UI thread waits (ui_thread_check.hpp).
static_assert(std::is_base_of_v<UiThreadChecked, UiStall>);
static_assert(std::is_base_of_v<UiThreadChecked, UiRetired>);
static_assert(std::is_base_of_v<UiThreadChecked, UiStallBench>);
} // namespace
